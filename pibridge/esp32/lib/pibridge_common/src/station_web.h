// Web part of the shared station: JSON API, MeOS remote input (ROC / MIP) and /station.js, which
// draws the "SI station" + "MeOS remote input" sections into <div id="station-ui"> of the page.
// The page provides $, msg, post, save, fmtAge and calls stationFill(cfg) / stationUpdate(status)
// (returns extra warning text).
#pragma once
#include <WebServer.h>

#include <functional>

// auth: answers 401 itself and returns false; admin_pass: MIP "pwd" must match when not empty
void station_web_begin(WebServer& server, std::function<bool()> auth, std::function<String()> admin_pass);
