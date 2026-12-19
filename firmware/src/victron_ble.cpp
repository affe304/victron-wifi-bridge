#include "victron_ble.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

namespace vble {

bool parseHeader(const uint8_t* d, size_t len, Header& h) {
  if (len < 4 || d[0] != 0x10) return false;
  h = Header();
  h.productId = d[2] | (d[3] << 8);
  if (len < 9) return true;
  h.readout = true;
  h.recordType = d[4];
  h.nonce = d + 5;
  h.keyCheck = d[7];
  h.payload = d + 8;
  size_t n = len - 8;
  h.payloadLen = n > 32 ? 32 : (uint8_t)n;
  return true;
}

void Decoded::add(const char* path, bool valid, double value, uint8_t decimals) {
  if (count < sizeof(items) / sizeof(items[0])) items[count++] = {path, value, decimals, valid};
}

const Item* Decoded::find(const char* path) const {
  for (uint8_t i = 0; i < count; i++)
    if (!strcmp(items[i].path, path)) return &items[i];
  return nullptr;
}

std::string Decoded::json() const {
  std::string s = "{";
  char num[32];
  for (uint8_t i = 0; i < count; i++) {
    if (i) s += ',';
    s += '"';
    s += items[i].path;
    s += "\":";
    if (items[i].valid) {
      double v = items[i].value;
      if (fabs(v) < 0.5 * pow(10, -items[i].decimals)) v = 0;  // no "-0.0"
      snprintf(num, sizeof(num), "%.*f", items[i].decimals, v);
      s += num;
    } else {
      s += "null";
    }
  }
  return s + "}";
}

namespace {

// Little endian bit fields. A field that does not fit in the payload is "not available":
// records may be shorter or longer depending on the device's firmware.
struct Bits {
  const uint8_t* p;
  size_t bits;

