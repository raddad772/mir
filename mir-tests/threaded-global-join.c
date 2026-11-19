/* A local join result may equal a tied global on one edge, but must not take
   ownership of that global on another edge.  Threaded successors observe it
   even when the current function has no explicit read after the join. */
#include "mir.h"
#include "mir-gen.h"
#include <inttypes.h>
#include <stdio.h>

int main (void) {
#if !defined(__aarch64__)
  puts ("threaded global join: AArch64 register-bank test skipped");
  return 0;
#else
  int failed = 0, checks = 0;
  for (unsigned opt = 0; opt <= 3; opt++)
    for (unsigned transfer = 0; transfer < 3; transfer++) {
      uint64_t observed = 0;
      char text[4096];
      const char *exit = transfer != 2 ? "jret leave\n"
        : "mov original_leave, leave\nladdr leave, called\njcall p, relay\n"
          "called: mov leave, original_leave\njret leave\n";
      const char *enter = transfer == 1 ? "mov dst, body\njmpi dst\n" : "jcall p, body\n";
      snprintf (text, sizeof text,
        "m: module\nexport run\nforward relay\np: proto\n"
        "body: func\n"
        "global i64:saved:r21, i64:other:r22, i64:choice:r23, i64:leave:r20\n"
        "local i64:pc, i64:out, i64:original_leave\n"
        "beq alternative, choice, 0\nmov pc, saved\njmp join\n"
        "alternative: mov pc, other\n"
        "join: mov out, %" PRIuPTR "\nmov i64:(out), pc\n%s"
        "endfunc\n"
        "relay: func\n"
        "global i64:saved:r21, i64:other:r22, i64:choice:r23, i64:leave:r20\n"
        "jret leave\nendfunc\n"
        "run: func i64, i64:arg\n"
        "global i64:saved:r21, i64:other:r22, i64:choice:r23, i64:leave:r20\n"
        "local i64:old_saved, i64:old_other, i64:old_choice, i64:old_leave, i64:result, i64:dst\n"
        "mov old_saved, saved\nmov old_other, other\nmov old_choice, choice\n"
        "mov old_leave, leave\n"
        "mov saved, 305419896\nmov other, 1985229328\nmov choice, arg\n"
        "laddr leave, resumed\n%s"
        "resumed: mov result, saved\n"
        "mov saved, old_saved\nmov other, old_other\nmov choice, old_choice\n"
        "mov leave, old_leave\nret result\nendfunc\nendmodule\n",
        (uintptr_t) &observed, exit, enter);
      MIR_context_t ctx = MIR_init ();
      MIR_scan_string (ctx, text);
      MIR_module_t module = DLIST_TAIL (MIR_module_t, *MIR_get_module_list (ctx));
      MIR_item_t run = DLIST_TAIL (MIR_item_t, module->items);
      MIR_gen_init (ctx);
      MIR_gen_set_optimize_level (ctx, opt);
      MIR_load_module (ctx, module);
      MIR_link (ctx, MIR_set_gen_interface, NULL);
      uint64_t (*fn) (uint64_t) = MIR_gen (ctx, run);
      for (uint64_t choice = 0; choice <= 1; choice++) {
        uint64_t result = fn (choice);
        checks++;
        if (result != 305419896 || observed != (choice ? 305419896 : 1985229328)) {
          fprintf (stderr, "FAIL opt=%u transfer=%u choice=%" PRIu64
                   " global=%" PRIx64 " join=%" PRIx64 "\n",
                   opt, transfer, choice, result, observed);
          failed++;
        }
      }
      MIR_gen_finish (ctx);
      MIR_finish (ctx);
    }
  printf ("threaded global join: %d checks, %d failed\n", checks, failed);
  return failed != 0;
#endif
}
