/* A va_list field loaded before a branch and loaded again after a join must
   be read again when one arm of the branch did a va_arg: the va_* insns
   update the va_list in memory, and the block holding one must pass no
   available memory through to its successors. */
#include <stdarg.h>

#if defined(__aarch64__) && defined(__APPLE__)
typedef long cursor_t;
#define CURSOR_WORD 0 /* the argument pointer */
#elif defined(__aarch64__) && !defined(_WIN32)
typedef int cursor_t;
#define CURSOR_WORD 6 /* int __gr_offs, at byte 24 */
#elif defined(__x86_64__) && !defined(_WIN32)
typedef int cursor_t;
#define CURSOR_WORD 0 /* unsigned gp_offset */
#endif

#ifdef CURSOR_WORD
static int f (int n, ...) {
  va_list ap;
  cursor_t *w, before, after;
  int a = 0;

  va_start (ap, n);
  w = (cursor_t *) (void *) &ap;
  before = w[CURSOR_WORD];
  if (n > 0) a = va_arg (ap, int);
  after = w[CURSOR_WORD];
  va_end (ap);
  return n > 0 ? before != after && a == 42 : before == after;
}
#endif

int main (void) {
#ifdef CURSOR_WORD
  return f (1, 42) && f (0) ? 0 : 1;
#else
  return 0;
#endif
}
