// g++ -std=c++17 -I../firmware/src test_version.cpp -o /tmp/tv && /tmp/tv
#include <cstdio>
#include "version_cmp.h"
int main() {
  struct { const char *a, *b; int want; } t[] = {
      {"1.3.4", "1.3.3", 1}, {"1.3.3", "1.3.4", -1}, {"1.3.4", "1.3.4", 0}, {"1.3.10", "1.3.9", 1},
      {"1.4", "1.3.9", 1}, {"1.3.1", "1.3", 1}, {"1.3", "1.3.1", -1}, {"1.3.4-test", "1.3.4", -1},
      {"1.3.4", "1.3.4-test", 1}, {"1.3.4-test", "1.3.3", 1}, {"2.0.0", "1.99.99", 1}, {"", "1.0", -1}};
  int bad = 0;
  for (auto& x : t) {
    int r = netupd::compareVersions(x.a, x.b);
    r = r > 0 ? 1 : r < 0 ? -1 : 0;
    if (r != x.want) { printf("FAIL %s vs %s: %d, wanted %d\n", x.a, x.b, r, x.want); bad++; }
  }
  printf(bad ? "%d failed\n" : "OK\n", bad);
  return bad;
}
