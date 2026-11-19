#ifndef MIR_ALLOC_ORDER_H
#define MIR_ALLOC_ORDER_H
#include <stddef.h>

static inline int mir_alloc_order_compare(int tied1, long freq1, size_t length1, unsigned reg1,
                                         double priority1,
                                         int tied2, long freq2, size_t length2, unsigned reg2,
                                         double priority2) {
  if (!!tied1 != !!tied2) return tied1 ? -1 : 1;
  if (!tied1 && priority1 != priority2) return priority1 > priority2 ? -1 : 1;
  if (freq1 != freq2) return freq1 > freq2 ? -1 : 1;
  if (length1 != length2) return length1 > length2 ? -1 : 1;
  return reg1 < reg2 ? -1 : reg1 > reg2 ? 1 : 0;
}
#endif
