/* Immediate MMX shift counts must survive simplification even without GVN.
   Check every supported count, signed/unsigned literals, aliased/distinct
   registers, and packed edge/random inputs against an integer oracle, opt0..3.
   The generated functions contain no C calls. */
#include "mir.h"
#include "mir-gen.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#if !defined(__aarch64__) && !defined(__x86_64__)
int main (void) {
  puts ("MMX immediate shifts: skipped (requires AArch64 or x86-64)");
  return 0;
}
#else
static const struct {
  MIR_insn_code_t code;
  unsigned width, left, arithmetic;
} operations[] = {
  {MIR_MMX_PSRLW, 16, 0, 0}, {MIR_MMX_PSRAW, 16, 0, 1},
  {MIR_MMX_PSLLW, 16, 1, 0}, {MIR_MMX_PSRLD, 32, 0, 0},
  {MIR_MMX_PSRAD, 32, 0, 1}, {MIR_MMX_PSLLD, 32, 1, 0},
  {MIR_MMX_PSRLQ, 64, 0, 0}, {MIR_MMX_PSLLQ, 64, 1, 0},
};

static MIR_item_t function (MIR_context_t ctx, unsigned op, unsigned count,
                            unsigned alias, unsigned unsigned_literal) {
  char name[32];
  snprintf (name, sizeof name, "shift_%u", count);
  MIR_new_module (ctx, name);
  MIR_item_t f = MIR_new_func (ctx, name, 0, NULL, 1, MIR_T_P, "packet");
  MIR_reg_t p = MIR_reg (ctx, "packet", f->u.func);
  MIR_reg_t bits = MIR_new_func_reg (ctx, f->u.func, MIR_T_I64, "bits");
  MIR_reg_t src = MIR_new_func_reg (ctx, f->u.func, MIR_T_D, "src");
  MIR_reg_t dst = alias ? src : MIR_new_func_reg (ctx, f->u.func, MIR_T_D, "dst");
  MIR_op_t word = MIR_new_mem_op (ctx, MIR_T_I64, 0, p, 0, 1);
  MIR_op_t rbits = MIR_new_reg_op (ctx, bits), rsrc = MIR_new_reg_op (ctx, src);
  MIR_op_t rdst = MIR_new_reg_op (ctx, dst);
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_MOV, rbits, word));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_I2DB, rsrc, rbits));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, operations[op].code, rdst, rsrc,
                   unsigned_literal ? MIR_new_uint_op (ctx, count) : MIR_new_int_op (ctx, count)));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_D2IB, rbits, rdst));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_MOV, word, rbits));
  MIR_append_insn (ctx, f, MIR_new_ret_insn (ctx, 0));
  MIR_finish_func (ctx);
  MIR_finish_module (ctx);
  MIR_load_module (ctx, f->module);
  return f;
}

static uint64_t expected (uint64_t input, unsigned op, unsigned count) {
  unsigned width = operations[op].width;
  uint64_t mask = width == 64 ? UINT64_MAX : (UINT64_C (1) << width) - 1;
  uint64_t result = 0;
  for (unsigned bit = 0; bit < 64; bit += width) {
    uint64_t lane = (input >> bit) & mask;
    uint64_t shifted = operations[op].left ? (lane << count) & mask : lane >> count;
    if (operations[op].arithmetic && (lane & (UINT64_C (1) << (width - 1))))
      shifted |= mask ^ (mask >> count);
    result |= shifted << bit;
  }
  return result;
}

int main (int argc, char **argv) {
  const uint64_t edges[] = {0, UINT64_MAX, 1, UINT64_C (0x8000000000000000),
    UINT64_C (0x8000800080008000), UINT64_C (0x7fff7fff7fff7fff),
    UINT64_C (0x8000000080000000), UINT64_C (0x7fffffff7fffffff),
    UINT64_C (0x0123456789abcdef), UINT64_C (0xfedcba9876543210)};
  uint64_t random = UINT64_C (0x127f549ab87630ed);
  unsigned first = argc > 1 ? (unsigned) atoi (argv[1]) : 0;
  unsigned last = argc > 1 ? first : 3;
  unsigned failures = 0, executions = 0;
  if (first > 3) return 2;
  for (unsigned level = first; level <= last; ++level) {
    for (unsigned op = 0; op < sizeof operations / sizeof operations[0]; ++op)
      for (unsigned alias = 0; alias < 2; ++alias)
        for (unsigned literal = 0; literal < 2; ++literal) {
          MIR_context_t ctx = MIR_init ();
          MIR_item_t funcs[64];
          unsigned width = operations[op].width;
          for (unsigned count = 1; count < width; ++count)
            funcs[count] = function (ctx, op, count, alias, literal);
          MIR_gen_init (ctx);
          MIR_gen_set_optimize_level (ctx, level);
          MIR_link (ctx, MIR_set_gen_interface, NULL);
          for (unsigned count = 1; count < width; ++count) {
            void (*shift) (uint64_t *) = (void (*) (uint64_t *)) MIR_gen (ctx, funcs[count]);
            for (unsigned n = 0; n < 64; ++n) {
              random ^= random << 13; random ^= random >> 7; random ^= random << 17;
              uint64_t input = n < sizeof edges / sizeof edges[0] ? edges[n] : random;
              uint64_t actual = input, want = expected (input, op, count);
              shift (&actual);
              if (actual != want) {
                if (failures++ < 8)
                  fprintf (stderr, "opt=%u op=%u count=%u alias=%u uint=%u input=%016" PRIx64
                           " actual=%016" PRIx64 " expected=%016" PRIx64 "\n",
                           level, op, count, alias, literal, input, actual, want);
              }
              ++executions;
            }
          }
          MIR_gen_finish (ctx);
          MIR_finish (ctx);
        }
    printf ("opt=%u cumulative executions=%u failures=%u\n", level, executions, failures);
  }
  return failures != 0;
}
#endif
