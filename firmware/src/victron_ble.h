// Victron BLE "Instant Readout" -> Venus OS D-Bus paths.
// Plain C++ without Arduino, so it is unit-tested on a PC (test/test_decode.cpp).
//
// Manufacturer data after the company id 0x02E1:
//   0     0x10 product advertisement (anything else is NOT instant readout)
//   2-3   product id, little endian
//   4     record type
//   5-6   nonce, little endian
//   7     first byte of the key (key check)
//   8-    payload, AES-128-CTR (counter block = nonce + 14 zero bytes)
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <string>

namespace vble {

enum RecordType : uint8_t {
  REC_SOLAR = 0x01,
  REC_BATTERY_MONITOR = 0x02,
  REC_INVERTER = 0x03,
  REC_DCDC = 0x04,
  REC_SMART_LITHIUM = 0x05,
  REC_AC_CHARGER = 0x08,
  REC_BMS = 0x0A,
  REC_DC_METER = 0x0D,
  REC_ORION_XS = 0x0F,
};

struct Header {
  uint16_t productId = 0;
  bool readout = false;  // false: Instant Readout is switched off in the device
  uint8_t recordType = 0;
  uint8_t keyCheck = 0;
  const uint8_t* nonce = nullptr;
  const uint8_t* payload = nullptr;
  uint8_t payloadLen = 0;
};

// data = manufacturer data after the company id. False: not a product advertisement.
bool parseHeader(const uint8_t* data, size_t len, Header& h);

struct Item {
  const char* path;
  double value;
  uint8_t decimals;
  bool valid;
};

struct Decoded {
  const char* role = nullptr;  // com.victronenergy.<role>
  Item items[40];
  uint8_t count = 0;

  void add(const char* path, bool valid, double value, uint8_t decimals = 0);
  const Item* find(const char* path) const;
  std::string json() const;  // {"/Dc/0/Voltage":13.20,"/Soc":null,...}
};

bool supported(uint8_t recordType);
const char* typeName(uint8_t recordType);  // English; the web page translates it

// payload is decrypted. orionPsu: remembers that an Orion XS runs as a power supply
// (state 11), because it then belongs to another device class on the Cerbo.
bool decode(uint8_t recordType, const uint8_t* payload, size_t len, bool& orionPsu, Decoded& out);

}  // namespace vble
