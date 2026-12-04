#include "ble_printer.h"

#include <BLEDevice.h>

// --- receipt bitmap ------------------------------------------------------------
static uint32_t next_cp(const char*& s) {  // UTF-8 -> code point
  uint8_t c = *s++;
  if (c < 0x80) return c;
  int n = (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : 0;
  uint32_t cp = c & (0x3F >> n);
  for (int i = 0; i < n && (*s & 0xC0) == 0x80; i++) cp = (cp << 6) | (*s++ & 0x3F);
  return cp;
}

static int utf8_len(const char* s) {
  int n = 0;
  while (*s) {
    next_cp(s);
    n++;
  }
  return n;
}

static int glyph_index(const LcdFont& f, uint32_t cp) {
  int lo = 0, hi = f.count - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (f.codepoints[mid] == cp) return mid;
    if (f.codepoints[mid] < cp) lo = mid + 1;
    else hi = mid - 1;
  }
  return cp == '?' ? 0 : glyph_index(f, '?');
}

void Receipt::feed(int px) { rows.resize(rows.size() + px * BPR, 0); }

void Receipt::rule(int thickness, int gap) {
  feed(gap);
  rows.resize(rows.size() + thickness * BPR, 0xFF);
  feed(gap);
}

// draws s into band (f.h * scale rows) from x on; stops at the paper edge
void Receipt::glyphs(uint8_t* band, int x, const char* s, const LcdFont& f, int scale) {
  int gw = f.w * scale;
  while (*s) {
    uint32_t cp = next_cp(s);
    if (x + gw > W) break;
    const uint8_t* g = f.bitmaps + glyph_index(f, cp) * f.h * f.bytes_per_row;
    for (int r = 0; r < f.h; r++) {
      uint32_t bits = 0;
      for (int b = 0; b < f.bytes_per_row; b++) bits = (bits << 8) | g[r * f.bytes_per_row + b];
      int top = f.bytes_per_row * 8 - 1;
      for (int col = 0; col < f.w; col++) {
        if (!((bits >> (top - col)) & 1)) continue;
        for (int sy = 0; sy < scale; sy++)
          for (int sx = 0; sx < scale; sx++) {
            int px = x + col * scale + sx;
            band[(r * scale + sy) * BPR + px / 8] |= 0x80 >> (px % 8);
          }
      }
    }
    x += gw;
  }
}

void Receipt::text(const char* s, const LcdFont& f, Align a, int scale) {
  size_t at = rows.size();
  feed(f.h * scale);
  int w = utf8_len(s) * f.w * scale;
  int x = a == Left ? 0 : a == Center ? (W - w) / 2 : W - w;
  glyphs(rows.data() + at, max(0, x), s, f, scale);
}

void Receipt::text_lr(const char* left, const char* right, const LcdFont& f) {
  size_t at = rows.size();
  feed(f.h);
  glyphs(rows.data() + at, 0, left, f, 1);
  int x = W - utf8_len(right) * f.w;
  if (x < 0) x = 0;
  // clear what the left text drew under the right one
  for (int r = 0; r < f.h; r++)
    for (int px = x; px < W; px++) rows[at + r * BPR + px / 8] &= ~(0x80 >> (px % 8));
  glyphs(rows.data() + at, x, right, f, 1);
}

// --- BLE -------------------------------------------------------------------------
static const char* SVC = "49535343-fe7d-4ae5-8fa9-9fafd205e455";
static const char* CH_WRITE = "49535343-8841-43f4-a8d4-ecbe34729bb3";
static const char* CH_NOTIFY = "49535343-1e4d-4bd9-ba61-23c647249616";
static constexpr uint32_t IDLE_DISCONNECT_MS = 60000;  // let the phone app have the printer between jobs
static constexpr int QUEUE_LEN = 4;

static std::function<BlePrinterSettings()> get_settings;
static std::function<uint32_t()> get_gen;
static QueueHandle_t q;  // Receipt*
static SemaphoreHandle_t mtx;

static struct {
  String state = "off";  // off | idle | scanning | connecting | connected | printing | not found | error
  String error;
  String name, address;  // printer found by the last scan
  String info;           // status reply: HV=..,SV=..,VOLT=..,DPI=..
  int volt_mv = 0;
  uint32_t printed = 0, failed = 0;
  uint32_t last_ms = 0;  // last job done
} st;

static String notify_buf;  // written from the BLE host task

static void set_state(const char* s, const String& err = "") {
  xSemaphoreTake(mtx, portMAX_DELAY);
  st.state = s;
  st.error = err;
  xSemaphoreGive(mtx);
}

