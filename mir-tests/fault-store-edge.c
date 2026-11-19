/* AArch64 fault-store side exit: final PCs, normal execution, and real signal
   redirection into an allocator-visible cold continuation with live spills. */
#if defined(__APPLE__) && !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE 1
#endif
#include "mir.h"
#include "mir-gen.h"
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__aarch64__)
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#include <ucontext.h>

struct site {
  size_t store, exceptional;
  MIR_type_t type;
  MIR_reg_t base, value;
  uint32_t marker;
};
struct observations {
  struct site sites[8];
  unsigned count, marker_count, errors;
};

static void observe_fault (void *data, size_t store, size_t exceptional, MIR_insn_t insn) {
  struct observations *o = data;
  if (o->count == 8) abort ();
  if (insn == NULL || insn->code != MIR_FAULT_STORE
      || insn->ops[0].mode != MIR_OP_LABEL || insn->ops[1].mode != MIR_OP_VAR_MEM
      || insn->ops[2].mode != MIR_OP_VAR) {
    ++o->errors;
    return;
  }
  o->sites[o->count++] = (struct site){store, exceptional, insn->ops[1].u.var_mem.type,
                                      insn->ops[1].u.var_mem.base, insn->ops[2].u.var,
                                      insn->ops[1].u.var_mem.code_marker};
}

static void observe_marker (void *data, uint64_t id, size_t offset, MIR_reg_t base,
                            MIR_insn_t insn) {
  struct observations *o = data;
  if (insn == NULL || insn->code != MIR_FAULT_STORE || insn->ops[1].mode != MIR_OP_VAR_MEM
      || insn->ops[1].u.var_mem.code_marker != id + 1
      || insn->ops[1].u.var_mem.base != base) {
    ++o->errors;
    return;
  }
  unsigned matches = 0;
  for (unsigned n = 0; n < o->count; ++n)
    if (o->sites[n].store == offset && o->sites[n].marker == id + 1) ++matches;
  if (matches != 1) ++o->errors;
  ++o->marker_count;
}

static MIR_op_t reg (MIR_context_t ctx, MIR_reg_t r) { return MIR_new_reg_op (ctx, r); }
static MIR_op_t mem (MIR_context_t ctx, MIR_type_t type, MIR_reg_t base,
                     MIR_disp_t disp, uint32_t marker) {
  MIR_op_t op = MIR_new_mem_op (ctx, type, disp, base, 0, 1);
  op.u.mem.code_marker = marker;
  return op;
}
static void mov (MIR_context_t ctx, MIR_item_t f, MIR_op_t dst, MIR_op_t src) {
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_MOV, dst, src));
}

static MIR_item_t make_integer (MIR_context_t ctx, struct observations *o) {
  MIR_type_t result_type = MIR_T_I64;
  MIR_new_module (ctx, "fault_integer");
  MIR_item_t f = MIR_new_func (ctx, "fault_integer_body", 1, &result_type, 3,
                               MIR_T_P, "dest", MIR_T_P, "source", MIR_T_I64, "value");
  MIR_func_t func = f->u.func;
  MIR_reg_t dest = MIR_reg (ctx, "dest", func), source = MIR_reg (ctx, "source", func);
  MIR_reg_t value = MIR_reg (ctx, "value", func);
  MIR_reg_t live[40];
  for (unsigned n = 0; n < 40; ++n) {
    char name[20];
    snprintf (name, sizeof name, "live%u", n);
    live[n] = MIR_new_func_reg (ctx, func, MIR_T_I64, name);
    mov (ctx, f, reg (ctx, live[n]), mem (ctx, MIR_T_I64, source, n * 8, 0));
  }
  MIR_label_t cold = MIR_new_label (ctx);
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_FAULT_STORE, MIR_new_label_op (ctx, cold),
                                        mem (ctx, MIR_T_I64, dest, 0, 11), reg (ctx, value)));
  MIR_reg_t result = MIR_new_func_reg (ctx, func, MIR_T_I64, "result");
  MIR_reg_t three = MIR_new_func_reg (ctx, func, MIR_T_I64, "three");
  mov (ctx, f, reg (ctx, three), MIR_new_int_op (ctx, 3));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_ADD, reg (ctx, result), reg (ctx, value),
                                        reg (ctx, three)));
  MIR_append_insn (ctx, f, MIR_new_ret_insn (ctx, 1, reg (ctx, result)));
  MIR_append_insn (ctx, f, cold);
  mov (ctx, f, reg (ctx, result), reg (ctx, value));
  for (unsigned n = 0; n < 40; ++n)
    MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_ADD, reg (ctx, result),
                                          reg (ctx, result), reg (ctx, live[n])));
  MIR_append_insn (ctx, f, MIR_new_ret_insn (ctx, 1, reg (ctx, result)));
  MIR_finish_func (ctx);
  MIR_finish_module (ctx);
  func->machine_code_fault_store = observe_fault;
  func->machine_code_fault_store_data = o;
  func->machine_code_marker = observe_marker;
  func->machine_code_marker_data = o;
  return f;
}

