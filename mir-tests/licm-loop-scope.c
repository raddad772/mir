/* A loop invariant may be used after the loop alongside a later load.  LICM
   must not pull that user into the preheader before its other input exists.
   Aliasing the load with the loop store also catches premature load motion.
   Compare native code at every optimization level with an independent integer
   expectation and the MIR interpreter.  An optional argument enables pass logs. */
#include "mir.h"
#include "mir-gen.h"
#include <inttypes.h>
#include <stdio.h>

static MIR_item_t build (MIR_context_t ctx) {
  const char *source
    = "m: module\n"
      "f: func i64, i64:n, i64:a, i64:p, i64:q\n"
      "local i64:invariant, i64:loaded, i64:result\n"
      "loop:\n"
      "mul invariant, a, 3\n"
      "mov i64:(p), n\n"
      "sub n, n, 1\n"
      "bgt loop, n, 0\n"
      "mov loaded, i64:(q)\n"
      "add result, invariant, loaded\n"
      "ret result\n"
      "endfunc\n"
      "endmodule\n";
  MIR_scan_string (ctx, source);
  MIR_module_t m = DLIST_HEAD (MIR_module_t, *MIR_get_module_list (ctx));
  MIR_item_t f = DLIST_HEAD (MIR_item_t, m->items);
  MIR_load_module (ctx, m);
  return f;
}

int main (int argc, char **argv) {
  unsigned failures = 0, checks = 0;
  (void) argv;
  for (unsigned level = 0; level < 4; ++level) {
    MIR_context_t ctx = MIR_init (), ictx = MIR_init ();
    MIR_item_t f = build (ctx), interp = build (ictx);
    MIR_link (ictx, MIR_set_interp_interface, NULL);
    MIR_gen_init (ctx);
    MIR_gen_set_optimize_level (ctx, level);
    if (argc > 1) {
      MIR_gen_set_debug_file (ctx, stderr);
      MIR_gen_set_debug_level (ctx, 2);
    }
    MIR_link (ctx, MIR_set_gen_interface, NULL);
    uint64_t (*fn) (uint64_t, uint64_t, uint64_t *, uint64_t *) = MIR_gen (ctx, f);
    for (unsigned alias = 0; alias < 2; ++alias)
      for (uint64_t n = 1; n <= 8; ++n)
        for (uint64_t a = 0; a < 4; ++a) {
          uint64_t p = 0, q = UINT64_C (0x123456789abcdef0), *input = alias ? &p : &q;
          uint64_t expected = a * 3 + (alias ? 1 : q);
          MIR_val_t args[4] = {{.u = n}, {.u = a}, {.u = (uintptr_t) &p},
                              {.u = (uintptr_t) input}}, r;
          MIR_interp_arr (ictx, interp, &r, 4, args);
          if (r.u != expected || p != 1) {
            fprintf (stderr, "LICM loop scope: interpreter mismatch\n");
            return 2;
          }
          p = 0;
          uint64_t actual = fn (n, a, &p, input);
          ++checks;
          if (actual != expected || p != 1) {
            if (failures++ < 16)
              fprintf (stderr, "FAIL level=%u alias=%u n=%" PRIu64 " a=%" PRIu64
                       " actual=%016" PRIx64 " expected=%016" PRIx64 " p=%" PRIu64 "\n",
                       level, alias, n, a, actual, expected, p);
          }
        }
    printf ("LICM loop scope: level=%u checks=%u cumulative_failures=%u\n",
            level, checks, failures);
    MIR_gen_finish (ctx);
    MIR_finish (ctx);
    MIR_finish (ictx);
  }
  return failures ? 1 : 0;
}
