/* A PowerPC trace's shape on AArch64, for the Xbox 360 JIT's MIR tier (emusyne's
   X360_PPC_MIR_TIER.md): the byte swaps a big-endian guest's accesses need, against the
   interpreter and generated code; then a preserve-none JRET function on pinned registers (x20 the
   CPU, x21 the guest window, x22 the run state), its one guard a fault store whose landing leaves,
   and a load whose fault site carries a recipe (where a dirty guest register lives there). x30,
   the loop's return, is one MIR cannot tie (it is fixed), and needs not: a body without calls never
   touches it, and its exits to the loop JRET to a shared `ret` stub. Each path is run for real:
   ordinary, with the guard page armed, and with the window page unmapped, the fault left through
   the recipe to that stub. */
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

static MIR_op_t reg (MIR_context_t ctx, MIR_reg_t r) { return MIR_new_reg_op (ctx, r); }
static void ins2 (MIR_context_t ctx, MIR_item_t f, MIR_insn_code_t code, MIR_op_t a, MIR_op_t b) {
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, code, a, b));
}
static void ins3 (MIR_context_t ctx, MIR_item_t f, MIR_insn_code_t code, MIR_op_t a, MIR_op_t b,
                  MIR_op_t c) {
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, code, a, b, c));
}

static const MIR_insn_code_t swaps[3] = {MIR_BSWAP16, MIR_BSWAP32, MIR_BSWAP64};
static uint64_t swapped (int k, uint64_t x) {
  return k == 0 ? __builtin_bswap16 ((uint16_t) x)
         : k == 1 ? __builtin_bswap32 ((uint32_t) x)
                  : __builtin_bswap64 (x);
}

static MIR_item_t make_swap (MIR_context_t ctx, int k) {
  char name[32];
  MIR_type_t rt = MIR_T_I64;
  snprintf (name, sizeof name, "swap_mod%d", k);
  MIR_new_module (ctx, name);
  snprintf (name, sizeof name, "swap%d", k);
  MIR_item_t f = MIR_new_func (ctx, name, 1, &rt, 1, MIR_T_I64, "x");
  MIR_reg_t x = MIR_reg (ctx, "x", f->u.func);
  MIR_reg_t r = MIR_new_func_reg (ctx, f->u.func, MIR_T_I64, "r");
  ins2 (ctx, f, swaps[k], reg (ctx, r), reg (ctx, x));
  MIR_append_insn (ctx, f, MIR_new_ret_insn (ctx, 1, reg (ctx, r)));
  MIR_finish_func (ctx);
  MIR_finish_module (ctx);
  return f;
}

static uint64_t next_random (uint64_t *s) {
  *s ^= *s << 13;
  *s ^= *s >> 7;
  *s ^= *s << 17;
  return *s;
}

static unsigned check_swaps (void) {
  unsigned failures = 0;
  uint64_t inputs[64], seed = UINT64_C (0x9e3779b97f4a7c15);
  inputs[0] = 0;
  inputs[1] = ~UINT64_C (0);
  inputs[2] = UINT64_C (0x0123456789abcdef);
  for (int n = 3; n < 64; ++n) inputs[n] = next_random (&seed);
  for (int k = 0; k < 3; ++k) {
    MIR_context_t ictx = MIR_init ();
    MIR_item_t fi = make_swap (ictx, k);
    MIR_load_module (ictx, fi->module);
    for (int n = 0; n < 64; ++n) {
      MIR_val_t arg = {.u = inputs[n]}, res = {0};
      MIR_interp_arr (ictx, fi, &res, 1, &arg);
      if (res.u != swapped (k, inputs[n])) {
        fprintf (stderr, "bswap%d interp: %016" PRIx64 " -> %016" PRIx64 "\n", 16 << k,
                 inputs[n], res.u);
        ++failures;
      }
    }
    MIR_finish (ictx);
    for (unsigned level = 0; level <= 2; level += 2) {
      MIR_context_t ctx = MIR_init ();
      MIR_item_t f = make_swap (ctx, k);
      MIR_load_module (ctx, f->module);
      MIR_gen_init (ctx);
      MIR_gen_set_optimize_level (ctx, level);
      MIR_link (ctx, MIR_set_gen_interface, NULL);
      uint64_t (*fn) (uint64_t) = MIR_gen (ctx, f);
      for (int n = 0; n < 64; ++n)
        if (fn (inputs[n]) != swapped (k, inputs[n])) {
          fprintf (stderr, "bswap%d gen O%u: %016" PRIx64 " -> %016" PRIx64 "\n", 16 << k, level,
                   inputs[n], fn (inputs[n]));
          ++failures;
        }
      MIR_gen_finish (ctx);
      MIR_finish (ctx);
    }
  }
  return failures;
}

