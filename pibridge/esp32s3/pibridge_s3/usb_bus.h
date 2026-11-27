// USB host on the ESP32-S3 OTG port (external hubs supported by ESP-IDF 5.5).
// Keeps a list of attached devices and hands them to the class drivers (printer, USB-serial).
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#include <usb/usb_host.h>

void usb_bus_begin();
void usb_bus_json(JsonArray arr);   // attached devices with VID/PID, class and interfaces
usb_host_client_handle_t usb_client();

// --- helpers for class drivers -------------------------------------------------
struct UsbEndpoints {
  uint8_t iface = 0xFF;
  uint8_t ep_out = 0, ep_in = 0, ep_intr = 0;
  uint16_t mps_out = 64, mps_in = 64;
};
// first interface matching cls (0xFF = any) with bulk endpoints
bool usb_find_bulk(const usb_config_desc_t* cd, uint8_t cls, UsbEndpoints& out);

// The S3 host controller has only 8 channels and every claimed endpoint keeps one. Endpoints a
// driver never uses (printer bulk IN, USB-serial interrupt IN) are hidden in the cached config
// descriptor before usb_host_interface_claim(), so no pipe is allocated for them.
void usb_hide_unused_endpoints(const usb_config_desc_t* cd, uint8_t iface, const uint8_t* keep, int nkeep);

// blocking transfers (call from any task except the USB client task)
esp_err_t usb_control(usb_device_handle_t dev, uint8_t bm_request_type, uint8_t b_request, uint16_t w_value,
                      uint16_t w_index, uint8_t* data, uint16_t w_length, uint32_t timeout_ms = 1000);
// bulk OUT: sends all of data (split as needed); returns bytes sent or -1
int usb_bulk_out(usb_device_handle_t dev, uint8_t ep, const uint8_t* data, size_t len, uint32_t timeout_ms);
// bulk IN: one transfer, up to len bytes; returns bytes received, 0 on timeout, -1 on error
int usb_bulk_in(usb_device_handle_t dev, uint8_t ep, uint16_t mps, uint8_t* data, size_t len, uint32_t timeout_ms);
