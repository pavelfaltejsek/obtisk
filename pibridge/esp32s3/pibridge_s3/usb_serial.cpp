#include "usb_serial.h"

#include <freertos/stream_buffer.h>

#include "usb_bus.h"

volatile uint32_t g_usb_serial_gen = 0;
volatile uint32_t g_usb_serial_attach_gen = 0;

enum class Chip : uint8_t { None, Pl2303Hxn, Pl2303Legacy, Cp210x, Ch34x, Ftdi, CdcAcm };

static const char* chip_name(Chip c) {
  switch (c) {
    case Chip::Pl2303Hxn: return "PL2303 (HXN/GT)";
    case Chip::Pl2303Legacy: return "PL2303 (HX/TA)";
    case Chip::Cp210x: return "CP210x";
    case Chip::Ch34x: return "CH340/CH341";
    case Chip::Ftdi: return "FTDI";
    case Chip::CdcAcm: return "CDC-ACM";
    default: return "";
  }
}

static constexpr size_t RX_BUF = 8192;
static constexpr int N_IN = 2;

static SemaphoreHandle_t io_mtx;      // control + bulk OUT
static SemaphoreHandle_t st_mtx;
static StreamBufferHandle_t rxbuf;
static TaskHandle_t task;

static usb_device_handle_t dev = nullptr;
static volatile bool gone = false, ready = false, rx_running = false;
static volatile int in_flight = 0;
static usb_transfer_t* in_xfer[N_IN];
static Chip chip = Chip::None;
static UsbEndpoints eps;
static uint8_t ctrl_iface = 0;        // CDC-ACM: communication interface (class requests)
static bool pl_hx = false;            // legacy PL2303: HX variant
static uint32_t baud = 38400;

static struct {
  String id, product, error;
  uint32_t rx = 0, tx = 0, overflow = 0;
} st;

static void set_error(const String& e) {
  xSemaphoreTake(st_mtx, portMAX_DELAY);
  st.error = e;
  xSemaphoreGive(st_mtx);
  if (!e.isEmpty()) log_w("serial: %s", e.c_str());
}

// --- RX: continuously queued bulk IN transfers ------------------------------------
static void in_cb(usb_transfer_t* t) {
  if (t->status == USB_TRANSFER_STATUS_COMPLETED) {
    uint8_t* d = t->data_buffer;
    int n = t->actual_num_bytes;
    uint32_t dropped = 0;
    if (chip == Chip::Ftdi) {  // every max-packet starts with 2 modem status bytes
      for (int off = 0; off < n; off += eps.mps_in) {
        int len = min((int)eps.mps_in, n - off) - 2;
        if (len > 0) dropped += len - xStreamBufferSend(rxbuf, d + off + 2, len, 0);
      }
    } else if (n > 0) {
      dropped = n - xStreamBufferSend(rxbuf, d, n, 0);
    }
    st.rx += n;
    st.overflow += dropped;
    if (rx_running && !gone && usb_host_transfer_submit(t) == ESP_OK) return;
  } else if (t->status != USB_TRANSFER_STATUS_CANCELED && t->status != USB_TRANSFER_STATUS_NO_DEVICE) {
    log_w("serial: IN transfer status %d", t->status);
  }
  in_flight = in_flight - 1;
}

static bool start_rx() {
  rx_running = true;
  size_t n = eps.mps_in * (chip == Chip::Ftdi ? 1 : 8);
  for (int i = 0; i < N_IN; i++) {
    if (!in_xfer[i] && usb_host_transfer_alloc(n, 0, &in_xfer[i]) != ESP_OK) return false;
    usb_transfer_t* t = in_xfer[i];
    t->device_handle = dev;
    t->bEndpointAddress = eps.ep_in;
    t->num_bytes = n;
    t->callback = in_cb;
    t->context = nullptr;
    t->timeout_ms = 0;
    in_flight = in_flight + 1;
    if (usb_host_transfer_submit(t) != ESP_OK) {
      in_flight = in_flight - 1;
      return false;
    }
  }
  return true;
}

