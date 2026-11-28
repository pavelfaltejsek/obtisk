#include "printer_server.h"

#include <WiFi.h>

#include "config.h"
#include "escpos.h"
#include "net.h"
#include "usb_printer.h"

static constexpr uint32_t IDLE_END_MS = 30000;     // job ends when the client closes or is silent this long
static constexpr uint32_t WAIT_PRINTER_MS = 10000; // a job waits this long for a missing printer
static constexpr size_t MAX_JOB_BYTES = 4 * 1024 * 1024;

static SemaphoreHandle_t job_mtx;
static SemaphoreHandle_t st_mtx;
static struct {
  uint32_t jobs = 0, failed = 0;
  bool busy = false;
  String client;
  uint32_t job_bytes = 0;
  uint32_t last_job_ms = 0;
  uint32_t last_job_bytes = 0;
  String last_error;
  uint16_t port = 0;
} st;

static void set_busy(bool busy, const String& client = "") {
  xSemaphoreTake(st_mtx, portMAX_DELAY);
  st.busy = busy;
  st.client = client;
  st.job_bytes = 0;
  xSemaphoreGive(st_mtx);
}

// a whole job is read into PSRAM first (like the Pi: plain text needs to be seen complete)
static bool write_job(const uint8_t* data, size_t len) {
  if (escpos_is_plain_text(data, len)) {
    auto out = escpos_render_text(String((const char*)data, len));
    return usb_printer_write(out.data(), out.size());
  }
  return usb_printer_write(data, len);
}

static void count_failed(const char* why) {
  xSemaphoreTake(st_mtx, portMAX_DELAY);
  st.failed++;
  st.last_error = why;
  xSemaphoreGive(st_mtx);
}

static void job(NetworkClient& c) {
  String peer = c.remoteIP().toString();
  set_busy(true, peer);
  size_t cap = 64 * 1024, total = 0;
  uint8_t* buf = (uint8_t*)ps_malloc(cap);
  uint32_t last_rx = millis();
  bool too_big = false;
  while (buf && (c.connected() || c.available())) {
    if (total == cap) {
      if (cap >= MAX_JOB_BYTES) {
        too_big = true;
        break;
      }
      uint8_t* nb = (uint8_t*)ps_realloc(buf, cap * 2);
      if (!nb) {
        too_big = true;
        break;
      }
      buf = nb;
      cap *= 2;
    }
    int n = c.read(buf + total, cap - total);
    if (n > 0) {
      total += n;
      last_rx = millis();
      xSemaphoreTake(st_mtx, portMAX_DELAY);
      st.job_bytes = total;
      xSemaphoreGive(st_mtx);
    } else {
      if (millis() - last_rx > IDLE_END_MS) break;
      delay(2);
    }
  }
  c.stop();
  bool ok = false;
  if (!buf) {
    count_failed("out of memory");
  } else if (too_big) {
    count_failed("job too big");
  } else if (total) {
    uint32_t start = millis();
    while (!usb_printer_present() && millis() - start < WAIT_PRINTER_MS) delay(100);
    xSemaphoreTake(job_mtx, portMAX_DELAY);
    ok = usb_printer_present() && write_job(buf, total);
    xSemaphoreGive(job_mtx);
    if (!ok) count_failed(usb_printer_present() ? "printer stopped accepting data" : "no printer");
  }
  free(buf);
  xSemaphoreTake(st_mtx, portMAX_DELAY);
  if (total) st.jobs++;
  st.last_job_ms = millis();
  st.last_job_bytes = total;
  xSemaphoreGive(st_mtx);
  set_busy(false);
  log_i("print: job from %s, %u bytes%s", peer.c_str(), (unsigned)total, ok || !total ? "" : " - FAILED");
}

static void server_task(void*) {
  NetworkServer server;
  uint16_t port = 0;
  uint32_t gen = 0;
  while (!net_connected() && !net_ap_active()) delay(200);  // lwIP is up only once Wi-Fi started
  for (;;) {
    if (gen != g_cfg_gen) {
      gen = g_cfg_gen;
      uint16_t p = config_get().printer_port;
      if (p != port) {
        if (port) server.end();
        port = p;
        server.begin(port);
        server.setNoDelay(true);
        xSemaphoreTake(st_mtx, portMAX_DELAY);
        st.port = port;
        xSemaphoreGive(st_mtx);
        log_i("print: listening on TCP %u", port);
      }
    }
    NetworkClient c = server.accept();
    if (!c) {
      delay(50);
      continue;
    }
    job(c);
    c.stop();
  }
}

bool printer_print(const uint8_t* data, size_t len) {
  if (xSemaphoreTake(job_mtx, pdMS_TO_TICKS(2000)) != pdTRUE) return false;
  bool ok = usb_printer_write(data, len);
  xSemaphoreGive(job_mtx);
  return ok;
}

bool printer_print_job(const uint8_t* data, size_t len, String& err) {
  uint32_t start = millis();
  while (!usb_printer_present() && millis() - start < WAIT_PRINTER_MS) delay(100);
  if (!usb_printer_present()) {
    err = "offline";
    count_failed("no printer");
    return false;
  }
  set_busy(true, "pull");
  xSemaphoreTake(job_mtx, portMAX_DELAY);
  bool ok = write_job(data, len);
  xSemaphoreGive(job_mtx);
  if (!ok) {
    err = "printer stopped accepting data";
    count_failed(err.c_str());
  }
  xSemaphoreTake(st_mtx, portMAX_DELAY);
  st.jobs++;
  st.last_job_ms = millis();
  st.last_job_bytes = len;
  xSemaphoreGive(st_mtx);
  set_busy(false);
  return ok;
}

void printer_server_begin() {
  job_mtx = xSemaphoreCreateMutex();
  st_mtx = xSemaphoreCreateMutex();
  xTaskCreate(server_task, "print9100", 6144, nullptr, 4, nullptr);
}

void printer_server_json(JsonObject o) {
  xSemaphoreTake(st_mtx, portMAX_DELAY);
  o["port"] = st.port;
  o["busy"] = st.busy;
  if (st.busy) {
    o["client"] = st.client;
    o["job_bytes"] = st.job_bytes;
  }
  o["jobs"] = st.jobs;
  o["failed"] = st.failed;
  if (st.last_job_ms) {
    o["last_job_s"] = (millis() - st.last_job_ms) / 1000;
    o["last_job_bytes"] = st.last_job_bytes;
  }
  if (!st.last_error.isEmpty()) o["last_error"] = st.last_error;
  xSemaphoreGive(st_mtx);
}
