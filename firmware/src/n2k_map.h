// Victron values -> NMEA 2000 messages. Needs only the message part of the NMEA2000 library,
// so it is tested on a PC (test/test_n2k.cpp).
//
//   127508 Battery Status       voltage, current, temperature    every device with a DC output
//   127506 DC Detailed Status   state of charge, time left, kind of source
//   127507 Charger Status       off / bulk / absorption / float ...
// The instance number identifies the device. A charger reports its own output under its own
// instance, it does not know which battery it is connected to.
#pragma once
#include <N2kMessages.h>

#include "victron_ble.h"

namespace n2k {
constexpr int MAX_MSG = 3;

// Everything the bridge can send. The web page shows this table and the bus gets it as the
// bridge's PGN list (126464), so add new messages here.
struct PgnInfo {
  uint32_t pgn;
  const char* name;     // English; the web page translates it
  const char* english;  // the name in the NMEA 2000 standard, as plotters show it
  const char* fields;
  const char* devices;
};
constexpr int PGN_COUNT = 3;
extern const PgnInfo PGNS[PGN_COUNT];
int pgnIndex(uint32_t pgn);  // place in PGNS, -1 if it is not there

// Fills out[] and returns the number of messages
int build(const vble::Decoded& d, uint8_t instance, uint8_t sid, tN2kMsg out[MAX_MSG]);
}  // namespace n2k
