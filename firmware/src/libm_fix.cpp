// The RISC-V toolchain (ESP32-C3) ships a floorl() and ceill() that call themselves forever, so
// the first call overflows the stack and the chip restarts. The NMEA2000 library reaches them
// through round() (floor(val + 0.5L)) every time it packs a value. These replace them; double is
// precise enough for every value the bridge sends.
#if defined(__riscv)
#include <math.h>
extern "C" long double floorl(long double x) { return floor((double)x); }
extern "C" long double ceill(long double x) { return ceil((double)x); }
#endif