static BLEClient* client = nullptr;
static BLERemoteCharacteristic* wr = nullptr;
static BLEAddress found_addr;
static uint8_t found_type = 0;
static bool have_addr = false;

static void disconnect() {
  if (client && client->isConnected()) client->disconnect();
  wr = nullptr;
}

static bool is_mac(const String& s) { return s.length() == 17 && s[2] == ':' && s[5] == ':'; }

static bool scan(const BlePrinterSettings& s, String& err) {
  set_state("scanning");
  BLEScan* sc = BLEDevice::getScan();
  sc->setActiveScan(true);
  sc->setInterval(100);
  sc->setWindow(99);
  BLEScanResults* res = sc->start(5, false);
  String want = s.target;
  want.toLowerCase();
  have_addr = false;
  for (int i = 0; res && i < res->getCount() && !have_addr; i++) {
    BLEAdvertisedDevice d = res->getDevice(i);
    String name = d.haveName() ? d.getName() : "";
    String addr = d.getAddress().toString();
    String lname = name;
    lname.toLowerCase();
    addr.toLowerCase();
    bool match = want.isEmpty() ? lname.startsWith("yhk-") : is_mac(want) ? addr == want : lname.startsWith(want);
    if (!match) continue;
    found_addr = d.getAddress();
    found_type = d.getAddressType();
    have_addr = true;
    xSemaphoreTake(mtx, portMAX_DELAY);
    st.name = name;
    st.address = addr;
    xSemaphoreGive(mtx);
  }
  sc->clearResults();
  if (!have_addr) err = want.isEmpty() ? "no YHK-xxxx printer in range (on? connected to a phone?)" : "printer '" + s.target + "' not found";
  return have_addr;
}

static bool write(const uint8_t* d, size_t n) { return wr && wr->writeValue(const_cast<uint8_t*>(d), n, true); }

static bool connect(const BlePrinterSettings& s, String& err) {
  if (client && client->isConnected() && wr) return true;
  if (!have_addr && !scan(s, err)) return false;
  set_state("connecting");
  if (!client) client = BLEDevice::createClient();
  if (!client->connect(found_addr, found_type, 10000)) {
    have_addr = false;  // rescan next time (other address, printer off)
    err = "connect failed";
    return false;
  }
  BLERemoteService* svc = client->getService(SVC);
  wr = svc ? svc->getCharacteristic(CH_WRITE) : nullptr;
  BLERemoteCharacteristic* nt = svc ? svc->getCharacteristic(CH_NOTIFY) : nullptr;
  if (!wr) {
    err = "printer service not found (not a YHK printer?)";
    disconnect();
    have_addr = false;
    return false;
  }
  if (nt && nt->canNotify())
    nt->registerForNotify([](BLERemoteCharacteristic*, uint8_t* d, size_t n, bool) {
      for (size_t i = 0; i < n && notify_buf.length() < 96; i++)
        if (d[i]) notify_buf += (char)d[i];
    });
  // status: HV=H1.0,SV=V1.01,VOLT=7600mv,DPI=384,
  notify_buf = "";
  static const uint8_t q_status[] = {0x1E, 0x47, 0x03};
  write(q_status, sizeof q_status);
  for (int i = 0; i < 20 && notify_buf.indexOf("DPI=") < 0; i++) vTaskDelay(pdMS_TO_TICKS(50));
  xSemaphoreTake(mtx, portMAX_DELAY);
  if (notify_buf.length()) {
    st.info = notify_buf;
    int v = notify_buf.indexOf("VOLT=");
    if (v >= 0) st.volt_mv = notify_buf.substring(v + 5).toInt();
  }
  xSemaphoreGive(mtx);
  set_state("connected");
  return true;
}

