// The station logic is shared (esp32/lib/pibridge_common/src/si_station.*); this sketch supplies the
// USB-serial adapter (BSM7/8-USB, SRR dongle, PL2303 + RS232 station ...) as its port.
#pragma once
#include "si_station.h"

void station_port_begin();  // starts the station task on the USB-serial adapter
