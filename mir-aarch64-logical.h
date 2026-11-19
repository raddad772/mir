/* A64 logical-immediate encoding: a repeated, rotated run of one bits. */
#ifndef MIR_AARCH64_LOGICAL_H
#define MIR_AARCH64_LOGICAL_H
#include <stdint.h>

static int mir_aarch64_logical_imm (uint64_t value, unsigned width, unsigned *encoding) {
  if (width != 32 && width != 64) return 0;
  uint64_t mask = UINT64_MAX >> (64 - width);
  value &= mask;
  if (value == 0 || value == mask) return 0;
  unsigned size = width;
  while (size > 2) {
    unsigned half = size / 2;
    uint64_t low = (UINT64_C (1) << half) - 1;
    if ((value & low) != ((value >> half) & low)) break;
    value &= low;
    size = half;
  }
  mask = UINT64_MAX >> (64 - size);
  for (unsigned rotation = 0; rotation < size; ++rotation) {
    if ((value & (value + 1)) == 0) {
      unsigned ones = 0;
      for (uint64_t bits = value; bits; bits >>= 1) ++ones;
      *encoding = ((size == 64) << 12) | (((size - rotation) & (size - 1)) << 6)
                  | (((~(size - 1) << 1) | (ones - 1)) & 63);
      return 1;
    }
    value = (value >> 1) | ((value & 1) << (size - 1));
  }
  return 0;
}
#endif
