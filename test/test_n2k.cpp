// Victron values -> NMEA 2000 and back with the library's own parsers.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <utility>
#include "../firmware/src/n2k_map.h"
#include <N2kTimer.h>
uint32_t N2kMillis() { return 1; }
static int bad = 0;
#define OK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); bad++; } } while (0)
static bool near(double a, double b, double e = 0.006) { return fabs(a - b) <= e; }
struct Pay { uint8_t b[20] = {}; void put(int s, int n, long v) { for (int i = 0; i < n; i++) { b[(s+i)>>3] &= ~(1 << ((s+i)&7)); b[(s+i)>>3] |= ((v >> i) & 1) << ((s+i)&7); } } };
static int make(int rt, Pay& p, tN2kMsg* m, uint8_t inst) { vble::Decoded d; bool psu = false; vble::decode(rt, p.b, 16, psu, d); return n2k::build(d, inst, 7, m); }
int main() {
  tN2kMsg m[n2k::MAX_MSG]; unsigned char sid, inst, bi; double v, a, t, left, rip, cap, eq; uint8_t soc, soh; tN2kDCType ty; tN2kChargeState cs; tN2kChargerMode cm; tN2kOnOff en, ep;
  { Pay p; p.put(0,16,754); p.put(16,16,1327); p.put(48,16,29465); p.put(64,2,2); p.put(66,22,-12345); p.put(88,20,234); p.put(108,10,876);  // SmartShunt
    OK(make(2, p, m, 10) == 2);
    OK(ParseN2kPGN127508(m[0], inst, v, a, t, sid) && inst == 10 && near(v, 13.27) && near(a, -12.3, .06) && near(t, 273.15 + 21.5, .02) && sid == 7);
    OK(ParseN2kPGN127506(m[1], sid, inst, ty, soc, soh, left, rip, cap) && inst == 10 && ty == N2kDCt_Battery && soc == 88 && near(left, 754 * 60, 60) && soh == 255); }
  { Pay p; p.put(0,16,0xFFFF); p.put(16,16,0x7FFF); p.put(64,2,3); p.put(66,22,0x3FFFFF); p.put(88,20,0xFFFFF); p.put(108,10,0x3FF); OK(make(2, p, m, 10) == 0); }  // nothing known: nothing sent
  { Pay p; p.put(0,8,3); p.put(16,16,1420); p.put(32,16,499); p.put(48,16,1385); p.put(64,16,520);  // Orion XS
    OK(make(15, p, m, 12) == 3);
    OK(ParseN2kPGN127508(m[0], inst, v, a, t, sid) && inst == 12 && near(v, 14.2) && near(a, 49.9, .06) && N2kIsNA(t));
    OK(ParseN2kPGN127506(m[1], sid, inst, ty, soc, soh, left, rip, cap) && ty == N2kDCt_Converter && N2kIsNA(soc) && N2kIsNA(left));
    OK(ParseN2kPGN127507(m[2], inst, bi, cs, cm, en, ep, eq) && inst == 12 && cs == N2kCS_Bulk && en == N2kOnOff_On); }
  { Pay p; p.put(16,16,1315); p.put(32,16,0x7FFF); p.put(48,32,0x80);  // Orion-Tr, off: no output voltage
    OK(make(4, p, m, 13) == 2); OK(m[0].PGN == 127506 && ParseN2kPGN127507(m[1], inst, bi, cs, cm, en, ep, eq) && cs == N2kCS_Not_Charging && en == N2kOnOff_Off); }
  { Pay p; p.put(0,8,5); p.put(16,16,1350); p.put(32,16,84); p.put(64,16,112); p.put(80,9,0x1FF);  // MPPT
    OK(make(1, p, m, 11) == 3); OK(ParseN2kPGN127506(m[1], sid, inst, ty, soc, soh, left, rip, cap) && ty == N2kDCt_SolarCell); OK(ParseN2kPGN127507(m[2], inst, bi, cs, cm, en, ep, eq) && cs == N2kCS_Float); }
  { Pay p; p.put(0,8,9); p.put(24,16,1290); p.put(40,16,350); OK(make(3, p, m, 14) == 1 && m[0].PGN == 127508); }  // inverter
  // SmartShunt as DC energy meter: the monitor mode decides the source type
  for (auto mt : {std::pair<int, tN2kDCType>{-9, N2kDCt_SolarCell}, {-8, N2kDCt_WindGenerator}, {-6, N2kDCt_Alternator}, {-1, N2kDCt_Converter}, {-5, N2kDCt_Converter}}) {
    Pay p; p.put(0,16,mt.first); p.put(16,16,1250); p.put(64,2,3); p.put(66,22,4200);
    OK(make(13, p, m, 3) == 2); OK(ParseN2kPGN127506(m[1], sid, inst, ty, soc, soh, left, rip, cap) && inst == 3 && ty == mt.second); }
  { Pay p; p.put(0,16,1); p.put(16,16,1250); p.put(64,2,3); p.put(66,22,4200); OK(make(13, p, m, 3) == 1); }  // a load: voltage and current only
  // every message that can be built is in the table the web page shows
  for (int rt : {1, 2, 3, 4, 5, 8, 10, 13, 15}) for (int st = 0; st < 12; st++) { Pay p; p.put(0, 8, st); p.put(16, 16, 1330); int n = make(rt, p, m, 10);
    for (int i = 0; i < n; i++) OK(n2k::pgnIndex(m[i].PGN) >= 0); }
  for (auto& x : n2k::PGNS) OK(x.name[0] && x.english[0] && x.fields[0] && x.devices[0]);
  printf(bad ? "FAIL\n" : "ok\n"); return bad;
}
