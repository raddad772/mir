/* Directed AArch64 stencil contract test.  The ordinary interpreter checks the
   initial instance; copied code checks independent parameter instances. */
#include "mir.h"
#include "mir-gen.h"
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct capture {
  size_t code_len, executable_len, count;
  MIR_stencil_patch_t patches[8];
};

static void capture_stencil (void *data, size_t code_len, size_t executable_len,
                             const MIR_stencil_patch_t *patches, size_t count) {
  struct capture *c = data;
  if (count > 8) abort ();
  c->code_len = code_len;
  c->executable_len = executable_len;
  c->count = count;
  memcpy (c->patches, patches, count * sizeof (*patches));
}

static MIR_item_t make_reference (MIR_context_t ctx, uint64_t initial_bits) {
  MIR_type_t result_type = MIR_T_I64;
  MIR_item_t f = MIR_new_func (ctx, "reference", 1, &result_type, 0);
  MIR_reg_t value = MIR_new_func_reg (ctx, f->u.func, MIR_T_I64, "value");
  MIR_op_t r = MIR_new_reg_op (ctx, value);
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_STENCIL_CONST, r,
                                        MIR_new_uint_op (ctx, 7),
                                        MIR_new_uint_op (ctx, initial_bits)));
  MIR_append_insn (ctx, f, MIR_new_ret_insn (ctx, 1, r));
  MIR_finish_func (ctx);
  return f;
}

#if defined(__aarch64__)
static MIR_item_t make_ordinary (MIR_context_t ctx) {
  MIR_type_t result_type = MIR_T_I64;
  MIR_item_t f = MIR_new_func (ctx, "ordinary", 1, &result_type, 0);
  MIR_reg_t value = MIR_new_func_reg (ctx, f->u.func, MIR_T_I64, "value");
  MIR_op_t r = MIR_new_reg_op (ctx, value);
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_MOV, r,
                                        MIR_new_uint_op (ctx, UINT64_C (0xfedcba9876543210))));
  MIR_append_insn (ctx, f, MIR_new_ret_insn (ctx, 1, r));
  MIR_finish_func (ctx);
  return f;
}

__attribute__((naked, noinline)) static uint64_t invoke_stencil (void *entry) {
  __asm__ volatile (
    "sub sp,sp,#160\n"
    "stp x19,x20,[sp,#0]\nstp x21,x22,[sp,#16]\nstp x23,x24,[sp,#32]\n"
    "stp x25,x26,[sp,#48]\nstp x27,x28,[sp,#64]\n"
    "stp d8,d9,[sp,#80]\nstp d10,d11,[sp,#96]\nstp d12,d13,[sp,#112]\nstp d14,d15,[sp,#128]\n"
    "stp x29,x30,[sp,#144]\n"
    "mov x16,x0\nadr x20,1f\nbr x16\n"
    "1: ldp x19,x20,[sp,#0]\nldp x21,x22,[sp,#16]\nldp x23,x24,[sp,#32]\n"
    "ldp x25,x26,[sp,#48]\nldp x27,x28,[sp,#64]\n"
    "ldp d8,d9,[sp,#80]\nldp d10,d11,[sp,#96]\nldp d12,d13,[sp,#112]\nldp d14,d15,[sp,#128]\n"
    "ldp x29,x30,[sp,#144]\nadd sp,sp,#160\nret");
}

static uint32_t word_at (const uint8_t *p) {
  return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16)
         | ((uint32_t) p[3] << 24);
}

static void put_word (uint8_t *p, uint32_t value) {
  for (unsigned n = 0; n < 4; ++n) p[n] = (uint8_t) (value >> (8 * n));
}

static int patch_constant (uint8_t *copy, size_t len, const MIR_stencil_patch_t *site,
                           uint64_t bits) {
  if (site->offset + 16 > len || site->reg >= 31) return 0;
  for (unsigned half = 0; half < 4; ++half) {
    uint8_t *p = copy + site->offset + 4 * half;
    uint32_t original = word_at (p);
    uint32_t expected = (half == 0 ? 0xd2800000u : 0xf2800000u)
                        | (half << 21) | site->reg;
    if ((original & ~0x1fffe0u) != expected) return 0;
    put_word (p, expected | (uint32_t) (((bits >> (16 * half)) & 0xffffu) << 5));
  }
  return 1;
}

static MIR_item_t make_stencil (MIR_context_t ctx, struct capture *capture) {
  MIR_item_t f = MIR_new_func (ctx, "body", 0, NULL, 0);
  MIR_func_t func = f->u.func;
  MIR_reg_t output = MIR_new_global_func_reg (ctx, func, MIR_T_I64, "output", "r0");
  MIR_reg_t leave = MIR_new_global_func_reg (ctx, func, MIR_T_I64, "leave", "r20");
  MIR_reg_t a = MIR_new_func_reg (ctx, func, MIR_T_I64, "a");
  MIR_reg_t b = MIR_new_func_reg (ctx, func, MIR_T_I64, "b");
  MIR_reg_t sum = MIR_new_func_reg (ctx, func, MIR_T_I64, "sum");
  MIR_op_t ra = MIR_new_reg_op (ctx, a), rb = MIR_new_reg_op (ctx, b);
  const uint64_t initial = UINT64_C (0x0123456789abcdef);
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_STENCIL_CONST, ra,
                                        MIR_new_uint_op (ctx, 7), MIR_new_uint_op (ctx, initial)));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_STENCIL_CONST, rb,
                                        MIR_new_uint_op (ctx, 7), MIR_new_uint_op (ctx, initial)));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_ADD, MIR_new_reg_op (ctx, sum), ra, rb));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_ADD, MIR_new_reg_op (ctx, output),
                                        MIR_new_reg_op (ctx, sum), MIR_new_int_op (ctx, 1)));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_JRET, MIR_new_reg_op (ctx, leave)));
  MIR_finish_func (ctx);
  func->aarch64_preserve_none_p = 1;
  func->machine_code_stencil = capture_stencil;
  func->machine_code_stencil_data = capture;
  return f;
}
#endif