#if defined(__aarch64__)
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#include <ucontext.h>

/* The guest CPU, as the trace sees it through x20. */
struct cpu {
  uint64_t pc;
  uint64_t gpr[32];
};
enum { PC_OFF = 0, GPR_OFF = 8 };
/* The run state through x22: its first page, then the guard page (a host page on: 4 KB at the
   JIT's EL1, 16 KB in a macOS process; STR's 8-byte form reaches 32760). */
enum { EXIT_OFF = 0 };
static size_t page_size;
enum { EXIT_DONE = 1, EXIT_GUARD = 2, EXIT_LEFT = 3 };
enum { SITE = 7 };

/* The shared exit stub every exit to the loop goes through (and a left fault resumes at): back to the loop through x30, which the trace
   never touches (no call, no frame). */
extern char ppc_exit_stub[] __asm__ ("ppc_trace_exit_stub");
__asm__ (".text\n.p2align 2\nppc_trace_exit_stub:\n\tret\n");

struct compiled {
  size_t guard_store, guard_landing, access, recipe_position;
  int guards, accesses, recipes, errors;
  MIR_reg_t r3_home; /* the dirty r3's host register at the access (MIR_NON_VAR: not a register) */
};

static void observe_store (void *data, size_t store, size_t exceptional, MIR_insn_t insn) {
  struct compiled *c = data;
  if (insn == NULL || insn->code != MIR_FAULT_STORE) ++c->errors;
  c->guard_store = store;
  c->guard_landing = exceptional;
  ++c->guards;
}

static void observe_marker (void *data, uint64_t id, size_t offset, MIR_reg_t base,
                            MIR_insn_t insn) {
  struct compiled *c = data;
  if (insn == NULL) {
    ++c->errors;
    return;
  }
  if (insn->code == MIR_USE) { /* the recipe: operands after the tag and id */
    if (id != SITE || insn->nops != 3) {
      ++c->errors;
      return;
    }
    c->recipe_position = offset;
    c->r3_home = insn->ops[2].mode == MIR_OP_VAR ? insn->ops[2].u.var : MIR_NON_VAR;
    ++c->recipes;
    return;
  }
  if (id != SITE || insn->code != MIR_MOV) {
    ++c->errors;
    return;
  }
  (void) base;
  c->access = offset;
  ++c->accesses;
}

/* lwz r5, 0(r4) with r3 = r4 + 1 dirty before it, then the exit: r3 and r5 written back, the pc,
   EXIT_DONE. The guard's landing: EXIT_GUARD, nothing written back (nothing has run). */
