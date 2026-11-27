#include "raw_bridge.h"

#include <WiFi.h>

#include "config.h"
#include "net.h"
#include "usb_serial.h"

static SemaphoreHandle_t mtx;
static struct {
  bool listening = false;
  uint16_t port = 0;
  String client;
  uint32_t since_ms = 0;
  uint32_t to_station = 0, from_station = 0;
  uint32_t connections = 0;
} st;

static void raw_task(void*) {
  while (!net_connected() && !net_ap_active()) delay(200);  // lwIP is up only once Wi-Fi started
  NetworkServer server;
  NetworkClient client;
  uint16_t port = 0;
  uint32_t gen = 0;
  bool enabled = false;
  uint32_t baud = 38400;
  static uint8_t buf[1024];
  for (;;) {
    if (gen != g_cfg_gen) {
      gen = g_cfg_gen;
      Config c = config_get();
      bool want = c.mode == Mode::Raw;
      if (!want || c.raw_port != port) {
        if (client) client.stop();
        if (port) server.end();
        port = 0;
      }
      enabled = want;
      baud = c.baud ? c.baud : 38400;
      if (enabled && !port) {
        port = c.raw_port;
        server.begin(port);
        server.setNoDelay(true);
        log_i("raw: listening on TCP %u", port);
      }
      if (enabled) usb_serial_set_baud(baud);
      xSemaphoreTake(mtx, portMAX_DELAY);
      st.listening = enabled;
      st.port = port;
      if (!client) st.client = "";
      xSemaphoreGive(mtx);
    }
    if (!enabled) {
      delay(200);
      continue;
    }
    NetworkClient n = server.accept();
    if (n) {
      if (client) {
        log_i("raw: %s replaced by %s", client.remoteIP().toString().c_str(), n.remoteIP().toString().c_str());
        client.stop();
      }
      client = n;
      client.setNoDelay(true);
      usb_serial_set_baud(baud);
      usb_serial_flush_input();
      xSemaphoreTake(mtx, portMAX_DELAY);
      st.client = client.remoteIP().toString();
      st.since_ms = millis();
      st.connections++;
      xSemaphoreGive(mtx);
      log_i("raw: client %s", st.client.c_str());
    }
    bool busy = false;
    if (client && client.connected()) {
      int avail = client.available();
      if (avail > 0) {
        int r = client.read(buf, min(avail, (int)sizeof buf));
        if (r > 0 && usb_serial_write(buf, r) > 0) st.to_station += r;
        busy = true;
      }
      int m = usb_serial_read(buf, sizeof buf, busy ? 0 : 5);
      if (m > 0) {
        client.write(buf, m);
        st.from_station += m;
      }
    } else {
      if (client) {
        log_i("raw: client %s left", st.client.c_str());
        client.stop();
        xSemaphoreTake(mtx, portMAX_DELAY);
        st.client = "";
        xSemaphoreGive(mtx);
      }
      uint8_t drop[256];
      usb_serial_read(drop, sizeof drop, 20);  // nobody listening: discard station output
    }
  }
}

void raw_bridge_begin() {
  mtx = xSemaphoreCreateMutex();
  xTaskCreate(raw_task, "raw10001", 6144, nullptr, 5, nullptr);
}

void raw_bridge_json(JsonObject o) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  o["listening"] = st.listening;
  if (st.listening) o["port"] = st.port;
  if (!st.client.isEmpty()) {
    o["client"] = st.client;
    o["connected_s"] = (millis() - st.since_ms) / 1000;
  }
  o["connections"] = st.connections;
  o["to_station"] = st.to_station;
  o["from_station"] = st.from_station;
  xSemaphoreGive(mtx);
}