static MIR_item_t make_fp (MIR_context_t ctx, struct observations *o) {
  MIR_new_module (ctx, "fault_fp");
  MIR_item_t f = MIR_new_func (ctx, "fault_fp_body", 0, NULL, 4,
                               MIR_T_P, "dest", MIR_T_I64, "integer",
                               MIR_T_F, "single", MIR_T_D, "doub");
  MIR_func_t func = f->u.func;
  MIR_reg_t dest = MIR_reg (ctx, "dest", func);
  MIR_reg_t integer = MIR_reg (ctx, "integer", func);
  MIR_reg_t narrow_value = MIR_new_func_reg (ctx, func, MIR_T_I64, "narrow_value");
  MIR_reg_t single = MIR_reg (ctx, "single", func), doub = MIR_reg (ctx, "doub", func);
  MIR_label_t cold_8 = MIR_new_label (ctx), cold_16 = MIR_new_label (ctx);
  MIR_label_t cold_32 = MIR_new_label (ctx), cold_f = MIR_new_label (ctx);
  MIR_label_t cold_d = MIR_new_label (ctx);
  mov (ctx, f, reg (ctx, narrow_value), MIR_new_int_op (ctx, 0xef));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_FAULT_STORE, MIR_new_label_op (ctx, cold_8),
                                        mem (ctx, MIR_T_U8, dest, 0, 13), reg (ctx, narrow_value)));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_FAULT_STORE, MIR_new_label_op (ctx, cold_16),
                                        mem (ctx, MIR_T_U16, dest, 2, 14), reg (ctx, integer)));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_FAULT_STORE, MIR_new_label_op (ctx, cold_32),
                                        mem (ctx, MIR_T_U32, dest, 4, 15), reg (ctx, integer)));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_FAULT_STORE, MIR_new_label_op (ctx, cold_f),
                                        mem (ctx, MIR_T_F, dest, 16, 12), reg (ctx, single)));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_FAULT_STORE, MIR_new_label_op (ctx, cold_d),
                                        mem (ctx, MIR_T_D, dest, 24, 12), reg (ctx, doub)));
  MIR_append_insn (ctx, f, MIR_new_ret_insn (ctx, 0));
  MIR_append_insn (ctx, f, cold_8);
  MIR_append_insn (ctx, f, MIR_new_ret_insn (ctx, 0));
  MIR_append_insn (ctx, f, cold_16);
  MIR_append_insn (ctx, f, MIR_new_ret_insn (ctx, 0));
  MIR_append_insn (ctx, f, cold_32);
  MIR_append_insn (ctx, f, MIR_new_ret_insn (ctx, 0));
  MIR_append_insn (ctx, f, cold_f);
  MIR_append_insn (ctx, f, MIR_new_ret_insn (ctx, 0));
  MIR_append_insn (ctx, f, cold_d);
  MIR_append_insn (ctx, f, MIR_new_ret_insn (ctx, 0));
  MIR_finish_func (ctx);
  MIR_finish_module (ctx);
  func->machine_code_fault_store = observe_fault;
  func->machine_code_fault_store_data = o;
  func->machine_code_marker = observe_marker;
  func->machine_code_marker_data = o;
  return f;
}

