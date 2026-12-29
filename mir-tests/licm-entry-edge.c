/* This file is a part of MIR project.

   Regression test for the block licm puts before a loop (create_preheader_from_edge).  Here the
   loop's back edge comes before its entry edge in the code, so it is the first of the head's in
   edges.  The operands of a phi go by the order of those edges.  The new entry edge was put first
   whatever the order: s and i took each other's ways' values, a wrong result or a loop without an
   end at optimize level 2 and up.  The calls below ended with the wrong result; the right ones are
   required at every level. */

#include <stdio.h>
#include <mir.h>
#include <mir-gen.h>

static const char *text
  = "m: module\n"
    "   export f\n"
    "f: func i64, i64:n, i64:k\n"
    "   local i64:s, i64:i, i64:t\n"
    "   mov s, 100\n"
    "   mov i, n\n"
    "   jmp entry\n"
    "back:\n"
    "   sub i, i, 1\n"
    "   bgt head, i, 0\n"
    "   ret s\n"
    "entry:\n"
    "   beq out, k, 0\n"
    "head:\n"
    "   mul t, k, k\n"
    "   add s, s, t\n"
    "   add s, s, i\n"
    "   jmp back\n"
    "out:\n"
    "   ret -1\n"
    "   endfunc\n"
    "   endmodule\n";

typedef int64_t (*func_t) (int64_t, int64_t);

int main (void) {
  static const int64_t calls[][3] = {{1, 0, -1}, {1, 2, 105}, {2, 1, 105}};
  int bad = 0;

  for (unsigned level = 0; level <= 3; level++) {
    MIR_context_t ctx = MIR_init ();
    MIR_item_t func = NULL;

    MIR_scan_string (ctx, text);
    MIR_module_t m = DLIST_TAIL (MIR_module_t, *MIR_get_module_list (ctx));
    for (MIR_item_t item = DLIST_HEAD (MIR_item_t, m->items); item != NULL;
         item = DLIST_NEXT (MIR_item_t, item))
      if (item->item_type == MIR_func_item) func = item;
    MIR_load_module (ctx, m);
    MIR_gen_init (ctx);
    MIR_gen_set_optimize_level (ctx, level);
    MIR_link (ctx, MIR_set_gen_interface, NULL);
    func_t f = (func_t) MIR_gen (ctx, func);
    for (size_t i = 0; i < sizeof (calls) / sizeof (calls[0]); i++) {
      int64_t res = f (calls[i][0], calls[i][1]);
      if (res == calls[i][2]) continue;
      fprintf (stderr, "level %u: f (%lld, %lld) = %lld, not %lld\n", level,
               (long long) calls[i][0], (long long) calls[i][1], (long long) res,
               (long long) calls[i][2]);
      bad++;
    }
    MIR_gen_finish (ctx);
    MIR_finish (ctx);
  }
  fprintf (stderr, "licm entry edge: %s\n", bad ? "FAILED" : "passed");
  return bad != 0;
}
