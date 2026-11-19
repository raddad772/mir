/* MIR_T_V128: every vector operation's generated code (optimize levels 0-3) against the MIR
   interpreter, byte for byte, over random lanes and FP edge values.  Each operation also runs in
   shapes which stress the allocator: its output aliasing an input, two inputs in one register,
   48 more live vectors (spills through the reload temps), the result live across a C call (no
   callee-saved vector register holds 128 bits), a loop feeding the result back (PHIs), and the
   output and every input one register among the 48 (a spilled register named by each operand of
   one instruction: MULSS x,x).
   Usage: v128 [debug-file]. */
#include "mir.h"
#include "mir-gen.h"
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(__aarch64__) && !defined(__x86_64__)
int main (void) {
  puts ("v128: skipped (the vector generator is AArch64 and x86-64 only for now)");
  return 0;
}
#else

/* The packet: input vectors, then the inputs' integer and double words, then the outputs. */
enum { NIN = 64, IN_INT = NIN * 16, IN_DBL = IN_INT + 64, OUT = IN_DBL + 64, OUT_WORDS = 8,
       PACKET = OUT + OUT_WORDS * 16 };
enum { PLAIN, ALIAS_OUT, ALIAS_IN, PRESSURE, ACROSS_CALL, LOOP, ALIAS_SPILLED, SHAPES };
static const char *const shape_names[SHAPES] = {"plain", "alias-out", "alias-in", "pressure",
                                                "across-call", "loop", "alias-spilled"};

/* An operation's operands: k = V128 input count, i = an int input, d = a double input,
   imm = an immediate (its range), out = the result's kind. */