/* Both stores share the frontend cold label, so SSA must form a cold PHI.
   The first store's normal fallthrough is also shared with a bypass jump,
   giving its normal successor a separate PHI. */
static MIR_item_t make_phi (MIR_context_t ctx, struct observations *o) {
  MIR_type_t result_type = MIR_T_I64;
  MIR_new_module (ctx, "fault_phi");
  MIR_item_t f = MIR_new_func (ctx, "fault_phi_body", 1, &result_type, 5,
                               MIR_T_P, "dest", MIR_T_I64, "selector",
                               MIR_T_I64, "left", MIR_T_I64, "right", MIR_T_I64, "base");
  MIR_func_t func = f->u.func;
  MIR_reg_t dest = MIR_reg (ctx, "dest", func);
  MIR_reg_t selector = MIR_reg (ctx, "selector", func);
  MIR_reg_t left = MIR_reg (ctx, "left", func), right = MIR_reg (ctx, "right", func);
  MIR_reg_t base = MIR_reg (ctx, "base", func);
  MIR_reg_t one = MIR_new_func_reg (ctx, func, MIR_T_I64, "one");
  MIR_reg_t two = MIR_new_func_reg (ctx, func, MIR_T_I64, "two");
  MIR_reg_t five = MIR_new_func_reg (ctx, func, MIR_T_I64, "five");
  MIR_reg_t choice = MIR_new_func_reg (ctx, func, MIR_T_I64, "choice");
  MIR_reg_t result = MIR_new_func_reg (ctx, func, MIR_T_I64, "result");
  MIR_label_t path_left = MIR_new_label (ctx), path_right = MIR_new_label (ctx);
  MIR_label_t normal_join = MIR_new_label (ctx), cold = MIR_new_label (ctx);
  mov (ctx, f, reg (ctx, one), MIR_new_int_op (ctx, 1));
  mov (ctx, f, reg (ctx, two), MIR_new_int_op (ctx, 2));
  mov (ctx, f, reg (ctx, five), MIR_new_int_op (ctx, 5));
  mov (ctx, f, reg (ctx, choice), reg (ctx, base));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_BEQ, MIR_new_label_op (ctx, path_left),
                                        reg (ctx, selector), reg (ctx, one)));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_BEQ, MIR_new_label_op (ctx, path_right),
                                        reg (ctx, selector), reg (ctx, two)));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_JMP, MIR_new_label_op (ctx, normal_join)));
  MIR_append_insn (ctx, f, path_left);
  mov (ctx, f, reg (ctx, choice), reg (ctx, left));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_FAULT_STORE, MIR_new_label_op (ctx, cold),
                                        mem (ctx, MIR_T_I64, dest, 0, 21), reg (ctx, left)));
  MIR_append_insn (ctx, f, normal_join);
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_ADD, reg (ctx, result),
                                        reg (ctx, choice), reg (ctx, one)));
  MIR_append_insn (ctx, f, MIR_new_ret_insn (ctx, 1, reg (ctx, result)));
  MIR_append_insn (ctx, f, path_right);
  mov (ctx, f, reg (ctx, choice), reg (ctx, right));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_FAULT_STORE, MIR_new_label_op (ctx, cold),
                                        mem (ctx, MIR_T_I64, dest, 0, 22), reg (ctx, right)));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_ADD, reg (ctx, result),
                                        reg (ctx, choice), reg (ctx, one)));
  MIR_append_insn (ctx, f, MIR_new_ret_insn (ctx, 1, reg (ctx, result)));
  MIR_append_insn (ctx, f, cold);
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_ADD, reg (ctx, result),
                                        reg (ctx, choice), reg (ctx, five)));
  MIR_append_insn (ctx, f, MIR_new_ret_insn (ctx, 1, reg (ctx, result)));
  MIR_finish_func (ctx);
  MIR_finish_module (ctx);
  func->machine_code_fault_store = observe_fault;
  func->machine_code_fault_store_data = o;
  func->machine_code_marker = observe_marker;
  func->machine_code_marker_data = o;
  return f;
}

