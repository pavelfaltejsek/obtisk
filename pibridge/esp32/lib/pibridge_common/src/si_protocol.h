// SportIdent extended protocol (BSM7/8 station) and MeOS "TCP input" records.
// C++ port of pi/si_protocol.py - keep both in sync. Pure functions, no I/O.
// Internal time unit: tenths of a second since midnight (same as MeOS 4.x).
#pragma once
#include <Arduino.h>
#include <time.h>
#include <vector>

namespace si {

constexpr uint8_t STX = 0x02, ETX = 0x03, ACK = 0x06, NAK = 0x15, WAKEUP = 0xFF;

constexpr uint8_t CMD_SET_MS = 0xF0;        // set master/slave mode (0x4D = direct)
constexpr uint8_t CMD_GET_SYS = 0x83;       // read system (backup) memory
constexpr uint8_t CMD_SET_SYS = 0x82;       // write system memory: ADR + data bytes
constexpr uint8_t CMD_SET_TIME = 0xF6;      // YY MM DD TD TH TL TSS
constexpr uint8_t CMD_GET_TIME = 0xF7;
constexpr uint8_t CMD_SET_BAUD = 0xFE;      // 0x00 = 4800, 0x01 = 38400 (RS232 / USB serial speed)
constexpr uint8_t CMD_SI5_DETECTED = 0xE5;
constexpr uint8_t CMD_SI6_DETECTED = 0xE6;
constexpr uint8_t CMD_SI9_DETECTED = 0xE8;  // SI8/9/10/11, SIAC, pCard, tCard
constexpr uint8_t CMD_CARD_REMOVED = 0xE7;
constexpr uint8_t CMD_PUNCH = 0xD3;         // autosend punch (control/start/finish station)
constexpr uint8_t CMD_READ_SI5 = 0xB1;
constexpr uint8_t CMD_READ_SI6 = 0xE1;
constexpr uint8_t CMD_READ_SI9 = 0xEF;

constexpr int32_t UNITS = 10;               // time units per second
constexpr int32_t HALF_DAY = 12 * 3600 * UNITS;
constexpr int32_t NO_TIME = -1;
constexpr uint8_t SI6_BLOCKS[] = {0, 6, 7, 2, 3, 4, 5};

// MeOS special punch codes inside a card record
constexpr uint16_t CODE_START = 1, CODE_FINISH = 2, CODE_CHECK = 3;

// --- framing ---------------------------------------------------------------
uint16_t crc16(const uint8_t* d, size_t n);
std::vector<uint8_t> frame(uint8_t cmd, const uint8_t* data = nullptr, size_t n = 0);

struct Frame {
  uint8_t cmd;
  std::vector<uint8_t> data;
};

// Extracts frames STX CMD LEN DATA CRC CRC ETX from a byte stream.
class FrameParser {
 public:
  void feed(const uint8_t* data, size_t n, std::vector<Frame>& out);
  void reset() { buf.clear(); }

 private:
  std::vector<uint8_t> buf;
};

// --- station ---------------------------------------------------------------
struct StationInfo {
  uint16_t code = 0;
  uint32_t serial = 0;
  char firmware[4] = "";
  uint8_t mode_id = 0;
  bool extended = false, autosend = false, handshake = false;
};
// system memory offsets (CMD_GET_SYS / CMD_SET_SYS)
constexpr uint8_t SYS_MODE = 0x71;          // operating mode, see mode_name()
constexpr uint8_t SYS_CODE = 0x72;          // station code bits 0-7
constexpr uint8_t SYS_FEEDBACK = 0x73;      // bits 6-7 = station code bits 8-9, bit 0 optical, bit 2 acoustic
constexpr uint8_t SYS_PROTO = 0x74;         // bit 0 extended, 1 autosend, 2 handshake
// operating modes; beacon (SIAC Air+) variants exist for control / start / finish / readout
constexpr uint8_t MODE_CONTROL = 2, MODE_START = 3, MODE_FINISH = 4, MODE_READOUT = 5, MODE_CLEAR = 7,
                  MODE_CHECK = 10, MODE_BEACON_OFFSET = 0x10;
// payload of the CMD_GET_SYS reply asked for address 0x00, 0x80 bytes
bool parse_system_data(const std::vector<uint8_t>& payload, StationInfo& out);
const char* mode_name(uint8_t mode_id);

// CMD_SET_TIME payload (7 bytes) for a local broken-down time + fraction of a second
void time_payload(const struct tm& tm, uint32_t usec, uint8_t out[7]);
// CMD_GET_TIME reply (CN1 CN0 + 7 bytes) -> local broken-down time + 1/256 s; false if invalid
bool parse_time(const std::vector<uint8_t>& payload, struct tm& tm, uint8_t& tss);

// --- cards -----------------------------------------------------------------
struct Punch {
  uint16_t code;
  int32_t time;
};

struct Card {
  uint32_t number = 0;
  const char* kind = "";
  std::vector<Punch> punches;
  int32_t start = NO_TIME, finish = NO_TIME, check = NO_TIME;
  bool twelve_hour = false;  // SI5: times are 0..12h, resolve later
  // SI5 has no AM/PM: take the latest of t / t+12h that is not in the future
  void resolve_half_day(int32_t now);
};

bool parse_si5(const uint8_t* d, size_t n, Card& card);
// b = blocks in SI6_BLOCKS order, 128 bytes each (as many as were read)
bool parse_si6(const uint8_t* b, size_t n, Card& card);
// which blocks to read for SI8/9/10/11/SIAC/pCard/tCard, given block 0
void si9_blocks(const uint8_t* block0, std::vector<uint8_t>& blocks);
// b = blocks from si9_blocks(), concatenated
bool parse_si9(const uint8_t* b, size_t n, Card& card);

struct PunchRecord {
  uint16_t code;
  uint32_t card;
  int32_t time;
};
// CMD_PUNCH payload: CN1 CN0 SI3 SI2 SI1 SI0 TD TH TL TSS MEM2 MEM1 MEM0
bool parse_punch(const uint8_t* d, size_t n, PunchRecord& out);

// card number straight from a CMD_SIx_DETECTED payload (CN1 CN0 SI3 SI2 SI1 SI0)
uint32_t detected_card_number(uint8_t cmd, const uint8_t* d, size_t n);
const char* detected_kind(uint8_t cmd);

// --- MeOS TCP input --------------------------------------------------------
// struct SIOnlinePunch { BYTE Type; WORD CodeNo; DWORD SICardNo; DWORD CodeDay; DWORD CodeTime; }
// packed, little endian. Type 0 = punch. Type 64 + CodeNo=n (2..192) + CodeTime=0 = card
// followed by n x { DWORD Code; DWORD Time; } (start=1, finish=2, check=3).
std::vector<uint8_t> meos_punch(uint16_t code, uint32_t card, int32_t t, int units_per_second);
// false if the card has fewer than 2 punches (MeOS cannot take such a card record)
bool meos_card(const Card& card, int units_per_second, std::vector<uint8_t>& out);

String fmt_time(int32_t t);

}  // namespace si
