#include "usb_bus.h"

#include <vector>

#include "usb_printer.h"
#include "usb_serial.h"

struct UsbIface {
  uint8_t number, cls, subclass, protocol;
};

struct UsbDev {
  uint8_t addr;
  usb_device_handle_t handle;
  uint16_t vid, pid;
  uint8_t cls;
  uint8_t speed;
  String product, manufacturer;
  String driver;
  std::vector<UsbIface> ifaces;
};

static SemaphoreHandle_t mtx;
static usb_host_client_handle_t client;
static std::vector<UsbDev> devices;
static QueueHandle_t gone_queue;   // handles to release + close outside the client task

usb_host_client_handle_t usb_client() { return client; }

static String str_desc(const usb_str_desc_t* d) {
  String s;
  if (!d) return s;
  for (int i = 0; i < (d->bLength - 2) / 2; i++) {
    uint16_t c = d->wData[i];
    s += (c >= 0x20 && c < 0x7F) ? (char)c : '?';
  }
  return s;
}

bool usb_find_bulk(const usb_config_desc_t* cd, uint8_t cls, UsbEndpoints& out) {
  int offset = 0;
  const usb_standard_desc_t* p = (const usb_standard_desc_t*)cd;
  bool in_match = false;
  UsbEndpoints cur;
  while ((p = usb_parse_next_descriptor(p, cd->wTotalLength, &offset)) != nullptr) {
    if (p->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
      if (in_match && cur.ep_out && cur.ep_in) break;
      const usb_intf_desc_t* id = (const usb_intf_desc_t*)p;
      in_match = id->bAlternateSetting == 0 && (cls == 0xFF || id->bInterfaceClass == cls);
      cur = UsbEndpoints();
      cur.iface = id->bInterfaceNumber;
    } else if (p->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT && in_match) {
      const usb_ep_desc_t* ep = (const usb_ep_desc_t*)p;
      uint8_t type = ep->bmAttributes & 0x03;
      bool is_in = ep->bEndpointAddress & 0x80;
      if (type == USB_BM_ATTRIBUTES_XFER_BULK && is_in && !cur.ep_in) {
        cur.ep_in = ep->bEndpointAddress;
        cur.mps_in = ep->wMaxPacketSize;
      } else if (type == USB_BM_ATTRIBUTES_XFER_BULK && !is_in && !cur.ep_out) {
        cur.ep_out = ep->bEndpointAddress;
        cur.mps_out = ep->wMaxPacketSize;
      } else if (type == USB_BM_ATTRIBUTES_XFER_INT && is_in && !cur.ep_intr) {
        cur.ep_intr = ep->bEndpointAddress;
      }
    }
  }
  if (in_match && (cur.ep_out || cur.ep_in)) {
    out = cur;
    return true;
  }
  return false;
}

void usb_hide_unused_endpoints(const usb_config_desc_t* cd, uint8_t iface, const uint8_t* keep, int nkeep) {
  int offset = 0;
  usb_standard_desc_t* p = (usb_standard_desc_t*)cd;  // the cache lives in RAM; IDF hands it out as const
  usb_intf_desc_t* cur = nullptr;
  while ((p = (usb_standard_desc_t*)usb_parse_next_descriptor(p, cd->wTotalLength, &offset)) != nullptr) {
    if (p->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
      usb_intf_desc_t* id = (usb_intf_desc_t*)p;
      cur = (id->bInterfaceNumber == iface && id->bAlternateSetting == 0) ? id : nullptr;
    } else if (p->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT && cur) {
      uint8_t addr = ((usb_ep_desc_t*)p)->bEndpointAddress;
      bool used = false;
      for (int i = 0; i < nkeep; i++) used |= keep[i] == addr;
      if (!used) {
        p->bDescriptorType = 0xFF;  // parsers look for type 0x05 only
        cur->bNumEndpoints--;
        log_i("usb: endpoint 0x%02x of interface %u not used - no pipe", addr, iface);
      }
    }
  }
}

// --- blocking transfers ----------------------------------------------------------
static void xfer_cb(usb_transfer_t* t) { xSemaphoreGive((SemaphoreHandle_t)t->context); }