static uint32_t instruction (MIR_item_t f, size_t offset) {
  uint32_t word = 0;
  memcpy (&word, (uint8_t *) f->u.func->machine_code + offset, sizeof word);
  return word;
}

static int check_sites (MIR_item_t f, struct observations *o, unsigned expected,
                        unsigned level) {
  const char *name = f->u.func->name;
  if (o->errors != 0 || o->count != expected || o->marker_count != expected) {
    fprintf (stderr, "level %u %s: callback errors=%u sites=%u markers=%u expected=%u\n",
             level, name, o->errors, o->count, o->marker_count, expected);
    return 0;
  }
  for (unsigned n = 0; n < o->count; ++n) {
    struct site *s = &o->sites[n];
    if (s->store + 4 > f->u.func->machine_code_len
        || s->exceptional + 4 > f->u.func->machine_code_len || s->exceptional == s->store
        || s->base >= 31 || s->value >= 64 || s->marker == 0
        || ((s->type == MIR_T_F || s->type == MIR_T_D) ? s->value < 32
                                                     : s->value >= 31)) {
      fprintf (stderr, "level %u %s site %u: invalid offsets/registers store=%zu exceptional=%zu base=%u value=%u type=%u\n",
               level, name, n, s->store, s->exceptional, s->base, s->value, s->type);
      return 0;
    }
    uint32_t word = instruction (f, s->store);
    unsigned top = s->type == MIR_T_F ? 0xbdu : s->type == MIR_T_D ? 0xfdu
                   : s->type == MIR_T_U8 ? 0x39u : s->type == MIR_T_U16 ? 0x79u
                   : s->type == MIR_T_U32 ? 0xb9u : 0xf9u;
    if ((word >> 24) != top && (word >> 24) != top - 1) {
      fprintf (stderr, "level %u %s site %u: unexpected store word %08x for type %u\n",
               level, name, n, word, s->type);
      return 0;
    }
    if (((word >> 5) & 31) != s->base || (word & 31) != (s->value & 31)) {
      fprintf (stderr, "level %u %s site %u: allocated registers disagree with word %08x\n",
               level, name, n, word);
      return 0;
    }
  }
  return 1;
}

static volatile sig_atomic_t handled, bad_signal;
static void *protected_page;
static size_t page_size;
static uintptr_t store_pc, exceptional_pc;
static MIR_reg_t source_register;

static void signal_store (int signo, siginfo_t *info, void *opaque) {
  ucontext_t *context = opaque;
  if (source_register >= 31) {
    bad_signal = 1;
    _Exit (2);
  }
#if defined(__APPLE__)
  uintptr_t pc = (uintptr_t) context->uc_mcontext->__ss.__pc;
  uint64_t value = context->uc_mcontext->__ss.__x[source_register];
#else
  uintptr_t pc = (uintptr_t) context->uc_mcontext.pc;
  uint64_t value = context->uc_mcontext.regs[source_register];
#endif
  if (signo != SIGSEGV && signo != SIGBUS) bad_signal = 1;
  if (pc != store_pc || info->si_addr != protected_page
      || mprotect (protected_page, page_size, PROT_READ | PROT_WRITE) != 0) {
    bad_signal = 1;
    _Exit (2);
  }
  *(volatile uint64_t *) protected_page = value;
  ++handled;
#if defined(__APPLE__)
  context->uc_mcontext->__ss.__pc = exceptional_pc;
#else
  context->uc_mcontext.pc = exceptional_pc;
#endif
}
#endif