enum kind { KV, KI, KD };
struct op {
  MIR_insn_code_t code;
  const char *name;
  int vin, int_in, dbl_in, imm_max; /* imm_max -1: no immediate; -2: VMOVI32's lane values */
  enum kind out;
};
static const struct op ops[] = {
  {MIR_VMOV, "vmov", 1, 0, 0, -1, KV},          {MIR_VZERO, "vzero", 0, 0, 0, -1, KV},
  {MIR_VDUP32, "vdup32", 0, 1, 0, -1, KV},      {MIR_VAND, "vand", 2, 0, 0, -1, KV},
  {MIR_VOR, "vor", 2, 0, 0, -1, KV},            {MIR_VXOR, "vxor", 2, 0, 0, -1, KV},
  {MIR_VANDN, "vandn", 2, 0, 0, -1, KV},        {MIR_VADD32, "vadd32", 2, 0, 0, -1, KV},
  {MIR_VSUB32, "vsub32", 2, 0, 0, -1, KV},      {MIR_VSHL32I, "vshl32i", 1, 0, 0, 31, KV},
  {MIR_VUSHR32I, "vushr32i", 1, 0, 0, 31, KV},  {MIR_VCMEQ32, "vcmeq32", 2, 0, 0, -1, KV},
  {MIR_VCMHI32, "vcmhi32", 2, 0, 0, -1, KV},    {MIR_VUMINV32, "vuminv32", 1, 0, 0, -1, KI},
  {MIR_VBSL, "vbsl", 3, 0, 0, -1, KV},          {MIR_VFADD32, "vfadd32", 2, 0, 0, -1, KV},
  {MIR_VFSUB32, "vfsub32", 2, 0, 0, -1, KV},    {MIR_VFMUL32, "vfmul32", 2, 0, 0, -1, KV},
  {MIR_VFDIV32, "vfdiv32", 2, 0, 0, -1, KV},    {MIR_VFSQRT32, "vfsqrt32", 1, 0, 0, -1, KV},
  {MIR_VFADD32S, "vfadd32s", 2, 0, 0, -1, KV},  {MIR_VFSUB32S, "vfsub32s", 2, 0, 0, -1, KV},
  {MIR_VFMUL32S, "vfmul32s", 2, 0, 0, -1, KV},  {MIR_VFDIV32S, "vfdiv32s", 2, 0, 0, -1, KV},
  {MIR_VFSQRT32S, "vfsqrt32s", 2, 0, 0, -1, KV}, {MIR_VFCMEQ32, "vfcmeq32", 2, 0, 0, -1, KV},
  {MIR_VFCMGT32, "vfcmgt32", 2, 0, 0, -1, KV},  {MIR_VFCMGE32, "vfcmge32", 2, 0, 0, -1, KV},
  {MIR_VSCVTF32, "vscvtf32", 1, 0, 0, -1, KV},  {MIR_VFRINTX32, "vfrintx32", 1, 0, 0, -1, KV},
  {MIR_VFRINTZ32, "vfrintz32", 1, 0, 0, -1, KV}, {MIR_VFCVTZS32, "vfcvtzs32", 1, 0, 0, -1, KV},
  {MIR_VZIP1_32, "vzip1_32", 2, 0, 0, -1, KV},  {MIR_VZIP2_32, "vzip2_32", 2, 0, 0, -1, KV},
  {MIR_VSHUF32, "vshuf32", 2, 0, 0, 255, KV},   {MIR_VINSLO64, "vinslo64", 1, 1, 0, -1, KV},
  {MIR_VINSHI64, "vinshi64", 1, 1, 0, -1, KV},  {MIR_VEXTLO64, "vextlo64", 1, 0, 0, -1, KI},
  {MIR_VEXTHI64, "vexthi64", 1, 0, 0, -1, KI},  {MIR_VINSLOD, "vinslod", 1, 0, 1, -1, KV},
  {MIR_VEXTLOD, "vextlod", 1, 0, 0, -1, KD},    {MIR_VINS32, "vins32", 1, 1, 0, 3, KV},
  {MIR_VEXT32, "vext32", 1, 0, 0, 3, KI},       {MIR_VSIGNMASK32, "vsignmask32", 1, 0, 0, -1, KI},
  {MIR_FPCTL, "fpctl", 0, 0, 0, -1, KI},
  {MIR_VSSHR32I, "vsshr32i", 1, 0, 0, 31, KV},  {MIR_VCMGT32, "vcmgt32", 2, 0, 0, -1, KV},
  {MIR_VSMULL32LO, "vsmull32lo", 2, 0, 0, -1, KV}, {MIR_VSMULL32HI, "vsmull32hi", 2, 0, 0, -1, KV},
  {MIR_VADD64, "vadd64", 2, 0, 0, -1, KV},      {MIR_VSUB64, "vsub64", 2, 0, 0, -1, KV},
  {MIR_VCMGT64, "vcmgt64", 2, 0, 0, -1, KV},    {MIR_VSHL64I, "vshl64i", 1, 0, 0, 63, KV},
  {MIR_VUSHR64I, "vushr64i", 1, 0, 0, 63, KV},  {MIR_VSSHR64I, "vsshr64i", 1, 0, 0, 63, KV},
#if defined(__aarch64__) /* (x86-64 hosts run the x86 guests' own recompiler, not MIR) */
  {MIR_VINSV32, "vinsv32", 2, 0, 0, 15, KV},    {MIR_VFROMI32, "vfromi32", 0, 1, 0, -1, KV},
  {MIR_VFROMI64, "vfromi64", 0, 1, 0, -1, KV},  {MIR_VMOVI32, "vmovi32", 0, 0, 0, -2, KV},
#endif
};
enum { NOPS = sizeof (ops) / sizeof (ops[0]) };

static uint64_t rng_state = UINT64_C (0x9e3779b97f4a7c15);
static uint64_t rnd (void) {
  rng_state ^= rng_state << 13;
  rng_state ^= rng_state >> 7;
  rng_state ^= rng_state << 17;
  return rng_state;
}
/* A lane: mostly finite normals, sometimes an edge (zeros, ones, infinities, NaNs, denormals,
   integer-range bounds), sometimes raw bits. */