static void stop_rx() {
  rx_running = false;
  if (in_flight > 0 && dev) {
    usb_host_endpoint_halt(dev, eps.ep_in);
    usb_host_endpoint_flush(dev, eps.ep_in);
    for (int i = 0; i < 100 && in_flight > 0; i++) vTaskDelay(pdMS_TO_TICKS(10));
    usb_host_endpoint_clear(dev, eps.ep_in);
  }
  if (in_flight <= 0)
    for (auto& t : in_xfer) {
      usb_host_transfer_free(t);
      t = nullptr;
    }
  else log_w("serial: %d IN transfers still in flight", in_flight);
}

// --- chip specific setup -------------------------------------------------------------
static bool ctl(uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint8_t* data = nullptr, uint16_t len = 0) {
  esp_err_t e = usb_control(dev, type, req, value, index, data, len, 1000);
  if (e != ESP_OK) log_w("serial: control %02x/%02x %04x %04x failed: %s", type, req, value, index, esp_err_to_name(e));
  return e == ESP_OK;
}

static bool pl_read(uint16_t value) {  // legacy vendor read (1 byte)
  uint8_t b;
  return ctl(0xC0, 0x01, value, 0, &b, 1);
}
static bool pl_write(uint16_t value, uint16_t index) { return ctl(0x40, 0x01, value, index); }

static bool cdc_line_coding(uint16_t iface, uint32_t b) {  // SET_LINE_CODING 8N1
  uint8_t lc[7] = {(uint8_t)b, (uint8_t)(b >> 8), (uint8_t)(b >> 16), (uint8_t)(b >> 24), 0, 0, 8};
  return ctl(0x21, 0x20, 0, iface, lc, 7);
}
static bool cdc_ctrl_lines(uint16_t iface) { return ctl(0x21, 0x22, 0x0003, iface); }  // DTR + RTS

static bool chip_init() {
  switch (chip) {
    case Chip::Pl2303Hxn:
      // reset both pipes (PL2303_HXN_RESET_REG 0x07), then no flow control (FLOWCTRL_REG 0x0a = 0x1c)
      if (!ctl(0x40, 0x80, 0x07, 0x03)) return false;
      {
        uint8_t r = 0;
        if (ctl(0xC0, 0x81, 0x0a, 0, &r, 1)) ctl(0x40, 0x80, 0x0a, (r & ~0x1c) | 0x1c);
      }
      return true;
    case Chip::Pl2303Legacy:
      // the "magic" start-up sequence of the Linux driver
      pl_read(0x8484);
      pl_write(0x0404, 0);
      pl_read(0x8484);
      pl_read(0x8383);
      pl_read(0x8484);
      pl_write(0x0404, 1);
      pl_read(0x8484);
      pl_read(0x8383);
      pl_write(0, 1);
      pl_write(1, 0);
      if (!pl_write(2, pl_hx ? 0x44 : 0x24)) return false;
      pl_write(0, 0);  // no flow control
      return true;
    case Chip::Cp210x:
      return ctl(0x41, 0x00, 0x0001, eps.iface);  // IFC_ENABLE
    case Chip::Ch34x:
      return ctl(0x40, 0xA1, 0, 0);  // SERIAL_INIT
    case Chip::Ftdi:
      ctl(0x40, 0x00, 0, 0);                 // reset
      ctl(0x40, 0x02, 0, 0);                 // no flow control
      return ctl(0x40, 0x04, 0x0008, 0);     // 8N1
    case Chip::CdcAcm:
      return true;
    default:
      return false;
  }
}

