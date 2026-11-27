// USB Printer class (TM-T88V in "Printer class" USB mode, 04b8:0e02): raw bytes to bulk OUT,
// paper / error state from GET_PORT_STATUS. One printer at a time.
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#include <usb/usb_host.h>

void usb_printer_init();   // before usb_bus_begin()
// called by usb_bus (client task: claim only, no transfers)
bool usb_printer_attach(usb_device_handle_t dev, const usb_device_desc_t* dd, const usb_config_desc_t* cd,
                        const String& product);
void usb_printer_gone(usb_device_handle_t dev);     // client task, non-blocking
void usb_printer_detach(usb_device_handle_t dev);   // cleanup task, waits for a running write

bool usb_printer_present();
// sends raw bytes; returns false if there is no printer or it stopped accepting data
bool usb_printer_write(const uint8_t* data, size_t len, uint32_t timeout_ms = 10000);
void usb_printer_json(JsonObject o);
