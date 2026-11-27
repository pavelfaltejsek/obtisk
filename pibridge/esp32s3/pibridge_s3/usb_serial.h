// USB-serial adapter for the SportIdent station (one at a time):
//   PL2303 (HXN e.g. 067b:23a3 and legacy HX/TA), CP210x (BSM7/8-USB 10c4:800a), CH340/CH341,
//   FTDI FT232, CDC-ACM. Always 8N1, no flow control, DTR+RTS on. Logic follows Linux drivers.
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#include <usb/usb_host.h>

void usb_serial_init();   // before usb_bus_begin()
// called by usb_bus (client task: claim only; the adapter is set up by the serial task)
bool usb_serial_attach(usb_device_handle_t dev, const usb_device_desc_t* dd, const usb_config_desc_t* cd,
                       const String& product);
void usb_serial_gone(usb_device_handle_t dev);
void usb_serial_detach(usb_device_handle_t dev);

bool usb_serial_ready();
uint32_t usb_serial_baud();
bool usb_serial_set_baud(uint32_t baud);        // blocking (control transfers)
int usb_serial_read(uint8_t* buf, size_t len, uint32_t timeout_ms);  // 0 = timeout, -1 = no adapter
int usb_serial_write(const uint8_t* data, size_t len);               // -1 = failed
void usb_serial_flush_input();
// change notifications: bumped on attach / detach / baud change
extern volatile uint32_t g_usb_serial_gen;
// bumped only when the adapter appears / disappears / gets ready (not on baud changes)
extern volatile uint32_t g_usb_serial_attach_gen;
void usb_serial_json(JsonObject o);