static MIR_item_t make_trace (MIR_context_t ctx, struct compiled *c) {
  MIR_new_module (ctx, "ppc_trace");
  MIR_item_t f = MIR_new_func (ctx, "ppc_trace_body", 0, NULL, 0);
  MIR_func_t fn = f->u.func;
  fn->aarch64_preserve_none_p = TRUE;
  fn->machine_code_fault_store = observe_store;
  fn->machine_code_fault_store_data = c;
  fn->machine_code_marker = observe_marker;
  fn->machine_code_marker_data = c;
  MIR_reg_t cpu = MIR_new_global_func_reg (ctx, fn, MIR_T_I64, "cpu", "r20");
  MIR_reg_t win = MIR_new_global_func_reg (ctx, fn, MIR_T_I64, "win", "r21");
  MIR_reg_t rs = MIR_new_global_func_reg (ctx, fn, MIR_T_I64, "rs", "r22");
  MIR_reg_t stub = MIR_new_func_reg (ctx, fn, MIR_T_I64, "stub");
  MIR_reg_t zero = MIR_new_func_reg (ctx, fn, MIR_T_I64, "zero");
  MIR_reg_t r3 = MIR_new_func_reg (ctx, fn, MIR_T_I64, "r3");
  MIR_reg_t r4 = MIR_new_func_reg (ctx, fn, MIR_T_I64, "r4");
  MIR_reg_t r5 = MIR_new_func_reg (ctx, fn, MIR_T_I64, "r5");
  MIR_reg_t word = MIR_new_func_reg (ctx, fn, MIR_T_I64, "word");
  MIR_label_t landing = MIR_new_label (ctx);

  ins2 (ctx, f, MIR_MOV, reg (ctx, zero), MIR_new_int_op (ctx, 0));
  MIR_append_insn (ctx, f,
                   MIR_new_insn (ctx, MIR_FAULT_STORE, MIR_new_label_op (ctx, landing),
                                 MIR_new_mem_op (ctx, MIR_T_I64, (MIR_disp_t) page_size, rs, 0, 1),
                                 reg (ctx, zero)));
  ins2 (ctx, f, MIR_MOV, reg (ctx, r4), MIR_new_mem_op (ctx, MIR_T_I64, GPR_OFF + 8 * 4, cpu, 0, 1));
  ins3 (ctx, f, MIR_ADD, reg (ctx, r3), reg (ctx, r4), MIR_new_int_op (ctx, 1));
  MIR_op_t recipe[] = {MIR_new_uint_op (ctx, MIR_USE_CODE_MARKER), MIR_new_uint_op (ctx, SITE),
                       reg (ctx, r3)};
  MIR_append_insn (ctx, f, MIR_new_insn_arr (ctx, MIR_USE, 3, recipe));
  MIR_op_t access = MIR_new_mem_op (ctx, MIR_T_U32, 0, win, r4, 1);
  access.u.mem.code_marker = SITE + 1;
  ins2 (ctx, f, MIR_MOV, reg (ctx, word), access);
  ins2 (ctx, f, MIR_BSWAP32, reg (ctx, r5), reg (ctx, word));
  ins2 (ctx, f, MIR_MOV, MIR_new_mem_op (ctx, MIR_T_I64, GPR_OFF + 8 * 3, cpu, 0, 1), reg (ctx, r3));
  ins2 (ctx, f, MIR_MOV, MIR_new_mem_op (ctx, MIR_T_I64, GPR_OFF + 8 * 5, cpu, 0, 1), reg (ctx, r5));
  ins2 (ctx, f, MIR_MOV, MIR_new_mem_op (ctx, MIR_T_I64, PC_OFF, cpu, 0, 1),
        MIR_new_int_op (ctx, 0x82000104));
  ins2 (ctx, f, MIR_MOV, MIR_new_mem_op (ctx, MIR_T_I64, EXIT_OFF, rs, 0, 1),
        MIR_new_int_op (ctx, EXIT_DONE));
  ins2 (ctx, f, MIR_MOV, reg (ctx, stub), MIR_new_uint_op (ctx, (uint64_t) (uintptr_t) ppc_exit_stub));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_JRET, reg (ctx, stub)));
  MIR_append_insn (ctx, f, landing);
  ins2 (ctx, f, MIR_MOV, MIR_new_mem_op (ctx, MIR_T_I64, EXIT_OFF, rs, 0, 1),
        MIR_new_int_op (ctx, EXIT_GUARD));
  ins2 (ctx, f, MIR_MOV, reg (ctx, stub), MIR_new_uint_op (ctx, (uint64_t) (uintptr_t) ppc_exit_stub));
  MIR_append_insn (ctx, f, MIR_new_insn (ctx, MIR_JRET, reg (ctx, stub)));
  MIR_finish_func (ctx);
  MIR_finish_module (ctx);
  return f;
}


static void enter (void *code, struct cpu *cpu, void *win, void *rs) {
  register void *x20 __asm__ ("x20") = cpu;
  register void *x21 __asm__ ("x21") = win;
  register void *x22 __asm__ ("x22") = rs;
  register void *x16 __asm__ ("x16") = code;
  __asm__ volatile ("blr x16"
                    : "+r"(x20), "+r"(x21), "+r"(x22), "+r"(x16)
                    :
                    : "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11",
                      "x12", "x13", "x14", "x15", "x17", "x19", "x23", "x24", "x25", "x26",
                      "x27", "x28", "x30", "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8",
                      "v9", "v10", "v11", "v12", "v13", "v14", "v15", "v16", "v17", "v18", "v19",
                      "v20", "v21", "v22", "v23", "v24", "v25", "v26", "v27", "v28", "v29", "v30",
                      "v31", "cc", "memory");
}

static uintptr_t code_base;
static struct compiled *active;
static struct cpu *active_cpu;
static uint8_t *active_rs;
static void *armed_page;
static volatile sig_atomic_t guard_faults, left_faults, stray;

