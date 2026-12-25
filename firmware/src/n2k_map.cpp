#include "n2k_map.h"

#include <string.h>

namespace n2k {

const PgnInfo PGNS[PGN_COUNT] = {
    {127508, "Battery Status", "Battery Status", "Voltage, current and temperature", "all devices"},
    {127506, "DC Detailed Status", "DC Detailed Status", "State of charge, time remaining and type of source",
     "battery monitor, battery, solar charger, DC-DC and charger"},
    {127507, "Charger Status", "Charger Status", "Charge state: off, bulk, absorption, float, equalize or fault",
     "solar charger, DC-DC and charger"},
};

int pgnIndex(uint32_t pgn) {
  for (int i = 0; i < PGN_COUNT; i++)
    if (PGNS[i].pgn == pgn) return i;
  return -1;
}

namespace {

double val(const vble::Decoded& d, const char* path) {
  const vble::Item* i = d.find(path);
  return i && i->valid ? i->value : N2kDoubleNA;
}

tN2kChargeState chargeState(double s) {
  if (N2kIsNA(s)) return N2kCS_Unavailable;
  switch ((int)s) {
    case 0: case 1: return N2kCS_Not_Charging;
    case 2: return N2kCS_Fault;
    case 3: return N2kCS_Bulk;
    case 4: return N2kCS_Absorption;
    case 5: case 6: return N2kCS_Float;  // 6 = storage
    case 7: return N2kCS_Equalise;
    case 11: return N2kCS_Constant_VI;   // power supply
  }
  return N2kCS_Unavailable;
}

}  // namespace

int build(const vble::Decoded& d, uint8_t inst, uint8_t sid, tN2kMsg out[MAX_MSG]) {
  if (!d.role) return 0;
  int n = 0;
  auto is = [&](const char* r) { return !strcmp(d.role, r); };

  double volts = val(d, "/Dc/0/Voltage"), amps = val(d, "/Dc/0/Current"), celsius = val(d, "/Dc/0/Temperature");
  if (!N2kIsNA(volts) || !N2kIsNA(amps))
    SetN2kPGN127508(out[n++], inst, volts, amps, N2kIsNA(celsius) ? N2kDoubleNA : CToKelvin(celsius), sid);

  tN2kDCType type = N2kDCt_Battery;
  if (is("solarcharger")) type = N2kDCt_SolarCell;
  else if (is("charger") || is("dcdc") || is("alternator") || is("dcsource") || is("fuelcell")) {
    // A SmartShunt as DC energy meter says what it measures (VE.Direct MON values)
    double mode = val(d, "/Settings/MonitorMode");
    type = mode == -9 ? N2kDCt_SolarCell : mode == -8 ? N2kDCt_WindGenerator : mode == -6 ? N2kDCt_Alternator
                                                                                          : N2kDCt_Converter;
  }
  else if (!is("battery")) return n;  // loads and inverters: only the voltage and current

  double soc = val(d, "/Soc"), left = val(d, "/TimeToGo");
  if (type != N2kDCt_Battery || !N2kIsNA(soc) || !N2kIsNA(left)) {
    const double longest = 65532 * 60.0;  // the field is in minutes
    if (!N2kIsNA(left) && left > longest) left = N2kDoubleNA;
    SetN2kPGN127506(out[n++], sid, inst, type, N2kIsNA(soc) ? N2kUInt8NA : (uint8_t)(soc + 0.5), N2kUInt8NA, left);
  }
  if (type != N2kDCt_Battery && d.find("/State")) {
    double s = val(d, "/State");
    SetN2kPGN127507(out[n++], inst, inst, chargeState(s), N2kCM_Standalone,
                    N2kIsNA(s) ? N2kOnOff_Unavailable : s == 0 ? N2kOnOff_Off : N2kOnOff_On);
  }
  return n;
}

}  // namespace n2k