int main (void) {
  int failures = 0;
  MIR_context_t interp = MIR_init ();
  MIR_module_t ref_module = MIR_new_module (interp, "initial_value");
  MIR_item_t reference = make_reference (interp, UINT64_C (0x8000000000000000));
  MIR_val_t result = {0};
  MIR_finish_module (interp);
  MIR_load_module (interp, ref_module);
  MIR_interp (interp, reference, &result, 0);
  if (result.u != UINT64_C (0x8000000000000000)) {
    fprintf (stderr, "stencil interpreter initial bits: got=%016" PRIx64 "\n", result.u);
    ++failures;
  }
  MIR_finish (interp);
#if defined(__aarch64__)
  for (unsigned level = 0; level <= 2; level += 2) {
    struct capture capture = {0};
    MIR_context_t ctx = MIR_init ();
    MIR_module_t module = MIR_new_module (ctx, "stencil");
    MIR_item_t body = make_stencil (ctx, &capture);
    MIR_item_t ordinary = make_ordinary (ctx);
    MIR_finish_module (ctx);
    MIR_load_module (ctx, module);
    MIR_gen_init (ctx);
    MIR_gen_set_optimize_level (ctx, level);
    MIR_link (ctx, MIR_set_gen_interface, NULL);
    MIR_gen (ctx, body);
    uint64_t (*ordinary_fn) (void) = MIR_gen (ctx, ordinary);
    if (ordinary_fn () != UINT64_C (0xfedcba9876543210)) {
      fprintf (stderr, "level=%u ordinary MIR result differs\n", level);
      ++failures;
    }
    uint8_t *original = body->u.func->machine_code;
    size_t nconst = 0, njret = 0;
    for (size_t n = 0; n < capture.count; ++n) {
      const MIR_stencil_patch_t *p = &capture.patches[n];
      if (p->kind == MIR_STENCIL_PATCH_CONST64) {
        nconst++;
        if (p->parameter_id != 7 || p->initial_bits != UINT64_C (0x0123456789abcdef)
            || p->offset + 16 > capture.executable_len) {
          fprintf (stderr, "level=%u invalid CONST64 record %zu\n", level, n);
          ++failures;
        }
      } else if (p->kind == MIR_STENCIL_PATCH_JRET) {
        njret++;
        if (p->offset + 4 != capture.executable_len || p->reg >= 31
            || word_at (original + p->offset) != (0xd61f0000u | (p->reg << 5))) {
          fprintf (stderr, "level=%u invalid JRET record %zu offset=%zu executable=%zu reg=%u word=%08x\n",
                   level, n, p->offset, capture.executable_len, p->reg,
                   word_at (original + p->offset));
          ++failures;
        }
      } else {
        fprintf (stderr, "level=%u unexpected patch kind %u\n", level, p->kind);
        ++failures;
      }
    }
    if (nconst != 2 || njret != 1 || capture.code_len != body->u.func->machine_code_len
        || capture.executable_len > capture.code_len) {
      fprintf (stderr, "level=%u invalid patch totals const=%zu jret=%zu count=%zu len=%zu executable=%zu\n",
               level, nconst, njret, capture.count, capture.code_len, capture.executable_len);
      ++failures;
    }
    const uint64_t values[] = {0, UINT64_MAX, UINT64_C (0x8000000000000000),
                               UINT64_C (0x0123456789abcdef)};
    void *copies[4];
    for (unsigned instance = 0; instance < 4; ++instance) {
      uint8_t *bytes = malloc (capture.code_len);
      if (bytes == NULL) abort ();
      memcpy (bytes, original, capture.code_len);
      for (size_t n = 0; n < capture.count; ++n)
        if (capture.patches[n].kind == MIR_STENCIL_PATCH_CONST64
            && !patch_constant (bytes, capture.executable_len, &capture.patches[n],
                                values[instance])) {
          fprintf (stderr, "level=%u instance=%u invalid constant site %zu\n", level, instance, n);
          ++failures;
        }
      copies[instance] = _MIR_publish_code (ctx, bytes, capture.code_len);
      free (bytes);
    }
    if (copies[0] == copies[1]) {
      fprintf (stderr, "level=%u separately published copies alias\n", level);
      ++failures;
    }
    for (unsigned instance = 0; instance < 4; ++instance) {
      uint64_t got = invoke_stencil (copies[instance]);
      uint64_t want = values[instance] * 2 + 1;
      if (got != want) {
        fprintf (stderr, "level=%u instance=%u got=%016" PRIx64 " want=%016" PRIx64 "\n",
                 level, instance, got, want);
        ++failures;
      }
    }
    /* The records are body-relative: a patch in one published copy must not
       alter the same-offset instruction at a distinct allocation address. */
    if (capture.count && (uint8_t *) copies[0] + capture.patches[0].offset
                             == (uint8_t *) copies[1] + capture.patches[0].offset) {
      fprintf (stderr, "level=%u identical relocation addresses in distinct copies\n", level);
      ++failures;
    }
    MIR_gen_finish (ctx);
    MIR_finish (ctx);
  }
#else
  puts ("stencil native checks: AArch64 only");
#endif
  printf ("stencil const: %d failures\n", failures);
  return failures != 0;
}