static uint32_t lane (void) {
  static const uint32_t edges[]
    = {0,          0x80000000, 0x3f800000, 0xbf800000, 0x7f800000, 0xff800000, 0x7fc00000,
       0x7fa00001, 0x00000001, 0x807fffff, 0x4f000000, 0xcf000000, 0x4effffff, 0x7f7fffff,
       0x0000ffff, 0xffffffff, 0x7fffffff, 0x12345678};
  uint32_t v = (uint32_t) rnd ();
  switch (rnd () % 8) {
  case 0: return edges[rnd () % (sizeof (edges) / sizeof (edges[0]))];
  case 1: return v;
  default: return (v & 0x807fffff) | ((uint32_t) (100 + (v >> 23) % 56) << 23);
  }
}

static void touch (int64_t x) { /* a C call which clobbers every caller-saved vector register */
  volatile float sink = (float) x;
#if defined(__aarch64__)
  __asm__ volatile ("movi v0.2d, #0\n movi v1.2d, #0\n movi v7.2d, #0\n movi v16.2d, #0\n"
                    "movi v17.2d, #0\n movi v18.2d, #0\n movi v19.2d, #0\n movi v31.2d, #0"
                    ::: "v0", "v1", "v7", "v16", "v17", "v18", "v19", "v31", "memory");
#elif defined(_WIN32) /* Win64 preserves xmm6-xmm15 */
  __asm__ volatile ("pcmpeqd %%xmm0, %%xmm0\n pcmpeqd %%xmm1, %%xmm1\n pcmpeqd %%xmm2, %%xmm2\n"
                    "pcmpeqd %%xmm3, %%xmm3\n pcmpeqd %%xmm4, %%xmm4\n pcmpeqd %%xmm5, %%xmm5"
                    ::: "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "memory");
#else
  __asm__ volatile ("pcmpeqd %%xmm0, %%xmm0\n pcmpeqd %%xmm1, %%xmm1\n pcmpeqd %%xmm3, %%xmm3\n"
                    "pcmpeqd %%xmm7, %%xmm7\n pcmpeqd %%xmm8, %%xmm8\n pcmpeqd %%xmm9, %%xmm9\n"
                    "pcmpeqd %%xmm10, %%xmm10\n pcmpeqd %%xmm15, %%xmm15"
                    ::: "xmm0", "xmm1", "xmm3", "xmm7", "xmm8", "xmm9", "xmm10", "xmm15", "memory");
#endif
  (void) sink;
}

struct builder {
  MIR_context_t ctx;
  MIR_item_t f;
  unsigned next;
};
static MIR_reg_t new_reg (struct builder *b, MIR_type_t type) {
  char name[32];
  snprintf (name, sizeof name, "t%u", b->next++);
  return MIR_new_func_reg (b->ctx, b->f->u.func, type, name);
}
static MIR_op_t R (struct builder *b, MIR_reg_t r) { return MIR_new_reg_op (b->ctx, r); }
static void emit (struct builder *b, MIR_insn_t insn) { MIR_append_insn (b->ctx, b->f, insn); }
static MIR_op_t vmem (struct builder *b, MIR_reg_t base, int offset) {
  return MIR_new_mem_op (b->ctx, MIR_T_V128, offset, base, 0, 1);
}

/* The function op_i_shape: loads its inputs from the packet, computes the operation (shaped),
   stores the result (and the pressure shape's checksum) into the packet's outputs. */
static MIR_item_t make (MIR_context_t ctx, unsigned op_index, int imm, unsigned shape,
                        MIR_item_t *proto_out, MIR_item_t *import_out) {
  const struct op *o = &ops[op_index];
  char name[64];
  snprintf (name, sizeof name, "%s_%d_%s", o->name, imm, shape_names[shape]);
  MIR_new_module (ctx, name);
  MIR_item_t proto = MIR_new_proto (ctx, "touch_p", 0, NULL, 1, MIR_T_I64, "x");
  MIR_item_t import = MIR_new_import (ctx, "touch");
  struct builder b = {ctx, MIR_new_func (ctx, name, 0, NULL, 1, MIR_T_P, "packet"), 0};
  MIR_reg_t packet = MIR_reg (ctx, "packet", b.f->u.func);
  MIR_reg_t in[3], ival = 0, dval = 0, out, extra[48], count = 0;
  MIR_label_t loop = NULL;
  for (int k = 0; k < o->vin; k++) {
    in[k] = new_reg (&b, MIR_T_V128);
    emit (&b, MIR_new_insn (ctx, MIR_VMOV, R (&b, in[k]), vmem (&b, packet, 16 * k)));
  }
  if ((shape == ALIAS_IN || shape == ALIAS_SPILLED) && o->vin >= 2) in[1] = in[0];
  if (shape == ALIAS_SPILLED && o->vin >= 3) in[2] = in[0];
  if (o->int_in) {
    ival = new_reg (&b, MIR_T_I64);
    emit (&b, MIR_new_insn (ctx, MIR_MOV, R (&b, ival),
                            MIR_new_mem_op (ctx, MIR_T_I64, IN_INT, packet, 0, 1)));
  }
  if (o->dbl_in) {
    dval = new_reg (&b, MIR_T_D);
    emit (&b, MIR_new_insn (ctx, MIR_DMOV, R (&b, dval),
                            MIR_new_mem_op (ctx, MIR_T_D, IN_DBL, packet, 0, 1)));
  }
  if (shape == PRESSURE || shape == ALIAS_SPILLED)
    for (int k = 0; k < 48; k++) {
      extra[k] = new_reg (&b, MIR_T_V128);
      emit (&b, MIR_new_insn (ctx, MIR_VMOV, R (&b, extra[k]), vmem (&b, packet, 16 * (8 + k))));
    }
  if (shape == LOOP) {
    count = new_reg (&b, MIR_T_I64);
    emit (&b, MIR_new_insn (ctx, MIR_MOV, R (&b, count), MIR_new_int_op (ctx, 3)));
    loop = MIR_new_label (ctx);
    emit (&b, loop);
  }
  if (shape == ALIAS_SPILLED) { /* the extras used again and again, the shared input idle: it spills */
    MIR_reg_t mix = new_reg (&b, MIR_T_V128);
    emit (&b, MIR_new_insn (ctx, MIR_VZERO, R (&b, mix)));
    for (int round = 0; round < 4; round++)
      for (int k = 0; k < 48; k++)
        emit (&b, MIR_new_insn (ctx, MIR_VXOR, R (&b, mix), R (&b, mix), R (&b, extra[k])));
    emit (&b, MIR_new_insn (ctx, MIR_VMOV, vmem (&b, packet, OUT + 16), R (&b, mix)));
  }
  MIR_type_t out_type = o->out == KV ? MIR_T_V128 : o->out == KI ? MIR_T_I64 : MIR_T_D;
  out = (shape == ALIAS_OUT || shape == ALIAS_SPILLED) && o->vin >= 1 && o->out == KV
          ? in[0] : new_reg (&b, out_type);
  MIR_op_t args[6];
  int n = 0;
  args[n++] = R (&b, out);
  for (int k = 0; k < o->vin; k++) args[n++] = R (&b, in[k]);
  if (o->int_in) args[n++] = R (&b, ival);
  if (o->dbl_in) args[n++] = R (&b, dval);
  if (o->imm_max >= 0 || o->imm_max == -2) args[n++] = MIR_new_int_op (ctx, imm);
  emit (&b, MIR_new_insn_arr (ctx, o->code, n, args));
  if (shape == LOOP) { /* the result feeds the next iteration's first input */
    if (o->out == KV && o->vin >= 1 && out != in[0])
      emit (&b, MIR_new_insn (ctx, MIR_VMOV, R (&b, in[0]), R (&b, out)));
    emit (&b, MIR_new_insn (ctx, MIR_SUB, R (&b, count), R (&b, count), MIR_new_int_op (ctx, 1)));
    emit (&b, MIR_new_insn (ctx, MIR_BNE, MIR_new_label_op (ctx, loop), R (&b, count),
                            MIR_new_int_op (ctx, 0)));
  }
  if (shape == ACROSS_CALL)
    emit (&b, MIR_new_call_insn (ctx, 3, MIR_new_ref_op (ctx, proto), MIR_new_ref_op (ctx, import),
                                 MIR_new_int_op (ctx, 7)));
  if (o->out == KV)
    emit (&b, MIR_new_insn (ctx, MIR_VMOV, vmem (&b, packet, OUT), R (&b, out)));
  else if (o->out == KI)
    emit (&b, MIR_new_insn (ctx, MIR_MOV, MIR_new_mem_op (ctx, MIR_T_I64, OUT, packet, 0, 1),
                            R (&b, out)));
  else
    emit (&b, MIR_new_insn (ctx, MIR_DMOV, MIR_new_mem_op (ctx, MIR_T_D, OUT, packet, 0, 1),
                            R (&b, out)));
  if (shape == PRESSURE || shape == ALIAS_SPILLED) { /* every extra stays live to here: a checksum */
    MIR_reg_t sum = new_reg (&b, MIR_T_V128);
    emit (&b, MIR_new_insn (ctx, MIR_VMOV, R (&b, sum), R (&b, extra[0])));
    for (int k = 1; k < 48; k++)
      emit (&b, MIR_new_insn (ctx, MIR_VXOR, R (&b, sum), R (&b, sum), R (&b, extra[k])));
    emit (&b, MIR_new_insn (ctx, MIR_VMOV, vmem (&b, packet, OUT + 16), R (&b, sum)));
  }
  MIR_finish_func (ctx);
  MIR_finish_module (ctx);
  *proto_out = proto;
  *import_out = import;
  return b.f;
}

static int run_one (unsigned op_index, int imm, unsigned shape, FILE *debug, unsigned rounds) {
  int failures = 0;
  MIR_item_t gfunc[4], ifunc, proto, import;
  MIR_context_t gctx[4], ictx = MIR_init ();
  ifunc = make (ictx, op_index, imm, shape, &proto, &import);
  MIR_load_module (ictx, ifunc->module);
  MIR_load_external (ictx, "touch", (void *) touch);
  MIR_link (ictx, MIR_set_interp_interface, NULL);
  for (unsigned level = 0; level < 4; level++) {
    gctx[level] = MIR_init ();
    gfunc[level] = make (gctx[level], op_index, imm, shape, &proto, &import);
    MIR_load_module (gctx[level], gfunc[level]->module);
    MIR_load_external (gctx[level], "touch", (void *) touch);
    MIR_gen_init (gctx[level]);
    MIR_gen_set_optimize_level (gctx[level], level);
    if (debug != NULL) {
      MIR_gen_set_debug_file (gctx[level], debug);
      MIR_gen_set_debug_level (gctx[level], 2);
    }
    MIR_link (gctx[level], MIR_set_gen_interface, NULL);
  }
  static uint8_t packet[PACKET], reference[PACKET], result[PACKET];
  for (unsigned round = 0; round < rounds && failures < 4; round++) {
    for (int k = 0; k < PACKET / 4; k++) {
      uint32_t v = lane ();
      memcpy (packet + 4 * k, &v, 4);
    }
    /* The outputs start as different poison in the two runs, so an output either side failed to
       write shows up as a mismatch too. */
    memcpy (reference, packet, PACKET);
    memset (reference + OUT, 0x5a, 32);
    ((void (*) (void *)) ifunc->addr) (reference);
    for (unsigned level = 0; level < 4; level++) {
      memcpy (result, packet, PACKET);
      memset (result + OUT, 0xa5, 32);
      ((void (*) (void *)) gfunc[level]->addr) (result);
      if (memcmp (result + OUT, reference + OUT, ops[op_index].out == KV ? 16 : 8) != 0
          || (shape == PRESSURE && memcmp (result + OUT + 16, reference + OUT + 16, 16) != 0)) {
        failures++;
        printf ("FAIL %s imm=%d %s level=%u round=%u\n", ops[op_index].name, imm,
                shape_names[shape], level, round);
        for (int w = 0; w < 8; w++) {
          uint32_t g, i;
          memcpy (&g, result + OUT + 4 * w, 4);
          memcpy (&i, reference + OUT + 4 * w, 4);
          printf ("  word %d: generated %08" PRIx32 " interpreter %08" PRIx32 "%s\n", w, g, i,
                  g != i ? " <-" : "");
        }
        for (int k = 0; k < 3; k++) {
          uint32_t v[4];
          memcpy (v, packet + 16 * k, 16);
          printf ("  in%d: %08" PRIx32 " %08" PRIx32 " %08" PRIx32 " %08" PRIx32 "\n", k, v[0],
                  v[1], v[2], v[3]);
        }
      }
    }
  }
  for (unsigned level = 0; level < 4; level++) {
    MIR_gen_finish (gctx[level]);
    MIR_finish (gctx[level]);
  }
  MIR_finish (ictx);
  return failures;
}

int main (int argc, char **argv) {
  FILE *debug = argc > 1 ? fopen (argv[1], "w") : NULL;
  int failures = 0, runs = 0;
  for (unsigned op_index = 0; op_index < NOPS; op_index++) {
    const struct op *o = &ops[op_index];
    int imms[16], nimm = 0;
    if (o->imm_max == -2) { /* each MOVI and MVNI form: lsl 0, 8, 16, 24 and msl 8, 16 */
      static const uint32_t values[]
        = {0x00000000, 0x000000a5, 0x00001200, 0x00340000, 0x01000000, 0xfe000000, 0x000012ff,
           0x0034ffff, 0xffffff5a, 0xffffedff, 0xffcbffff, 0xfeffffff, 0xffffed00, 0xffcb0000};
      for (size_t k = 0; k < sizeof (values) / sizeof (values[0]); k++) imms[nimm++] = (int) values[k];
    } else if (o->imm_max < 0) imms[nimm++] = 0;
    else if (o->imm_max == 3 || o->imm_max == 15) for (int k = 0; k <= o->imm_max; k++) imms[nimm++] = k;
    else if (o->imm_max == 31) {
      static const int counts[] = {1, 7, 16, 24, 31};
      /* The signed shift also takes a count of 0 (the older 32-bit shifts are never given one). */
      if (o->code == MIR_VSSHR32I) imms[nimm++] = 0;
      for (int k = 0; k < 5; k++) imms[nimm++] = counts[k];
    } else if (o->imm_max == 63) {
      static const int counts[] = {0, 1, 7, 24, 32, 48, 63};
      for (int k = 0; k < 7; k++) imms[nimm++] = counts[k];
    } else {
      static const int sels[] = {0x00, 0xe4, 0x1b, 0x44, 0xee, 0x93, 0xff, 0x4e, 0x88};
      for (int k = 0; k < 9; k++) imms[nimm++] = sels[k];
    }
    for (int k = 0; k < nimm; k++)
      for (unsigned shape = 0; shape < SHAPES; shape++) {
        if (shape == ALIAS_OUT && (o->vin == 0 || o->out != KV)) continue;
        if (shape == ALIAS_IN && o->vin < 2) continue;
        if (shape == LOOP && (o->out != KV || o->vin == 0)) continue;
        failures += run_one (op_index, imms[k], shape, debug, 64);
        runs++;
      }
  }
  printf ("v128: %d runs, %d failures\n", runs, failures);
  if (debug != NULL) fclose (debug);
  return failures != 0;
}
#endif
