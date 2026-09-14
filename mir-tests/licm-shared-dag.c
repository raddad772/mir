/* Shared invariant inputs form a DAG, not a tree. A backwards marking walk
   must visit each instruction once even when many dependency paths reach it.
   The 64-node default makes an unbounded recursive expansion impractical while
   the generated function and its independent integer oracle remain small. */
#include "mir.h"
#include "mir-gen.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static MIR_item_t build (MIR_context_t ctx, unsigned depth) {
  char source[16384];
  size_t used = (size_t) snprintf (source, sizeof source,
      "m: module\nf: func i64, i64:n, i64:a, i64:b\nlocal i64:sum");
  for (unsigned i = 0; i < depth; ++i)
    used += (size_t) snprintf (source + used, sizeof source - used, ", i64:v%u", i);
  used += (size_t) snprintf (source + used, sizeof source - used,
      "\nmov sum, 0\nloop:\nadd v0, a, b\nadd v1, v0, a\n");
  for (unsigned i = 2; i < depth; ++i)
    used += (size_t) snprintf (source + used, sizeof source - used,
                              "add v%u, v%u, v%u\n", i, i - 1, i - 2);
  used += (size_t) snprintf (source + used, sizeof source - used,
      "add sum, sum, v%u\nsub n, n, 1\nbgt loop, n, 0\nret sum\nendfunc\nendmodule\n",
      depth - 1);
  assert (used < sizeof source);
  MIR_scan_string (ctx, source);
  MIR_module_t m = DLIST_HEAD (MIR_module_t, *MIR_get_module_list (ctx));
  MIR_item_t f = DLIST_HEAD (MIR_item_t, m->items);
  MIR_load_module (ctx, m);
  return f;
}

int main (int argc, char **argv) {
  unsigned depth = argc > 1 ? (unsigned) strtoul (argv[1], NULL, 10) : 64;
  unsigned first = argc > 2 ? (unsigned) strtoul (argv[2], NULL, 10) : 0;
  unsigned last = argc > 2 ? first : 3;
  if (depth < 2 || depth > 80 || first > 3) return 2;
  const uint64_t seeds[] = {0, 1, 7, UINT64_C (0xffffffff), UINT64_MAX,
                            UINT64_C (0x8000000000000000)};
  unsigned checks = 0;
  for (unsigned level = first; level <= last; ++level) {
    MIR_context_t ctx = MIR_init (), ictx = MIR_init ();
    MIR_item_t f = build (ctx, depth), interp = build (ictx, depth);
    MIR_link (ictx, MIR_set_interp_interface, NULL);
    MIR_gen_init (ctx);
    MIR_gen_set_optimize_level (ctx, level);
    printf ("LICM shared DAG: compiling depth=%u level=%u\n", depth, level);
    fflush (stdout);
    clock_t start = clock ();
    MIR_link (ctx, MIR_set_gen_interface, NULL);
    uint64_t (*fn) (uint64_t, uint64_t, uint64_t) = MIR_gen (ctx, f);
    double seconds = (double) (clock () - start) / CLOCKS_PER_SEC;
    for (unsigned ai = 0; ai < sizeof seeds / sizeof *seeds; ++ai)
      for (unsigned bi = 0; bi < sizeof seeds / sizeof *seeds; ++bi)
        for (uint64_t n = 1; n <= 3; ++n) {
          uint64_t a = seeds[ai], b = seeds[bi], prev = a + b, value = prev + a;
          for (unsigned i = 2; i < depth; ++i) {
            uint64_t next = prev + value;
            prev = value;
            value = next;
          }
          uint64_t expected = value * n;
          MIR_val_t args[3] = {{.u = n}, {.u = a}, {.u = b}}, r;
          MIR_interp_arr (ictx, interp, &r, 3, args);
          uint64_t actual = fn (n, a, b);
          if (actual != expected || r.u != expected) {
            fprintf (stderr, "FAIL level=%u n=%" PRIu64 " a=%016" PRIx64
                     " b=%016" PRIx64 " native=%016" PRIx64 " interp=%016" PRIx64
                     " expected=%016" PRIx64 "\n", level, n, a, b, actual, r.u, expected);
            return 1;
          }
          ++checks;
        }
    printf ("LICM shared DAG: depth=%u level=%u compile_seconds=%.6f checks=%u\n",
            depth, level, seconds, checks);
    MIR_gen_finish (ctx);
    MIR_finish (ctx);
    MIR_finish (ictx);
  }
  return 0;
}