static esp_err_t run(usb_transfer_t* t, uint32_t timeout_ms, bool control) {
  SemaphoreHandle_t sem = xSemaphoreCreateBinary();
  t->callback = xfer_cb;
  t->context = sem;
  esp_err_t e = control ? usb_host_transfer_submit_control(client, t) : usb_host_transfer_submit(t);
  if (e != ESP_OK) {
    vSemaphoreDelete(sem);
    return e;
  }
  if (xSemaphoreTake(sem, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
    if (!control) {  // cancel: halt + flush makes the transfer complete as CANCELED
      usb_host_endpoint_halt(t->device_handle, t->bEndpointAddress);
      usb_host_endpoint_flush(t->device_handle, t->bEndpointAddress);
    }
    bool done = xSemaphoreTake(sem, pdMS_TO_TICKS(3000)) == pdTRUE;
    if (!control) usb_host_endpoint_clear(t->device_handle, t->bEndpointAddress);
    if (!done) return ESP_ERR_INVALID_STATE;  // still in flight: caller must not free it (leaks sem)
    vSemaphoreDelete(sem);
    return ESP_ERR_TIMEOUT;
  }
  vSemaphoreDelete(sem);
  return t->status == USB_TRANSFER_STATUS_COMPLETED ? ESP_OK : ESP_FAIL;
}

esp_err_t usb_control(usb_device_handle_t dev, uint8_t bm_request_type, uint8_t b_request, uint16_t w_value,
                      uint16_t w_index, uint8_t* data, uint16_t w_length, uint32_t timeout_ms) {
  usb_transfer_t* t;
  if (usb_host_transfer_alloc(sizeof(usb_setup_packet_t) + w_length, 0, &t) != ESP_OK) return ESP_ERR_NO_MEM;
  usb_setup_packet_t* s = (usb_setup_packet_t*)t->data_buffer;
  s->bmRequestType = bm_request_type;
  s->bRequest = b_request;
  s->wValue = w_value;
  s->wIndex = w_index;
  s->wLength = w_length;
  bool in = bm_request_type & 0x80;
  if (!in && w_length) memcpy(t->data_buffer + sizeof(usb_setup_packet_t), data, w_length);
  t->device_handle = dev;
  t->bEndpointAddress = 0;
  t->num_bytes = sizeof(usb_setup_packet_t) + w_length;
  esp_err_t e = run(t, timeout_ms, true);
  if (e == ESP_OK && in && w_length) {
    int got = t->actual_num_bytes - (int)sizeof(usb_setup_packet_t);
    if (got > 0) memcpy(data, t->data_buffer + sizeof(usb_setup_packet_t), min(got, (int)w_length));
  }
  if (e != ESP_ERR_INVALID_STATE) usb_host_transfer_free(t);
  return e;
}

int usb_bulk_out(usb_device_handle_t dev, uint8_t ep, const uint8_t* data, size_t len, uint32_t timeout_ms) {
  constexpr size_t CHUNK = 4096;
  usb_transfer_t* t;
  if (usb_host_transfer_alloc(CHUNK, 0, &t) != ESP_OK) return -1;
  size_t sent = 0;
  esp_err_t e = ESP_OK;
  while (sent < len) {
    size_t n = min(CHUNK, len - sent);
    memcpy(t->data_buffer, data + sent, n);
    t->device_handle = dev;
    t->bEndpointAddress = ep;
    t->num_bytes = n;
    t->timeout_ms = 0;
    e = run(t, timeout_ms, false);
    if (e != ESP_OK) break;
    sent += t->actual_num_bytes;
  }
  if (e != ESP_ERR_INVALID_STATE) usb_host_transfer_free(t);
  return e == ESP_OK ? (int)sent : -1;
}

int usb_bulk_in(usb_device_handle_t dev, uint8_t ep, uint16_t mps, uint8_t* data, size_t len, uint32_t timeout_ms) {
  size_t n = (len + mps - 1) / mps * mps;  // IN transfers must be a multiple of MPS
  usb_transfer_t* t;
  if (usb_host_transfer_alloc(n, 0, &t) != ESP_OK) return -1;
  t->device_handle = dev;
  t->bEndpointAddress = ep;
  t->num_bytes = n;
  esp_err_t e = run(t, timeout_ms, false);
  int got = 0;
  if (e == ESP_OK) {
    got = min((int)len, t->actual_num_bytes);
    memcpy(data, t->data_buffer, got);
  }
  if (e != ESP_ERR_INVALID_STATE) usb_host_transfer_free(t);
  return e == ESP_OK ? got : (e == ESP_ERR_TIMEOUT ? 0 : -1);
}

// --- enumeration -----------------------------------------------------------------
static void on_new_device(uint8_t addr) {
  UsbDev d{};
  d.addr = addr;
  if (usb_host_device_open(client, addr, &d.handle) != ESP_OK) {
    log_w("usb: cannot open device %u", addr);
    return;
  }
  usb_device_info_t info;
  usb_host_device_info(d.handle, &info);
  d.speed = info.speed;
  d.product = str_desc(info.str_desc_product);
  d.manufacturer = str_desc(info.str_desc_manufacturer);
  const usb_device_desc_t* dd;
  usb_host_get_device_descriptor(d.handle, &dd);
  d.vid = dd->idVendor;
  d.pid = dd->idProduct;
  d.cls = dd->bDeviceClass;
  const usb_config_desc_t* cd = nullptr;
  if (usb_host_get_active_config_descriptor(d.handle, &cd) == ESP_OK) {
    int offset = 0;
    const usb_standard_desc_t* p = (const usb_standard_desc_t*)cd;
    while ((p = usb_parse_next_descriptor(p, cd->wTotalLength, &offset)) != nullptr) {
      if (p->bDescriptorType != USB_B_DESCRIPTOR_TYPE_INTERFACE) continue;
      const usb_intf_desc_t* id = (const usb_intf_desc_t*)p;
      if (id->bAlternateSetting == 0)
        d.ifaces.push_back({id->bInterfaceNumber, id->bInterfaceClass, id->bInterfaceSubClass, id->bInterfaceProtocol});
    }
  }
  log_i("usb: device %u attached: %04x:%04x class %02x '%s' '%s'", addr, d.vid, d.pid, d.cls,
        d.manufacturer.c_str(), d.product.c_str());
  if (cd && usb_printer_attach(d.handle, dd, cd, d.product)) d.driver = "printer";
  else if (cd && usb_serial_attach(d.handle, dd, cd, d.product)) d.driver = "serial";
  if (d.driver.isEmpty()) log_i("usb: no driver for %04x:%04x", d.vid, d.pid);
  xSemaphoreTake(mtx, portMAX_DELAY);
  devices.push_back(std::move(d));
  xSemaphoreGive(mtx);
}

static void on_gone(usb_device_handle_t h) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  for (auto it = devices.begin(); it != devices.end(); ++it) {
    if (it->handle != h) continue;
    log_i("usb: device %u (%04x:%04x) removed", it->addr, it->vid, it->pid);
    devices.erase(it);
    break;
  }
  xSemaphoreGive(mtx);
  usb_printer_gone(h);  // non-blocking: just marks it
  usb_serial_gone(h);
  xQueueSend(gone_queue, &h, portMAX_DELAY);
}