static bool send_receipt(const Receipt& r, bool flip, String& err) {
  static const uint8_t init[] = {0x1B, 0x40};
  static const uint8_t heat[] = {0x1B, 0x37, 0x07, 0xA0, 0x02};  // max dots 64, heat time 1.6 ms, interval 20 us
  static const uint8_t start[] = {0x1D, 0x49, 0xF0, 0x19};
  if (!write(init, sizeof init)) return err = "write failed", false;
  vTaskDelay(pdMS_TO_TICKS(500));
  write(heat, sizeof heat);
  vTaskDelay(pdMS_TO_TICKS(200));
  write(start, sizeof start);
  vTaskDelay(pdMS_TO_TICKS(500));
  size_t chunk = client->getMTU() > 23 ? client->getMTU() - 3 : 20;
  std::vector<uint8_t> buf;
  buf.reserve(chunk + 56);
  int h = r.height();
  for (int i = 0; i < h; i++) {
    static const uint8_t row_hdr[] = {0x1D, 0x76, 0x30, 0x00, Receipt::BPR, 0x00, 0x01, 0x00};
    buf.insert(buf.end(), row_hdr, row_hdr + sizeof row_hdr);
    const uint8_t* src = r.rows.data() + (flip ? h - 1 - i : i) * Receipt::BPR;
    if (flip) {  // mirror the row: last byte first, bits reversed
      for (int b = Receipt::BPR - 1; b >= 0; b--) {
        uint8_t v = src[b], o = 0;
        for (int k = 0; k < 8; k++) o |= ((v >> k) & 1) << (7 - k);
        buf.push_back(o);
      }
    } else {
      buf.insert(buf.end(), src, src + Receipt::BPR);
    }
    while (buf.size() >= chunk || (i == h - 1 && !buf.empty())) {
      size_t n = min(chunk, buf.size());
      if (!write(buf.data(), n)) return err = "write failed (disconnected?)", false;
      buf.erase(buf.begin(), buf.begin() + n);
    }
  }
  uint8_t tail[8];
  memset(tail, 0x0A, sizeof tail);
  write(tail, sizeof tail);
  return true;
}

static void task(void*) {
  uint32_t seen_gen = 0;
  BlePrinterSettings s;
  bool ble_up = false;
  auto reload = [&] {  // settings changed: apply them (also right after a job arrived)
    if (get_gen() == seen_gen) return;
    seen_gen = get_gen();
    BlePrinterSettings n = get_settings();
    if (n.target != s.target) {
      disconnect();
      have_addr = false;
    }
    s = n;
    if (!s.enabled) disconnect();
    set_state(s.enabled ? "idle" : "off");
  };
  for (;;) {
    reload();
    Receipt* r = nullptr;
    xQueueReceive(q, &r, pdMS_TO_TICKS(1000));
    reload();
    if (!s.enabled) {
      delete r;
      continue;
    }
    if (!ble_up) {
      BLEDevice::init("");
      BLEDevice::setMTU(247);
      ble_up = true;
    }
    if (!r) {
      if (client && client->isConnected() && millis() - st.last_ms > IDLE_DISCONNECT_MS) {
        disconnect();
        set_state("idle");
      }
      continue;
    }
    String err;
    bool ok = false;
    for (int attempt = 0; attempt < 2 && !ok; attempt++) {  // second try after a reconnect
      if (!connect(s, err)) continue;
      set_state("printing");
      ok = send_receipt(*r, s.flip, err);
      if (!ok) disconnect();
    }
    delete r;
    xSemaphoreTake(mtx, portMAX_DELAY);
    if (ok) st.printed++;
    else st.failed++;
    st.last_ms = millis();
    xSemaphoreGive(mtx);
    if (ok) log_i("printer: receipt printed");
    else log_w("printer: %s", err.c_str());
    set_state(ok ? "connected" : (have_addr ? "error" : "not found"), err);
  }
}

void ble_printer_begin(std::function<BlePrinterSettings()> settings, std::function<uint32_t()> gen) {
  get_settings = settings;
  get_gen = gen;
  mtx = xSemaphoreCreateMutex();
  q = xQueueCreate(QUEUE_LEN, sizeof(Receipt*));
  xTaskCreate(task, "bleprn", 6144, nullptr, 2, nullptr);
}

bool ble_printer_print(Receipt&& r, String& err) {
  if (!get_settings || !get_settings().enabled) return err = "printer off", false;
  Receipt* p = new Receipt(std::move(r));
  if (xQueueSend(q, &p, 0) != pdTRUE) {
    delete p;
    return err = "print queue full", false;
  }
  return true;
}

void ble_printer_json(JsonObject o) {
  if (!mtx) {
    o["state"] = "off";
    return;
  }
  xSemaphoreTake(mtx, portMAX_DELAY);
  o["state"] = st.state;
  if (!st.error.isEmpty()) o["error"] = st.error;
  if (!st.name.isEmpty()) o["name"] = st.name;
  if (!st.address.isEmpty()) o["address"] = st.address;
  if (!st.info.isEmpty()) o["info"] = st.info;
  if (st.volt_mv) o["volt_mv"] = st.volt_mv;
  o["printed"] = st.printed;
  o["failed"] = st.failed;
  o["queued"] = q ? uxQueueMessagesWaiting(q) : 0;
  xSemaphoreGive(mtx);
}