static void on_fault (int signo, siginfo_t *info, void *opaque) {
  ucontext_t *uc = opaque;
#if defined(__APPLE__)
  uintptr_t pc = (uintptr_t) uc->uc_mcontext->__ss.__pc;
#define HOST_X(n) (uc->uc_mcontext->__ss.__x[n])
#define SET_PC(v) (uc->uc_mcontext->__ss.__pc = (v))
#else
  uintptr_t pc = (uintptr_t) uc->uc_mcontext.pc;
#define HOST_X(n) (uc->uc_mcontext.regs[n])
#define SET_PC(v) (uc->uc_mcontext.pc = (v))
#endif
  (void) signo;
  if (info->si_addr < armed_page || (uint8_t *) info->si_addr >= (uint8_t *) armed_page + page_size
      || mprotect (armed_page, page_size, PROT_READ | PROT_WRITE) != 0) {
    stray = 1;
    _Exit (3);
  }
  if (pc == code_base + active->guard_store) { /* the guard: nothing has run; leave by the landing */
    ++guard_faults;
    SET_PC (code_base + active->guard_landing);
    return;
  }
  if (pc == code_base + active->access && active->r3_home < 31) { /* leave: the recipe written back */
    active_cpu->gpr[3] = HOST_X (active->r3_home);
    active_cpu->pc = 0x82000100; /* the faulting instruction, run again by the interpreter */
    *(uint64_t *) (active_rs + EXIT_OFF) = EXIT_LEFT;
    ++left_faults;
    SET_PC ((uintptr_t) ppc_exit_stub);
    return;
  }
  stray = 1;
  _Exit (4);
}

static int frameless (const uint32_t *code, size_t words) {
  for (size_t n = 0; n < words; ++n) {
    uint32_t w = code[n];
    if ((w & 0xff0003ffu) == 0xd10003ffu) return 0; /* sub sp, sp, #imm */
    if ((w & 0xffc003e0u) == 0xa98003e0u) return 0; /* stp ..., [sp, #imm]! */
    if (w == 0xd65f03c0u) return 0;                 /* ret: a JRET body leaves by br */
    if ((w & 0xfc000000u) == 0x94000000u || (w & 0xfffffc1fu) == 0xd63f0000u)
      return 0; /* bl, blr: x30 written */
  }
  return 1;
}

