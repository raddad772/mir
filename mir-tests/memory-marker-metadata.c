/* Final-PC metadata for AArch64 scalar memory accesses.  Tagged stores in
   both sides of a branch use the same id to exercise occurrence handling. */
#include "mir.h"
#include "mir-gen.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__aarch64__)
struct site {
  uint64_t id;
  size_t offset;
  MIR_insn_code_t code;
  MIR_type_t type;
  MIR_op_mode_t value_mode;
  MIR_reg_t base, index, value_reg;
  MIR_disp_t disp;
  uint64_t immediate;
  int store;
};
struct observations {
  struct site sites[256];
  unsigned count, positions, errors;
};

static void observe (void *opaque, uint64_t id, size_t offset, MIR_reg_t marker_reg,
                     MIR_insn_t insn) {
  struct observations *o = opaque;
  if (insn == NULL) { ++o->errors; return; }
  if (insn->code == MIR_USE) {
    if (id != 90 || marker_reg != MIR_NON_VAR) ++o->errors;
    ++o->positions;
    return;
  }
  if (o->count == 256) abort ();
  if (insn->code != MIR_MOV && insn->code != MIR_FMOV && insn->code != MIR_DMOV) {
    ++o->errors;
    return;
  }
  int store = insn->ops[0].mode == MIR_OP_VAR_MEM;
  MIR_op_t mem = insn->ops[store ? 0 : 1];
  MIR_op_t value = insn->ops[store ? 1 : 0];
  if (mem.mode != MIR_OP_VAR_MEM || mem.u.var_mem.base != marker_reg
      || mem.u.var_mem.code_marker != id + 1) ++o->errors;
  struct site *s = &o->sites[o->count++];
  *s = (struct site){id, offset, insn->code, mem.u.var_mem.type, value.mode,
                     mem.u.var_mem.base, mem.u.var_mem.index,
                     value.mode == MIR_OP_VAR ? value.u.var : MIR_NON_VAR,
                     mem.u.var_mem.disp,
                     value.mode == MIR_OP_INT || value.mode == MIR_OP_UINT ? value.u.u : 0,
                     store};
}

static MIR_op_t reg (MIR_context_t ctx, MIR_reg_t r) { return MIR_new_reg_op (ctx, r); }

static MIR_op_t marked_mem (MIR_context_t ctx, MIR_type_t type, MIR_reg_t base,
                            MIR_disp_t disp, uint32_t id) {
  MIR_op_t m = MIR_new_mem_op (ctx, type, disp, base, 0, 1);
  m.u.mem.code_marker = id + 1;
  return m;
}

static void append2 (MIR_context_t ctx, MIR_item_t f, MIR_insn_code_t code,
                      MIR_op_t dst, MIR_op_t src) {
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, code, dst, src));
}

static MIR_item_t make_function (MIR_context_t ctx, struct observations *observed) {
  MIR_new_module (ctx, "marker_metadata");
  MIR_item_t f = MIR_new_func (ctx, "body", 0, NULL, 5,
                               MIR_T_P, "packet", MIR_T_I64, "word",
                               MIR_T_F, "single", MIR_T_D, "double",
                               MIR_T_I64, "selector");
  MIR_func_t func = f->u.func;
  MIR_reg_t packet = MIR_reg (ctx, "packet", func);
  MIR_reg_t word = MIR_reg (ctx, "word", func);
  MIR_reg_t single = MIR_reg (ctx, "single", func);
  MIR_reg_t doub = MIR_reg (ctx, "double", func);
  MIR_reg_t selector = MIR_reg (ctx, "selector", func);
  MIR_reg_t live[36];
  MIR_op_t position[] = {MIR_new_uint_op (ctx, MIR_USE_CODE_MARKER),
                         MIR_new_uint_op (ctx, 90)};
  MIR_append_insn (ctx, f, MIR_new_insn_arr (ctx, MIR_USE, 2, position));
  for (unsigned n = 0; n < 36; ++n) {
    char name[24];
    snprintf (name, sizeof name, "live%u", n);
    live[n] = MIR_new_func_reg (ctx, func, MIR_T_I64, name);
    append2 (ctx, f, MIR_MOV, reg (ctx, live[n]),
             MIR_new_mem_op (ctx, MIR_T_I64, 128 + 8 * n, packet, 0, 1));
  }
  append2 (ctx, f, MIR_MOV, marked_mem (ctx, MIR_T_I64, packet, 0, 0), reg (ctx, word));
  append2 (ctx, f, MIR_FMOV, marked_mem (ctx, MIR_T_F, packet, 16, 1), reg (ctx, single));
  append2 (ctx, f, MIR_DMOV, marked_mem (ctx, MIR_T_D, packet, 24, 2), reg (ctx, doub));
  append2 (ctx, f, MIR_MOV, marked_mem (ctx, MIR_T_I64, packet, 32, 3),
           MIR_new_int_op (ctx, 0));
  MIR_label_t alternate = MIR_new_label (ctx), joined = MIR_new_label (ctx);
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_BF,
                                        MIR_new_label_op (ctx, alternate), reg (ctx, selector)));
  append2 (ctx, f, MIR_MOV, marked_mem (ctx, MIR_T_I64, packet, 40, 4), reg (ctx, word));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_JMP, MIR_new_label_op (ctx, joined)));
  MIR_append_insn (ctx, f, alternate);
  append2 (ctx, f, MIR_MOV, marked_mem (ctx, MIR_T_I64, packet, 48, 4), reg (ctx, word));
  MIR_append_insn (ctx, f, joined);
  /* All 36 values remain live here.  Their marked stores exercise metadata
     after the allocator inserts reloads for register pressure. */
  for (unsigned n = 0; n < 36; ++n)
    append2 (ctx, f, MIR_MOV, marked_mem (ctx, MIR_T_I64, packet, 512 + 8 * n, 10 + n),
             reg (ctx, live[n]));
  MIR_reg_t sum = MIR_new_func_reg (ctx, func, MIR_T_I64, "sum");
  append2 (ctx, f, MIR_MOV, reg (ctx, sum), reg (ctx, live[0]));
  for (unsigned n = 1; n < 36; ++n)
    MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_ADD, reg (ctx, sum),
                                          reg (ctx, sum), reg (ctx, live[n])));
  MIR_reg_t loaded = MIR_new_func_reg (ctx, func, MIR_T_I64, "loaded");
  append2 (ctx, f, MIR_MOV, reg (ctx, loaded),
           marked_mem (ctx, MIR_T_I64, packet, 80, 5));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_ADD, reg (ctx, sum),
                                        reg (ctx, sum), reg (ctx, loaded)));
  append2 (ctx, f, MIR_MOV, MIR_new_mem_op (ctx, MIR_T_I64, 56, packet, 0, 1),
           reg (ctx, sum));
  MIR_append_insn (ctx, f, MIR_new_ret_insn (ctx, 0));
  MIR_finish_func (ctx);
  MIR_finish_module (ctx);
  func->machine_code_marker = observe;
  func->machine_code_marker_data = observed;
  return f;
}

