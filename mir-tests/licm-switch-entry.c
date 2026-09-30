/* A loop whose only entry is a switch label placed right after the switch.  The switch
   reaches that label by jumping, not by falling through, so LICM must not put the loop's
   preheader between the switch and the label: the switch would jump over it and the hoisted
   invariant would never be computed.  Compare native code at every optimization level with an
   independent integer expectation and the MIR interpreter.  An optional argument enables pass
   logs. */
#include "mir.h"
#include "mir-gen.h"
#include <inttypes.h>
#include <stdio.h>

static MIR_item_t build (MIR_context_t ctx) {
  const char *source
    = "m: module\n"
      "f: func i64, i64:sel, i64:n, i64:a, i64:p\n"
      "local i64:invariant, i64:loaded, i64:sum\n"
      "mov sum, 0\n"
      "switch sel, loop, other\n"
      "loop:\n"
      "mul invariant, a, 3\n"
      "add invariant, invariant, 7\n"
      "mov loaded, i64:8(p)\n"
      "add sum, sum, invariant\n"
      "add sum, sum, loaded\n"
      "sub n, n, 1\n"
      "bgt loop, n, 0\n"
      "ret sum\n"
      "other:\n"
      "ret 99\n"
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
  uint64_t words[2] = {0, 5};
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
    uint64_t (*fn) (uint64_t, uint64_t, uint64_t, uint64_t *) = MIR_gen (ctx, f);
    for (uint64_t sel = 0; sel < 2; ++sel)
      for (uint64_t n = 1; n <= 8; ++n)
        for (uint64_t a = 0; a < 4; ++a) {
          const uint64_t expected = sel ? 99 : n * (a * 3 + 7 + words[1]);
          MIR_val_t args[4] = {{.u = sel}, {.u = n}, {.u = a}, {.u = (uintptr_t) words}}, r;
          MIR_interp_arr (ictx, interp, &r, 4, args);
          if (r.u != expected) {
            fprintf (stderr, "LICM switch entry: interpreter mismatch\n");
            return 2;
          }
          const uint64_t got = fn (sel, n, a, words);
          ++checks;
          if (got != expected) {
            ++failures;
            fprintf (stderr, "LICM switch entry: level %u sel=%" PRIu64 " n=%" PRIu64 " a=%" PRIu64
                     ": got %" PRIu64 ", expected %" PRIu64 "\n",
                     level, sel, n, a, got, expected);
          }
        }
    MIR_gen_finish (ctx);
    MIR_finish (ctx);
    MIR_finish (ictx);
    fprintf (stderr, "LICM switch entry: level=%u checks=%u cumulative_failures=%u\n", level, checks,
             failures);
  }
  return failures != 0;
}
