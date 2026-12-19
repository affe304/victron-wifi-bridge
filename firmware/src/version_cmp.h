// Compares firmware versions: "1.3.10" > "1.3.9", and "1.3.4-test" < "1.3.4" (a test build
// comes before the release with the same number). Returns <0, 0 or >0.
#pragma once
#include <ctype.h>
#include <stdlib.h>

namespace netupd {

inline int compareVersions(const char* a, const char* b) {
  if (!a || !b) return 0;
  while (true) {
    while (*a == '.') a++;
    while (*b == '.') b++;
    bool da = isdigit((unsigned char)*a), db = isdigit((unsigned char)*b);
    if (!da || !db) {
      if (da) return 1;   // "1.3.1" vs "1.3": longer is newer
      if (db) return -1;
      // both ended or both at a suffix: no suffix is newer than a suffix
      bool sa = *a == '-', sb = *b == '-';
      if (sa != sb) return sa ? -1 : 1;
      return 0;
    }
    char* ea;
    char* eb;
    long na = strtol(a, &ea, 10), nb = strtol(b, &eb, 10);
    if (na != nb) return na < nb ? -1 : 1;
    a = ea;
    b = eb;
  }
}

}  // namespace netupd
