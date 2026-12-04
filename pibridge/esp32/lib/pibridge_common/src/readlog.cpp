#include "readlog.h"

#include <esp_partition.h>

static constexpr uint32_t MAGIC = 0x5243444C;  // "LDCR"
static constexpr size_t SLOT = 1024, SECTOR = 4096;

#pragma pack(push, 1)
struct Head {
  uint32_t magic;
  uint32_t seq;
  uint32_t ts;
  uint32_t card;
  int32_t start, finish, check;
  uint16_t n;    // punches that follow (6 bytes each: code u16, time i32)
  uint16_t crc;  // crc16 of the slot after the head (n punches) + head with crc = 0
  char kind[12];
};
struct PunchRec {
  uint16_t code;
  int32_t time;
};
#pragma pack(pop)
static constexpr size_t MAX_PUNCHES = (SLOT - sizeof(Head)) / sizeof(PunchRec);  // 163

static const esp_partition_t* part = nullptr;
static SemaphoreHandle_t mtx;
static size_t slots = 0, head = 0;  // head = next slot to write
static uint32_t last_seq = 0;

static bool read_slot(size_t i, Head& h) {
  return esp_partition_read(part, i * SLOT, &h, sizeof h) == ESP_OK && h.magic == MAGIC && h.seq != 0xFFFFFFFF &&
         h.n <= MAX_PUNCHES;
}

bool readlog_begin() {
  mtx = xSemaphoreCreateMutex();
  part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "spiffs");
  if (!part) {
    log_w("readlog: no 'spiffs' partition - readouts are not stored");
    return false;
  }
  slots = part->size / SLOT;
  size_t newest = 0;
  for (size_t i = 0; i < slots; i++) {
    Head h;
    if (read_slot(i, h) && h.seq > last_seq) {
      last_seq = h.seq;
      newest = i;
    }
  }
  head = last_seq ? (newest + 1) % slots : 0;
  log_i("readlog: %u slots, last seq %u", (unsigned)slots, (unsigned)last_seq);
  return true;
}

void readlog_add(const si::Card& c) {
  if (!part) return;
  uint8_t buf[SLOT];
  memset(buf, 0xFF, sizeof buf);
  Head* h = (Head*)buf;
  memset(h, 0, sizeof *h);
  h->magic = MAGIC;
  h->card = c.number;
  h->start = c.start;
  h->finish = c.finish;
  h->check = c.check;
  time_t now = time(nullptr);
  h->ts = now > 1700000000 ? (uint32_t)now : 0;
  strncpy(h->kind, c.kind ? c.kind : "", sizeof h->kind);
  h->n = min(c.punches.size(), MAX_PUNCHES);
  PunchRec* p = (PunchRec*)(buf + sizeof(Head));
  for (size_t i = 0; i < h->n; i++) p[i] = {c.punches[i].code, c.punches[i].time};
  size_t len = sizeof(Head) + h->n * sizeof(PunchRec);
  xSemaphoreTake(mtx, portMAX_DELAY);
  h->seq = ++last_seq;
  h->crc = si::crc16(buf, len);
  if (head * SLOT % SECTOR == 0) esp_partition_erase_range(part, head * SLOT, SECTOR);
  esp_err_t err = esp_partition_write(part, head * SLOT, buf, len);
  head = (head + 1) % slots;
  xSemaphoreGive(mtx);
  if (err != ESP_OK) log_w("readlog: write failed (%d)", err);
}

static bool load(size_t i, ReadlogEntry& e) {
  uint8_t buf[SLOT];
  Head& h = *(Head*)buf;
  if (!read_slot(i, h)) return false;
  size_t len = sizeof(Head) + h.n * sizeof(PunchRec);
  if (esp_partition_read(part, i * SLOT, buf, len) != ESP_OK) return false;
  uint16_t crc = h.crc;
  h.crc = 0;
  if (si::crc16(buf, len) != crc) return false;
  e.seq = h.seq;
  e.ts = h.ts;
  memcpy(e.kind, h.kind, sizeof h.kind);
  e.kind[sizeof h.kind] = 0;
  e.card = si::Card();
  e.card.number = h.card;
  e.card.kind = e.kind;
  e.card.start = h.start;
  e.card.finish = h.finish;
  e.card.check = h.check;
  const PunchRec* p = (const PunchRec*)(buf + sizeof(Head));
  for (size_t k = 0; k < h.n; k++) e.card.punches.push_back({p[k].code, p[k].time});
  return true;
}

void readlog_each(std::function<bool(const ReadlogEntry&)> fn) {
  if (!part) return;
  xSemaphoreTake(mtx, portMAX_DELAY);
  size_t start = head;
  xSemaphoreGive(mtx);
  ReadlogEntry e;  // ~1 KB slot buffer lives in load(), the entry itself is small
  for (size_t k = 0; k < slots; k++) {
    size_t i = (start + k) % slots;  // from the oldest
    if (load(i, e) && !fn(e)) return;
  }
}

bool readlog_find(uint32_t card_no, ReadlogEntry& out) {
  if (!part) return false;
  xSemaphoreTake(mtx, portMAX_DELAY);
  size_t start = head;
  xSemaphoreGive(mtx);
  for (size_t k = 1; k <= slots; k++) {  // newest first
    size_t i = (start + slots - k) % slots;
    Head h;
    if (!read_slot(i, h) || (card_no && h.card != card_no)) continue;
    if (load(i, out)) return true;
  }
  return false;
}

void readlog_json(JsonObject o) {
  if (!part) {
    o["capacity"] = 0;
    return;
  }
  size_t n = 0;
  for (size_t i = 0; i < slots; i++) {
    Head h;
    if (read_slot(i, h)) n++;
  }
  o["count"] = n;
  o["capacity"] = slots - SECTOR / SLOT;  // one sector is always being recycled
  o["last_seq"] = last_seq;
}

void readlog_clear() {
  if (!part) return;
  xSemaphoreTake(mtx, portMAX_DELAY);
  esp_partition_erase_range(part, 0, slots * SLOT);
  head = 0;  // seq keeps counting (until the next reboot)
  xSemaphoreGive(mtx);
}
