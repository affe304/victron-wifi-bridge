// Internet check and updates from GitHub (the bridge fetches new firmware by itself)
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

#include "version_cmp.h"

#ifndef GH_REPO
#define GH_REPO "affe304/victron-wifi-bridge"
#endif
#ifndef BOARD_ID
#define BOARD_ID "esp32"
#endif

namespace netupd {

// Call in setup() after WiFi.begin() and before Bluetooth starts: waits up to waitMs for the WiFi,
// asks GitHub for the latest version and installs it if the user asked for that (then restarts)
void atStart(uint32_t waitMs);
// Call from loop(). sta: connected to a WiFi network (not only our own)
void service(bool sta);
void checkNow();             // restarts the bridge to ask GitHub (before Bluetooth starts)
bool install();              // restarts to install; false if no newer version is known
void json(JsonObject o);     // for /api/status

}  // namespace netupd
