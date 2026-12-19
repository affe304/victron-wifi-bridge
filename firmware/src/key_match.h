// Checks an encryption key against what a device really sends, and repairs doubtful
// characters of a key that was read from a screenshot. Plain C++, tested on a PC.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "victron_ble.h"

namespace vble {

constexpr int MAX_SAMPLES = 3;
struct Samples {  // advertisements with different content, after the company id
  uint8_t raw[MAX_SAMPLES][40];
  uint8_t len[MAX_SAMPLES] = {};
  uint8_t count = 0;
};

// AES-128-CTR with the nonce as the start of the counter block
typedef void (*CtrFn)(const uint8_t* key, const uint8_t* nonce, const uint8_t* in, uint8_t* out, size_t n);

struct Alt {  // position 0-31 in the key and the other possible hex digit
  uint8_t pos, nibble;
};

// Do all samples decrypt to believable values that fit together?
bool keyFits(const uint8_t key[16], const Samples& s, CtrFn ctr);

enum Match { MATCH_NO, MATCH_OK, MATCH_UNSURE };
// Tries the key and every combination of the (at most 10) alternatives. On MATCH_OK the key
// is corrected in place. UNSURE: too little heard to tell several possibilities apart.
Match repairKey(uint8_t key[16], const Alt* alts, int altCount, const Samples& s, CtrFn ctr);

}  // namespace vble