static bool chip_set_baud(uint32_t b) {
  switch (chip) {
    case Chip::Pl2303Hxn:
    case Chip::Pl2303Legacy:
      return cdc_line_coding(0, b) && cdc_ctrl_lines(0);
    case Chip::CdcAcm:
      return cdc_line_coding(ctrl_iface, b) && cdc_ctrl_lines(ctrl_iface);
    case Chip::Cp210x: {
      uint8_t d[4] = {(uint8_t)b, (uint8_t)(b >> 8), (uint8_t)(b >> 16), (uint8_t)(b >> 24)};
      return ctl(0x41, 0x1E, 0, eps.iface, d, 4) &&      // SET_BAUDRATE
             ctl(0x41, 0x03, 0x0800, eps.iface) &&       // SET_LINE_CTL 8N1
             ctl(0x41, 0x07, 0x0303, eps.iface);         // SET_MHS DTR+RTS
    }
    case Chip::Ch34x: {
      uint32_t factor = 1532620800u / b;  // CH341_BAUDBASE_FACTOR
      int divisor = 3;
      while (factor > 0xfff0 && divisor) {
        factor >>= 3;
        divisor--;
      }
      if (factor > 0xfff0) return false;
      factor = 0x10000 - factor;
      uint16_t a = (factor & 0xff00) | divisor;
      return ctl(0x40, 0x9A, 0x1312, a) && ctl(0x40, 0x9A, 0x0f2c, factor & 0xff) &&
             ctl(0x40, 0x9A, 0x2518, 0xC3) &&            // LCR: RX + TX enable, CS8
             ctl(0x40, 0xA4, (uint16_t)~0x60, 0);        // modem control: DTR + RTS active (inverted)
    }
    case Chip::Ftdi: {
      // FT232R/BM: 3 MHz / baud with eighths encoded in bits 14..16
      static const uint8_t frac_code[8] = {0, 3, 2, 4, 1, 5, 6, 7};
      uint32_t div8 = (3000000u * 8 + b / 2) / b;
      uint32_t enc = (div8 >> 3) | ((uint32_t)frac_code[div8 & 7] << 14);
      if (enc == 1) enc = 0;  // 2 MBd special case of the chip
      return ctl(0x40, 0x03, enc & 0xFFFF, (enc >> 16) & 1) && ctl(0x40, 0x01, 0x0303, 0);  // + DTR/RTS
    }
    default:
      return false;
  }
}

// --- attach / detach -------------------------------------------------------------------
static Chip detect(const usb_device_desc_t* dd, const usb_config_desc_t* cd, UsbEndpoints& e, uint8_t& ctrl) {
  uint16_t vid = dd->idVendor, pid = dd->idProduct;
  if (vid == 0x067b) {
    if (!usb_find_bulk(cd, 0xFF, e)) return Chip::None;
    bool hxn = pid == 0x23a3 || pid == 0x23b3 || pid == 0x23c3 || pid == 0x23d3 || pid == 0x23e3 || pid == 0x23f3;
    pl_hx = dd->bDeviceClass != 0x02 && dd->bMaxPacketSize0 == 0x40;
    return hxn ? Chip::Pl2303Hxn : Chip::Pl2303Legacy;
  }
  if (vid == 0x10c4 && usb_find_bulk(cd, 0xFF, e)) return Chip::Cp210x;
  if (vid == 0x1a86 && (pid == 0x7523 || pid == 0x5523) && usb_find_bulk(cd, 0xFF, e)) return Chip::Ch34x;
  if (vid == 0x0403 && usb_find_bulk(cd, 0xFF, e)) return Chip::Ftdi;
  if (usb_find_bulk(cd, 0x0A, e)) {  // CDC data interface; the comm interface is the one before it
    ctrl = e.iface ? e.iface - 1 : 0;
    return Chip::CdcAcm;
  }
  return Chip::None;
}

bool usb_serial_attach(usb_device_handle_t d, const usb_device_desc_t* dd, const usb_config_desc_t* cd,
                       const String& product) {
  UsbEndpoints e;
  uint8_t ctrl = 0;
  Chip c = detect(dd, cd, e, ctrl);
  if (c == Chip::None || !e.ep_in || !e.ep_out) return false;
  if (dev) {
    log_w("serial: a second USB-serial adapter is ignored");
    return false;
  }
  uint8_t keep[2] = {e.ep_in, e.ep_out};
  usb_hide_unused_endpoints(cd, e.iface, keep, 2);  // interrupt IN (line state) unused
  esp_err_t ce = usb_host_interface_claim(usb_client(), d, e.iface, 0);
  if (ce != ESP_OK) {
    log_w("serial: cannot claim interface %u: %s", e.iface, esp_err_to_name(ce));
    set_error(String("cannot claim the adapter: ") + esp_err_to_name(ce));
    return false;
  }
  if (c == Chip::CdcAcm && ctrl != e.iface) usb_host_interface_claim(usb_client(), d, ctrl, 0);
  chip = c;
  eps = e;
  ctrl_iface = ctrl;
  gone = false;
  ready = false;
  dev = d;
  char id[10];
  snprintf(id, sizeof id, "%04x:%04x", dd->idVendor, dd->idProduct);
  xSemaphoreTake(st_mtx, portMAX_DELAY);
  st.id = id;
  st.product = product;
  st.error = "";
  xSemaphoreGive(st_mtx);
  log_i("serial: %s %s (if %u, in 0x%02x, out 0x%02x)", id, chip_name(c), e.iface, e.ep_in, e.ep_out);
  xTaskNotifyGive(task);  // set-up needs control transfers - not allowed in the client task
  return true;
}

