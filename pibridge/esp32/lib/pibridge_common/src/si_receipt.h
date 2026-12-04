// Readout receipt for the BLE mini printer: card number, start, every punch with its split, finish, total.
// Big font (Terminus 16x32, 24 chars per line); cards with more than 40 punches use 10x20 for the punch rows
// to keep the bitmap in RAM (~48 bytes per dot row).
// Only what is on the card - course and competitor name are known to MeOS, not to the unit. Czech text.
#pragma once
#include "ble_printer.h"
#include "si_protocol.h"

// footer = small line at the bottom (unit name), may be empty; read_at = when the card was read
// (0 = now), reprint adds "DOTISK" to the header
void si_receipt(const si::Card& card, const char* footer, Receipt& r, time_t read_at = 0, bool reprint = false);
