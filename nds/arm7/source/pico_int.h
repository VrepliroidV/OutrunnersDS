/* minimal stand-in for PicoDrive's pico_int.h (YM2612 core only) */
#ifndef PICO_INT_SHIM
#define PICO_INT_SHIM
#include "pico_types.h"
#include <string.h>
#define elprintf(...) do {} while (0)
static inline void memset32_(void *d, int c, int n) { int *p = d; while (n--) *p++ = c; }
#define memset32(d, c, n) memset32_(d, c, n)
#endif
