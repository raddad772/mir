/* A late physical-register substitution must not extend a value across a
   native seam which RA did not arrange to save. The original compiler returned
   0x1234 at levels 2/3: it moved EXT32 past the call using an unsaved x8.
   No guest emulator or external state is involved. */
#include "mir.h"
#include "mir-gen.h"
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>

#if defined(__aarch64__)
__attribute__((naked, noinline)) static void overwrite (void) {
  __asm__ volatile ("mov x8,#0x1234\nret");
}

/* JRET bodies use preserve-none, so the test's C-facing entry must protect the
   complete AAPCS64 callee bank even if the MIR wrapper itself does not use it. */
__attribute__((naked, noinline)) static uint64_t invoke (uint64_t (*fn) (uint64_t), uint64_t arg) {
  __asm__ volatile (
    "sub sp,sp,#160\n"
    "stp x19,x20,[sp,#0]\nstp x21,x22,[sp,#16]\nstp x23,x24,[sp,#32]\n"
    "stp x25,x26,[sp,#48]\nstp x27,x28,[sp,#64]\n"
    "stp d8,d9,[sp,#80]\nstp d10,d11,[sp,#96]\nstp d12,d13,[sp,#112]\nstp d14,d15,[sp,#128]\n"
    "stp x29,x30,[sp,#144]\nmov x16,x0\nmov x0,x1\nblr x16\n"
    "ldp x19,x20,[sp,#0]\nldp x21,x22,[sp,#16]\nldp x23,x24,[sp,#32]\n"
    "ldp x25,x26,[sp,#48]\nldp x27,x28,[sp,#64]\n"
    "ldp d8,d9,[sp,#80]\nldp d10,d11,[sp,#96]\nldp d12,d13,[sp,#112]\nldp d14,d15,[sp,#128]\n"
    "ldp x29,x30,[sp,#144]\nadd sp,sp,#160\nret");
}
#endif

int main (void) {
#if !defined(__aarch64__)
  puts ("native seam combine: AArch64 only");
  return 0;
#else
  int failed = 0, checks = 0;
  for (unsigned opt = 0; opt < 4; ++opt)
    for (unsigned uns = 0; uns < 2; ++uns) {
      char text[8192];
      snprintf (text, sizeof text,
        "m: module\nexport run\np: proto\nq: proto i64:a,i64:b,i64:c,i64:d,i64:e,i64:f\n"
        "body: func\n"
        "global i64:g0:r0,i64:g1:r1,i64:g2:r2,i64:g3:r3,i64:g4:r4,i64:g5:r5,"
        "i64:g6:r7,i64:g7:r21,i64:fl:r6,i64:aux:r12,i64:cpu:r19,i64:leave:r20,"
        "i64:mask:r22,i64:source:r23,i64:entry:r24\n"
        "local i64:t,i64:saved\n"
        "adds t,g4,28\n%sext32 g4,t\nmov saved,g4\n"
        "call q, %" PRIuPTR ",1,2,3,4,5,6\nmov g4,saved\njret leave\nendfunc\n"
        "run: func i64,i64:arg\n"
        "global i64:g4:r4,i64:leave:r20\nlocal i64:old_leave,i64:result\n"
        "mov old_leave,leave\nmov g4,arg\nladdr leave,resumed\njcall p,body\n"
        "resumed: mov result,g4\nmov leave,old_leave\nret result\nendfunc\nendmodule\n",
        uns ? "u" : "", (uintptr_t) &overwrite);
      MIR_context_t ctx = MIR_init ();
      MIR_scan_string (ctx, text);
      MIR_module_t mod = DLIST_TAIL (MIR_module_t, *MIR_get_module_list (ctx));
      MIR_item_t run = NULL;
      for (MIR_item_t item = DLIST_HEAD (MIR_item_t, mod->items); item;
           item = DLIST_NEXT (MIR_item_t, item)) {
        if (item->item_type != MIR_func_item) continue;
        if (item->u.func->jret_p) item->u.func->aarch64_preserve_none_p = 1;
        else run = item;
      }
      MIR_gen_init (ctx);
      MIR_gen_set_optimize_level (ctx, opt);
      MIR_load_module (ctx, mod);
      MIR_link (ctx, MIR_set_gen_interface, NULL);
      uint64_t (*fn) (uint64_t) = MIR_gen (ctx, run);
      const uint32_t inputs[] = {0x1000, 0x7ffffff0, 0xfffffff0, 0x87654321};
      for (unsigned n = 0; n < sizeof inputs / sizeof inputs[0]; ++n) {
        uint64_t arg = inputs[n];
        uint64_t want = uns ? (uint64_t) (uint32_t) (arg + 28)
                            : (uint64_t) (int64_t) (int32_t) (arg + 28);
        uint64_t got = invoke (fn, arg);
        ++checks;
        if (got != want) {
          ++failed;
          fprintf (stderr, "FAIL opt=%u unsigned=%u input=%" PRIx64
                           " want=%" PRIx64 " got=%" PRIx64 "\n", opt, uns, arg, want, got);
        }
      }
      MIR_gen_finish (ctx);
      MIR_finish (ctx);
    }
  printf ("native seam combine: %d checks, %d failures\n", checks, failed);
  return failed != 0;
#endif
}
