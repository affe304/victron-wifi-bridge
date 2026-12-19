#include "key_match.h"

#include <math.h>
#include <string.h>

namespace vble {
namespace {

bool endsWith(const char* s, const char* end) {
  size_t a = strlen(s), b = strlen(end);
  return a >= b && !strcmp(s + a - b, end);
}

bool isDcVoltage(const char* p) {
  return strncmp(p, "/Ac", 3) && (endsWith(p, "/Voltage") || endsWith(p, "/In/V") || endsWith(p, "/MidVoltage"));
}

bool believable(const Decoded& d) {
  bool anyVoltage = false;
  for (uint8_t i = 0; i < d.count; i++) {
    const Item& x = d.items[i];
    if (!x.valid) continue;
    const char* p = x.path;
    double v = x.value;
    if (isDcVoltage(p)) {
      if (v < -1 || v > 80) return false;
      if (v > 1) anyVoltage = true;
    } else if (!strcmp(p, "/State")) {
      int s = (int)v;
      if (!((s >= 0 && s <= 11) || s == 245 || (s >= 246 && s <= 252))) return false;
    } else if (!strcmp(p, "/Soc")) {
      if (v > 100) return false;
    } else if (endsWith(p, "/Current") || endsWith(p, "/In/I")) {
      if (fabs(v) > 1200) return false;
    } else if (endsWith(p, "/Temperature")) {
      if (v < -45 || v > 110) return false;
    } else if (!strcmp(p, "/Ac/Out/L1/V")) {
      if (v > 300) return false;
    } else if (!strcmp(p, "/Settings/MonitorMode")) {
      if (v < -9 || v > 20) return false;
    }
  }
  // A Smart Lithium battery: 4 or 8 cells in series have to add up to the battery voltage
  const Item *lo = d.find("/System/MinCellVoltage"), *hi = d.find("/System/MaxCellVoltage");
  const Item* u = d.find("/Dc/0/Voltage");
  if (lo && hi && u && lo->valid && hi->valid && u->valid) {
    bool sum = false;
    for (int cells = 4; cells <= 8; cells += 4)
      sum |= u->value > cells * lo->value - 0.4 && u->value < cells * hi->value + 0.4;
    if (!sum || hi->value - lo->value > 0.6) return false;
  }
  return anyVoltage;
}

// Two advertisements a moment apart
bool together(const Decoded& a, const Decoded& b) {
  if (strcmp(a.role, b.role)) return false;
  for (uint8_t i = 0; i < a.count && i < b.count; i++) {
    const Item &x = a.items[i], &y = b.items[i];
    if (!x.valid || !y.valid) continue;
    double diff = fabs(x.value - y.value);
    if (isDcVoltage(x.path) && diff > 4) return false;
    if (!strcmp(x.path, "/Soc") && diff > 3) return false;
    if (!strcmp(x.path, "/ConsumedAmphours") && diff > 5) return false;
    if (!strcmp(x.path, "/History/Daily/0/Yield") && diff > 1 && x.value > 0.05 && y.value > 0.05) return false;
    if (endsWith(x.path, "/Temperature") && diff > 5) return false;
    if (endsWith(x.path, "CellVoltage") && diff > 0.15) return false;
    if (!strcmp(x.path, "/Settings/MonitorMode") && diff > 0) return false;
  }
  return true;
}

}  // namespace

bool keyFits(const uint8_t key[16], const Samples& s, CtrFn ctr) {
  static Decoded first, next;  // only used from the main loop
  for (int i = 0; i < s.count; i++) {
    Header h;
    if (!parseHeader(s.raw[i], s.len[i], h) || !h.readout || h.keyCheck != key[0]) return false;
    uint8_t plain[32];
    ctr(key, h.nonce, h.payload, plain, h.payloadLen);
    bool psu = false;
    Decoded& d = i ? next : first;
    if (!decode(h.recordType, plain, h.payloadLen, psu, d) || !believable(d)) return false;
    if (i && !together(first, d)) return false;
  }
  return s.count > 0;
}

Match repairKey(uint8_t key[16], const Alt* alts, int n, const Samples& s, CtrFn ctr) {
  if (!s.count) return MATCH_NO;
  if (n > 10) n = 10;
  uint8_t found[16];
  int hits = 0;
  // Fewest changes first: the key as it was read is the likeliest
  for (int changes = 0; changes <= n; changes++) {
    for (int mask = 0; mask < (1 << n); mask++) {
      if (__builtin_popcount(mask) != changes) continue;
      uint8_t k[16];
      memcpy(k, key, 16);
      for (int i = 0; i < n; i++)
        if (mask >> i & 1) {
          uint8_t& b = k[alts[i].pos / 2];
          b = alts[i].pos & 1 ? (b & 0xF0) | alts[i].nibble : (b & 0x0F) | alts[i].nibble << 4;
        }
      if (!keyFits(k, s, ctr)) continue;
      if (s.count < 2) return MATCH_UNSURE;  // one sample proves little
      if (!mask) return MATCH_OK;
      if (!hits++) memcpy(found, k, 16);
    }
  }
  if (hits == 1) {
    memcpy(key, found, 16);
    return MATCH_OK;
  }
  return hits ? MATCH_UNSURE : MATCH_NO;
}

}  // namespace vble