int main (void) {
#if !defined(__aarch64__)
  puts ("fault store edge: AArch64 only");
  return 0;
#else
  unsigned failures = 0;
  uint64_t source[40], expected_sum = 0;
  for (unsigned n = 0; n < 40; ++n) {
    source[n] = UINT64_C (0x100000000) + 17 * n;
    expected_sum += source[n];
  }
  page_size = (size_t) sysconf (_SC_PAGESIZE);
  for (unsigned level = 0; level <= 2; level += 2) {
    /* The interpreter uses MIR_insn.data for its own bytecode addresses;
       compile a fresh function so its CFG starts with untouched insn data. */
    MIR_context_t reference_ctx = MIR_init ();
    struct observations reference_obs = {0};
    MIR_item_t reference_func = make_integer (reference_ctx, &reference_obs);
    MIR_load_module (reference_ctx, reference_func->module);
    uint64_t ordinary_dest = 0;
    MIR_val_t args[3] = {{.a = &ordinary_dest}, {.a = source}, {.u = 77}};
    MIR_val_t reference = {0};
    MIR_interp_arr (reference_ctx, reference_func, &reference, 3, args);
    if (reference.u != 80 || ordinary_dest != 77) {
      fprintf (stderr, "level %u interpreter: result=%" PRIu64 " store=%" PRIu64 "\n",
               level, reference.u, ordinary_dest);
      ++failures;
    }
    MIR_finish (reference_ctx);

    MIR_context_t ctx = MIR_init ();
    struct observations integer_obs = {0}, fp_obs = {0}, phi_obs = {0};
    MIR_item_t integer = make_integer (ctx, &integer_obs);
    MIR_item_t fp = make_fp (ctx, &fp_obs);
    MIR_item_t phi = make_phi (ctx, &phi_obs);
    MIR_load_module (ctx, integer->module);
    MIR_load_module (ctx, fp->module);
    MIR_load_module (ctx, phi->module);
    MIR_gen_init (ctx);
    MIR_gen_set_optimize_level (ctx, level);
    MIR_link (ctx, MIR_set_gen_interface, NULL);
    uint64_t (*integer_fn) (void *, void *, uint64_t) = MIR_gen (ctx, integer);
    uint8_t fp_dest[32] = {0};
    void (*fp_fn) (void *, uint64_t, float, double) = MIR_gen (ctx, fp);
    uint64_t (*phi_fn) (void *, uint64_t, uint64_t, uint64_t, uint64_t) = MIR_gen (ctx, phi);
    if (!check_sites (integer, &integer_obs, 1, level)
        || !check_sites (fp, &fp_obs, 5, level)
        || !check_sites (phi, &phi_obs, 2, level)) {
      ++failures;
      MIR_gen_finish (ctx);
      MIR_finish (ctx);
      continue;
    }
    ordinary_dest = 0;
    uint64_t ordinary_result = integer_fn (&ordinary_dest, source, 77);
    if (ordinary_result != 80 || ordinary_dest != 77) {
      fprintf (stderr, "level %u native normal path: result=%" PRIu64 " store=%" PRIu64 "\n",
               level, ordinary_result, ordinary_dest);
      ++failures;
    }
    fp_fn (fp_dest, UINT64_C (0x0123456789abcdef), 1.25f, -2.5);
    uint8_t got_8 = fp_dest[0];
    uint16_t got_16 = 0;
    uint32_t got_32 = 0;
    memcpy (&got_16, fp_dest + 2, sizeof got_16);
    memcpy (&got_32, fp_dest + 4, sizeof got_32);
    float got_f = 0;
    double got_d = 0;
    memcpy (&got_f, fp_dest + 16, sizeof got_f);
    memcpy (&got_d, fp_dest + 24, sizeof got_d);
    if (got_8 != 0xef || got_16 != 0xcdef || got_32 != 0x89abcdefu
        || got_f != 1.25f || got_d != -2.5) {
      fprintf (stderr, "level %u native scalar stores: u8=%02x u16=%04x u32=%08x single=%g double=%g\n",
               level, got_8, got_16, got_32, got_f, got_d);
      ++failures;
    }
    uint64_t phi_dest = 0;
    uint64_t phi_bypass = phi_fn (&phi_dest, 0, 101, 202, 303);
    uint64_t phi_left = phi_fn (&phi_dest, 1, 101, 202, 303);
    uint64_t left_stored = phi_dest;
    uint64_t phi_right = phi_fn (&phi_dest, 2, 101, 202, 303);
    if (phi_bypass != 304 || phi_left != 102 || left_stored != 101
        || phi_right != 203 || phi_dest != 202) {
      fprintf (stderr, "level %u normal PHI: bypass=%" PRIu64 " left=%" PRIu64
                       " right=%" PRIu64 " left_store=%" PRIu64 " right_store=%" PRIu64 "\n",
               level, phi_bypass, phi_left, phi_right, left_stored, phi_dest);
      ++failures;
    }

    void *page = mmap (NULL, page_size, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANON, -1, 0);
    if (page == MAP_FAILED) abort ();
    protected_page = page;
    *(uint64_t *) page = 0;
    store_pc = (uintptr_t) integer->u.func->machine_code + integer_obs.sites[0].store;
    exceptional_pc = (uintptr_t) integer->u.func->machine_code
                     + integer_obs.sites[0].exceptional;
    source_register = integer_obs.sites[0].value;
    handled = bad_signal = 0;
    struct sigaction action = {0}, old_segv, old_bus;
    action.sa_sigaction = signal_store;
    action.sa_flags = SA_SIGINFO;
    sigemptyset (&action.sa_mask);
    if (sigaction (SIGSEGV, &action, &old_segv) != 0
        || sigaction (SIGBUS, &action, &old_bus) != 0
        || mprotect (page, page_size, PROT_READ) != 0) abort ();
    uint64_t cold = integer_fn (page, source, 77);
    if (mprotect (page, page_size, PROT_READ | PROT_WRITE) != 0) abort ();
    sigaction (SIGBUS, &old_bus, NULL);
    sigaction (SIGSEGV, &old_segv, NULL);
    if (bad_signal || handled != 1 || *(uint64_t *) page != 77
        || cold != expected_sum + 77) {
      fprintf (stderr, "fault edge level %u: handled=%d bad_signal=%d stored=%016" PRIx64
                       " cold=%016" PRIx64 " expected=%016" PRIx64 "\n",
               level, (int) handled, (int) bad_signal, *(uint64_t *) page, cold,
               expected_sum + 77);
      ++failures;
    }
    for (unsigned selected = 0; selected < 2; ++selected) {
      const struct site *site = NULL;
      uint32_t marker = selected == 0 ? 21 : 22;
      uint64_t selector = selected == 0 ? 1 : 2;
      uint64_t expected_store = selected == 0 ? 101 : 202;
      for (unsigned n = 0; n < phi_obs.count; ++n)
        if (phi_obs.sites[n].marker == marker) site = &phi_obs.sites[n];
      if (site == NULL) {
        fprintf (stderr, "level %u missing PHI fault site marker %u\n", level, marker);
        ++failures;
        continue;
      }
      *(uint64_t *) page = 0;
      store_pc = (uintptr_t) phi->u.func->machine_code + site->store;
      exceptional_pc = (uintptr_t) phi->u.func->machine_code + site->exceptional;
      source_register = site->value;
      handled = bad_signal = 0;
      if (sigaction (SIGSEGV, &action, &old_segv) != 0
          || sigaction (SIGBUS, &action, &old_bus) != 0
          || mprotect (page, page_size, PROT_READ) != 0) abort ();
      uint64_t cold_phi = phi_fn (page, selector, 101, 202, 303);
      if (mprotect (page, page_size, PROT_READ | PROT_WRITE) != 0) abort ();
      sigaction (SIGBUS, &old_bus, NULL);
      sigaction (SIGSEGV, &old_segv, NULL);
      if (bad_signal || handled != 1 || *(uint64_t *) page != expected_store
          || cold_phi != expected_store + 5) {
        fprintf (stderr, "level %u cold PHI selector=%" PRIu64 ": handled=%d bad=%d stored=%" PRIu64
                         " result=%" PRIu64 "\n",
                 level, selector, (int) handled, (int) bad_signal, *(uint64_t *) page, cold_phi);
        ++failures;
      }
    }
    munmap (page, page_size);
    MIR_gen_finish (ctx);
    MIR_finish (ctx);
  }
  printf ("fault store edge: %u failures\n", failures);
  return failures != 0;
#endif
}
