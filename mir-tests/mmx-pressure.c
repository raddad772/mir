/* Focused host MIR test: the multi-step MMX operations (packs, register-count shifts) under
   register pressure.  40 sources, 40 shift counts and 40 results are live at once, so operands
   and results are spilled and reloaded through the generator's temporary vector registers; a
   pattern scratch that is also a reload temp overwrites an operand.  Checked against a C oracle
   at optimize levels 0-3. */
#include "mir.h"
#include "mir-gen.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(__aarch64__)
int main (void) {
  puts ("MMX pressure: skipped (requires AArch64)");
  return 0;
}
#else

enum { LIVE = 40 };
static const struct {
  MIR_insn_code_t code;
  const char *name;
  int lane_bits; /* shifts: the lane width; 0 for a pack */
} ops[] = {
  {MIR_MMX_PACKSSDW, "packssdw", 0}, {MIR_MMX_PACKSSWB, "packsswb", 0},
  {MIR_MMX_PACKUSWB, "packuswb", 0}, {MIR_MMX_VPSRLW, "vpsrlw", 16},
  {MIR_MMX_VPSRAW, "vpsraw", 16},    {MIR_MMX_VPSLLW, "vpsllw", 16},
  {MIR_MMX_VPSRLD, "vpsrld", 32},    {MIR_MMX_VPSRAD, "vpsrad", 32},
  {MIR_MMX_VPSLLD, "vpslld", 32},    {MIR_MMX_VPSRLQ, "vpsrlq", 64},
  {MIR_MMX_VPSLLQ, "vpsllq", 64},
};
enum { NOPS = sizeof (ops) / sizeof (ops[0]) };

static int16_t sat16 (int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t) v; }
static int8_t sat8 (int16_t v) { return v > 127 ? 127 : v < -128 ? -128 : (int8_t) v; }
static uint8_t usat8 (int16_t v) { return v > 255 ? 255 : v < 0 ? 0 : (uint8_t) v; }

static uint64_t oracle (unsigned op, uint64_t a, uint64_t b) {
  uint64_t r = 0;
  int bits = ops[op].lane_bits;
  MIR_insn_code_t code = ops[op].code;
  if (code == MIR_MMX_PACKSSDW) {
    int32_t l[4] = {(int32_t) a, (int32_t) (a >> 32), (int32_t) b, (int32_t) (b >> 32)};
    for (int i = 0; i < 4; i++) r |= (uint64_t) (uint16_t) sat16 (l[i]) << (16 * i);
  } else if (code == MIR_MMX_PACKSSWB || code == MIR_MMX_PACKUSWB) {
    for (int i = 0; i < 8; i++) {
      int16_t w = (int16_t) ((i < 4 ? a : b) >> (16 * (i & 3)));
      uint8_t v = code == MIR_MMX_PACKSSWB ? (uint8_t) sat8 (w) : usat8 (w);
      r |= (uint64_t) v << (8 * i);
    }
  } else { /* b is the count, already clamped to the lane width */
    uint64_t mask = bits == 64 ? ~(uint64_t) 0 : ((uint64_t) 1 << bits) - 1;
    int arith = code == MIR_MMX_VPSRAW || code == MIR_MMX_VPSRAD;
    int left = code == MIR_MMX_VPSLLW || code == MIR_MMX_VPSLLD || code == MIR_MMX_VPSLLQ;
    for (int i = 0; i < 64; i += bits) {
      uint64_t lane = (a >> i) & mask, v;
      if (left) v = b >= (uint64_t) bits ? 0 : (lane << b) & mask;
      else if (!arith) v = b >= (uint64_t) bits ? 0 : lane >> b;
      else {
        int64_t s = (int64_t) (lane << (64 - bits)) >> (64 - bits); /* sign-extended lane */
        v = (uint64_t) (s >> (b >= (uint64_t) bits ? bits - 1 : b)) & mask;
      }
      r |= v << i;
    }
  }
  return r;
}