  bool u(size_t start, size_t n, uint32_t na, uint32_t& out) const {
    if (start + n > bits) return false;
    uint32_t v = 0;
    for (size_t i = 0; i < n; i++)
      if (p[(start + i) >> 3] >> ((start + i) & 7) & 1) v |= 1UL << i;
    out = v;
    return v != na;
  }
  bool s(size_t start, size_t n, uint32_t na, int32_t& out) const {
    uint32_t v;
    bool ok = u(start, n, na, v);
    if (!ok) return false;
    if (n < 32 && (v >> (n - 1) & 1)) v |= ~0UL << n;
    out = (int32_t)v;
    return true;
  }
};

constexpr uint32_t NO_NA = 0xFFFFFFFF;  // for fields without a "not available" value

bool addU(Decoded& o, const Bits& b, const char* path, size_t start, size_t n, uint32_t na,
          double scale = 1, uint8_t dec = 0, double offset = 0, double* val = nullptr) {
  uint32_t raw = 0;
  bool ok = b.u(start, n, na, raw);
  double v = ok ? raw * scale + offset : 0;
  o.add(path, ok, v, dec);
  if (val) *val = v;
  return ok;
}

bool addS(Decoded& o, const Bits& b, const char* path, size_t start, size_t n, uint32_t na,
          double scale = 1, uint8_t dec = 0, double* val = nullptr) {
  int32_t raw = 0;
  bool ok = b.s(start, n, na, raw);
  double v = ok ? raw * scale : 0;
  o.add(path, ok, v, dec);
  if (val) *val = v;
  return ok;
}

// Bit mask of VE_REG_ALARM_REASON -> 0 (ok) / 2 (alarm)
void addAlarm(Decoded& o, bool ok, uint32_t reason, uint32_t bit, const char* path) {
  o.add(path, ok, reason & bit ? 2 : 0);
}

// SmartShunt/BMV: the 22-bit current; two "not available" values are seen in the wild
bool shuntCurrent(Decoded& o, const Bits& b, size_t start, double& amps) {
  int32_t raw = 0;
  bool ok = b.s(start, 22, 0x3FFFFF, raw) && raw != 0x1FFFFF;
  amps = ok ? raw * 0.001 : 0;
  o.add("/Dc/0/Current", ok, amps, 3);
  return ok;
}

void solar(const Bits& b, Decoded& o) {
  o.role = "solarcharger";
  addU(o, b, "/State", 0, 8, 0xFF);
  addU(o, b, "/ErrorCode", 8, 8, 0xFF);
  addS(o, b, "/Dc/0/Voltage", 16, 16, 0x7FFF, 0.01, 2);
  addS(o, b, "/Dc/0/Current", 32, 16, 0x7FFF, 0.1, 1);
  addU(o, b, "/History/Daily/0/Yield", 48, 16, 0xFFFF, 0.01, 2);
  addU(o, b, "/Yield/Power", 64, 16, 0xFFFF);
  addU(o, b, "/Load/I", 80, 9, 0x1FF, 0.1, 1);
}

void batteryMonitor(const Bits& b, Decoded& o) {
  o.role = "battery";
  double v, i;
  bool vok = addS(o, b, "/Dc/0/Voltage", 16, 16, 0x7FFF, 0.01, 2, &v);
  bool iok = shuntCurrent(o, b, 66, i);
  o.add("/Dc/0/Power", vok && iok, v * i, 1);
  addU(o, b, "/Soc", 108, 10, 0x3FF, 0.1, 1);
  addU(o, b, "/ConsumedAmphours", 88, 20, 0xFFFFF, -0.1, 1);
  addU(o, b, "/TimeToGo", 0, 16, 0xFFFF, 60);

  uint32_t aux = 3;
  b.u(64, 2, NO_NA, aux);
  Bits none{b.p, 0};
  addS(o, aux == 0 ? b : none, "/Dc/1/Voltage", 48, 16, 0x7FFF, 0.01, 2);
  double mid;
  bool mok = addU(o, aux == 1 ? b : none, "/Dc/0/MidVoltage", 48, 16, 0xFFFF, 0.01, 2, 0, &mid);
  o.add("/Dc/0/MidVoltageDeviation", mok && vok && v > 0, v > 0 ? 100 * (v - 2 * mid) / v : 0, 1);
  addU(o, aux == 2 ? b : none, "/Dc/0/Temperature", 48, 16, 0xFFFF, 0.01, 1, -273.15);

  uint32_t ar = 0;
  bool ok = b.u(32, 16, NO_NA, ar);
  addAlarm(o, ok, ar, 0x01, "/Alarms/LowVoltage");
  addAlarm(o, ok, ar, 0x02, "/Alarms/HighVoltage");
  addAlarm(o, ok, ar, 0x04, "/Alarms/LowSoc");
  addAlarm(o, ok && aux == 0, ar, 0x08, "/Alarms/LowStarterVoltage");
  addAlarm(o, ok && aux == 0, ar, 0x10, "/Alarms/HighStarterVoltage");
  addAlarm(o, ok && aux == 2, ar, 0x20, "/Alarms/LowTemperature");
  addAlarm(o, ok && aux == 2, ar, 0x40, "/Alarms/HighTemperature");
  addAlarm(o, ok && aux == 1, ar, 0x80, "/Alarms/MidVoltage");
}

void inverter(const Bits& b, Decoded& o) {
  o.role = "inverter";
  addU(o, b, "/State", 0, 8, 0xFF);
  addS(o, b, "/Dc/0/Voltage", 24, 16, 0x7FFF, 0.01, 2);
  addU(o, b, "/Ac/Out/L1/S", 40, 16, 0xFFFF);
  addU(o, b, "/Ac/Out/L1/V", 56, 15, 0x7FFF, 0.01, 1);
  addU(o, b, "/Ac/Out/L1/I", 71, 11, 0x7FF, 0.1, 1);
  uint32_t ar = 0;
  bool ok = b.u(8, 16, NO_NA, ar);
  addAlarm(o, ok, ar, 0x0001, "/Alarms/LowVoltage");
  addAlarm(o, ok, ar, 0x0002, "/Alarms/HighVoltage");
  addAlarm(o, ok, ar, 0x0020, "/Alarms/LowTemperature");
  addAlarm(o, ok, ar, 0x0040, "/Alarms/HighTemperature");
  addAlarm(o, ok, ar, 0x0100, "/Alarms/Overload");
  addAlarm(o, ok, ar, 0x0200, "/Alarms/Ripple");
  addAlarm(o, ok, ar, 0x0400, "/Alarms/LowVoltageAcOut");
  addAlarm(o, ok, ar, 0x0800, "/Alarms/HighVoltageAcOut");
}

void dcdc(const Bits& b, Decoded& o) {  // Orion-Tr Smart: does not measure any current
  o.role = "dcdc";
  addU(o, b, "/State", 0, 8, 0xFF);
  addU(o, b, "/ErrorCode", 8, 8, 0xFF);
  addU(o, b, "/Dc/In/V", 16, 16, 0xFFFF, 0.01, 2);
  addS(o, b, "/Dc/0/Voltage", 32, 16, 0x7FFF, 0.01, 2);
  addU(o, b, "/DeviceOffReason", 48, 32, NO_NA);
}

void orionXs(const Bits& b, bool& psu, Decoded& o) {
  uint32_t state = 0xFF;
  b.u(0, 8, 0xFF, state);
  if (state == 11) psu = true;                      // power supply mode
  if (state >= 3 && state <= 7) psu = false;        // charging
  o.role = psu ? "dcdc" : "alternator";             // the same classes as over VE.Direct
  addU(o, b, "/State", 0, 8, 0xFF);
  addU(o, b, "/ErrorCode", 8, 8, 0xFF);
  double v, i;
  bool vok = addS(o, b, "/Dc/0/Voltage", 16, 16, 0x7FFF, 0.01, 2, &v);
  bool iok = addS(o, b, "/Dc/0/Current", 32, 16, 0x7FFF, 0.1, 1, &i);
  o.add("/Dc/0/Power", vok && iok, v * i, 0);
  vok = addU(o, b, "/Dc/In/V", 48, 16, 0xFFFF, 0.01, 2, 0, &v);
  iok = addU(o, b, "/Dc/In/I", 64, 16, 0xFFFF, 0.1, 1, 0, &i);
  o.add("/Dc/In/P", vok && iok, v * i, 0);
  addU(o, b, "/DeviceOffReason", 80, 32, NO_NA);
}

void smartLithium(const Bits& b, Decoded& o) {
  o.role = "battery";
  addU(o, b, "/Dc/0/Voltage", 104, 12, 0xFFF, 0.01, 2);
  addU(o, b, "/Dc/0/Temperature", 120, 7, 0x7F, 1, 0, -40);
  double lo = 99, hi = 0;
  bool loOk = true, hiOk = true;
  int cells = 0;
  for (int c = 0; c < 8; c++) {
    uint32_t raw;
    if (!b.u(48 + 7 * c, 7, 0x7F, raw)) continue;
    cells++;
    if (raw == 0) loOk = false;        // "below 2.61 V": no figure to show
    else if (raw == 0x7E) hiOk = false;  // "above 3.85 V"
    else {
      double v = 2.60 + raw * 0.01;
      if (v < lo) lo = v;
      if (v > hi) hi = v;
    }
  }
  o.add("/System/MinCellVoltage", cells && loOk && lo < 99, lo, 2);
  o.add("/System/MaxCellVoltage", cells && hiOk && hi > 0, hi, 2);
}

void acCharger(const Bits& b, Decoded& o) {
  o.role = "charger";
  addU(o, b, "/State", 0, 8, 0xFF);
  addU(o, b, "/ErrorCode", 8, 8, 0xFF);
  static const char* const V[] = {"/Dc/0/Voltage", "/Dc/1/Voltage", "/Dc/2/Voltage"};
  static const char* const I[] = {"/Dc/0/Current", "/Dc/1/Current", "/Dc/2/Current"};
  int outputs = 0;
  for (int n = 0; n < 3; n++) {
    if (addU(o, b, V[n], 16 + 24 * n, 13, 0x1FFF, 0.01, 2)) outputs = n + 1;
    addU(o, b, I[n], 29 + 24 * n, 11, 0x7FF, 0.1, 1);
  }
  o.add("/NrOfOutputs", outputs > 0, outputs);
  addU(o, b, "/Dc/0/Temperature", 88, 7, 0x7F, 1, 0, -40);
  addU(o, b, "/Ac/In/L1/I", 95, 9, 0x1FF, 0.1, 1);
}

// 2-bit status: 0 not available, 1 ok, 2 warning, 3 alarm -> Venus 0 / 1 / 2
void addBmsAlarm(Decoded& o, const Bits& b, size_t start, const char* path) {
  addU(o, b, path, start, 2, 0, 1, 0, -1);
}
// 2-bit switch: 0 not available, 1 on, else off
void addBmsIo(Decoded& o, const Bits& b, size_t start, const char* path) {
  uint32_t raw = 0;
  bool ok = b.u(start, 2, 0, raw);
  o.add(path, ok, raw == 1 ? 1 : 0);
}

void bms(const Bits& b, Decoded& o) {  // Lynx Smart BMS (NG), VE.Bus BMS NG, smallBMS NG
  o.role = "battery";
  addU(o, b, "/ErrorCode", 0, 8, NO_NA);
  addU(o, b, "/TimeToGo", 8, 16, 0xFFFF, 60);
  double v, i;
  bool vok = addS(o, b, "/Dc/0/Voltage", 24, 16, 0x7FFF, 0.01, 2, &v);
  bool iok = addS(o, b, "/Dc/0/Current", 40, 16, 0x7FFF, 0.1, 1, &i);
  o.add("/Dc/0/Power", vok && iok, v * i, 0);
  addBmsIo(o, b, 58, "/Io/AllowToCharge");
  addBmsIo(o, b, 60, "/Io/AllowToDischarge");
  addBmsIo(o, b, 62, "/Io/ExternalRelay");
  addBmsAlarm(o, b, 72, "/Alarms/LowCellVoltage");
  addBmsAlarm(o, b, 74, "/Alarms/HighCurrent");
  addBmsAlarm(o, b, 76, "/Alarms/HighInternalTemperature");
  addBmsAlarm(o, b, 78, "/Alarms/Contactor");
  addBmsAlarm(o, b, 80, "/Alarms/BmsCable");
  addBmsAlarm(o, b, 82, "/Alarms/LoadDisconnect");
  addBmsAlarm(o, b, 84, "/Alarms/LowSoc");
  addBmsAlarm(o, b, 88, "/Alarms/HighTemperature");
  addU(o, b, "/Soc", 90, 10, 0x3FF, 0.1, 1);
  addU(o, b, "/ConsumedAmphours", 100, 20, 0xFFFFF, -0.1, 1);
  addU(o, b, "/Dc/0/Temperature", 120, 7, 0x7F, 1, 0, -40);
}

void dcMeter(const Bits& b, Decoded& o) {  // SmartShunt set up as "DC energy meter"
  int32_t type = -1;
  b.s(0, 16, NO_NA, type);
  o.role = type == -6  ? "alternator"
           : type == -5 ? "fuelcell"
           : type == 6  ? "dcsystem"
           : type > 0   ? "dcload"
                        : "dcsource";
  o.add("/Settings/MonitorMode", true, type);
  double v, i;
  bool vok = addS(o, b, "/Dc/0/Voltage", 16, 16, 0x7FFF, 0.01, 2, &v);
  bool iok = shuntCurrent(o, b, 66, i);
  o.add("/Dc/0/Power", vok && iok, v * i, 1);
  uint32_t aux = 3;
  b.u(64, 2, NO_NA, aux);
  Bits none{b.p, 0};
  addS(o, aux == 0 ? b : none, "/Dc/1/Voltage", 48, 16, 0x7FFF, 0.01, 2);
  addU(o, aux == 2 ? b : none, "/Dc/0/Temperature", 48, 16, 0xFFFF, 0.01, 1, -273.15);
  uint32_t ar = 0;
  bool ok = b.u(32, 16, NO_NA, ar);
  addAlarm(o, ok, ar, 0x01, "/Alarms/LowVoltage");
  addAlarm(o, ok, ar, 0x02, "/Alarms/HighVoltage");
}

}  // namespace

bool supported(uint8_t rt) {
  switch (rt) {
    case REC_SOLAR: case REC_BATTERY_MONITOR: case REC_INVERTER: case REC_DCDC:
    case REC_SMART_LITHIUM: case REC_AC_CHARGER: case REC_BMS: case REC_DC_METER:
    case REC_ORION_XS:
      return true;
  }
  return false;
}

const char* typeName(uint8_t rt) {
  switch (rt) {
    case REC_SOLAR: return "Solar charger";
    case REC_BATTERY_MONITOR: return "Battery monitor";
    case REC_INVERTER: return "Inverter";
    case REC_DCDC: return "DC/DC charger";
    case REC_SMART_LITHIUM: return "Lithium battery";
    case REC_AC_CHARGER: return "AC charger";
    case 0x09: return "BatteryProtect";
    case REC_BMS: return "BMS";
    case 0x06: case 0x0B: return "Inverter RS";
    case 0x0C: return "MultiPlus";
    case REC_DC_METER: return "DC meter";
    case REC_ORION_XS: return "Orion XS";
  }
  return "Unknown type";
}

bool decode(uint8_t rt, const uint8_t* payload, size_t len, bool& orionPsu, Decoded& out) {
  out = Decoded();
  Bits b{payload, len * 8};
  switch (rt) {
    case REC_SOLAR: solar(b, out); return true;
    case REC_BATTERY_MONITOR: batteryMonitor(b, out); return true;
    case REC_INVERTER: inverter(b, out); return true;
    case REC_DCDC: dcdc(b, out); return true;
    case REC_SMART_LITHIUM: smartLithium(b, out); return true;
    case REC_AC_CHARGER: acCharger(b, out); return true;
    case REC_BMS: bms(b, out); return true;
    case REC_DC_METER: dcMeter(b, out); return true;
    case REC_ORION_XS: orionXs(b, orionPsu, out); return true;
  }
  return false;
}

}  // namespace vble