static void client_cb(const usb_host_client_event_msg_t* msg, void*) {
  if (msg->event == USB_HOST_CLIENT_EVENT_NEW_DEV) on_new_device(msg->new_dev.address);
  else if (msg->event == USB_HOST_CLIENT_EVENT_DEV_GONE) on_gone(msg->dev_gone.dev_hdl);
}

static void host_task(void*) {
  usb_host_config_t cfg = {};
  cfg.intr_flags = ESP_INTR_FLAG_LEVEL1;
  esp_err_t e = usb_host_install(&cfg);
  if (e != ESP_OK) {
    log_e("usb: host install failed: %s", esp_err_to_name(e));
    vTaskDelete(nullptr);
  }
  log_i("usb: host installed");
  for (;;) {
    uint32_t flags;
    usb_host_lib_handle_events(portMAX_DELAY, &flags);
    if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) usb_host_device_free_all();
  }
}

static void client_task(void*) {
  vTaskDelay(pdMS_TO_TICKS(200));  // host_task installs the library first
  usb_host_client_config_t cc = {};
  cc.is_synchronous = false;
  cc.max_num_event_msg = 8;
  cc.async.client_event_callback = client_cb;
  ESP_ERROR_CHECK(usb_host_client_register(&cc, &client));
  for (;;) usb_host_client_handle_events(client, portMAX_DELAY);
}

// releases interfaces of removed devices once their drivers are idle, then closes them
static void cleanup_task(void*) {
  for (;;) {
    usb_device_handle_t h;
    if (xQueueReceive(gone_queue, &h, portMAX_DELAY) != pdTRUE) continue;
    usb_printer_detach(h);
    usb_serial_detach(h);
    usb_host_device_close(client, h);
  }
}

void usb_bus_begin() {
  usb_printer_init();
  usb_serial_init();
  mtx = xSemaphoreCreateMutex();
  gone_queue = xQueueCreate(8, sizeof(usb_device_handle_t));
  xTaskCreatePinnedToCore(host_task, "usb_host", 4096, nullptr, 10, nullptr, 0);
  xTaskCreatePinnedToCore(client_task, "usb_client", 6144, nullptr, 9, nullptr, 0);
  xTaskCreate(cleanup_task, "usb_cleanup", 4096, nullptr, 5, nullptr);
}

void usb_bus_json(JsonArray arr) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  for (auto& d : devices) {
    JsonObject o = arr.add<JsonObject>();
    char id[10];
    snprintf(id, sizeof id, "%04x:%04x", d.vid, d.pid);
    o["addr"] = d.addr;
    o["id"] = id;
    o["speed"] = d.speed == USB_SPEED_FULL ? "full" : "low";
    if (!d.manufacturer.isEmpty()) o["manufacturer"] = d.manufacturer;
    if (!d.product.isEmpty()) o["product"] = d.product;
    o["driver"] = d.driver.isEmpty() ? "none" : d.driver;
    JsonArray ifs = o["interfaces"].to<JsonArray>();
    for (auto& i : d.ifaces) {
      char c[12];
      snprintf(c, sizeof c, "%02x/%02x/%02x", i.cls, i.subclass, i.protocol);
      ifs.add(c);
    }
  }
  xSemaphoreGive(mtx);
}