static uint32_t read_word (const uint8_t *p) {
  uint32_t result;
  memcpy (&result, p, sizeof result);
  return result;
}

static int expected_access_word (const struct site *s, uint32_t word) {
  if (s->code == MIR_MOV) {
    if (s->store)
      return (word & 0xffc00000u) == 0xf9000000u
             || (word & 0xffe00c00u) == 0xf8200800u;
    return (word & 0xffc00000u) == 0xf9400000u
           || (word & 0xffe00c00u) == 0xf8600800u;
  }
  if (s->code == MIR_FMOV)
    return s->store ? (word & 0xffc00000u) == 0xbd000000u
                        || (word & 0xff600c00u) == 0xbc200800u
                    : (word & 0xffc00000u) == 0xbd400000u
                        || (word & 0xff600c00u) == 0xbc600800u;
  if (s->code == MIR_DMOV)
    return s->store ? (word & 0xffc00000u) == 0xfd000000u
                        || (word & 0xff600c00u) == 0xfc200800u
                    : (word & 0xffc00000u) == 0xfd400000u
                        || (word & 0xff600c00u) == 0xfc600800u;
  return 0;
}

static int check_site (MIR_item_t f, const struct site *s) {
  if (s->offset + 4 > f->u.func->machine_code_len || s->base >= 32) return 0;
  uint32_t word = read_word ((uint8_t *) f->u.func->machine_code + s->offset);
  if (!expected_access_word (s, word) || ((word >> 5) & 31) != s->base) return 0;
  int scaled = (word & 0xffc00000u) == 0xf9000000u
               || (word & 0xffc00000u) == 0xf9400000u
               || (word & 0xffc00000u) == 0xbd000000u
               || (word & 0xffc00000u) == 0xbd400000u
               || (word & 0xffc00000u) == 0xfd000000u
               || (word & 0xffc00000u) == 0xfd400000u;
  if (scaled) {
    unsigned bytes = s->type == MIR_T_F ? 4 : 8;
    if (s->index != MIR_NON_VAR
        || (MIR_disp_t) (((word >> 10) & 0xfff) * bytes) != s->disp) return 0;
  } else {
    unsigned index = s->index == MIR_NON_VAR ? 31 : s->index;
    if (s->disp != 0 || ((word >> 16) & 31) != index) return 0;
  }
  unsigned rt = word & 31;
  if (s->value_mode == MIR_OP_VAR) return rt == (s->value_reg & 31);
  if (s->store && (s->value_mode == MIR_OP_INT || s->value_mode == MIR_OP_UINT)
      && s->immediate == 0) return rt == 31;
  return 0;
}
#endif

int main (void) {
#if !defined(__aarch64__)
  puts ("memory marker metadata: AArch64 only");
  return 0;
#else
  unsigned failures = 0;
  for (unsigned level = 0; level <= 2; level += 2) {
    struct observations observed = {0};
    MIR_context_t ctx = MIR_init ();
    MIR_item_t f = make_function (ctx, &observed);
    MIR_load_module (ctx, f->module);
    MIR_gen_init (ctx);
    MIR_gen_set_optimize_level (ctx, level);
    MIR_link (ctx, MIR_set_gen_interface, NULL);
    MIR_gen (ctx, f);
    unsigned id_count[46] = {0};
    for (unsigned n = 0; n < observed.count; ++n) {
      struct site *s = &observed.sites[n];
      if (s->id >= 46 || !check_site (f, s)) ++failures;
      else ++id_count[s->id];
    }
    if (observed.errors || observed.positions == 0) ++failures;
    for (unsigned id = 0; id < 6; ++id)
      if (id_count[id] < (id == 4 ? 2u : 1u)) ++failures;
    for (unsigned id = 10; id < 46; ++id)
      if (id_count[id] == 0) ++failures;
    for (unsigned i = 0; i < observed.count; ++i)
      for (unsigned j = i + 1; j < observed.count; ++j)
        if (observed.sites[i].offset == observed.sites[j].offset) ++failures;
    MIR_gen_finish (ctx);
    MIR_finish (ctx);
  }
  printf ("memory marker metadata: %u failures\n", failures);
  return failures != 0;
#endif
}