/* Memory: LIVE sources, LIVE counts (or second sources), LIVE results, LIVE sources stored back. */
static MIR_item_t build (MIR_context_t ctx, unsigned op, unsigned stride) {
  char name[48];
  snprintf (name, sizeof name, "%s_%u", ops[op].name, stride);
  MIR_new_module (ctx, name);
  MIR_item_t f = MIR_new_func (ctx, name, 0, NULL, 1, MIR_T_P, "p");
  MIR_reg_t p = MIR_reg (ctx, "p", f->u.func);
  MIR_reg_t bits = MIR_new_func_reg (ctx, f->u.func, MIR_T_I64, "bits");
  MIR_reg_t d[LIVE], k[LIVE], r[LIVE];
  char nm[16];
  for (unsigned i = 0; i < LIVE; i++) {
    snprintf (nm, sizeof nm, "d%u", i); d[i] = MIR_new_func_reg (ctx, f->u.func, MIR_T_D, nm);
    snprintf (nm, sizeof nm, "k%u", i); k[i] = MIR_new_func_reg (ctx, f->u.func, MIR_T_D, nm);
    snprintf (nm, sizeof nm, "r%u", i); r[i] = MIR_new_func_reg (ctx, f->u.func, MIR_T_D, nm);
  }
  for (unsigned i = 0; i < 2 * LIVE; i++) {
    MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_MOV, MIR_new_reg_op (ctx, bits),
                                           MIR_new_mem_op (ctx, MIR_T_I64, 8 * i, p, 0, 1)));
    MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_I2DB,
                                           MIR_new_reg_op (ctx, i < LIVE ? d[i] : k[i - LIVE]),
                                           MIR_new_reg_op (ctx, bits)));
  }
  /* Every source and count stays live past the last operation, every result until its store. */
  for (unsigned i = 0; i < LIVE; i++) {
    MIR_reg_t second = ops[op].lane_bits ? k[(i + stride) % LIVE] : d[(i + stride) % LIVE];
    MIR_append_insn (ctx, f, MIR_new_insn (ctx, ops[op].code, MIR_new_reg_op (ctx, r[i]),
                                           MIR_new_reg_op (ctx, d[i]), MIR_new_reg_op (ctx, second)));
  }
  for (unsigned i = 0; i < LIVE; i++) {
    MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_D2IB, MIR_new_reg_op (ctx, bits),
                                           MIR_new_reg_op (ctx, r[i])));
    MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_MOV,
                                           MIR_new_mem_op (ctx, MIR_T_I64, 8 * (2 * LIVE + i), p, 0, 1),
                                           MIR_new_reg_op (ctx, bits)));
  }
  for (unsigned i = 0; i < 2 * LIVE; i++) {
    MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_D2IB, MIR_new_reg_op (ctx, bits),
                                           MIR_new_reg_op (ctx, i < LIVE ? d[i] : k[i - LIVE])));
    MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_MOV,
                                           MIR_new_mem_op (ctx, MIR_T_I64, 8 * (3 * LIVE + i), p, 0, 1),
                                           MIR_new_reg_op (ctx, bits)));
  }
  MIR_append_insn (ctx, f, MIR_new_ret_insn (ctx, 0));
  MIR_finish_func (ctx);
  MIR_finish_module (ctx);
  MIR_load_module (ctx, f->module);
  return f;
}

static uint64_t rng = UINT64_C (0x9e3779b97f4a7c15);
static uint64_t rnd (void) {
  rng ^= rng << 13;
  rng ^= rng >> 7;
  rng ^= rng << 17;
  return rng;
}

int main (void) {
  unsigned failures = 0, checks = 0, op_failures[NOPS] = {0};
  for (unsigned level = 0; level <= 3; level++)
    for (unsigned op = 0; op < NOPS; op++)
      for (unsigned stride = 1; stride < LIVE; stride += 6) {
        MIR_context_t ctx = MIR_init ();
        MIR_item_t f = build (ctx, op, stride);
        MIR_gen_init (ctx);
        MIR_gen_set_optimize_level (ctx, level);
        MIR_link (ctx, MIR_set_gen_interface, NULL);
        void (*fn) (uint64_t *) = (void (*) (uint64_t *)) MIR_gen (ctx, f);
        static uint64_t buf[5 * LIVE], in[2 * LIVE];
        int lane_bits = ops[op].lane_bits;
        for (int rep = 0; rep < 4; rep++) {
          for (unsigned i = 0; i < 2 * LIVE; i++) {
            uint64_t v = rnd ();
            if (i < LIVE || !lane_bits) buf[i] = rep == 0 ? (v & UINT64_C (0x0000ffff0000ffff)) : v;
            else buf[i] = v % (uint64_t) (lane_bits + 1); /* the frontend's clamped count */
          }
          memcpy (in, buf, sizeof in);
          fn (buf);
          for (unsigned i = 0; i < LIVE; i++) {
            uint64_t second = lane_bits ? in[LIVE + (i + stride) % LIVE] : in[(i + stride) % LIVE];
            uint64_t want = oracle (op, in[i], second);
            checks++;
            if (buf[2 * LIVE + i] != want) {
              op_failures[op]++;
              if (failures < 12)
                printf ("FAIL %s level %u stride %u lane %u: got %016" PRIx64 " want %016" PRIx64
                        "\n",
                        ops[op].name, level, stride, i, buf[2 * LIVE + i], want);
              failures++;
            }
          }
          for (unsigned i = 0; i < 2 * LIVE; i++)
            if (buf[3 * LIVE + i] != in[i]) {
              op_failures[op]++;
              if (failures < 12) printf ("FAIL %s: input %u clobbered\n", ops[op].name, i);
              failures++;
            }
        }
        MIR_gen_finish (ctx);
        MIR_finish (ctx);
      }
  for (unsigned op = 0; op < NOPS; op++)
    if (op_failures[op]) printf ("  %s: %u failures\n", ops[op].name, op_failures[op]);
  printf ("MMX pressure: %u checks, %u failures\n", checks, failures);
  return failures != 0;
}
#endif
