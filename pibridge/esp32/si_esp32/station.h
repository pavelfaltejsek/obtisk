// The station logic is shared (lib/pibridge_common/src/si_station.*); this sketch supplies the UART port.
#pragma once
#include "si_station.h"

void station_port_begin();  // UART on the configured pins, starts the station task
