// PC tool around the firmware's decoder.
//   decode_cli adv <manufacturer data hex, after the company id> <key hex>
//   decode_cli raw <record type hex> <decrypted payload hex>
#include <openssl/evp.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "../firmware/src/victron_ble.h"
static std::vector<uint8_t> hex(const char* s) {
  std::vector<uint8_t> v; unsigned x;
  for (; s[0] && s[1]; s += 2) { sscanf(s, "%2x", &x); v.push_back(x); }
  return v;
}
int main(int c, char** a) {
  if (c < 4) return 2;
  vble::Decoded d; bool psu = false; uint8_t rt; std::vector<uint8_t> pl;
  if (!strcmp(a[1], "adv")) {
    auto m = hex(a[2]), k = hex(a[3]); vble::Header h;
    if (!vble::parseHeader(m.data(), m.size(), h) || !h.readout) { puts("null"); return 0; }
    if (h.keyCheck != k[0]) { puts("\"wrong key\""); return 0; }
    uint8_t iv[16] = {h.nonce[0], h.nonce[1]}; int n = 0; pl.resize(h.payloadLen + 16);
    EVP_CIPHER_CTX* x = EVP_CIPHER_CTX_new();
    EVP_EncryptInit_ex(x, EVP_aes_128_ctr(), nullptr, k.data(), iv);
    EVP_EncryptUpdate(x, pl.data(), &n, h.payload, h.payloadLen); EVP_CIPHER_CTX_free(x);
    pl.resize(h.payloadLen); rt = h.recordType;
    printf("{\"pid\":%u,\"rt\":%u,", h.productId, rt);
  } else { rt = strtol(a[2], 0, 16); pl = hex(a[3]); printf("{\"rt\":%u,", rt); }
  if (!vble::decode(rt, pl.data(), pl.size(), psu, d)) { puts("\"role\":null}"); return 0; }
  printf("\"role\":\"%s\",\"d\":%s}\n", d.role, d.json().c_str());
}
