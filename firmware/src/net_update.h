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

// Call from loop(). sta: connected to a WiFi network (not only our own)
void service(bool sta);
void checkNow();             // internet and latest version, as soon as possible
bool install();              // false if no newer version is known
bool bleHold();              // BLE must be switched off (TLS needs its memory)
void bleIsOff(bool off);     // loop() tells when BLE is off, so the work can start
bool restartNeeded();        // a new version is written; restart
void json(JsonObject o);     // for /api/status

}  // namespace netupd