void usb_serial_gone(usb_device_handle_t d) {
  if (d != dev) return;
  gone = true;
  ready = false;
  g_usb_serial_gen = g_usb_serial_gen + 1;
  g_usb_serial_attach_gen = g_usb_serial_attach_gen + 1;
}

void usb_serial_detach(usb_device_handle_t d) {
  if (d != dev) return;
  xSemaphoreTake(io_mtx, portMAX_DELAY);
  stop_rx();
  usb_host_interface_release(usb_client(), d, eps.iface);
  if (chip == Chip::CdcAcm && ctrl_iface != eps.iface) usb_host_interface_release(usb_client(), d, ctrl_iface);
  dev = nullptr;
  chip = Chip::None;
  xSemaphoreGive(io_mtx);
  log_i("serial: adapter removed");
}

static void serial_task(void*) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    xSemaphoreTake(io_mtx, portMAX_DELAY);
    if (dev && !gone && !ready) {
      xStreamBufferReset(rxbuf);
      if (!chip_init()) set_error("adapter init failed");
      else if (!chip_set_baud(baud)) set_error("cannot set baud rate");
      else if (!start_rx()) set_error("cannot start receiving");
      else {
        ready = true;
        set_error("");
        log_i("serial: ready at %u baud", (unsigned)baud);
      }
      g_usb_serial_gen = g_usb_serial_gen + 1;
      g_usb_serial_attach_gen = g_usb_serial_attach_gen + 1;
    }
    xSemaphoreGive(io_mtx);
  }
}

// --- API ---------------------------------------------------------------------------------
void usb_serial_init() {
  io_mtx = xSemaphoreCreateMutex();
  st_mtx = xSemaphoreCreateMutex();
  rxbuf = xStreamBufferCreate(RX_BUF, 1);
  xTaskCreate(serial_task, "usb_serial", 4096, nullptr, 6, &task);
}

bool usb_serial_ready() { return ready && !gone; }
uint32_t usb_serial_baud() { return baud; }

bool usb_serial_set_baud(uint32_t b) {
  if (b == baud && ready) return true;
  xSemaphoreTake(io_mtx, portMAX_DELAY);
  baud = b;
  bool ok = !(dev && !gone && ready) || chip_set_baud(b);
  xSemaphoreGive(io_mtx);
  if (ok) g_usb_serial_gen = g_usb_serial_gen + 1;
  return ok;
}

int usb_serial_read(uint8_t* buf, size_t len, uint32_t timeout_ms) {
  if (!usb_serial_ready()) {
    vTaskDelay(pdMS_TO_TICKS(min(timeout_ms, (uint32_t)100)));
    return -1;
  }
  return xStreamBufferReceive(rxbuf, buf, len, pdMS_TO_TICKS(timeout_ms));
}

int usb_serial_write(const uint8_t* data, size_t len) {
  xSemaphoreTake(io_mtx, portMAX_DELAY);
  int n = -1;
  if (dev && !gone && ready) n = usb_bulk_out(dev, eps.ep_out, data, len, 2000);
  xSemaphoreGive(io_mtx);
  if (n > 0) st.tx += n;
  return n;
}

void usb_serial_flush_input() { xStreamBufferReset(rxbuf); }

void usb_serial_json(JsonObject o) {
  xSemaphoreTake(st_mtx, portMAX_DELAY);
  o["present"] = dev != nullptr && !gone;
  o["ready"] = usb_serial_ready();
  if (dev && !gone) {
    o["id"] = st.id;
    o["chip"] = chip_name(chip);
    o["product"] = st.product;
  }
  o["baud"] = baud;
  o["rx"] = st.rx;
  o["tx"] = st.tx;
  if (st.overflow) o["overflow"] = st.overflow;
  if (!st.error.isEmpty()) o["error"] = st.error;
  xSemaphoreGive(st_mtx);
}