static unsigned check_trace (void) {
  unsigned failures = 0;
  page_size = (size_t) sysconf (_SC_PAGESIZE);
  /* The run state: its page, then the guard page; the window: one page of guest RAM. */
  uint8_t *rs = mmap (NULL, 2 * page_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  uint8_t *win = mmap (NULL, page_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (rs == MAP_FAILED || win == MAP_FAILED || page_size > 16384) {
    fprintf (stderr, "trace: mmap, or a page past STR's reach (%zu)\n", page_size);
    return 1;
  }
  const uint32_t guest_word = 0x11223344u; /* big-endian in guest RAM: bytes 11 22 33 44 */
  uint8_t be[4] = {0x11, 0x22, 0x33, 0x44};
  memcpy (win + 0x40, be, 4);
  struct sigaction action = {0}, old_segv, old_bus;
  action.sa_sigaction = on_fault;
  action.sa_flags = SA_SIGINFO;
  sigemptyset (&action.sa_mask);
  if (sigaction (SIGSEGV, &action, &old_segv) != 0 || sigaction (SIGBUS, &action, &old_bus) != 0)
    abort ();
  for (unsigned level = 0; level <= 2; level += 2) {
    struct compiled c = {.r3_home = MIR_NON_VAR};
    MIR_context_t ctx = MIR_init ();
    MIR_item_t f = make_trace (ctx, &c);
    MIR_load_module (ctx, f->module);
    MIR_gen_init (ctx);
    MIR_gen_set_optimize_level (ctx, level);
    MIR_link (ctx, MIR_set_gen_interface, NULL);
    MIR_gen (ctx, f);
    void *code = f->u.func->machine_code;
    size_t len = f->u.func->machine_code_len;
    code_base = (uintptr_t) code;
    active = &c;
    if (c.errors || c.guards != 1 || c.accesses != 1 || c.recipes != 1 || c.r3_home >= 31
        || !frameless (code, len / 4)) {
      fprintf (stderr,
               "trace O%u: errors %d guards %d accesses %d recipes %d r3 in %u frameless %d\n",
               level, c.errors, c.guards, c.accesses, c.recipes, (unsigned) c.r3_home,
               frameless (code, len / 4));
      ++failures;
      MIR_gen_finish (ctx);
      MIR_finish (ctx);
      continue;
    }
    struct cpu cpu;
    /* 1. Ordinary: r3 = r4 + 1, r5 the word byte-swapped, the pc, EXIT_DONE. */
    memset (&cpu, 0, sizeof cpu);
    cpu.gpr[4] = 0x40;
    cpu.gpr[5] = 0x5555;
    *(uint64_t *) rs = 0;
    enter (code, &cpu, win, rs);
    if (*(uint64_t *) rs != EXIT_DONE || cpu.gpr[3] != 0x41 || cpu.gpr[5] != guest_word
        || cpu.pc != 0x82000104) {
      fprintf (stderr, "trace O%u ordinary: exit %" PRIu64 " r3 %" PRIx64 " r5 %" PRIx64 "\n",
               level, *(uint64_t *) rs, cpu.gpr[3], cpu.gpr[5]);
      ++failures;
    }
    /* 2. The guard armed: nothing runs, EXIT_GUARD. */
    memset (&cpu, 0, sizeof cpu);
    cpu.gpr[4] = 0x40;
    cpu.gpr[5] = 0x5555;
    *(uint64_t *) rs = 0;
    armed_page = rs + page_size;
    active_cpu = &cpu;
    active_rs = rs;
    guard_faults = 0;
    if (mprotect (armed_page, page_size, PROT_READ) != 0) abort ();
    enter (code, &cpu, win, rs);
    if (guard_faults != 1 || *(uint64_t *) rs != EXIT_GUARD || cpu.gpr[3] != 0
        || cpu.gpr[5] != 0x5555 || cpu.pc != 0) {
      fprintf (stderr, "trace O%u guard: faults %d exit %" PRIu64 " r3 %" PRIx64 "\n", level,
               (int) guard_faults, *(uint64_t *) rs, cpu.gpr[3]);
      ++failures;
    }
    /* 3. The window unmapped: the load faults; leave with r3 from the recipe, r5 untouched. */
    memset (&cpu, 0, sizeof cpu);
    cpu.gpr[4] = 0x40;
    cpu.gpr[5] = 0x5555;
    *(uint64_t *) rs = 0;
    armed_page = win;
    left_faults = 0;
    if (mprotect (armed_page, page_size, PROT_NONE) != 0) abort ();
    enter (code, &cpu, win, rs);
    if (left_faults != 1 || *(uint64_t *) rs != EXIT_LEFT || cpu.gpr[3] != 0x41
        || cpu.gpr[5] != 0x5555 || cpu.pc != 0x82000100) {
      fprintf (stderr, "trace O%u leave: faults %d exit %" PRIu64 " r3 %" PRIx64 " r5 %" PRIx64
               "\n", level, (int) left_faults, *(uint64_t *) rs, cpu.gpr[3], cpu.gpr[5]);
      ++failures;
    }
    if (getenv ("PPC_TRACE_DUMP") != NULL) { /* the code's words, for llvm-mc --disassemble */
      for (size_t n = 0; n < len / 4; ++n) {
        uint32_t w;
        memcpy (&w, (uint8_t *) code + 4 * n, 4);
        printf ("0x%02x 0x%02x 0x%02x 0x%02x\n", w & 0xff, (w >> 8) & 0xff, (w >> 16) & 0xff, w >> 24);
      }
    }
    printf ("trace O%u: %zu bytes; guard store +%zu landing +%zu; access +%zu (recipe at +%zu, r3 in "
            "x%u)\n", level, len, c.guard_store, c.guard_landing, c.access, c.recipe_position,
            (unsigned) c.r3_home);
    MIR_gen_finish (ctx);
    MIR_finish (ctx);
  }
  sigaction (SIGBUS, &old_bus, NULL);
  sigaction (SIGSEGV, &old_segv, NULL);
  return failures;
}
#endif

int main (void) {
  unsigned failures = check_swaps ();
#if defined(__aarch64__)
  failures += check_trace ();
#else
  puts ("ppc trace shape: the trace part is AArch64 only");
#endif
  printf ("ppc trace shape: %s (%u failures)\n", failures ? "FAIL" : "ok", failures);
  return failures != 0;
}
