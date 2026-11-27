#include "usb_printer.h"

#include "usb_bus.h"


static SemaphoreHandle_t io_mtx;     // held while a write or status request runs
static SemaphoreHandle_t st_mtx;     // protects st
static usb_device_handle_t dev = nullptr;
static volatile bool gone = false;
static UsbEndpoints eps;

static struct {
  String id, product;
  uint32_t bytes = 0;
  uint32_t errors = 0;
  int port_status = -1;   // last GET_PORT_STATUS byte, -1 = unknown
  uint32_t status_ms = 0;
} st;

void usb_printer_init() {
  io_mtx = xSemaphoreCreateMutex();
  st_mtx = xSemaphoreCreateMutex();
}

bool usb_printer_attach(usb_device_handle_t d, const usb_device_desc_t* dd, const usb_config_desc_t* cd,
                        const String& product) {
  UsbEndpoints e;
  if (!usb_find_bulk(cd, USB_CLASS_PRINTER, e) || !e.ep_out) return false;
  if (dev) {
    log_w("printer: a second printer is ignored");
    return false;
  }
  usb_hide_unused_endpoints(cd, e.iface, &e.ep_out, 1);  // bulk IN unused (status via GET_PORT_STATUS)
  if (usb_host_interface_claim(usb_client(), d, e.iface, 0) != ESP_OK) {
    log_w("printer: cannot claim interface %u", e.iface);
    return false;
  }
  eps = e;
  gone = false;
  dev = d;
  char id[10];
  snprintf(id, sizeof id, "%04x:%04x", dd->idVendor, dd->idProduct);
  xSemaphoreTake(st_mtx, portMAX_DELAY);
  st.id = id;
  st.product = product;
  st.port_status = -1;
  xSemaphoreGive(st_mtx);
  log_i("printer: %s '%s' ready (if %u, out 0x%02x, in 0x%02x)", id, product.c_str(), e.iface, e.ep_out, e.ep_in);
  return true;
}

void usb_printer_gone(usb_device_handle_t d) {
  if (d == dev) gone = true;
}

void usb_printer_detach(usb_device_handle_t d) {
  if (d != dev) return;
  xSemaphoreTake(io_mtx, portMAX_DELAY);  // a running transfer finishes with NO_DEVICE
  usb_host_interface_release(usb_client(), d, eps.iface);
  dev = nullptr;
  xSemaphoreGive(io_mtx);
  log_i("printer: removed");
}

bool usb_printer_present() { return dev && !gone; }

// GET_PORT_STATUS: bit 5 paper empty, bit 4 selected, bit 3 not error
static void poll_status() {
  uint8_t b = 0;
  esp_err_t e = usb_control(dev, 0xA1, 0x01, 0, (uint16_t)eps.iface << 8, &b, 1, 500);
  xSemaphoreTake(st_mtx, portMAX_DELAY);
  st.port_status = e == ESP_OK ? b : -1;
  st.status_ms = millis();
  xSemaphoreGive(st_mtx);
}

bool usb_printer_write(const uint8_t* data, size_t len, uint32_t timeout_ms) {
  xSemaphoreTake(io_mtx, portMAX_DELAY);
  bool ok = false;
  if (dev && !gone) {
    int n = usb_bulk_out(dev, eps.ep_out, data, len, timeout_ms);
    ok = n == (int)len;
    xSemaphoreTake(st_mtx, portMAX_DELAY);
    if (n > 0) st.bytes += n;
    if (!ok) st.errors++;
    xSemaphoreGive(st_mtx);
    if (!ok) log_w("printer: write failed (%d of %u bytes)", n, (unsigned)len);
  }
  xSemaphoreGive(io_mtx);
  return ok;
}

void usb_printer_json(JsonObject o) {
  bool present = usb_printer_present();
  // refresh the port status at most every 2 s, never while a job is printing
  if (present && millis() - st.status_ms > 2000 && xSemaphoreTake(io_mtx, 0) == pdTRUE) {
    if (dev && !gone) poll_status();
    xSemaphoreGive(io_mtx);
  }
  xSemaphoreTake(st_mtx, portMAX_DELAY);
  o["present"] = present;
  if (present) {
    o["id"] = st.id;
    o["product"] = st.product;
    if (st.port_status >= 0) {
      o["paper_low"] = (bool)(st.port_status & 0x20);  // "paper empty" bit; the TM-T88V sets it at near-end
      o["online"] = (bool)(st.port_status & 0x10);
      o["error"] = !(st.port_status & 0x08);
    }
  }
  o["bytes"] = st.bytes;
  o["errors"] = st.errors;
  xSemaphoreGive(st_mtx);
}
