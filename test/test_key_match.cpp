// g++ -std=c++17 -O2 test_key_match.cpp ../firmware/src/{key_match,victron_ble}.cpp -lcrypto && ./a.out
#include <openssl/aes.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <random>
#include "../firmware/src/key_match.h"
using namespace vble;
static void ctr(const uint8_t* key, const uint8_t* nonce, const uint8_t* in, uint8_t* out, size_t n) {
  static EVP_CIPHER_CTX* x = EVP_CIPHER_CTX_new(); uint8_t iv[16] = {nonce[0], nonce[1]}; int l;
  EVP_EncryptInit_ex(x, EVP_aes_128_ctr(), nullptr, key, iv); EVP_EncryptUpdate(x, out, &l, in, n);
}
static std::mt19937 rng(7);
struct Pay { uint8_t b[20] = {}; void put(int s, int n, long v) { for (int i = 0; i < n; i++) { b[(s+i)>>3] &= ~(1 << ((s+i)&7)); b[(s+i)>>3] |= ((v >> i) & 1) << ((s+i)&7); } } };
static Pay payload(int rt, int t) {  // believable data, drifting a little with t
  Pay p; int v = 1320 + t * 3;
  switch (rt) {
    case 1: p.put(0,8,3); p.put(16,16,v); p.put(32,16,84+t); p.put(48,16,44); p.put(64,16,112+t); p.put(80,9,0x1ff); break;
    case 2: p.put(0,16,754-t); p.put(16,16,v); p.put(48,16,0x7fff); p.put(64,2,3); p.put(66,22,-12345+50*t); p.put(88,20,234); p.put(108,10,876); break;
    case 4: p.put(0,8,0); p.put(16,16,v); p.put(32,16,0x7fff); p.put(48,32,0x80); break;
    case 5: for (int c = 0; c < 8; c++) p.put(48+7*c,7,c < 4 ? 71 : 127); p.put(104,12,1324+t); p.put(120,7,60); break;
    case 8: p.put(0,8,5); p.put(16,13,v); p.put(29,11,42+t); for (int i = 40; i < 88; i++) p.put(i,1,1); p.put(88,7,61); p.put(95,9,0x1ff); break;
    case 10: p.put(8,16,0xffff); p.put(24,16,v); p.put(40,16,-60-t); p.put(90,10,870); p.put(100,20,44); p.put(120,7,60); break;
    case 13: p.put(0,16,-3); p.put(16,16,v); p.put(48,16,0x7fff); p.put(64,2,3); p.put(66,22,2000+t); break;
    case 15: p.put(0,8,3); p.put(16,16,v); p.put(32,16,499); p.put(48,16,1385); p.put(64,16,520+t); break;
    case 3: p.put(0,8,9); p.put(24,16,v); p.put(40,16,350+t); p.put(56,15,23000); p.put(71,11,15); break;
  }
  return p;
}
static Samples samples(int rt, const uint8_t* key, int n) {
  Samples s; s.count = n;
  for (int i = 0; i < n; i++) {
    uint8_t* r = s.raw[i]; uint16_t nonce = rng(); Pay p = payload(rt, i);
    r[0] = 0x10; r[1] = 0; r[2] = 0x89; r[3] = 0xA3; r[4] = rt; r[5] = nonce; r[6] = nonce >> 8; r[7] = key[0];
    ctr(key, r + 5, p.b, r + 8, 16); s.len[i] = 24;
  }
  return s;
}
int main() {
  int fail = 0;
  for (int rt : {1, 2, 3, 4, 5, 8, 10, 13, 15}) {
    int right = 0, fixed = 0, wrongly = 0, unsure1 = 0, wrongly1 = 0; const int N = 300;
    for (int i = 0; i < N; i++) {
      uint8_t key[16]; for (auto& b : key) b = rng();
      Samples s = samples(rt, key, 3); right += keyFits(key, s, ctr);
      // 3 misread characters among 10 doubtful ones
      uint8_t read[16]; memcpy(read, key, 16); Alt a[10]; bool used[32] = {};
      for (int j = 0; j < 10; j++) {
        int p; do p = rng() % 32; while (used[p]); used[p] = true;
        uint8_t good = p & 1 ? key[p/2] & 15 : key[p/2] >> 4, bad = (good + 1 + rng() % 15) & 15;
        if (j < 3) { uint8_t& b = read[p/2]; b = p & 1 ? (b & 0xF0) | bad : (b & 15) | bad << 4; a[j] = {(uint8_t)p, good}; } else a[j] = {(uint8_t)p, bad};
      }
      uint8_t k[16]; memcpy(k, read, 16); Match m = repairKey(k, a, 10, s, ctr);
      if (m == MATCH_OK && !memcmp(k, key, 16)) fixed++; else if (m == MATCH_OK) wrongly++;
      // a read error that is not among the alternatives must never be accepted as right
      memcpy(k, read, 16); m = repairKey(k, a + 3, 7, s, ctr); if (m == MATCH_OK) wrongly++;
      Samples one = samples(rt, key, 1); memcpy(k, read, 16); m = repairKey(k, a, 10, one, ctr);
      if (m == MATCH_UNSURE) unsure1++;
      if (m == MATCH_OK && memcmp(k, key, 16)) wrongly1++;
    }
    printf("type %2d: right key %d/%d, repaired %d/%d, wrong key accepted %d | one sample: unsure %d, wrong %d\n", rt, right, N, fixed, N, wrongly, unsure1, wrongly1);
    if (right != N || wrongly1 || wrongly > 1 || fixed < N - 3) fail = 1;
  }
  puts(fail ? "FAIL" : "ok"); return fail;
}
