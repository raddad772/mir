/* This file is a part of MIR project.
   Copyright (C) 2018-2024 Vladimir Makarov <vmakarov.gcc@gmail.com>.
*/

#include <limits.h>

#include "mir-x86_64.h"

#define TEMP_FLOAT_HARD_REG1 (gen_ctx->x86_guest_xmm ? XMM12_HARD_REG : TEMP_FLOAT_HARD_REG1)
#define TEMP_FLOAT_HARD_REG2 (gen_ctx->x86_guest_xmm ? XMM13_HARD_REG : TEMP_FLOAT_HARD_REG2)
#define TEMP_DOUBLE_HARD_REG1 (gen_ctx->x86_guest_xmm ? XMM12_HARD_REG : TEMP_DOUBLE_HARD_REG1)
#define TEMP_DOUBLE_HARD_REG2 (gen_ctx->x86_guest_xmm ? XMM13_HARD_REG : TEMP_DOUBLE_HARD_REG2)
#define TEMP_V128_HARD_REG1 (gen_ctx->x86_guest_xmm ? XMM12_HARD_REG : TEMP_V128_HARD_REG1)
#define TEMP_V128_HARD_REG2 (gen_ctx->x86_guest_xmm ? XMM13_HARD_REG : TEMP_V128_HARD_REG2)
#define target_fixed_hard_reg_p(h) \
  (target_fixed_hard_reg_p (h) || (gen_ctx->x86_guest_xmm \
   && (((h) >= XMM0_HARD_REG && (h) <= XMM7_HARD_REG) \
       || ((h) >= XMM12_HARD_REG && (h) <= XMM15_HARD_REG))) \
   || (gen_ctx->x86_vector_scratch && ((h) == V128_SCRATCH_HARD_REG1 || (h) == V128_SCRATCH_HARD_REG2)))

#define MOVDQA_CODE 0

static const MIR_reg_t FP_HARD_REG = BP_HARD_REG;

#define TARGET_HAS_THIRD_RELOAD 1
/* The insns with three inputs of one register class (all may be spilled; the class's two reload
   registers are not enough): the third goes in the second V128 scratch register, never allocated
   in code that has these (MIR_gen_set_x86_vector_scratch), which no lowering of them writes before
   reading its inputs. (An early clobber there would end the reload's life before the insn reads it.) */
static int target_three_input_insn_p (MIR_insn_code_t code) {
  return code == MIR_DFMA || code == MIR_DFNMS || code == MIR_VRAW2T;
}
static MIR_reg_t target_third_reload_hreg (MIR_type_t type) {
  return MIR_fp_type_p (type) || type == MIR_T_V128 ? V128_SCRATCH_HARD_REG2 : MIR_NON_VAR;
}

#define TARGET_HAS_STACK_OPERAND_INSNS 1
static int target_stack_operand_insn_p (MIR_insn_t insn) {
  return insn->code >= MIR_F32ADD && insn->code <= MIR_I32X2TOF32;
}

static inline MIR_reg_t target_nth_loc (MIR_reg_t loc, MIR_type_t type MIR_UNUSED, int n) {
  return loc + n;
}

static inline int target_call_used_hard_reg_p (MIR_reg_t hard_reg, MIR_type_t type MIR_UNUSED) {
  assert (hard_reg <= MAX_HARD_REG);
#ifndef _WIN32
  return !(hard_reg == BP_HARD_REG || hard_reg == BX_HARD_REG || (hard_reg >= R12_HARD_REG && hard_reg <= R15_HARD_REG));
#else
  return !(hard_reg == BP_HARD_REG || hard_reg == BX_HARD_REG || hard_reg == SI_HARD_REG || hard_reg == DI_HARD_REG
           || (hard_reg >= R12_HARD_REG && hard_reg <= R15_HARD_REG)
           || (hard_reg >= XMM6_HARD_REG && hard_reg <= XMM15_HARD_REG));
#endif
}

#define TARGET_HAS_LIGHT_CALLS 1
#define TARGET_EXPLICIT_PINNED_CALL_SAVES 1
static inline int target_light_call_clobbered_p (MIR_reg_t hard_reg) {
  return hard_reg == AX_HARD_REG || (hard_reg >= XMM0_HARD_REG && hard_reg <= XMM5_HARD_REG);
}

/* Stack layout (sp refers to the last reserved stack slot address)
   from higher address to lower address memory:

      FP is required:                                      FP omitted:

|               |  prev func stack frame               |               |
| ...           |  (start addr aligned to 16 bytes)    | ...           |
|---------------|  				       |---------------|
| return pc     |  sp before call = start sp hard reg  |               |
|               |  absent for jcall/jret func          | return pc     |
|---------------|				       |               |
| old bp        |  new bp refers here		       |               |
|---------------|     				       |---------------|
|   reg save    |  176 bytes optional area for	       |   reg save    |
|     area      |  vararg func reg save area	       |     area      |
|---------------|				       |---------------|
| slots assigned|  can be absent for small functions   | saved regs    |
|   to pseudos  |     (known only after RA)	       |               |
|---------------|				       |               |
| saved regs    |  callee saved regs used in the func  |               |
|---------------|     (known only after RA)	       |---------------|
| alloca areas  |  optional			       |               |
|---------------|				       | slot assigned |
| slots for     |  dynamically reserved/freed	       |   to pseudos  |
|  passing args |      by caller		       |               |
|---------------|				       |---------------|
|  spill space  |  WIN32 only: 32 bytes spill space    |  spill space  |
|---------------|     for reg args (allocated at call) |---------------|

   size of slots and saved regs is multiple of 16 bytes
   will be fp ommited is defined after machinize

 */

#ifndef _WIN32
static const int reg_save_area_size = 176;
static const int spill_space_size = 0;
#else
static const int reg_save_area_size = 0;
static const int spill_space_size = 32;
#endif

static const MIR_insn_code_t target_io_dup_op_insn_codes[] = {
  /* see possible patterns */
  MIR_ADD,   MIR_ADDS,  MIR_FADD,   MIR_DADD,       MIR_LDADD, MIR_SUB,   MIR_SUBS,  MIR_FSUB,
  MIR_DSUB,  MIR_LDSUB, MIR_MUL,    MIR_MULS,       MIR_FMUL,  MIR_DMUL,  MIR_LDMUL, MIR_FDIV,
  MIR_DDIV,  MIR_LDDIV, MIR_AND,    MIR_ANDS,       MIR_OR,    MIR_ORS,   MIR_XOR,   MIR_XORS,
  MIR_LSH,   MIR_LSHS,  MIR_RSH,    MIR_RSHS,       MIR_URSH,  MIR_URSHS, MIR_NEG,   MIR_NEGS,
  MIR_FNEG,  MIR_DNEG,  MIR_LDNEG,  MIR_ADDO,       MIR_ADDOS, MIR_SUBO,  MIR_SUBOS, MIR_MULO,
  MIR_MULOS, MIR_UMULO, MIR_UMULOS, MIR_BSWAP16, MIR_BSWAP32, MIR_BSWAP64,
  /* SSE2: destructive destinations, unlike AArch64. */
  MIR_MMX_PADDUSW, MIR_MMX_PADDW, MIR_MMX_PADDD, MIR_MMX_PMULHW,
  MIR_MMX_PMADDWD, MIR_MMX_PUNPCKLWD, MIR_MMX_PUNPCKLDQ, MIR_MMX_PAND,
  MIR_MMX_PADDSSW, MIR_MMX_PACKSSDW, MIR_MMX_PUNPCKLBW, MIR_MMX_PUNPCKHBW,
  MIR_MMX_PUNPCKHWD, MIR_MMX_PUNPCKHDQ, MIR_MMX_PACKSSWB, MIR_MMX_PACKUSWB,
  MIR_MMX_PCMPGTB, MIR_MMX_PCMPGTW, MIR_MMX_PCMPGTD, MIR_MMX_PCMPEQB,
  MIR_MMX_PCMPEQW, MIR_MMX_PCMPEQD, MIR_MMX_PMULLW, MIR_MMX_PSUBUSB,
  MIR_MMX_PSUBUSW, MIR_MMX_PADDUSB, MIR_MMX_PANDN, MIR_MMX_POR,
  MIR_MMX_PXOR, MIR_MMX_PSUBSB, MIR_MMX_PSUBSW, MIR_MMX_PADDSB,
  MIR_MMX_PSUBB, MIR_MMX_PSUBW, MIR_MMX_PSUBD, MIR_MMX_PADDB,
  MIR_MMX_PMINUB, MIR_MMX_PMAXUB, MIR_MMX_PAVGB, MIR_MMX_PAVGW,
  MIR_MMX_PMULHUW, MIR_MMX_PMINSW, MIR_MMX_PMAXSW, MIR_MMX_PSADBW,
  MIR_MMX_PSRLW, MIR_MMX_PSRAW, MIR_MMX_PSLLW, MIR_MMX_PSRLD,
  MIR_MMX_PSRAD, MIR_MMX_PSLLD, MIR_MMX_PSRLQ, MIR_MMX_PSLLQ,
  MIR_MMX_VPSRLW, MIR_MMX_VPSRAW, MIR_MMX_VPSLLW, MIR_MMX_VPSRLD,
  MIR_MMX_VPSRAD, MIR_MMX_VPSLLD, MIR_MMX_VPSRLQ, MIR_MMX_VPSLLQ,
  MIR_VAND, MIR_VOR, MIR_VXOR, MIR_VANDN, MIR_VADD32, MIR_VSUB32, MIR_VSHL32I, MIR_VUSHR32I,
  MIR_VCMEQ32, MIR_VCMHI32, MIR_VFADD32, MIR_VFSUB32, MIR_VFMUL32, MIR_VFDIV32,
  MIR_VFADD32S, MIR_VFSUB32S, MIR_VFMUL32S, MIR_VFDIV32S, MIR_VFSQRT32S,
  MIR_VFCMEQ32, MIR_VFCMGT32, MIR_VFCMGE32, MIR_VZIP1_32, MIR_VZIP2_32, MIR_VSHUF32,
  MIR_VINSLO64, MIR_VINSHI64, MIR_VINSLOD, MIR_VINS32, MIR_VSSHR32I, MIR_VCMGT32,
  MIR_VADD64, MIR_VSUB64, MIR_VCMGT64, MIR_VSHL64I, MIR_VUSHR64I, MIR_VSSHR64I,
  /* NEON words that read their destination (their op1 tied to it). */
  MIR_VRAW1T, MIR_VRAW2T, MIR_VRAWFROMIT,
  MIR_INSN_BOUND,
};

static MIR_insn_code_t get_ext_code (MIR_type_t type) {
  switch (type) {
  case MIR_T_I8: return MIR_EXT8;
  case MIR_T_U8: return MIR_UEXT8;
  case MIR_T_I16: return MIR_EXT16;
  case MIR_T_U16: return MIR_UEXT16;
  case MIR_T_I32: return MIR_EXT32;
  case MIR_T_U32: return MIR_UEXT32;
  default: return MIR_INVALID_INSN;
  }
}

static MIR_reg_t get_fp_arg_reg (size_t fp_arg_num) {
  switch (fp_arg_num) {
  case 0:
  case 1:
  case 2:
  case 3:
#ifndef _WIN32
  case 4:
  case 5:
  case 6:
  case 7:
#endif
    return (MIR_reg_t) (XMM0_HARD_REG + fp_arg_num);
  default: return MIR_NON_VAR;
  }
}

static MIR_reg_t get_int_arg_reg (size_t int_arg_num) {
  switch (int_arg_num
#ifdef _WIN32
          + 2
#endif
  ) {
  case 0: return DI_HARD_REG;
  case 1: return SI_HARD_REG;
#ifdef _WIN32
  case 2: return CX_HARD_REG;
  case 3: return DX_HARD_REG;
#else
  case 2: return DX_HARD_REG;
  case 3: return CX_HARD_REG;
#endif
  case 4: return R8_HARD_REG;
  case 5: return R9_HARD_REG;
  default: return MIR_NON_VAR;
  }
}

#ifdef _WIN32
static int get_int_arg_reg_num (MIR_reg_t arg_reg) {
  switch (arg_reg) {
  case CX_HARD_REG: return 0;
  case DX_HARD_REG: return 1;
  case R8_HARD_REG: return 2;
  case R9_HARD_REG: return 3;
  default: assert (FALSE); return 0;
  }
}
#endif

static MIR_reg_t get_arg_reg (MIR_type_t arg_type, size_t *int_arg_num, size_t *fp_arg_num,
                              MIR_insn_code_t *mov_code) {
  MIR_reg_t arg_reg;

  if (arg_type == MIR_T_LD) {
    arg_reg = MIR_NON_VAR;
    *mov_code = MIR_LDMOV;
  } else if (arg_type == MIR_T_F || arg_type == MIR_T_D) {
    arg_reg = get_fp_arg_reg (*fp_arg_num);
    (*fp_arg_num)++;
#ifdef _WIN32
    (*int_arg_num)++; /* arg slot used by fp, skip int register */
#endif
    *mov_code = arg_type == MIR_T_F ? MIR_FMOV : MIR_DMOV;
  } else { /* including RBLK */
    arg_reg = get_int_arg_reg (*int_arg_num);
#ifdef _WIN32
    (*fp_arg_num)++; /* arg slot used by int, skip fp register */
#endif
    (*int_arg_num)++;
    *mov_code = MIR_MOV;
  }
  return arg_reg;
}

static void gen_mov (gen_ctx_t gen_ctx, MIR_insn_t anchor, MIR_insn_code_t code, MIR_op_t dst_op,
                     MIR_op_t src_op) {
  gen_add_insn_before (gen_ctx, anchor, MIR_new_insn (gen_ctx->ctx, code, dst_op, src_op));
}

static void prohibit_omitting_fp (gen_ctx_t gen_ctx);
static int reserve_fixed_outgoing_args (gen_ctx_t gen_ctx, size_t size);

static void machinize_call (gen_ctx_t gen_ctx, MIR_insn_t call_insn) {
  MIR_context_t ctx = gen_ctx->ctx;
  MIR_func_t func = curr_func_item->u.func;
  MIR_proto_t proto = call_insn->ops[0].u.ref->u.proto;
  size_t size, nargs, nops = MIR_insn_nops (ctx, call_insn), start = proto->nres + 2;
  size_t int_arg_num = 0, fp_arg_num = 0;
  size_t init_arg_stack_size = spill_space_size, arg_stack_size = init_arg_stack_size;
#ifdef _WIN32
  size_t block_offset = spill_space_size;
#endif
  MIR_type_t type, mem_type;
  MIR_op_mode_t mode;
  MIR_var_t *arg_vars = NULL;
  MIR_reg_t arg_reg;
  MIR_op_t arg_op, new_arg_op, temp_op, ret_reg_op, mem_op;
  MIR_insn_code_t new_insn_code, ext_code;
  MIR_insn_t new_insn, prev_insn, next_insn, ext_insn;
  MIR_insn_t prev_call_insn = DLIST_PREV (MIR_insn_t, call_insn);
  MIR_insn_t guest_xmm_restore = DLIST_NEXT (MIR_insn_t, call_insn);
  uint32_t n_iregs, n_xregs, n_fregs;

  assert (prev_call_insn != NULL);
  if (call_insn->code == MIR_INLAY || call_insn->code == MIR_INLINE) call_insn->code = MIR_CALL;
  if (proto->args == NULL) {
    nargs = 0;
  } else {
    gen_assert (nops >= VARR_LENGTH (MIR_var_t, proto->args)
                && (proto->vararg_p || nops - start == VARR_LENGTH (MIR_var_t, proto->args)));
    nargs = VARR_LENGTH (MIR_var_t, proto->args);
    arg_vars = VARR_ADDR (MIR_var_t, proto->args);
  }
  if (call_insn->ops[1].mode != MIR_OP_VAR && call_insn->ops[1].mode != MIR_OP_REF) {
    temp_op = _MIR_new_var_op (ctx, gen_new_temp_reg (gen_ctx, MIR_T_I64, func));
    new_insn = MIR_new_insn (ctx, MIR_MOV, temp_op, call_insn->ops[1]);
    call_insn->ops[1] = temp_op;
    gen_add_insn_before (gen_ctx, call_insn, new_insn);
  }
#ifdef _WIN32
  if ((nops - start) > 4) block_offset = (nops - start) * 8;
#endif
  for (size_t i = start; i < nops; i++) {
    arg_op = call_insn->ops[i];
    gen_assert (arg_op.mode == MIR_OP_VAR
                || (arg_op.mode == MIR_OP_VAR_MEM && MIR_all_blk_type_p (arg_op.u.var_mem.type)));
    if (i - start < nargs) {
      type = arg_vars[i - start].type;
    } else if (arg_op.mode == MIR_OP_VAR_MEM) {
      type = arg_op.u.var_mem.type;
      assert (MIR_all_blk_type_p (type));
    } else {
      mode = call_insn->ops[i].value_mode;  // ??? smaller ints
      gen_assert (mode == MIR_OP_INT || mode == MIR_OP_UINT || mode == MIR_OP_FLOAT
                  || mode == MIR_OP_DOUBLE || mode == MIR_OP_LDOUBLE);
      if (mode == MIR_OP_FLOAT)
        (*MIR_get_error_func (ctx)) (MIR_call_op_error,
                                     "passing float variadic arg (should be passed as double)");
      type = mode == MIR_OP_DOUBLE ? MIR_T_D : mode == MIR_OP_LDOUBLE ? MIR_T_LD : MIR_T_I64;
    }
    ext_insn = NULL;
    if ((ext_code = get_ext_code (type)) != MIR_INVALID_INSN) { /* extend arg if necessary */
      temp_op = _MIR_new_var_op (ctx, gen_new_temp_reg (gen_ctx, MIR_T_I64, func));
      ext_insn = MIR_new_insn (ctx, ext_code, temp_op, arg_op);
      call_insn->ops[i] = arg_op = temp_op;
    }
    size = 0;
    if (MIR_blk_type_p (type)) {
      gen_assert (arg_op.mode == MIR_OP_VAR_MEM);
      size = (arg_op.u.var_mem.disp + 7) / 8 * 8;
      gen_assert (prev_call_insn != NULL); /* call_insn should not be 1st after simplification */
    }
#ifndef _WIN32
    if ((type == MIR_T_BLK + 1 && get_int_arg_reg (int_arg_num) != MIR_NON_VAR
         && (size <= 8 || get_int_arg_reg (int_arg_num + 1) != MIR_NON_VAR))
        || (type == MIR_T_BLK + 2 && get_fp_arg_reg (fp_arg_num) != MIR_NON_VAR
            && (size <= 8 || get_fp_arg_reg (fp_arg_num + 1) != MIR_NON_VAR))) {
      /* all is passed in gprs or fprs */
      MIR_type_t mov_type = type == MIR_T_BLK + 1 ? MIR_T_I64 : MIR_T_D;
      MIR_insn_code_t mov_code;
      MIR_reg_t reg2, reg1 = get_arg_reg (mov_type, &int_arg_num, &fp_arg_num, &mov_code);

      assert (size <= 16);
      new_insn = MIR_new_insn (ctx, mov_code, _MIR_new_var_op (ctx, reg1),
                               _MIR_new_var_mem_op (ctx, mov_type, 0, arg_op.u.var_mem.base,
                                                    MIR_NON_VAR, 1));
      gen_add_insn_before (gen_ctx, call_insn, new_insn);
      setup_call_hard_reg_args (gen_ctx, call_insn, reg1);
      call_insn->ops[i].u.var_mem.base = MIR_NON_VAR; /* not used anymore */
      if (size > 8) {
        reg2 = get_arg_reg (mov_type, &int_arg_num, &fp_arg_num, &mov_code);
        new_insn = MIR_new_insn (ctx, mov_code, _MIR_new_var_op (ctx, reg2),
                                 _MIR_new_var_mem_op (ctx, mov_type, 8, arg_op.u.var_mem.base,
                                                      MIR_NON_VAR, 1));
        gen_add_insn_before (gen_ctx, call_insn, new_insn);
        setup_call_hard_reg_args (gen_ctx, call_insn, reg2);
      }
      continue;
    } else if ((type == MIR_T_BLK + 3 || type == MIR_T_BLK + 4)
               && get_int_arg_reg (int_arg_num) != MIR_NON_VAR
               && get_fp_arg_reg (fp_arg_num) != MIR_NON_VAR) {
      /* gpr and then fpr or fpr and then gpr */
      MIR_type_t mov_type1 = type == MIR_T_BLK + 3 ? MIR_T_I64 : MIR_T_D;
      MIR_type_t mov_type2 = type == MIR_T_BLK + 3 ? MIR_T_D : MIR_T_I64;
      MIR_insn_code_t mov_code1, mov_code2;
      MIR_reg_t reg1 = get_arg_reg (mov_type1, &int_arg_num, &fp_arg_num, &mov_code1);
      MIR_reg_t reg2 = get_arg_reg (mov_type2, &int_arg_num, &fp_arg_num, &mov_code2);

      assert (size > 8 && size <= 16);
      new_insn = MIR_new_insn (ctx, mov_code1, _MIR_new_var_op (ctx, reg1),
                               _MIR_new_var_mem_op (ctx, mov_type1, 0, arg_op.u.var_mem.base,
                                                    MIR_NON_VAR, 1));
      setup_call_hard_reg_args (gen_ctx, call_insn, reg1);
      call_insn->ops[i].u.var_mem.base = MIR_NON_VAR; /* not used anymore */
      gen_add_insn_before (gen_ctx, call_insn, new_insn);
      new_insn = MIR_new_insn (ctx, mov_code2, _MIR_new_var_op (ctx, reg2),
                               _MIR_new_var_mem_op (ctx, mov_type2, 8, arg_op.u.var_mem.base,
                                                    MIR_NON_VAR, 1));
      gen_add_insn_before (gen_ctx, call_insn, new_insn);
      setup_call_hard_reg_args (gen_ctx, call_insn, reg2);
      continue;
    }
#endif
    if (MIR_blk_type_p (type)) { /* put block arg on the stack */
      MIR_insn_t load_insn;
      size_t disp, dest_disp, start_dest_disp;
      int first_p, by_val_p = FALSE;

#ifdef _WIN32
      by_val_p = size <= 8;
#endif
      if (by_val_p) {
        temp_op = _MIR_new_var_op (ctx, gen_new_temp_reg (gen_ctx, MIR_T_I64, func));
        mem_op = _MIR_new_var_mem_op (ctx, MIR_T_I64, 0, arg_op.u.var_mem.base, MIR_NON_VAR, 1);
        load_insn = MIR_new_insn (ctx, MIR_MOV, temp_op, mem_op);
        gen_add_insn_after (gen_ctx, prev_call_insn, load_insn);
        arg_op = temp_op;
      } else if (size > 0 && size <= 2 * 8) { /* upto 2 moves */
        disp = 0;
        first_p = TRUE;
        temp_op = _MIR_new_var_op (ctx, gen_new_temp_reg (gen_ctx, MIR_T_I64, func));
        while (size != 0) {
          mem_op
            = _MIR_new_var_mem_op (ctx, MIR_T_I64, disp, arg_op.u.var_mem.base, MIR_NON_VAR, 1);
          load_insn = MIR_new_insn (ctx, MIR_MOV, temp_op, mem_op);
          gen_add_insn_after (gen_ctx, prev_call_insn, load_insn);
          disp += 8;
#ifdef _WIN32
          dest_disp = block_offset;
          if (first_p) start_dest_disp = dest_disp;
          block_offset += 8;
#else
          dest_disp = arg_stack_size;
          arg_stack_size += 8;
#endif
          mem_op = _MIR_new_var_mem_op (ctx, MIR_T_I64, dest_disp, SP_HARD_REG, MIR_NON_VAR, 1);
          new_insn = MIR_new_insn (ctx, MIR_MOV, mem_op, temp_op);
          size -= 8;
          gen_add_insn_after (gen_ctx, load_insn, new_insn);
          if (first_p) {
            call_insn->ops[i]
              = _MIR_new_var_mem_op (ctx, type, dest_disp, SP_HARD_REG, MIR_NON_VAR, 1);
            first_p = FALSE;
          }
        }
#ifdef _WIN32
        arg_op
          = _MIR_new_var_op (ctx, gen_new_temp_reg (gen_ctx, MIR_T_I64, curr_func_item->u.func));
        new_insn = MIR_new_insn (ctx, MIR_ADD, arg_op, _MIR_new_var_op (ctx, SP_HARD_REG),
                                 MIR_new_int_op (ctx, start_dest_disp));
        gen_add_insn_before (gen_ctx, call_insn, new_insn);
#endif
      } else { /* generate memcpy call before call arg moves */
        MIR_reg_t dest_reg;
        MIR_op_t freg_op, dest_reg_op, ops[5];
        MIR_item_t memcpy_proto_item
          = _MIR_builtin_proto (ctx, curr_func_item->module, "mir.arg_memcpy.p", 0, NULL, 3,
                                MIR_T_I64, "dest", MIR_T_I64, "src", MIR_T_I64, "n");
        MIR_item_t memcpy_import_item
          = _MIR_builtin_func (ctx, curr_func_item->module, "mir.arg_memcpy", memcpy);
        freg_op
          = _MIR_new_var_op (ctx, gen_new_temp_reg (gen_ctx, MIR_T_I64, curr_func_item->u.func));
        dest_reg = gen_new_temp_reg (gen_ctx, MIR_T_I64, curr_func_item->u.func);
        dest_reg_op = _MIR_new_var_op (ctx, dest_reg);
        ops[0] = MIR_new_ref_op (ctx, memcpy_proto_item);
        ops[1] = freg_op;
        ops[2] = _MIR_new_var_op (ctx, get_int_arg_reg (0));
        ops[3] = _MIR_new_var_op (ctx, get_int_arg_reg (1));
        ops[4] = _MIR_new_var_op (ctx, get_int_arg_reg (2));
        new_insn = MIR_new_insn_arr (ctx, MIR_CALL, 5, ops);
        gen_add_insn_after (gen_ctx, prev_call_insn, new_insn);
        new_insn = MIR_new_insn (ctx, MIR_MOV, ops[4], MIR_new_int_op (ctx, size));
        gen_add_insn_after (gen_ctx, prev_call_insn, new_insn);
        new_insn
          = MIR_new_insn (ctx, MIR_MOV, ops[3], _MIR_new_var_op (ctx, arg_op.u.var_mem.base));
        gen_add_insn_after (gen_ctx, prev_call_insn, new_insn);
        new_insn = MIR_new_insn (ctx, MIR_MOV, ops[2], dest_reg_op);
        gen_add_insn_after (gen_ctx, prev_call_insn, new_insn);
#ifdef _WIN32
        start_dest_disp = block_offset;
        block_offset += size;
#else
        start_dest_disp = arg_stack_size;
        arg_stack_size += size;
#endif
        new_insn = MIR_new_insn (ctx, MIR_ADD, dest_reg_op, _MIR_new_var_op (ctx, SP_HARD_REG),
                                 MIR_new_int_op (ctx, start_dest_disp));
        gen_add_insn_after (gen_ctx, prev_call_insn, new_insn);
        new_insn = MIR_new_insn (ctx, MIR_MOV, ops[1], MIR_new_ref_op (ctx, memcpy_import_item));
        gen_add_insn_after (gen_ctx, prev_call_insn, new_insn);
        call_insn->ops[i]
          = _MIR_new_var_mem_op (ctx, MIR_T_BLK, arg_op.u.var_mem.disp, dest_reg, MIR_NON_VAR, 1);
#ifdef _WIN32
        arg_op = dest_reg_op;
#endif
      }
#ifdef _WIN32
      if ((arg_reg = get_arg_reg (MIR_T_P, &int_arg_num, &fp_arg_num, &new_insn_code))
          != MIR_NON_VAR) {
        new_arg_op = _MIR_new_var_op (ctx, arg_reg);
        new_insn = MIR_new_insn (ctx, MIR_MOV, new_arg_op, arg_op);
        call_insn->ops[i] = new_arg_op;
      } else {
        mem_op = _MIR_new_var_mem_op (ctx, MIR_T_I64, arg_stack_size, SP_HARD_REG, MIR_NON_VAR, 1);
        new_insn = MIR_new_insn (ctx, MIR_MOV, mem_op, arg_op);
        call_insn->ops[i] = mem_op;
        arg_stack_size += 8;
      }
      gen_add_insn_before (gen_ctx, call_insn, new_insn);
#endif
    } else if ((arg_reg = get_arg_reg (type, &int_arg_num, &fp_arg_num, &new_insn_code))
               != MIR_NON_VAR) {
      /* put arguments to argument hard regs */
      if (ext_insn != NULL) gen_add_insn_before (gen_ctx, call_insn, ext_insn);
      if (type != MIR_T_RBLK) {
        new_arg_op = _MIR_new_var_op (ctx, arg_reg);
        new_insn = MIR_new_insn (ctx, new_insn_code, new_arg_op, arg_op);
      } else {
        assert (arg_op.mode == MIR_OP_VAR_MEM);
        new_insn = MIR_new_insn (ctx, new_insn_code, _MIR_new_var_op (ctx, arg_reg),
                                 _MIR_new_var_op (ctx, arg_op.u.var_mem.base));
        new_arg_op
          = _MIR_new_var_mem_op (ctx, MIR_T_RBLK, arg_op.u.var_mem.disp, arg_reg, MIR_NON_VAR, 1);
      }
      gen_add_insn_before (gen_ctx, call_insn, new_insn);
      call_insn->ops[i] = new_arg_op;
#ifdef _WIN32
      /* copy fp reg varargs into corresponding int regs */
      if (proto->vararg_p && type == MIR_T_D) {
        gen_assert (int_arg_num > 0 && int_arg_num <= 4);
        arg_reg = get_int_arg_reg (int_arg_num - 1);
        setup_call_hard_reg_args (gen_ctx, call_insn, arg_reg);
        /* mir does not support moving fp to int regs directly, spill and load them instead */
        mem_op = _MIR_new_var_mem_op (ctx, MIR_T_D, 8, SP_HARD_REG, MIR_NON_VAR, 1);
        new_insn = MIR_new_insn (ctx, MIR_DMOV, mem_op, arg_op);
        gen_add_insn_before (gen_ctx, call_insn, new_insn);
        mem_op = _MIR_new_var_mem_op (ctx, MIR_T_I64, 8, SP_HARD_REG, MIR_NON_VAR, 1);
        new_insn = MIR_new_insn (ctx, MIR_MOV, _MIR_new_var_op (ctx, arg_reg), mem_op);
        gen_add_insn_before (gen_ctx, call_insn, new_insn);
      }
#endif
    } else { /* put arguments on the stack */
      if (type == MIR_T_RBLK) {
        assert (arg_op.mode == MIR_OP_VAR_MEM);
        arg_op = _MIR_new_var_op (ctx, arg_op.u.var_mem.base);
      }
      mem_type = type == MIR_T_F || type == MIR_T_D || type == MIR_T_LD ? type : MIR_T_I64;
      new_insn_code = (type == MIR_T_F    ? MIR_FMOV
                       : type == MIR_T_D  ? MIR_DMOV
                       : type == MIR_T_LD ? MIR_LDMOV
                                          : MIR_MOV);
#ifndef _WIN32
      /* SysV 3.2.3: a memory argument is aligned to its type -- a long double
         takes a 16-byte ALIGNED stack slot, so after an odd number of
         eightbytes the caller pads one (gcc/clang callees read it there) */
      if (type == MIR_T_LD) arg_stack_size = (arg_stack_size + 15) / 16 * 16;
#endif
      mem_op = _MIR_new_var_mem_op (ctx, mem_type, arg_stack_size, SP_HARD_REG, MIR_NON_VAR, 1);
      new_insn = MIR_new_insn (ctx, new_insn_code, mem_op, arg_op);
      gen_assert (prev_call_insn != NULL); /* call_insn should not be 1st after simplification */
      MIR_insert_insn_after (ctx, curr_func_item, prev_call_insn, new_insn);
      prev_insn = DLIST_PREV (MIR_insn_t, new_insn);
      next_insn = DLIST_NEXT (MIR_insn_t, new_insn);
      create_new_bb_insns (gen_ctx, prev_insn, next_insn, call_insn);
      call_insn->ops[i] = mem_op;
#ifdef _WIN32
      arg_stack_size += 8;
#else
      arg_stack_size += type == MIR_T_LD ? 16 : 8;
#endif
      if (ext_insn != NULL) gen_add_insn_after (gen_ctx, prev_call_insn, ext_insn);
    }
  }
#ifndef _WIN32
  if (proto->vararg_p) {
    setup_call_hard_reg_args (gen_ctx, call_insn, AX_HARD_REG);
    /* %al: the number of XMM registers used, including those of block args
       passed in registers (MIR_T_BLK + 2..4). */
    new_insn = MIR_new_insn (ctx, MIR_MOV, _MIR_new_var_op (ctx, AX_HARD_REG),
                             MIR_new_int_op (ctx, fp_arg_num < 8 ? fp_arg_num : 8));
    gen_add_insn_before (gen_ctx, call_insn, new_insn);
  }
#else
  if (proto->nres > 1)
    (*MIR_get_error_func (ctx)) (MIR_ret_error,
                                 "Windows x86-64 doesn't support multiple return values");
#endif
  n_iregs = n_xregs = n_fregs = 0;
  for (size_t i = 0; i < proto->nres; i++) {
    ret_reg_op = call_insn->ops[i + 2];
    gen_assert (ret_reg_op.mode == MIR_OP_VAR);
    if (proto->res_types[i] == MIR_T_F && n_xregs < 2) {
      new_insn = MIR_new_insn (ctx, MIR_FMOV, ret_reg_op,
                               _MIR_new_var_op (ctx, n_xregs == 0 ? XMM0_HARD_REG : XMM1_HARD_REG));
      n_xregs++;
    } else if (proto->res_types[i] == MIR_T_D && n_xregs < 2) {
      new_insn = MIR_new_insn (ctx, MIR_DMOV, ret_reg_op,
                               _MIR_new_var_op (ctx, n_xregs == 0 ? XMM0_HARD_REG : XMM1_HARD_REG));
      n_xregs++;
    } else if (proto->res_types[i] == MIR_T_LD && n_fregs < 2) {
      new_insn = MIR_new_insn (ctx, MIR_LDMOV, ret_reg_op,
                               _MIR_new_var_op (ctx, n_fregs == 0 ? ST0_HARD_REG : ST1_HARD_REG));
      n_fregs++;
    } else if (n_iregs < 2) {
      new_insn = MIR_new_insn (ctx, MIR_MOV, ret_reg_op,
                               _MIR_new_var_op (ctx, n_iregs == 0 ? AX_HARD_REG : DX_HARD_REG));
      n_iregs++;
    } else {
      (*MIR_get_error_func (ctx)) (MIR_ret_error,
                                   "x86-64 can not handle this combination of return values");
    }
    MIR_insert_insn_after (ctx, curr_func_item, call_insn, new_insn);
    call_insn->ops[i + 2] = new_insn->ops[1];
    if ((ext_code = get_ext_code (proto->res_types[i])) != MIR_INVALID_INSN) {
      MIR_insert_insn_after (ctx, curr_func_item, new_insn,
                             MIR_new_insn (ctx, ext_code, ret_reg_op, ret_reg_op));
      new_insn = DLIST_NEXT (MIR_insn_t, new_insn);
    }
    create_new_bb_insns (gen_ctx, call_insn, DLIST_NEXT (MIR_insn_t, new_insn), call_insn);
  }
#ifdef _WIN32
  if (block_offset > arg_stack_size) arg_stack_size = block_offset;
#endif
  if (gen_ctx->x86_guest_xmm && call_insn->code == MIR_CALL) {
    size_t spill = (arg_stack_size + 15) / 16 * 16;
    arg_stack_size = spill + 8 * 16;
    if (!reserve_fixed_outgoing_args (gen_ctx, arg_stack_size))
      MIR_get_error_func (ctx) (MIR_hard_reg_error, "guest XMM calls require fixed-SP functions");
    MIR_insn_t save_anchor = DLIST_NEXT (MIR_insn_t, prev_call_insn);
    for (unsigned n = 0; n < 8; ++n) {
      MIR_op_t mem = _MIR_new_var_mem_op (ctx, MIR_T_D, spill + n * 16,
                                        SP_HARD_REG, MIR_NON_VAR, 1);
      MIR_op_t reg = _MIR_new_var_op (ctx, XMM0_HARD_REG + n);
      gen_add_insn_before (gen_ctx, save_anchor,
        _MIR_new_unspec_insn (ctx, 3, MIR_new_int_op (ctx, MOVDQA_CODE), mem, reg));
      gen_add_insn_before (gen_ctx, guest_xmm_restore,
        _MIR_new_unspec_insn (ctx, 3, MIR_new_int_op (ctx, MOVDQA_CODE), reg, mem));
    }
    MIR_op_t live[8];
    for (unsigned n = 0; n < 8; ++n) live[n] = _MIR_new_var_op (ctx, XMM0_HARD_REG + n);
    gen_add_insn_before (gen_ctx, guest_xmm_restore, MIR_new_insn_arr (ctx, MIR_USE, 8, live));
  }
  if (reserve_fixed_outgoing_args (gen_ctx, arg_stack_size)) return;
  if (arg_stack_size != 0) { /* allocate/deallocate stack for args passed on stack */
    arg_stack_size = (arg_stack_size + 15) / 16 * 16; /* make it of several 16 bytes */
    new_insn
      = MIR_new_insn (ctx, MIR_SUB, _MIR_new_var_op (ctx, SP_HARD_REG),
                      _MIR_new_var_op (ctx, SP_HARD_REG), MIR_new_int_op (ctx, arg_stack_size));
    MIR_insert_insn_after (ctx, curr_func_item, prev_call_insn, new_insn);
    next_insn = DLIST_NEXT (MIR_insn_t, new_insn);
    create_new_bb_insns (gen_ctx, prev_call_insn, next_insn, call_insn);
    new_insn
      = MIR_new_insn (ctx, MIR_ADD, _MIR_new_var_op (ctx, SP_HARD_REG),
                      _MIR_new_var_op (ctx, SP_HARD_REG), MIR_new_int_op (ctx, arg_stack_size));
    MIR_insert_insn_after (ctx, curr_func_item, call_insn, new_insn);
    next_insn = DLIST_NEXT (MIR_insn_t, new_insn);
    create_new_bb_insns (gen_ctx, call_insn, next_insn, call_insn);
  }
  if (arg_stack_size != 0) prohibit_omitting_fp (gen_ctx);
}

static float mir_ui2f (uint64_t i) { return (float) i; }
static double mir_ui2d (uint64_t i) { return (double) i; }
static long double mir_ui2ld (uint64_t i) { return (long double) i; }
static int64_t mir_ld2i (long double ld) { return (int64_t) ld; }
static const char *UI2F = "mir.ui2f";
static const char *UI2D = "mir.ui2d";
static const char *UI2LD = "mir.ui2ld";
static const char *LD2I = "mir.ld2i";
static const char *UI2F_P = "mir.ui2f.p";
static const char *UI2D_P = "mir.ui2d.p";
static const char *UI2LD_P = "mir.ui2ld.p";
static const char *LD2I_P = "mir.ld2i.p";

static const char *VA_ARG_P = "mir.va_arg.p";
static const char *VA_ARG = "mir.va_arg";
static const char *VA_BLOCK_ARG_P = "mir.va_block_arg.p";
static const char *VA_BLOCK_ARG = "mir.va_block_arg";

static void get_builtin (gen_ctx_t gen_ctx, MIR_insn_code_t code, MIR_item_t *proto_item,
                         MIR_item_t *func_import_item) {
  MIR_context_t ctx = gen_ctx->ctx;
  MIR_type_t res_type;

  *func_import_item = *proto_item = NULL; /* to remove uninitialized warning */
  switch (code) {
  case MIR_UI2F:
    res_type = MIR_T_F;
    *proto_item
      = _MIR_builtin_proto (ctx, curr_func_item->module, UI2F_P, 1, &res_type, 1, MIR_T_I64, "v");
    *func_import_item = _MIR_builtin_func (ctx, curr_func_item->module, UI2F, mir_ui2f);
    break;
  case MIR_UI2D:
    res_type = MIR_T_D;
    *proto_item
      = _MIR_builtin_proto (ctx, curr_func_item->module, UI2D_P, 1, &res_type, 1, MIR_T_I64, "v");
    *func_import_item = _MIR_builtin_func (ctx, curr_func_item->module, UI2D, mir_ui2d);
    break;
  case MIR_UI2LD:
    res_type = MIR_T_LD;
    *proto_item
      = _MIR_builtin_proto (ctx, curr_func_item->module, UI2LD_P, 1, &res_type, 1, MIR_T_I64, "v");
    *func_import_item = _MIR_builtin_func (ctx, curr_func_item->module, UI2LD, mir_ui2ld);
    break;
  case MIR_LD2I:
    res_type = MIR_T_I64;
    *proto_item
      = _MIR_builtin_proto (ctx, curr_func_item->module, LD2I_P, 1, &res_type, 1, MIR_T_LD, "v");
    *func_import_item = _MIR_builtin_func (ctx, curr_func_item->module, LD2I, mir_ld2i);
    break;
  case MIR_VA_ARG:
    res_type = MIR_T_I64;
    *proto_item = _MIR_builtin_proto (ctx, curr_func_item->module, VA_ARG_P, 1, &res_type, 2,
                                      MIR_T_I64, "va", MIR_T_I64, "type");
    *func_import_item = _MIR_builtin_func (ctx, curr_func_item->module, VA_ARG, va_arg_builtin);
    break;
  case MIR_VA_BLOCK_ARG:
    *proto_item
      = _MIR_builtin_proto (ctx, curr_func_item->module, VA_BLOCK_ARG_P, 0, NULL, 4, MIR_T_I64,
                            "res", MIR_T_I64, "va", MIR_T_I64, "size", MIR_T_I64, "ncase");
    *func_import_item
      = _MIR_builtin_func (ctx, curr_func_item->module, VA_BLOCK_ARG, va_block_arg_builtin);
    break;
  default: assert (FALSE);
  }
}

struct insn_pattern_info {
  int start, num;
};

typedef struct insn_pattern_info insn_pattern_info_t;

DEF_VARR (insn_pattern_info_t);

struct const_ref {
  int call_p;            /* flag that constant from call insn */
  MIR_item_t func_item;  /* non-null for constant representing reference to func item */
  size_t pc;             /* where rel32 address should be in code */
  size_t next_insn_disp; /* displacement of the next insn */
  size_t const_num;
  uint64_t hi; /* the slot's second doubleword (a 128-bit constant's high half) */
};

typedef struct const_ref const_ref_t;
DEF_VARR (const_ref_t);

struct label_ref {
  char abs_addr_p, short_p; /* 8 or 32-bit target */
  size_t label_val_disp, next_insn_disp;
  union {
    MIR_label_t label;
    void *jump_addr; /* absolute addr for BBV */
  } u;
};

typedef struct label_ref label_ref_t;
DEF_VARR (label_ref_t);

struct call_ref {
  MIR_item_t ref_func_item; /* func where the ref is located and referenced func */
  uint8_t *call_addr;       /* addr of rex call disp32(rip) or call *disp32(rip) */
};

typedef struct call_ref call_ref_t;
DEF_VARR (call_ref_t);

struct target_ctx {
  unsigned char alloca_p, block_arg_func_p, leaf_p, keep_fp_p, fixed_sp_p;
  size_t outgoing_args_size;
  int start_sp_from_bp_offset;
  MIR_insn_t temp_jump;
  int temp_jump_pat_ind;
  VARR (int) * pattern_indexes, *insn_pattern_indexes;
  VARR (insn_pattern_info_t) * insn_pattern_info;
  VARR (uint8_t) * result_code;
  VARR (uint64_t) * const_pool;
  VARR (const_ref_t) * const_refs;
  VARR (label_ref_t) * label_refs;
  VARR (uint64_t) * abs_address_locs;
  VARR (MIR_code_reloc_t) * relocs;
  VARR (call_ref_t) * call_refs;
};

#define fixed_sp_p gen_ctx->target_ctx->fixed_sp_p
#define outgoing_args_size gen_ctx->target_ctx->outgoing_args_size
#define alloca_p gen_ctx->target_ctx->alloca_p
#define block_arg_func_p gen_ctx->target_ctx->block_arg_func_p
#define leaf_p gen_ctx->target_ctx->leaf_p
#define keep_fp_p gen_ctx->target_ctx->keep_fp_p
#define start_sp_from_bp_offset gen_ctx->target_ctx->start_sp_from_bp_offset
#define temp_jump gen_ctx->target_ctx->temp_jump
#define temp_jump_pat_ind gen_ctx->target_ctx->temp_jump_pat_ind
#define pattern_indexes gen_ctx->target_ctx->pattern_indexes
#define insn_pattern_indexes gen_ctx->target_ctx->insn_pattern_indexes
#define insn_pattern_info gen_ctx->target_ctx->insn_pattern_info
#define result_code gen_ctx->target_ctx->result_code
#define const_pool gen_ctx->target_ctx->const_pool
#define const_refs gen_ctx->target_ctx->const_refs
#define label_refs gen_ctx->target_ctx->label_refs
#define abs_address_locs gen_ctx->target_ctx->abs_address_locs
#define relocs gen_ctx->target_ctx->relocs

static void prohibit_omitting_fp (gen_ctx_t gen_ctx) { keep_fp_p = TRUE; }

static int reserve_fixed_outgoing_args (gen_ctx_t gen_ctx, size_t size) {
  if (!fixed_sp_p) return FALSE;
  size = (size + 15) / 16 * 16;
  if (outgoing_args_size < size) outgoing_args_size = size;
  return TRUE;
}

static MIR_disp_t target_get_stack_slot_offset (gen_ctx_t gen_ctx, MIR_type_t type,
                                                MIR_reg_t slot) {
  /* slot is 0, 1, ... */
  if (keep_fp_p)
    return -((MIR_disp_t) (slot + (type == MIR_T_LD || type == MIR_T_V128 ? 2 : 1)) * 8
             + (curr_func_item->u.func->vararg_p ? reg_save_area_size : 0));
  return (MIR_disp_t) (slot * 8 + outgoing_args_size);
}

static MIR_reg_t target_get_stack_slot_base_reg (gen_ctx_t gen_ctx) {
  return keep_fp_p ? FP_HARD_REG : SP_HARD_REG;
}

static int target_valid_mem_offset_p (gen_ctx_t gen_ctx MIR_UNUSED, MIR_type_t type MIR_UNUSED,
                                      MIR_disp_t offset MIR_UNUSED) {
  return TRUE;
}

static void prepend_insn (gen_ctx_t gen_ctx, MIR_insn_t new_insn) {
  MIR_prepend_insn (gen_ctx->ctx, curr_func_item, new_insn);
  create_new_bb_insns (gen_ctx, NULL, DLIST_NEXT (MIR_insn_t, new_insn), NULL);
}

static MIR_reg_t tied_physical (gen_ctx_t gen_ctx, MIR_reg_t reg) {
  const char *name;
  if (reg == MIR_NON_VAR || reg <= MAX_HARD_REG) return reg;
  name = MIR_reg_hard_reg_name (gen_ctx->ctx, reg - MAX_HARD_REG, curr_func_item->u.func);
  return name == NULL ? MIR_NON_VAR : (MIR_reg_t) _MIR_get_hard_reg (gen_ctx->ctx, name);
}

static void target_get_early_clobbered_hard_regs (MIR_insn_t insn, MIR_reg_t *hr1, MIR_reg_t *hr2);

static void target_machinize (gen_ctx_t gen_ctx) {
  MIR_context_t ctx = gen_ctx->ctx;
  MIR_func_t func;
  MIR_type_t type, mem_type, res_type;
  MIR_insn_code_t code, new_insn_code;
  MIR_insn_t insn, next_insn, new_insn;
  MIR_reg_t ret_reg, arg_reg;
  MIR_op_t ret_reg_op, arg_reg_op, mem_op, temp_op;
  size_t i, blk_size, int_arg_num = 0, fp_arg_num = 0, mem_size = spill_space_size;

  assert (curr_func_item->item_type == MIR_func_item);
  func = curr_func_item->u.func;
  bitmap_t pinned = _MIR_get_module_global_var_hard_regs (ctx, curr_func_item->module);
  fixed_sp_p = FALSE;
  if (func->global_vars != NULL)
    for (size_t n = 0; n < VARR_LENGTH (MIR_var_t, func->global_vars); ++n) {
      MIR_reg_t reg = MIR_reg (ctx, VARR_GET (MIR_var_t, func->global_vars, n).name, func);
      const char *name = MIR_reg_hard_reg_name (ctx, reg, func);
      if (name != NULL && strcmp (name, "rbp") == 0) fixed_sp_p = TRUE;
    }
  outgoing_args_size = 0;
  if (fixed_sp_p && (func->vararg_p || func->nargs > 4))
    MIR_get_error_func (ctx) (MIR_hard_reg_error, "tied BP requires a fixed-SP register-argument function");
  block_arg_func_p = FALSE;
  start_sp_from_bp_offset = 8;
  keep_fp_p = func->vararg_p;
  for (i = 0; i < func->nargs; i++) {
    /* Argument extensions is already done in simplify */
    /* Prologue: generate arg_var = hard_reg|stack mem|stack addr ... */
    type = VARR_GET (MIR_var_t, func->vars, i).type;
    blk_size = MIR_blk_type_p (type) ? (VARR_GET (MIR_var_t, func->vars, i).size + 7) / 8 * 8 : 0;
#ifndef _WIN32
    if ((type == MIR_T_BLK + 1 && get_int_arg_reg (int_arg_num) != MIR_NON_VAR
         && (blk_size <= 8 || get_int_arg_reg (int_arg_num + 1) != MIR_NON_VAR))
        || (type == MIR_T_BLK + 2 && get_fp_arg_reg (fp_arg_num) != MIR_NON_VAR
            && (blk_size <= 8 || get_fp_arg_reg (fp_arg_num + 1) != MIR_NON_VAR))) {
      /* all is passed in gprs or fprs */
      MIR_type_t mov_type = type == MIR_T_BLK + 1 ? MIR_T_I64 : MIR_T_D;
      MIR_insn_code_t mov_code1, mov_code2;
      MIR_reg_t reg2, reg1 = get_arg_reg (mov_type, &int_arg_num, &fp_arg_num, &mov_code1);

      assert (blk_size <= 16);
      if (blk_size > 8) {
        reg2 = get_arg_reg (mov_type, &int_arg_num, &fp_arg_num, &mov_code2);
        new_insn = MIR_new_insn (ctx, mov_code1,
                                 _MIR_new_var_mem_op (ctx, mov_type, 8, i + MAX_HARD_REG + 1,
                                                      MIR_NON_VAR, 1),
                                 _MIR_new_var_op (ctx, reg2));
        prepend_insn (gen_ctx, new_insn);
      }
      new_insn = MIR_new_insn (ctx, mov_code1,
                               _MIR_new_var_mem_op (ctx, mov_type, 0, i + MAX_HARD_REG + 1,
                                                    MIR_NON_VAR, 1),
                               _MIR_new_var_op (ctx, reg1));
      prepend_insn (gen_ctx, new_insn);
      new_insn = MIR_new_insn (ctx, MIR_ALLOCA, _MIR_new_var_op (ctx, i + MAX_HARD_REG + 1),
                               MIR_new_int_op (ctx, blk_size));
      prepend_insn (gen_ctx, new_insn);
      continue;
    } else if ((type == MIR_T_BLK + 3 || type == MIR_T_BLK + 4)
               && get_int_arg_reg (int_arg_num) != MIR_NON_VAR
               && get_fp_arg_reg (fp_arg_num) != MIR_NON_VAR) {
      /* gpr and then fpr or fpr and then gpr */
      MIR_type_t mov_type1 = type == MIR_T_BLK + 3 ? MIR_T_I64 : MIR_T_D;
      MIR_type_t mov_type2 = type == MIR_T_BLK + 3 ? MIR_T_D : MIR_T_I64;
      MIR_insn_code_t mov_code1, mov_code2;
      MIR_reg_t reg1 = get_arg_reg (mov_type1, &int_arg_num, &fp_arg_num, &mov_code1);
      MIR_reg_t reg2 = get_arg_reg (mov_type2, &int_arg_num, &fp_arg_num, &mov_code2);

      assert (blk_size > 8 && blk_size <= 16);
      new_insn = MIR_new_insn (ctx, mov_code2,
                               _MIR_new_var_mem_op (ctx, mov_type2, 8, i + MAX_HARD_REG + 1,
                                                    MIR_NON_VAR, 1),
                               _MIR_new_var_op (ctx, reg2));
      prepend_insn (gen_ctx, new_insn);
      new_insn = MIR_new_insn (ctx, mov_code1,
                               _MIR_new_var_mem_op (ctx, mov_type1, 0, i + MAX_HARD_REG + 1,
                                                    MIR_NON_VAR, 1),
                               _MIR_new_var_op (ctx, reg1));
      prepend_insn (gen_ctx, new_insn);
      new_insn = MIR_new_insn (ctx, MIR_ALLOCA, _MIR_new_var_op (ctx, i + MAX_HARD_REG + 1),
                               MIR_new_int_op (ctx, blk_size));
      prepend_insn (gen_ctx, new_insn);
      continue;
    }
#endif
    int blk_p = MIR_blk_type_p (type);
#ifdef _WIN32
    if (blk_p && blk_size > 8) { /* just address */
      blk_p = FALSE;
      type = MIR_T_I64;
    }
#endif
    if (blk_p) {
      keep_fp_p = block_arg_func_p = TRUE;
#ifdef _WIN32
      assert (blk_size <= 8);
      if ((arg_reg = get_arg_reg (MIR_T_I64, &int_arg_num, &fp_arg_num, &new_insn_code))
          == MIR_NON_VAR) {
        new_insn
          = MIR_new_insn (ctx, MIR_ADD, _MIR_new_var_op (ctx, (MIR_reg_t) (i + MAX_HARD_REG + 1)),
                          _MIR_new_var_op (ctx, FP_HARD_REG),
                          MIR_new_int_op (ctx, mem_size + 8 /* ret */
                                                 + start_sp_from_bp_offset));
        mem_size += 8;
      } else { /* put reg into spill space and use its address: prepend in reverse order:  */
        int disp = (int) (mem_size + 8 /* ret */ + start_sp_from_bp_offset - spill_space_size
                          + 8 * get_int_arg_reg_num (arg_reg));
        new_insn
          = MIR_new_insn (ctx, MIR_ADD, _MIR_new_var_op (ctx, (MIR_reg_t) (i + MAX_HARD_REG + 1)),
                          _MIR_new_var_op (ctx, FP_HARD_REG), MIR_new_int_op (ctx, disp));
        prepend_insn (gen_ctx, new_insn);
        arg_reg_op = _MIR_new_var_op (ctx, arg_reg);
        mem_op = _MIR_new_var_mem_op (ctx, MIR_T_I64, disp, FP_HARD_REG, MIR_NON_VAR, 1);
        new_insn = MIR_new_insn (ctx, MIR_MOV, mem_op, arg_reg_op);
      }
#else
      new_insn = MIR_new_insn (ctx, MIR_ADD, _MIR_new_var_op (ctx, i + MAX_HARD_REG + 1),
                               _MIR_new_var_op (ctx, FP_HARD_REG),
                               MIR_new_int_op (ctx, mem_size + 8 /* ret addr */
                                                      + start_sp_from_bp_offset));
      mem_size += blk_size;
#endif
      prepend_insn (gen_ctx, new_insn);
    } else if ((arg_reg = get_arg_reg (type, &int_arg_num, &fp_arg_num, &new_insn_code))
               != MIR_NON_VAR) {
      arg_reg_op = _MIR_new_var_op (ctx, arg_reg);
      new_insn
        = MIR_new_insn (ctx, new_insn_code,
                        _MIR_new_var_op (ctx, (MIR_reg_t) (i + MAX_HARD_REG + 1)), arg_reg_op);
      prepend_insn (gen_ctx, new_insn);
    } else {
      /* arg is on the stack */
      keep_fp_p = block_arg_func_p = TRUE;
      mem_type = type == MIR_T_F || type == MIR_T_D || type == MIR_T_LD ? type : MIR_T_I64;
      new_insn_code = (type == MIR_T_F    ? MIR_FMOV
                       : type == MIR_T_D  ? MIR_DMOV
                       : type == MIR_T_LD ? MIR_LDMOV
                                          : MIR_MOV);
#ifndef _WIN32
      /* the caller's 16-byte aligned slot for a long double (see the call
         side): the incoming argument area starts 16-byte aligned */
      if (type == MIR_T_LD) mem_size = (mem_size + 15) / 16 * 16;
#endif
      mem_op = _MIR_new_var_mem_op (ctx, mem_type,
                                    mem_size + 8 /* ret */
                                      + start_sp_from_bp_offset,
                                    FP_HARD_REG, MIR_NON_VAR, 1);
      new_insn = MIR_new_insn (ctx, new_insn_code,
                               _MIR_new_var_op (ctx, (MIR_reg_t) (i + MAX_HARD_REG + 1)), mem_op);
      prepend_insn (gen_ctx, new_insn);
      mem_size += type == MIR_T_LD ? 16 : 8;
    }
  }
  alloca_p = FALSE;
  leaf_p = TRUE;
  for (insn = DLIST_HEAD (MIR_insn_t, func->insns); insn != NULL; insn = next_insn) {
    next_insn = DLIST_NEXT (MIR_insn_t, insn);
    code = insn->code;
    MIR_reg_t pin_save[16], pin_output[16], pin_dest[16];
    unsigned protect = 0;
    for (unsigned h = 0; h < 16; ++h) pin_save[h] = pin_output[h] = pin_dest[h] = MIR_NON_VAR;
    if (code == MIR_CALL || code == MIR_INLINE || code == MIR_INLAY) {
      for (unsigned h = 0; h < 16; ++h)
        if (target_call_used_hard_reg_p (h, MIR_T_I64)) protect |= 1u << h;
    } else if (code == MIR_LSH || code == MIR_RSH || code == MIR_URSH
               || code == MIR_LSHS || code == MIR_RSHS || code == MIR_URSHS) {
      protect = 1u << CX_HARD_REG;
    } else if (code == MIR_DIV || code == MIR_UDIV || code == MIR_DIVS || code == MIR_UDIVS
               || code == MIR_MOD || code == MIR_UMOD || code == MIR_MODS || code == MIR_UMODS
               || code == MIR_UMULO || code == MIR_UMULOS || code == MIR_UMULH || code == MIR_SMULH) {
      protect = (1u << AX_HARD_REG) | (1u << DX_HARD_REG);
    }
    MIR_reg_t early1, early2;
    target_get_early_clobbered_hard_regs (insn, &early1, &early2);
    if (early1 < 16) protect |= 1u << early1;
    if (early2 < 16) protect |= 1u << early2;
    for (unsigned h = 0; h < 16; ++h) {
      if (!(protect & (1u << h)) || pinned == NULL || !bitmap_bit_p (pinned, h)) continue;
      pin_save[h] = gen_new_temp_reg (gen_ctx, MIR_T_I64, func);
      gen_mov (gen_ctx, insn, MIR_MOV, _MIR_new_var_op (ctx, pin_save[h]), _MIR_new_var_op (ctx, h));
    }
    for (size_t n = 0; n < MIR_insn_nops (ctx, insn); ++n) {
      MIR_op_t *op = &insn->ops[n];
      int out;
      MIR_insn_op_mode (ctx, insn, n, &out);
      if (op->mode == MIR_OP_VAR) {
        MIR_reg_t h = tied_physical (gen_ctx, op->u.var);
        if (h >= 16 || pin_save[h] == MIR_NON_VAR) continue;
        if (!out) op->u.var = pin_save[h];
        else {
          pin_dest[h] = op->u.var;
          op->u.var = pin_output[h] = gen_new_temp_reg (gen_ctx, MIR_T_I64, func);
        }
      } else if (op->mode == MIR_OP_VAR_MEM) {
        MIR_reg_t h = tied_physical (gen_ctx, op->u.var_mem.base);
        if (h < 16 && pin_save[h] != MIR_NON_VAR) op->u.var_mem.base = pin_save[h];
        h = tied_physical (gen_ctx, op->u.var_mem.index);
        if (h < 16 && pin_save[h] != MIR_NON_VAR) op->u.var_mem.index = pin_save[h];
      }
    }
    switch (code) {
    case MIR_VBSL: {
      MIR_op_t t = _MIR_new_var_op (ctx, gen_new_temp_reg (gen_ctx, MIR_T_V128, func));
      gen_add_insn_before (gen_ctx, insn, MIR_new_insn (ctx, MIR_VXOR, t, insn->ops[2], insn->ops[3]));
      gen_add_insn_before (gen_ctx, insn, MIR_new_insn (ctx, MIR_VAND, t, t, insn->ops[1]));
      gen_add_insn_before (gen_ctx, insn, MIR_new_insn (ctx, MIR_VXOR, insn->ops[0], t, insn->ops[3]));
      gen_delete_insn (gen_ctx, insn);
      break;
    }
    case MIR_UI2F:
    case MIR_UI2D:
    case MIR_UI2LD:
    case MIR_LD2I: {
      /* Use a builtin func call: mov freg, func ref; call proto, freg, res_reg, op_reg */
      MIR_item_t proto_item, func_import_item;
      MIR_op_t freg_op, res_reg_op = insn->ops[0], op_reg_op = insn->ops[1], ops[4];

      get_builtin (gen_ctx, code, &proto_item, &func_import_item);
      assert (res_reg_op.mode == MIR_OP_VAR && op_reg_op.mode == MIR_OP_VAR);
      freg_op
        = _MIR_new_var_op (ctx, gen_new_temp_reg (gen_ctx, MIR_T_I64, curr_func_item->u.func));
      next_insn = new_insn
        = MIR_new_insn (ctx, MIR_MOV, freg_op, MIR_new_ref_op (ctx, func_import_item));
      gen_add_insn_before (gen_ctx, insn, new_insn);
      ops[0] = MIR_new_ref_op (ctx, proto_item);
      ops[1] = freg_op;
      ops[2] = res_reg_op;
      ops[3] = op_reg_op;
      new_insn = MIR_new_insn_arr (ctx, MIR_CALL, 4, ops);
      gen_add_insn_before (gen_ctx, insn, new_insn);
      gen_delete_insn (gen_ctx, insn);
      break;
    }
    case MIR_VA_START: {
      MIR_op_t treg_op
        = _MIR_new_var_op (ctx, gen_new_temp_reg (gen_ctx, MIR_T_I64, curr_func_item->u.func));
      MIR_op_t va_op = insn->ops[0];
      MIR_reg_t va_reg;
#ifndef _WIN32
      /* Use the arg passing state left by the prologue walk above: it is the
         only way to agree with the actual layout (register classes of block
         args, 8-byte rounding of memory-passed blocks, reg exhaustion). */
      int gp_offset = (int) (int_arg_num > 6 ? 48 : int_arg_num * 8);
      int fp_offset = (int) (48 + (fp_arg_num > 8 ? 128 : fp_arg_num * 16));
      int64_t mem_offset = (int64_t) (mem_size - spill_space_size);

      assert (func->vararg_p && va_op.mode == MIR_OP_VAR);
      va_reg = va_op.u.var;
      /* Insns can be not simplified as soon as they match a machine insn.  */
      /* mem32[va_reg] = gp_offset; mem32[va_reg] = fp_offset */
      gen_mov (gen_ctx, insn, MIR_MOV,
               _MIR_new_var_mem_op (ctx, MIR_T_U32, 0, va_reg, MIR_NON_VAR, 1),
               MIR_new_int_op (ctx, gp_offset));
      next_insn = DLIST_PREV (MIR_insn_t, insn);
      gen_mov (gen_ctx, insn, MIR_MOV,
               _MIR_new_var_mem_op (ctx, MIR_T_U32, 4, va_reg, MIR_NON_VAR, 1),
               MIR_new_int_op (ctx, fp_offset));
      /* overflow_arg_area_reg: treg = start sp + 8 + mem_offset; mem64[va_reg + 8] = treg */
      new_insn
        = MIR_new_insn (ctx, MIR_ADD, treg_op, _MIR_new_var_op (ctx, FP_HARD_REG),
                        MIR_new_int_op (ctx, 8 /*ret*/ + mem_offset + start_sp_from_bp_offset));
      gen_add_insn_before (gen_ctx, insn, new_insn);
      gen_mov (gen_ctx, insn, MIR_MOV,
               _MIR_new_var_mem_op (ctx, MIR_T_I64, 8, va_reg, MIR_NON_VAR, 1), treg_op);
      /* reg_save_area: treg = start sp - reg_save_area_size; mem64[va_reg + 16] = treg */
      new_insn = MIR_new_insn (ctx, MIR_ADD, treg_op, _MIR_new_var_op (ctx, FP_HARD_REG),
                               MIR_new_int_op (ctx, -reg_save_area_size));
      gen_add_insn_before (gen_ctx, insn, new_insn);
      gen_mov (gen_ctx, insn, MIR_MOV,
               _MIR_new_var_mem_op (ctx, MIR_T_I64, 16, va_reg, MIR_NON_VAR, 1), treg_op);
#else
      /* init va_list */
      mem_size = 8 /*ret*/ + start_sp_from_bp_offset + func->nargs * 8;
      new_insn = MIR_new_insn (ctx, MIR_ADD, treg_op, _MIR_new_var_op (ctx, FP_HARD_REG),
                               MIR_new_int_op (ctx, mem_size));
      gen_add_insn_before (gen_ctx, insn, new_insn);
      va_reg = va_op.u.var;
      gen_mov (gen_ctx, insn, MIR_MOV,
               _MIR_new_var_mem_op (ctx, MIR_T_I64, 0, va_reg, MIR_NON_VAR, 1), treg_op);
#endif
      gen_delete_insn (gen_ctx, insn);
      break;
    }
    case MIR_VA_END: /* do nothing */ gen_delete_insn (gen_ctx, insn); break;
    case MIR_VA_ARG:
    case MIR_VA_BLOCK_ARG: {
      /* Use a builtin func call:
         mov func_reg, func ref; [mov reg3, type;] call proto, func_reg, res_reg, va_reg,
         reg3 */
      MIR_item_t proto_item, func_import_item;
      MIR_op_t ops[6], func_reg_op, reg_op3;
      MIR_op_t res_reg_op = insn->ops[0], va_reg_op = insn->ops[1], op3 = insn->ops[2];

      get_builtin (gen_ctx, code, &proto_item, &func_import_item);
      assert (res_reg_op.mode == MIR_OP_VAR && va_reg_op.mode == MIR_OP_VAR
              && op3.mode == (code == MIR_VA_ARG ? MIR_OP_VAR_MEM : MIR_OP_VAR));
      func_reg_op = _MIR_new_var_op (ctx, gen_new_temp_reg (gen_ctx, MIR_T_I64, func));
      reg_op3 = _MIR_new_var_op (ctx, gen_new_temp_reg (gen_ctx, MIR_T_I64, func));
      next_insn = new_insn
        = MIR_new_insn (ctx, MIR_MOV, func_reg_op, MIR_new_ref_op (ctx, func_import_item));
      gen_add_insn_before (gen_ctx, insn, new_insn);
      if (code == MIR_VA_ARG) {
        new_insn = MIR_new_insn (ctx, MIR_MOV, reg_op3,
                                 MIR_new_int_op (ctx, (int64_t) op3.u.var_mem.type));
        op3 = reg_op3;
        gen_add_insn_before (gen_ctx, insn, new_insn);
      }
      ops[0] = MIR_new_ref_op (ctx, proto_item);
      ops[1] = func_reg_op;
      ops[2] = res_reg_op;
      ops[3] = va_reg_op;
      ops[4] = op3;
      if (code == MIR_VA_BLOCK_ARG) ops[5] = insn->ops[3];
      new_insn = MIR_new_insn_arr (ctx, MIR_CALL, code == MIR_VA_ARG ? 5 : 6, ops);
      gen_add_insn_before (gen_ctx, insn, new_insn);
      gen_delete_insn (gen_ctx, insn);
      break;
    }
    case MIR_ALLOCA:
      if (fixed_sp_p)
        MIR_get_error_func (ctx) (MIR_hard_reg_error, "tied BP does not permit dynamic stack allocation");
      keep_fp_p = alloca_p = TRUE; break;
    case MIR_RET: {
      /* In simplify we already transformed code for one return insn
         and added extension in return (if any).  */
      uint32_t n_iregs = 0, n_xregs = 0, n_fregs = 0;

#ifdef _WIN32
      if (curr_func_item->u.func->nres > 1)
        (*MIR_get_error_func (ctx)) (MIR_ret_error,
                                     "Windows x86-64 doesn't support multiple return values");
#endif
      assert (curr_func_item->u.func->nres == MIR_insn_nops (ctx, insn));
      for (size_t nres = 0; nres < curr_func_item->u.func->nres; nres++) {
        res_type = curr_func_item->u.func->res_types[nres];
        if ((res_type == MIR_T_F || res_type == MIR_T_D) && n_xregs < 2) {
          new_insn_code = res_type == MIR_T_F ? MIR_FMOV : MIR_DMOV;
          ret_reg = n_xregs++ == 0 ? XMM0_HARD_REG : XMM1_HARD_REG;
        } else if (res_type == MIR_T_LD && n_fregs < 2) {  // ???
          new_insn_code = MIR_LDMOV;
          ret_reg = n_fregs == 0 ? ST0_HARD_REG : ST1_HARD_REG;
          n_fregs++;
        } else if (n_iregs < 2) {
          new_insn_code = MIR_MOV;
          ret_reg = n_iregs++ == 0 ? AX_HARD_REG : DX_HARD_REG;
        } else {
          (*MIR_get_error_func (ctx)) (MIR_ret_error,
                                       "x86-64 can not handle this combination of return values");
        }
        ret_reg_op = _MIR_new_var_op (ctx, ret_reg);
        new_insn = MIR_new_insn (ctx, new_insn_code, ret_reg_op, insn->ops[nres]);
        gen_add_insn_before (gen_ctx, insn, new_insn);
        insn->ops[nres] = ret_reg_op;
      }
      break;
    }
    case MIR_LSH:
    case MIR_RSH:
    case MIR_URSH:
    case MIR_LSHS:
    case MIR_RSHS:
    case MIR_URSHS: {
      /* We can access only cl as shift register: */
      MIR_op_t creg_op = _MIR_new_var_op (ctx, CX_HARD_REG);

      new_insn = MIR_new_insn (ctx, MIR_MOV, creg_op, insn->ops[2]);
      gen_add_insn_before (gen_ctx, insn, new_insn);
      insn->ops[2] = creg_op;
      break;
    }
    case MIR_UMULO:
    case MIR_UMULOS: {
      /* We can use only ax as zero and the 1st operand: */
      MIR_op_t areg_op = _MIR_new_var_op (ctx, AX_HARD_REG);

      new_insn = MIR_new_insn (ctx, MIR_MOV, areg_op, insn->ops[1]);
      gen_add_insn_before (gen_ctx, insn, new_insn);
      new_insn = MIR_new_insn (ctx, MIR_MOV, insn->ops[0], areg_op);
      gen_add_insn_after (gen_ctx, insn, new_insn);
      insn->ops[0] = insn->ops[1] = areg_op;
      break;
    }
    case MIR_DIV:
    case MIR_UDIV:
    case MIR_DIVS:
    case MIR_UDIVS: {
      /* Divide uses ax/dx as operands: */
      MIR_op_t areg_op = _MIR_new_var_op (ctx, AX_HARD_REG);

      new_insn = MIR_new_insn (ctx, MIR_MOV, areg_op, insn->ops[1]);
      gen_add_insn_before (gen_ctx, insn, new_insn);
      new_insn = MIR_new_insn (ctx, MIR_MOV, insn->ops[0], areg_op);
      gen_add_insn_after (gen_ctx, insn, new_insn);
      insn->ops[0] = insn->ops[1] = areg_op;
      break;
    }
    case MIR_CASAL:
    case MIR_CASALS: {
      /* lock cmpxchg: the expected value in rax, the old one back in it. */
      MIR_op_t areg_op = _MIR_new_var_op (ctx, AX_HARD_REG);

      new_insn = MIR_new_insn (ctx, MIR_MOV, areg_op, insn->ops[1]);
      gen_add_insn_before (gen_ctx, insn, new_insn);
      insn->ops[1] = areg_op;
      new_insn = MIR_new_insn (ctx, MIR_MOV, insn->ops[0], areg_op);
      gen_add_insn_after (gen_ctx, insn, new_insn);
      insn->ops[0] = areg_op;
      break;
    }
    case MIR_MOD:
    case MIR_UMOD:
    case MIR_MODS:
    case MIR_UMODS:
    case MIR_UMULH:
    case MIR_SMULH: {
      /* Divide uses ax/dx as operands: */
      MIR_op_t areg_op = _MIR_new_var_op (ctx, AX_HARD_REG);
      MIR_op_t dreg_op = _MIR_new_var_op (ctx, DX_HARD_REG);

      new_insn = MIR_new_insn (ctx, MIR_MOV, areg_op, insn->ops[1]);
      gen_add_insn_before (gen_ctx, insn, new_insn);
      insn->ops[1] = areg_op;
      new_insn = MIR_new_insn (ctx, MIR_MOV, insn->ops[0], dreg_op);
      gen_add_insn_after (gen_ctx, insn, new_insn);
      insn->ops[0] = dreg_op;
      break;
    }
    case MIR_EQ:
    case MIR_NE:
    case MIR_LT:
    case MIR_ULT:
    case MIR_LE:
    case MIR_ULE:
    case MIR_GT:
    case MIR_UGT:
    case MIR_GE:
    case MIR_UGE:
    case MIR_EQS:
    case MIR_NES:
    case MIR_LTS:
    case MIR_ULTS:
    case MIR_LES:
    case MIR_ULES:
    case MIR_GTS:
    case MIR_UGTS:
    case MIR_GES:
    case MIR_UGES:
    case MIR_FEQ:
    case MIR_FNE:
    case MIR_FLT:
    case MIR_FLE:
    case MIR_FGT:
    case MIR_FGE:
    case MIR_DEQ:
    case MIR_DNE:
    case MIR_DLT:
    case MIR_DLE:
    case MIR_DGT:
    case MIR_DGE: {
      new_insn = MIR_new_insn (ctx, MIR_UEXT8, insn->ops[0], insn->ops[0]);
      gen_add_insn_after (gen_ctx, insn, new_insn);
      /* Following conditional branches are changed to correctly process unordered numbers: */
      switch (code) {
      case MIR_FLT:
        SWAP (insn->ops[1], insn->ops[2], temp_op);
        insn->code = MIR_FGT;
        break;
      case MIR_FLE:
        SWAP (insn->ops[1], insn->ops[2], temp_op);
        insn->code = MIR_FGE;
        break;
      case MIR_DLT:
        SWAP (insn->ops[1], insn->ops[2], temp_op);
        insn->code = MIR_DGT;
        break;
      case MIR_DLE:
        SWAP (insn->ops[1], insn->ops[2], temp_op);
        insn->code = MIR_DGE;
        break;
      default: break; /* do nothing */
      }
      break;
    }
    /* Following conditional branches are changed to correctly process unordered numbers: */
    case MIR_LDLT:
      SWAP (insn->ops[1], insn->ops[2], temp_op);
      insn->code = MIR_LDGT;
      break;
    case MIR_LDLE:
      SWAP (insn->ops[1], insn->ops[2], temp_op);
      insn->code = MIR_LDGE;
      break;
    case MIR_FBLT:
      SWAP (insn->ops[1], insn->ops[2], temp_op);
      insn->code = MIR_FBGT;
      break;
    case MIR_FBLE:
      SWAP (insn->ops[1], insn->ops[2], temp_op);
      insn->code = MIR_FBGE;
      break;
    case MIR_DBLT:
      SWAP (insn->ops[1], insn->ops[2], temp_op);
      insn->code = MIR_DBGT;
      break;
    case MIR_DBLE:
      SWAP (insn->ops[1], insn->ops[2], temp_op);
      insn->code = MIR_DBGE;
      break;
    case MIR_LDBLT:
      SWAP (insn->ops[1], insn->ops[2], temp_op);
      insn->code = MIR_LDBGT;
      break;
    case MIR_LDBLE:
      SWAP (insn->ops[1], insn->ops[2], temp_op);
      insn->code = MIR_LDBGE;
      break;
    default:
      if (MIR_call_code_p (code)) {
        machinize_call (gen_ctx, insn);
        leaf_p = FALSE;
      }
      break;
    }
    for (unsigned h = 0; h < 16; ++h) {
      if (pin_save[h] == MIR_NON_VAR) continue;
      gen_mov (gen_ctx, next_insn, MIR_MOV, _MIR_new_var_op (ctx, h), _MIR_new_var_op (ctx, pin_save[h]));
    }
    for (unsigned h = 0; h < 16; ++h) {
      if (pin_output[h] == MIR_NON_VAR) continue;
      gen_mov (gen_ctx, next_insn, MIR_MOV, _MIR_new_var_op (ctx, pin_dest[h]), _MIR_new_var_op (ctx, pin_output[h]));
    }
  }
}

static void isave (gen_ctx_t gen_ctx, MIR_insn_t anchor, int disp, MIR_reg_t hard_reg) {
  MIR_context_t ctx = gen_ctx->ctx;

  gen_mov (gen_ctx, anchor, MIR_MOV,
           _MIR_new_var_mem_op (ctx, MIR_T_I64, disp, SP_HARD_REG, MIR_NON_VAR, 1),
           _MIR_new_var_op (ctx, hard_reg));
}

static void dsave (gen_ctx_t gen_ctx, MIR_insn_t anchor, int disp, MIR_reg_t hard_reg) {
  MIR_context_t ctx = gen_ctx->ctx;

  gen_mov (gen_ctx, anchor, MIR_DMOV,
           _MIR_new_var_mem_op (ctx, MIR_T_D, disp, SP_HARD_REG, MIR_NON_VAR, 1),
           _MIR_new_var_op (ctx, hard_reg));
}

/* A register the frame keeps for the caller: in a preserve-none JRET function (the 360 JIT's MIR
   tier: entered by a jump, left by one) only rbp, which clang's preserve-none keeps (rsp and rbp):
   the C handlers it jumps into return through frames that hold rbp. */
static int x86_frame_preserved_reg_p (gen_ctx_t gen_ctx, MIR_reg_t reg) {
  MIR_func_t func = curr_func_item->u.func;
  if (func->aarch64_preserve_none_p && func->jret_p) return reg == BP_HARD_REG;
  return !target_call_used_hard_reg_p (reg, MIR_T_UNDEF);
}

static void target_make_prolog_epilog (gen_ctx_t gen_ctx, bitmap_t used_hard_regs,
                                       size_t stack_slots_num) {
  MIR_context_t ctx = gen_ctx->ctx;
  MIR_func_t func;
  MIR_insn_t anchor, new_insn;
  MIR_op_t sp_reg_op, fp_reg_op;
#ifdef MIR_NO_RED_ZONE_ABI
  MIR_op_t temp_reg_op;
#endif
  MIR_reg_t base_reg;
  int64_t bp_saved_reg_offset, offset;
  size_t i, service_area_size, saved_hard_regs_size, stack_slots_size, block_size;

  assert (curr_func_item->item_type == MIR_func_item);
  func = curr_func_item->u.func;
  for (i = saved_hard_regs_size = 0; i <= R15_HARD_REG; i++)
    if (x86_frame_preserved_reg_p (gen_ctx, (MIR_reg_t) i)
        && bitmap_bit_p (used_hard_regs, i))
      saved_hard_regs_size += 8;
#ifdef _WIN32
  for (; i <= XMM15_HARD_REG; i++)
    if (x86_frame_preserved_reg_p (gen_ctx, (MIR_reg_t) i)
        && !(gen_ctx->x86_guest_xmm && i < XMM8_HARD_REG)
        && bitmap_bit_p (used_hard_regs, i))
      saved_hard_regs_size += 16;
#endif
  if (leaf_p && !alloca_p && !block_arg_func_p && saved_hard_regs_size == 0 && !func->vararg_p
      && stack_slots_num == 0)
    return;
  anchor = DLIST_HEAD (MIR_insn_t, func->insns);
  sp_reg_op = _MIR_new_var_op (ctx, SP_HARD_REG);
  if (keep_fp_p) {
    fp_reg_op = _MIR_new_var_op (ctx, FP_HARD_REG);
#ifdef MIR_NO_RED_ZONE_ABI
    temp_reg_op = _MIR_new_var_op (ctx, TEMP_INT_HARD_REG1);
#endif
    /* Prologue: */
#ifdef MIR_NO_RED_ZONE_ABI
    new_insn = MIR_new_insn (ctx, MIR_ADD, temp_reg_op, sp_reg_op, MIR_new_int_op (ctx, -8));
    gen_add_insn_before (gen_ctx, anchor, new_insn); /* temp = sp - 8 */
#else
    new_insn = MIR_new_insn (ctx, MIR_MOV,
                             _MIR_new_var_mem_op (ctx, MIR_T_I64, -8, SP_HARD_REG, MIR_NON_VAR, 1),
                             fp_reg_op);
    gen_add_insn_before (gen_ctx, anchor, new_insn); /* -8(sp) = bp */
    /* Use add for matching LEA: */
    new_insn = MIR_new_insn (ctx, MIR_ADD, fp_reg_op, sp_reg_op, MIR_new_int_op (ctx, -8));
    gen_add_insn_before (gen_ctx, anchor, new_insn); /* bp = sp - 8 */
#endif
  }
#ifdef _WIN32
  if (func->vararg_p) { /* filling spill space */
    assert (keep_fp_p);
    for (i = 0, offset = 16 /* ret & bp */; i < 4; i++, offset += 8)
      gen_mov (gen_ctx, anchor, MIR_MOV,
               _MIR_new_var_mem_op (ctx, MIR_T_I64, offset, FP_HARD_REG, MIR_NON_VAR, 1),
               _MIR_new_var_op (ctx, get_int_arg_reg (i)));
  }
#endif
  service_area_size = func->vararg_p ? reg_save_area_size : 0;
  /* A preserve-none JRET function is entered as a called one is (rsp 8 mod 16): jumped to from code
     that was called. */
  if (!func->jret_p || func->aarch64_preserve_none_p) service_area_size += 8;
  else if (keep_fp_p) {
    service_area_size += 16;
  }
  stack_slots_size = stack_slots_num * 8 + outgoing_args_size;
  if (!keep_fp_p) stack_slots_size = (stack_slots_size + 15) / 16 * 16;
  /* stack slots, and saved regs as multiple of 16 bytes: */
  block_size = (stack_slots_size + saved_hard_regs_size + 15) / 16 * 16;
  new_insn = MIR_new_insn (ctx, MIR_SUB, sp_reg_op, sp_reg_op,
                           MIR_new_int_op (ctx, block_size + service_area_size));
  gen_add_insn_before (gen_ctx, anchor, new_insn); /* sp -= block size + service_area_size */
  bp_saved_reg_offset = block_size;
#ifdef MIR_NO_RED_ZONE_ABI
  if (keep_fp_p) {
    new_insn
      = MIR_new_insn (ctx, MIR_MOV,
                      _MIR_new_var_mem_op (ctx, MIR_T_I64, block_size + service_area_size - 8,
                                           SP_HARD_REG, MIR_NON_VAR, 1),
                      fp_reg_op);
    gen_add_insn_before (gen_ctx, anchor, new_insn); /* -8(old sp) = bp */
    new_insn = MIR_new_insn (ctx, MIR_MOV, fp_reg_op, temp_reg_op);
    gen_add_insn_before (gen_ctx, anchor, new_insn); /* bp = temp */
  }
#endif
#ifndef _WIN32
  if (func->vararg_p) {
    offset = block_size;
    isave (gen_ctx, anchor, offset, DI_HARD_REG);
    isave (gen_ctx, anchor, offset + 8, SI_HARD_REG);
    isave (gen_ctx, anchor, offset + 16, DX_HARD_REG);
    isave (gen_ctx, anchor, offset + 24, CX_HARD_REG);
    isave (gen_ctx, anchor, offset + 32, R8_HARD_REG);
    isave (gen_ctx, anchor, offset + 40, R9_HARD_REG);
    dsave (gen_ctx, anchor, offset + 48, XMM0_HARD_REG);
    dsave (gen_ctx, anchor, offset + 64, XMM1_HARD_REG);
    dsave (gen_ctx, anchor, offset + 80, XMM2_HARD_REG);
    dsave (gen_ctx, anchor, offset + 96, XMM3_HARD_REG);
    dsave (gen_ctx, anchor, offset + 112, XMM4_HARD_REG);
    dsave (gen_ctx, anchor, offset + 128, XMM5_HARD_REG);
    dsave (gen_ctx, anchor, offset + 144, XMM6_HARD_REG);
    dsave (gen_ctx, anchor, offset + 160, XMM7_HARD_REG);
    bp_saved_reg_offset += reg_save_area_size;
  }
#endif
  /* Saving callee saved hard registers: */
  offset = keep_fp_p ? -bp_saved_reg_offset : (int64_t) stack_slots_size;
  base_reg = keep_fp_p ? FP_HARD_REG : SP_HARD_REG;
#ifdef _WIN32
  for (i = XMM0_HARD_REG; i <= XMM15_HARD_REG; i++)
    if (x86_frame_preserved_reg_p (gen_ctx, (MIR_reg_t) i)
        && !(gen_ctx->x86_guest_xmm && i < XMM8_HARD_REG)
        && bitmap_bit_p (used_hard_regs, i)) {
      new_insn = _MIR_new_unspec_insn (ctx, 3, MIR_new_int_op (ctx, MOVDQA_CODE),
                                       _MIR_new_var_mem_op (ctx, MIR_T_D, offset, base_reg,
                                                            MIR_NON_VAR, 1),
                                       _MIR_new_var_op (ctx, (MIR_reg_t) i));
      gen_add_insn_before (gen_ctx, anchor, new_insn); /* disp(bp|sp) = saved hard reg */
      offset += 16;
    }
#endif
  for (i = 0; i <= R15_HARD_REG; i++)
    if (x86_frame_preserved_reg_p (gen_ctx, (MIR_reg_t) i)
        && bitmap_bit_p (used_hard_regs, i)) {
      new_insn
        = MIR_new_insn (ctx, MIR_MOV,
                        _MIR_new_var_mem_op (ctx, MIR_T_I64, offset, base_reg, MIR_NON_VAR, 1),
                        _MIR_new_var_op (ctx, (MIR_reg_t) i));
      gen_add_insn_before (gen_ctx, anchor, new_insn); /* disp(bp|sp) = saved hard reg */
      offset += 8;
    }
  for (anchor = DLIST_TAIL (MIR_insn_t, func->insns); anchor != NULL;
       anchor = DLIST_PREV (MIR_insn_t, anchor)) {
    if (anchor->code != MIR_RET && anchor->code != MIR_JRET) continue;
  /* Restoring hard registers: */
  offset = keep_fp_p ? -bp_saved_reg_offset : (int64_t) stack_slots_size;
#ifdef _WIN32
  for (i = XMM0_HARD_REG; i <= XMM15_HARD_REG; i++)
    if (x86_frame_preserved_reg_p (gen_ctx, (MIR_reg_t) i)
        && !(gen_ctx->x86_guest_xmm && i < XMM8_HARD_REG)
        && bitmap_bit_p (used_hard_regs, i)) {
      new_insn = _MIR_new_unspec_insn (ctx, 3, MIR_new_int_op (ctx, MOVDQA_CODE),
                                       _MIR_new_var_op (ctx, (MIR_reg_t) i),
                                       _MIR_new_var_mem_op (ctx, MIR_T_D, offset, base_reg,
                                                            MIR_NON_VAR, 1));
      gen_add_insn_before (gen_ctx, anchor, new_insn); /* hard reg = disp(bp|sp) */
      offset += 16;
    }
#endif
  for (i = 0; i <= R15_HARD_REG; i++)
    if (x86_frame_preserved_reg_p (gen_ctx, (MIR_reg_t) i)
        && bitmap_bit_p (used_hard_regs, i)) {
      new_insn
        = MIR_new_insn (ctx, MIR_MOV, _MIR_new_var_op (ctx, (MIR_reg_t) i),
                        _MIR_new_var_mem_op (ctx, MIR_T_I64, offset, base_reg, MIR_NON_VAR, 1));
      gen_add_insn_before (gen_ctx, anchor, new_insn); /* hard reg = disp(bp|sp) */
      offset += 8;
    }
  if (!keep_fp_p) {
    new_insn = MIR_new_insn (ctx, MIR_ADD, sp_reg_op, sp_reg_op,
                             MIR_new_int_op (ctx, block_size + service_area_size));
    gen_add_insn_before (gen_ctx, anchor, new_insn); /* sp += block size + service_area_size */
  } else {
#ifdef MIR_NO_RED_ZONE_ABI
    new_insn = MIR_new_insn (ctx, MIR_MOV, temp_reg_op, fp_reg_op);
    gen_add_insn_before (gen_ctx, anchor, new_insn); /* temp = bp */
    new_insn
      = MIR_new_insn (ctx, MIR_MOV, fp_reg_op,
                      _MIR_new_var_mem_op (ctx, MIR_T_I64, 0, TEMP_INT_HARD_REG1, MIR_NON_VAR, 1));
    gen_add_insn_before (gen_ctx, anchor, new_insn); /* bp = 0(bp) */
    new_insn = MIR_new_insn (ctx, MIR_ADD, sp_reg_op, temp_reg_op, MIR_new_int_op (ctx, 8));
    gen_add_insn_before (gen_ctx, anchor, new_insn); /* sp = temp + 8 */
#else
    new_insn = MIR_new_insn (ctx, MIR_ADD, sp_reg_op, fp_reg_op, MIR_new_int_op (ctx, 8));
    gen_add_insn_before (gen_ctx, anchor, new_insn); /* sp = bp + 8 */
    new_insn = MIR_new_insn (ctx, MIR_MOV, fp_reg_op,
                             _MIR_new_var_mem_op (ctx, MIR_T_I64, -8, SP_HARD_REG, MIR_NON_VAR, 1));
    gen_add_insn_before (gen_ctx, anchor, new_insn); /* bp = -8(sp) */
#endif
  }
  }
}

struct pattern {
  const MIR_insn_code_t code;
  /* Pattern elements:
     blank - ignore
     X - match everything
     $ - finish successfully matching
     r - register (we don't care about bp and sp because they are fixed and used correctly)
     t - ax, cx, dx, or bx register
     h[0-31] - hard register with given number
     z - operand is zero
     i[0-3] - immediate (including refs) of size 8,16,32,64-bits
     s - immediate 1, 2, 4, or 8 (scale)
     c<number> - immediate integer <number>
     m[0-3] - int (signed or unsigned) type memory of size 8,16,32,64-bits
     ms[0-3] - signed int type memory of size 8,16,32,64-bits
     mu[0-3] - unsigned int type memory of size 8,16,32,64-bits
     mf - memory of float
     md - memory of double
     mld - memory of long double
     L - label which can be present by 32-bit
     l - label which can be present by 8-bit
     [0-9] - an operand matching n-th operand (n should be less than given operand number)

     Remember we have no float or (long) double immediate at this stage. They are represented by
     a reference to data item.  */
  const char *pattern;
  /* Replacement elements:
     blank - ignore
     ; - insn separation
     X - REX byte with W=1
     Y - Optional REX byte with W=0
     Z - Obligatory REX byte with W=0
     [0-9A-F]+ pairs of hexidecimal digits opcode
     r[0-2] = n-th operand in ModRM:reg
     R[0-2] = n-th operand in ModRM:rm with mod == 3
     S[0-2] = n-th operand in ModRM:rm with mod == 3, 8-bit registers
     m[0-2] = n-th operand is mem
     mt = temp memory in red zone (-16(sp))
     mT = switch table memory (h11,r,8)
     ap = 2 and 3 operand forms address by plus (1st reg to base, 2nd reg to index, disp to disp)
     am = 2 and 3 operand forms address by mult (1st reg to index and mult const to scale)
     ad<value> - forms address: 1th operand is base reg and <value> is displacement
     i[0-2] - n-th operand in byte immediate (should be imm of type i8)
     I[0-2] - n-th operand in 4 byte immediate (should be imm of type i32)
     J[0-2] - n-th operand in 8 byte immediate
     P[0-2] - n-th operand is 64-bit call address in memory pool
     T     - relative switch table address
     q     - mod==0, rm==5 (ip-relative addressing)
     L[0-2] - n-th operand-label in 32-bit
     l[0-2] - n-th operand-label in 8-bit
     /[0-7] - opmod with given value (reg of MOD-RM)
     +[0-2] - lower 3-bit part of opcode used for n-th reg operand
     +h<one hex digit> - lower 3-bit part of opcode used for 0-15 hard reg operand
     c<value> - address of 32-bit or 64-bit constant in memory pool (we keep always 64-bit
                in memory pool. x86_64 is LE)
     h<one or two hex digits> - hardware register with given number in reg of ModRM:reg;
                                 one bit of 8-15 in REX.R
     H<one or two hex digits> - hardware register with given number in rm of MOD-RM with and mod=3
     (register); one bit of 8-15 in REX.B
     v<value> - 8-bit immediate with given hex value
     V<value> - 32-bit immediate with given hex value
  */
  const char *replacement;
  int max_insn_size;
};

// make imm always second operand (simplify for cmp and commutative op)
// make result of cmp op always a register and memory only the 2nd operand if first is reg,
// but not for FP (NAN) (simplify)
// for FP cmp first operand should be always reg (machinize)

#define IOP0(ICODE, SUFF, RRM_CODE, MR_CODE, RMI8_CODE, RMI32_CODE)      \
  {ICODE##SUFF, "r 0 r", "X " RRM_CODE " r0 R2", 0},       /* op r0,r2*/ \
    {ICODE##SUFF, "r 0 m3", "X " RRM_CODE " r0 m2", 0},    /* op r0,m2*/ \
    {ICODE##SUFF, "m3 0 r", "X " MR_CODE " r2 m0", 0},     /* op m0,r2*/ \
    {ICODE##SUFF, "r 0 i0", "X " RMI8_CODE " R0 i2", 0},   /* op r0,i2*/ \
    {ICODE##SUFF, "m3 0 i0", "X " RMI8_CODE " m0 i2", 0},  /* op m0,i2*/ \
    {ICODE##SUFF, "r 0 i2", "X " RMI32_CODE " R0 I2", 0},  /* op r0,i2*/ \
    {ICODE##SUFF, "m3 0 i2", "X " RMI32_CODE " m0 I2", 0}, /* op m0,i2*/

#define IOP0S(ICODE, SUFF, RRM_CODE, MR_CODE, RMI8_CODE, RMI32_CODE)     \
  {ICODE##SUFF, "r 0 r", "Y " RRM_CODE " r0 R2", 0},       /* op r0,r2*/ \
    {ICODE##SUFF, "r 0 m2", "Y " RRM_CODE " r0 m2", 0},    /* op r0,m2*/ \
    {ICODE##SUFF, "m2 0 r", "Y " MR_CODE " r2 m0", 0},     /* op m0,r2*/ \
    {ICODE##SUFF, "r 0 i0", "Y " RMI8_CODE " R0 i2", 0},   /* op r0,i2*/ \
    {ICODE##SUFF, "m2 0 i0", "Y " RMI8_CODE " m0 i2", 0},  /* op m0,i2*/ \
    {ICODE##SUFF, "r 0 i2", "Y " RMI32_CODE " R0 I2", 0},  /* op r0,i2*/ \
    {ICODE##SUFF, "m2 0 i2", "Y " RMI32_CODE " m0 I2", 0}, /* op m0,i2*/

#define IOP(ICODE, RRM_CODE, MR_CODE, RMI8_CODE, RMI32_CODE) \
  IOP0 (ICODE, , RRM_CODE, MR_CODE, RMI8_CODE, RMI32_CODE)   \
  IOP0S (ICODE, S, RRM_CODE, MR_CODE, RMI8_CODE, RMI32_CODE)

#define FOP(ICODE, OP_CODE) \
  {ICODE, "r 0 r", OP_CODE " r0 R2", 0}, {ICODE, "r 0 mf", OP_CODE " r0 m2", 0},

#define DOP(ICODE, OP_CODE) \
  {ICODE, "r 0 r", OP_CODE " r0 R2", 0}, {ICODE, "r 0 md", OP_CODE " r0 m2", 0},

#define LDOP(ICODE, OP_CODE)      \
  /* fld m1;fld m2;op;fstp m0: */ \
  {ICODE, "mld mld mld", "DB /5 m1; DB /5 m2; " OP_CODE "; DB /7 m0", 0},

#define SHOP(ICODE, CL_OP_CODE, I8_OP_CODE)                      \
  {ICODE, "r 0 h1", "X " CL_OP_CODE " R0"},       /* sh r0,cl */ \
    {ICODE, "m3 0 h1", "X " CL_OP_CODE " m0"},    /* sh m0,cl */ \
    {ICODE, "r 0 i0", "X " I8_OP_CODE " R0 i2"},  /* sh r0,i2 */ \
    {ICODE, "m3 0 i0", "X " I8_OP_CODE " m0 i2"}, /* sh m0,i2 */

#define SHOPS(ICODE, CL_OP_CODE, I8_OP_CODE)                     \
  {ICODE, "r 0 h1", "Y " CL_OP_CODE " R0"},       /* sh r0,cl */ \
    {ICODE, "m2 0 h1", "Y " CL_OP_CODE " m0"},    /* sh m0,cl */ \
    {ICODE, "r 0 i0", "Y " I8_OP_CODE " R0 i2"},  /* sh r0,i2 */ \
    {ICODE, "m2 0 i0", "Y " I8_OP_CODE " m0 i2"}, /* sh m0,i2 */

/* cmp ...; setx r0: */
#define CMP(ICODE, SETX)                                                      \
  {ICODE, "r r r", "X 3B r1 R2; Y " SETX " S0", 0},        /* cmp r1,r2;...*/ \
    {ICODE, "r r m3", "X 3B r1 m2; Y " SETX " S0", 0},     /* cmp r1,m2;...*/ \
    {ICODE, "r r i0", "X 83 /7 R1 i2; Y " SETX " S0", 0},  /* cmp r1,i2;...*/ \
    {ICODE, "r r i2", "X 81 /7 R1 I2; Y " SETX " S0", 0},  /* cmp r1,i2;...*/ \
    {ICODE, "r m3 i0", "X 83 /7 m1 i2; Y " SETX " S0", 0}, /* cmp m1,i2;...*/ \
    {ICODE, "r m3 i2", "X 81 /7 m1 I2; Y " SETX " S0", 0}, /* cmp m1,i2;...*/

#define CMPS(ICODE, SETX)                                                     \
  {ICODE, "r r r", "Y 3B r1 R2; Y " SETX " S0", 0},        /* cmp r1,r2;...*/ \
    {ICODE, "r r m2", "Y 3B r1 m2; Y " SETX " S0", 0},     /* cmp r1,m2;...*/ \
    {ICODE, "r r i0", "Y 83 /7 R1 i2; Y " SETX " S0", 0},  /* cmp r1,i2;...*/ \
    {ICODE, "r r i2", "Y 81 /7 R1 I2; Y " SETX " S0", 0},  /* cmp r1,i2;...*/ \
    {ICODE, "r m2 i0", "Y 83 /7 m1 i2; Y " SETX " S0", 0}, /* cmp m1,i2;...*/ \
    {ICODE, "r m2 i2", "Y 81 /7 m1 I2; Y " SETX " S0", 0}, /* cmp m1,i2;...*/

#define FEQ(ICODE, V, SET_OPCODE)                                                            \
  /*xor %r8d,%r8d;ucomiss r1,{r,m2};mov V,%r9d;set[n]p r0;cmovne %r9,%r8; mov %r8,r0:  */ \
  {ICODE, "r r r",                                                                           \
   "Y 33 h8 H8; Y 0F 2E r1 R2; Y B8 +h9 " V "; Y " SET_OPCODE " H8; X 0F 45 h8 H9; X 8B r0 H8", 0},      \
    {ICODE, "r r md",                                                                        \
     "Y 33 h8 H8; Y 0F 2E r1 m2; Y B8 +h9 " V "; Y " SET_OPCODE " H8; X 0F 45 h8 H9; X 8B r0 H8", 0},

#define DEQ(ICODE, V, SET_OPCODE)                                                            \
  /*xor %r8d,%r8d;ucomisd r1,{r,m2};mov V,%r9d;set[n]p r0;cmovne %r9,%r8; mov %r8,r0:  */ \
  {ICODE, "r r r",                                                                           \
   "Y 33 h8 H8; 66 Y 0F 2E r1 R2; Y B8 +h9 " V "; Y " SET_OPCODE " H8; X 0F 45 h8 H9; X 8B r0 H8", 0}, \
    {ICODE, "r r md",                                                                        \
     "Y 33 h8 H8; 66 Y 0F 2E r1 m2; Y B8 +h9 " V "; Y " SET_OPCODE " H8; X 0F 45 h8 H9; X 8B r0 H8", 0},

#define LDEQ(ICODE, V, SET_OPCODE)                                     \
  /*fld m2;fld m1;xor %r8d,%r8d;fucomip st,st(1);fstp %st;mov V,%r9d;  \
    set[n]p r0;cmovne %r9,%r8;mov %r8,r0: */                        \
  {ICODE, "r mld mld",                                                 \
   "DB /5 m2; DB /5 m1; Y 33 h8 H8; DF E9; DD D8; Y B8 +h9 " V "; Y " SET_OPCODE \
   " H8; X 0F 45 h8 H9; X 8B r0 H8",                                   \
   0},

#define FCMP(ICODE, SET_OPCODE)                                                 \
  /*xor %r8d,%r8d;ucomiss r1,r2;setx az; mov %r8,r0:  */                       \
  {ICODE, "r r r", "Y 33 h8 H8; Y 0F 2E r1 R2; Y " SET_OPCODE " H8;X 8B r0 H8", 0}, \
    {ICODE, "r r mf", "Y 33 h8 H8; Y 0F 2E r1 m2; Y " SET_OPCODE " H8;X 8B r0 H8", 0},

#define DCMP(ICODE, SET_OPCODE)                                                    \
  /*xor %r8d,%r8d;ucomisd r1,r2;setx az; mov %r8,r0:  */                          \
  {ICODE, "r r r", "Y 33 h8 H8; 66 Y 0F 2E r1 R2; Y " SET_OPCODE " H8;X 8B r0 H8", 0}, \
    {ICODE, "r r md", "Y 33 h8 H8; 66 Y 0F 2E r1 m2; Y " SET_OPCODE " H8;X 8B r0 H8", 0},

#define LDCMP(ICODE, SET_OPCODE)                                                                   \
  /*fld m2;fld m1;xor %r8d,%r8d;fcomip st,st(1);fstp %st;setx az; mov %r8,r0:  */                 \
  {ICODE, "r mld mld", "DB /5 m2; DB /5 m1; Y 33 h8 H8; DF F1; DD D8; Y " SET_OPCODE " H8;X 8B r0 H8", \
   0},

#define BRS0(ICODE, SUFF, PREF, SHORT_JMP_OPCODE)                                             \
  {ICODE##SUFF, "l r", #PREF " 85 r1 R1;" SHORT_JMP_OPCODE " l0", 0}, /*test r0,r0;jxx rel8*/ \
    {ICODE##SUFF, "l m3", #PREF " 83 /7 m1 v0;" SHORT_JMP_OPCODE " l0", 0}, /*cmp m0,$0;jxx rel8*/

#define BRS1(ICODE, SUFF, PREF, SHORT_JMP_OPCODE)                                                 \
  {ICODE##SUFF, "l m0", #PREF " 80 /7 m1 v0;" SHORT_JMP_OPCODE " l0", 0}, /*cmpb m0,$0;jxx rel8*/ \
    {ICODE##SUFF, "l m1", "66 " #PREF " 83 /7 m1 v0;" SHORT_JMP_OPCODE " l0", 0}, /*cmpw ...*/    \
    {ICODE##SUFF, "l m2", #PREF " 83 /7 m1 v0;" SHORT_JMP_OPCODE " l0", 0},       /*cmpl ...*/

#define BRS(ICODE, SHORT_JMP_OPCODE)   \
  BRS0 (ICODE, , X, SHORT_JMP_OPCODE)  \
  BRS0 (ICODE, S, Y, SHORT_JMP_OPCODE) \
  BRS1 (ICODE, , Y, SHORT_JMP_OPCODE)  \
  BRS1 (ICODE, S, Y, SHORT_JMP_OPCODE)

#define BR0(ICODE, SUFF, PREF, LONG_JMP_OPCODE)                                               \
  {ICODE##SUFF, "L r", #PREF " 85 r1 R1;" LONG_JMP_OPCODE " L0", 0}, /*test r0,r0;jxx rel32*/ \
    {ICODE##SUFF, "L m3", #PREF " 83 /7 m1 v0;" LONG_JMP_OPCODE " L0", 0}, /*cmp m0,$0;jxx rel32*/

#define BR1(ICODE, SUFF, PREF, LONG_JMP_OPCODE)                                                   \
  {ICODE##SUFF, "L m0", #PREF " 80 /7 m1 v0;" LONG_JMP_OPCODE " L0", 0}, /*cmpb m0,$0;jxx rel32*/ \
    {ICODE##SUFF, "L m1", "66 " #PREF " 83 /7 m1 v0;" LONG_JMP_OPCODE " L0", 0}, /*cmpw ...*/     \
    {ICODE##SUFF, "L m2", #PREF " 83 /7 m1 v0;" LONG_JMP_OPCODE " L0", 0},       /*cmpl ...*/

#define BR(ICODE, LONG_JMP_OPCODE)   \
  BR0 (ICODE, , X, LONG_JMP_OPCODE)  \
  BR0 (ICODE, S, Y, LONG_JMP_OPCODE) \
  BR1 (ICODE, , Y, LONG_JMP_OPCODE)  \
  BR1 (ICODE, S, Y, LONG_JMP_OPCODE)

#define BCMPS(ICODE, SHORT_JMP_OPCODE)                                                     \
  {ICODE, "l r r", "X 3B r1 R2;" SHORT_JMP_OPCODE " l0", 0},        /*cmp r0,r1;jxx rel8*/ \
    {ICODE, "l r m3", "X 3B r1 m2;" SHORT_JMP_OPCODE " l0", 0},     /*cmp r0,m1;...*/      \
    {ICODE, "l r i0", "X 83 /7 R1 i2;" SHORT_JMP_OPCODE " l0", 0},  /*cmp r0,i1;...*/      \
    {ICODE, "l r i2", "X 81 /7 R1 I2;" SHORT_JMP_OPCODE " l0", 0},  /*cmp r0,i1;...*/      \
    {ICODE, "l m3 i0", "X 83 /7 m1 i2;" SHORT_JMP_OPCODE " l0", 0}, /*cmp m0,i1;...*/      \
    {ICODE, "l m3 i2", "X 81 /7 m1 I2;" SHORT_JMP_OPCODE " l0", 0}, /*cmp m0,i1;...*/
#define SBCMPS(ICODE, SHORT_JMP_OPCODE)                                                    \
  {ICODE, "l r r", "Y 3B r1 R2;" SHORT_JMP_OPCODE " l0", 0},        /*cmp r0,r1;jxx rel8*/ \
    {ICODE, "l r m2", "Y 3B r1 m2;" SHORT_JMP_OPCODE " l0", 0},     /*cmp r0,m1;...*/      \
    {ICODE, "l r i0", "Y 83 /7 R1 i2;" SHORT_JMP_OPCODE " l0", 0},  /*cmp r0,i1;...*/      \
    {ICODE, "l r i2", "Y 81 /7 R1 I2;" SHORT_JMP_OPCODE " l0", 0},  /*cmp r0,i1;...*/      \
    {ICODE, "l m2 i0", "Y 83 /7 m1 i2;" SHORT_JMP_OPCODE " l0", 0}, /*cmp m0,i1;...*/      \
    {ICODE, "l m2 i2", "Y 81 /7 m1 I2;" SHORT_JMP_OPCODE " l0", 0}, /*cmp m0,i1;...*/

#define BCMP(ICODE, LONG_JMP_OPCODE)                                                       \
  {ICODE, "L r r", "X 3B r1 R2;" LONG_JMP_OPCODE " L0", 0},        /*cmp r0,r1;jxx rel32*/ \
    {ICODE, "L r m3", "X 3B r1 m2;" LONG_JMP_OPCODE " L0", 0},     /*cmp r0,m1;...*/       \
    {ICODE, "L r i0", "X 83 /7 R1 i2;" LONG_JMP_OPCODE " L0", 0},  /*cmp r0,i1;...*/       \
    {ICODE, "L r i2", "X 81 /7 R1 I2;" LONG_JMP_OPCODE " L0", 0},  /*cmp r0,i1;...*/       \
    {ICODE, "L m3 i0", "X 83 /7 m1 i2;" LONG_JMP_OPCODE " L0", 0}, /*cmp m0,i1;...*/       \
    {ICODE, "L m3 i2", "X 81 /7 m1 I2;" LONG_JMP_OPCODE " L0", 0}, /*cmp m0,i1;...*/
#define SBCMP(ICODE, LONG_JMP_OPCODE)                                                      \
  {ICODE, "L r r", "Y 3B r1 R2;" LONG_JMP_OPCODE " L0", 0},        /*cmp r0,r1;jxx rel32*/ \
    {ICODE, "L r m2", "Y 3B r1 m2;" LONG_JMP_OPCODE " L0", 0},     /*cmp r0,m1;...*/       \
    {ICODE, "L r i0", "Y 83 /7 R1 i2;" LONG_JMP_OPCODE " L0", 0},  /*cmp r0,i1;...*/       \
    {ICODE, "L r i2", "Y 81 /7 R1 I2;" LONG_JMP_OPCODE " L0", 0},  /*cmp r0,i1;...*/       \
    {ICODE, "L m2 i0", "Y 83 /7 m1 i2;" LONG_JMP_OPCODE " L0", 0}, /*cmp m0,i1;...*/       \
    {ICODE, "L m2 i2", "Y 81 /7 m1 I2;" LONG_JMP_OPCODE " L0", 0}, /*cmp m0,i1;...*/

#define FBCMPS(ICODE, SHORT_JMP_OPCODE) \
  {ICODE, "l r r", "Y 0F 2E r1 R2;" SHORT_JMP_OPCODE " l0", 0}, /* ucomiss r0,r1;jxx rel8*/
#define DBCMPS(ICODE, SHORT_JMP_OPCODE) \
  {ICODE, "l r r", "66 Y 0F 2E r1 R2;" SHORT_JMP_OPCODE " l0", 0}, /* ucomisd r0,r1;jxx rel8*/
#define LDBCMPS(ICODE, SHORT_JMP_OPCODE)                 \
  /* fld m2;fld m1; fcomip st,st(1); fstp st; jxx rel8*/ \
  {ICODE, "l mld mld", "DB /5 m2; DB /5 m1; DF F1; DD D8; " SHORT_JMP_OPCODE " l0", 0},

#define FBCMP(ICODE, LONG_JMP_OPCODE) \
  {ICODE, "L r r", "Y 0F 2E r1 R2;" LONG_JMP_OPCODE " L0", 0}, /* ucomiss r0,r1;jxx rel32*/
#define DBCMP(ICODE, LONG_JMP_OPCODE) \
  {ICODE, "L r r", "66 Y 0F 2E r1 R2;" LONG_JMP_OPCODE " L0", 0}, /* ucomisd r0,r1;jxx rel32*/
#define LDBCMP(ICODE, LONG_JMP_OPCODE)                    \
  /* fld m2;fld m1; fcomip st,st(1); fstp st; jxx rel32*/ \
  {ICODE, "L mld mld", "DB /5 m2; DB /5 m1; DF F1; DD D8; " LONG_JMP_OPCODE " L0", 0},

static struct pattern patterns[] = {
  {MIR_MOV, "r z", "Y 33 r0 R0", 0},      /* xor r0,r0 -- 32 bit xor */
  {MIR_MOV, "r r", "X 8B r0 R1", 0},      /* mov r0,r1 */
  {MIR_MOV, "r m3", "X 8B r0 m1", 0},     /* mov r0,m1 */
  {MIR_MOV, "m3 r", "X 89 r1 m0", 0},     /* mov m0,r1 */
  {MIR_MOV, "r i2", "X C7 /0 R0 I1", 0},  /* mov r0,i32 */
  {MIR_MOV, "m3 i2", "X C7 /0 m0 I1", 0}, /* mov m0,i32 */
  {MIR_MOV, "r i3", "X B8 +0 J1", 0},     /* mov r0,i64 */

  {MIR_MOV, "m0 r", "Z 88 r1 m0", 0},    /* mov m0, r1 */
  {MIR_MOV, "m1 r", "66 Y 89 r1 m0", 0}, /* mov m0, r1 */
  {MIR_MOV, "m2 r", "Y 89 r1 m0", 0},    /* mov m0, r1 */

  {MIR_MOV, "r ms0", "X 0F BE r0 m1", 0}, /* movsx r0, m1 */
  {MIR_MOV, "r ms1", "X 0F BF r0 m1", 0}, /* movsx r0, m1 */
  {MIR_MOV, "r ms2", "X 63 r0 m1", 0},    /* movsx r0, m1 */

  {MIR_MOV, "r mu0", "X 0F B6 r0 m1", 0}, /* movzx r0, m1 */
  {MIR_MOV, "r mu1", "X 0F B7 r0 m1", 0}, /* movzx r0, m1 */
  {MIR_MOV, "r mu2", "Y 8B r0 m1", 0},    /* mov r0, m1 */

  {MIR_MOV, "m0 i0", "Y C6 /0 m0 i1", 0}, /* mov m0,i8 */
  {MIR_MOV, "m2 i2", "Y C7 /0 m0 I1", 0}, /* mov m0,i32 */

  {MIR_FMOV, "r r", "Y 0F 28 r0 R1", 0},     /* movaps r0,r1 */
  {MIR_FMOV, "r mf", "F3 Y 0F 10 r0 m1", 0}, /* movss r0,m32 */
  {MIR_FMOV, "mf r", "F3 Y 0F 11 r1 m0", 0}, /* movss r0,m32 */

  {MIR_DMOV, "r r", "66 Y 0F 28 r0 R1", 0},  /* movapd r0,r1 */
  {MIR_DMOV, "r md", "F2 Y 0F 10 r0 m1", 0}, /* movsd r0,m64 */
  {MIR_DMOV, "md r", "F2 Y 0F 11 r1 m0", 0}, /* movsd m64,r0 */

  {MIR_VMOV, "r r", "66 Y 0F 6F r0 R1", 0},  /* movdqa r0,r1 */
  {MIR_VMOV, "r mv", "F3 Y 0F 6F r0 m1", 0}, /* movdqu r0,m128 */
  {MIR_VMOV, "mv r", "F3 Y 0F 7F r1 m0", 0}, /* movdqu m128,r1 */
  {MIR_VZERO, "r", "66 Y 0F EF r0 R0", 0},   /* pxor r0,r0 */
  /* A destructive SSE form: the vector result in its first input's register. */
  {MIR_VDUP32, "r r", "@v128", 0},
  {MIR_VAND, "r 0 r", "@v128", 0},
  {MIR_VOR, "r 0 r", "@v128", 0},
  {MIR_VXOR, "r 0 r", "@v128", 0},
  {MIR_VANDN, "r 0 r", "@v128", 0},
  {MIR_VADD32, "r 0 r", "@v128", 0},
  {MIR_VSUB32, "r 0 r", "@v128", 0},
  {MIR_VSHL32I, "r 0 X", "@v128", 0},
  {MIR_VUSHR32I, "r 0 X", "@v128", 0},
  {MIR_VCMEQ32, "r 0 r", "@v128", 0},
  {MIR_VCMHI32, "r 0 r", "@v128", 0},
  {MIR_VUMINV32, "r r", "@v128", 0},
  {MIR_VFADD32, "r 0 r", "@v128", 0},
  {MIR_VFSUB32, "r 0 r", "@v128", 0},
  {MIR_VFMUL32, "r 0 r", "@v128", 0},
  {MIR_VFDIV32, "r 0 r", "@v128", 0},
  {MIR_VFSQRT32, "r r", "@v128", 0},
  {MIR_VFADD32S, "r 0 r", "@v128", 0},
  {MIR_VFSUB32S, "r 0 r", "@v128", 0},
  {MIR_VFMUL32S, "r 0 r", "@v128", 0},
  {MIR_VFDIV32S, "r 0 r", "@v128", 0},
  {MIR_VFSQRT32S, "r 0 r", "@v128", 0},
  {MIR_VFCMEQ32, "r 0 r", "@v128", 0},
  {MIR_VFCMGT32, "r 0 r", "@v128", 0},
  {MIR_VFCMGE32, "r 0 r", "@v128", 0},
  {MIR_VSCVTF32, "r r", "@v128", 0},
  {MIR_VFRINTX32, "r r", "@v128", 0},
  {MIR_VFRINTZ32, "r r", "@v128", 0},
  {MIR_VFCVTZS32, "r r", "@v128", 0},
  {MIR_VZIP1_32, "r 0 r", "@v128", 0},
  {MIR_VZIP2_32, "r 0 r", "@v128", 0},
  {MIR_VSHUF32, "r 0 r X", "@v128", 0},
  {MIR_VINSLO64, "r 0 r", "@v128", 0},
  {MIR_VINSHI64, "r 0 r", "@v128", 0},
  {MIR_VEXTLO64, "r r", "@v128", 0},
  {MIR_VEXTHI64, "r r", "@v128", 0},
  {MIR_VINSLOD, "r 0 r", "@v128", 0},
  {MIR_VEXTLOD, "r r", "@v128", 0},
  {MIR_VINS32, "r 0 r X", "@v128", 0},
  {MIR_VEXT32, "r r X", "@v128", 0},
  {MIR_VSIGNMASK32, "r r", "@v128", 0},
  {MIR_VSSHR32I, "r 0 X", "@v128", 0},
  {MIR_VCMGT32, "r 0 r", "@v128", 0},
  {MIR_VSMULL32LO, "r r r", "@v128", 0},
  {MIR_VSMULL32HI, "r r r", "@v128", 0},
  {MIR_VADD64, "r 0 r", "@v128", 0},
  {MIR_VSUB64, "r 0 r", "@v128", 0},
  {MIR_VCMGT64, "r 0 r", "@v128", 0},
  {MIR_VSHL64I, "r 0 X", "@v128", 0},
  {MIR_VUSHR64I, "r 0 X", "@v128", 0},
  {MIR_VSSHR64I, "r 0 X", "@v128", 0},
  {MIR_FPCTL, "r", "@v128", 0},
  {MIR_FPCTLSET, "r", "@v128", 0},
  {MIR_DRINTI, "r r", "@v128", 0},
  {MIR_DFMA, "r r r r", "@v128", 0},
  {MIR_DFNMS, "r r r r", "@v128", 0},
  {MIR_VRAW0, "r X", "@vraw", 0},
  {MIR_VRAW1, "r r X", "@vraw", 0},
  {MIR_VRAW2, "r r r X", "@vraw", 0},
  {MIR_VRAW1T, "r 0 r X", "@vraw", 0},
  {MIR_VRAW2T, "r 0 r r X", "@vraw", 0},
  {MIR_VRAWTOI, "r r X", "@vraw", 0},
  {MIR_VRAWFROMI, "r r X", "@vraw", 0},
  {MIR_VRAWFROMIT, "r 0 r X", "@vraw", 0},
  {MIR_BSWAP16, "r 0", "Y 0F C8 +0; Y C1 /5 R0 v10", 0}, /* bswap r32; shr r32,16 */
  {MIR_BSWAP32, "r 0", "Y 0F C8 +0", 0},                 /* bswap r32 */
  {MIR_BSWAP64, "r 0", "X 0F C8 +0", 0},                 /* bswap r64 */
  {MIR_CLZ, "r r", "F3 X 0F BD r0 R1", 0},               /* lzcnt r0,r1 (LZCNT: Haswell on) */
  {MIR_CLZS, "r r", "F3 Y 0F BD r0 R1", 0},              /* lzcnt r0d,r1d */
  {MIR_UMULH, "h2 h0 r", "X F7 /4 R2", 0},               /* mul r2: rdx:rax = rax * r2 */
  /* lock cmpxchg m3, r2 (rax the expected value in, the old one out); the 32-bit form's old value
     zero-extended (cmpxchg leaves rax as it was on success): */
  {MIR_CASAL, "h0 h0 r m3", "F0 X 0F B1 r2 m3", 0},
  {MIR_CASALS, "h0 h0 r m2", "F0 Y 0F B1 r2 m3; Y 8B r0 R0", 0},
  {MIR_SMULH, "h2 h0 r", "X F7 /5 R2", 0},               /* imul r2 */
  {MIR_FENCE, "", "0F AE F0", 0},                        /* mfence */

#define MMX_DOP(ICODE, OPCODE) {ICODE, "r 0 r", "66 Y 0F " OPCODE " r0 R2", 0}
  MMX_DOP (MIR_MMX_PADDUSW, "DD"),
  MMX_DOP (MIR_MMX_PADDW, "FD"),
  MMX_DOP (MIR_MMX_PADDD, "FE"),
  MMX_DOP (MIR_MMX_PMULHW, "E5"),
  MMX_DOP (MIR_MMX_PMADDWD, "F5"),
  MMX_DOP (MIR_MMX_PUNPCKLWD, "61"),
  MMX_DOP (MIR_MMX_PUNPCKLDQ, "62"),
  MMX_DOP (MIR_MMX_PAND, "DB"),
  MMX_DOP (MIR_MMX_PADDSSW, "ED"),
  /* SSE2 packs four/eight lanes from each 128-bit source, not the MMX half-width banks. */
  {MIR_MMX_PACKSSDW, "r 0 r", "Y 0F 16 r0 R2; 66 Y 0F 6B r0 R0", 0},
  MMX_DOP (MIR_MMX_PUNPCKLBW, "60"),
  {MIR_MMX_PUNPCKHBW, "r 0 r", "66 Y 0F 60 r0 R2; 66 Y 0F 73 /3 R0 v08", 0},
  {MIR_MMX_PUNPCKHWD, "r 0 r", "66 Y 0F 61 r0 R2; 66 Y 0F 73 /3 R0 v08", 0},
  {MIR_MMX_PUNPCKHDQ, "r 0 r", "66 Y 0F 62 r0 R2; 66 Y 0F 73 /3 R0 v08", 0},
  /* SSE2 packs four/eight lanes from each 128-bit source, not the MMX half-width banks. */
  {MIR_MMX_PACKSSWB, "r 0 r", "Y 0F 16 r0 R2; 66 Y 0F 63 r0 R0", 0},
  /* SSE2 packs four/eight lanes from each 128-bit source, not the MMX half-width banks. */
  {MIR_MMX_PACKUSWB, "r 0 r", "Y 0F 16 r0 R2; 66 Y 0F 67 r0 R0", 0},
  MMX_DOP (MIR_MMX_PCMPGTB, "64"),
  MMX_DOP (MIR_MMX_PCMPGTW, "65"),
  MMX_DOP (MIR_MMX_PCMPGTD, "66"),
  MMX_DOP (MIR_MMX_PCMPEQB, "74"),
  MMX_DOP (MIR_MMX_PCMPEQW, "75"),
  MMX_DOP (MIR_MMX_PCMPEQD, "76"),
  MMX_DOP (MIR_MMX_PMULLW, "D5"),
  MMX_DOP (MIR_MMX_PSUBUSB, "D8"),
  MMX_DOP (MIR_MMX_PSUBUSW, "D9"),
  MMX_DOP (MIR_MMX_PADDUSB, "DC"),
  MMX_DOP (MIR_MMX_PANDN, "DF"),
  MMX_DOP (MIR_MMX_POR, "EB"),
  MMX_DOP (MIR_MMX_PXOR, "EF"),
  MMX_DOP (MIR_MMX_PSUBSB, "E8"),
  MMX_DOP (MIR_MMX_PSUBSW, "E9"),
  MMX_DOP (MIR_MMX_PADDSB, "EC"),
  MMX_DOP (MIR_MMX_PSUBB, "F8"),
  MMX_DOP (MIR_MMX_PSUBW, "F9"),
  MMX_DOP (MIR_MMX_PSUBD, "FA"),
  MMX_DOP (MIR_MMX_PADDB, "FC"),
  {MIR_F32X4ADD, "X X X X X X X X", "@packed-f32"},
  {MIR_F32X4MUL, "X X X X X X X X", "@packed-f32"},
  {MIR_F32X4SUB, "X X X X X X X X", "@packed-f32"},
  {MIR_F32X4DIV, "X X X X X X X X", "@packed-f32"},
  {MIR_F32X4SQRT, "X X X X X X", "@packed-f32"},
  {MIR_F32X4RCP, "X X X X X X", "@packed-f32"},
  {MIR_F32X4RSQRT, "X X X X X X", "@packed-f32"},
  {MIR_I32X2TOF32, "X X X X", "@packed-f32"},
  {MIR_SFENCE, "", "0F AE F8"},
  {MIR_F32ADD, "X X X X", "@packed-f32"},
  {MIR_F32SUB, "X X X X", "@packed-f32"},
  {MIR_F32MUL, "X X X X", "@packed-f32"},
  {MIR_F32DIV, "X X X X", "@packed-f32"},
  {MIR_F32SQRT, "X X X X", "@packed-f32"},
  {MIR_I32TOF32, "X X X X", "@packed-f32"},
  {MIR_F32TOI32, "X X X X", "@packed-f32"},
  {MIR_F32TOI32Z, "X X X X", "@packed-f32"},

  MMX_DOP (MIR_MMX_PMINUB, "DA"),
  MMX_DOP (MIR_MMX_PMAXUB, "DE"),
  MMX_DOP (MIR_MMX_PAVGB, "E0"),
  MMX_DOP (MIR_MMX_PAVGW, "E3"),
  MMX_DOP (MIR_MMX_PMULHUW, "E4"),
  MMX_DOP (MIR_MMX_PMINSW, "EA"),
  MMX_DOP (MIR_MMX_PMAXSW, "EE"),
  MMX_DOP (MIR_MMX_PSADBW, "F6"),
#undef MMX_DOP
#define MMX_SHIFT(ICODE, OPCODE, SUB) \
  {ICODE, "r 0 i0", "66 Y 0F " OPCODE " /" SUB " R0 i2", 0}, \
  {ICODE, "r 0 r", "@mmx-shift", 0}
  MMX_SHIFT (MIR_MMX_PSRLW, "71", "2"),
  MMX_SHIFT (MIR_MMX_PSRAW, "71", "4"),
  MMX_SHIFT (MIR_MMX_PSLLW, "71", "6"),
  MMX_SHIFT (MIR_MMX_PSRLD, "72", "2"),
  MMX_SHIFT (MIR_MMX_PSRAD, "72", "4"),
  MMX_SHIFT (MIR_MMX_PSLLD, "72", "6"),
  MMX_SHIFT (MIR_MMX_PSRLQ, "73", "2"),
  MMX_SHIFT (MIR_MMX_PSLLQ, "73", "6"),
#undef MMX_SHIFT
#define MMX_VSHIFT(ICODE, OPCODE) {ICODE, "r 0 r", "66 Y 0F " OPCODE " r0 R2", 0}
  MMX_VSHIFT (MIR_MMX_VPSRLW, "D1"),
  MMX_VSHIFT (MIR_MMX_VPSRAW, "E1"),
  MMX_VSHIFT (MIR_MMX_VPSLLW, "F1"),
  MMX_VSHIFT (MIR_MMX_VPSRLD, "D2"),
  MMX_VSHIFT (MIR_MMX_VPSRAD, "E2"),
  MMX_VSHIFT (MIR_MMX_VPSLLD, "F2"),
  MMX_VSHIFT (MIR_MMX_VPSRLQ, "D3"),
  MMX_VSHIFT (MIR_MMX_VPSLLQ, "F3"),
#undef MMX_VSHIFT

  {MIR_LDMOV, "mld h32", "DB /7 m0", 0},        /*only for ret and calls in given order: fstp m0 */
  {MIR_LDMOV, "h32 mld", "DB /5 m1", 0},        /*only for ret and calls in given order: fld m1 */
  {MIR_LDMOV, "mld h33", "D9 C9; DB /7 m0", 0}, /*only for ret and calls: fxch;fstp m0 */
  {MIR_LDMOV, "h33 mld", "DB /5 m1; D9 C9", 0}, /*only for ret and calls: fld m1; fxch */
  {MIR_LDMOV, "mld mld", "DB /5 m1; DB /7 m0", 0}, /* fld m1; fstp m0 */

#define STR(c) #c
#define STR_VAL(c) STR (c)

  {MIR_UNSPEC, "c" STR_VAL (MOVDQA_CODE) " r r", "F3 Y 0F 6F r1 R2", 0},  /* movdqu r0,r1 */
  {MIR_UNSPEC, "c" STR_VAL (MOVDQA_CODE) " r md", "F3 Y 0F 6F r1 m2", 0}, /* movdqu r0,m128 */
  {MIR_UNSPEC, "c" STR_VAL (MOVDQA_CODE) " md r", "F3 Y 0F 7F r2 m1", 0}, /* movdqu m128,r0 */

  {MIR_EXT8, "r r", "X 0F BE r0 R1", 0},    /* movsx r0,r1 */
  {MIR_EXT8, "r m0", "X 0F BE r0 m1", 0},   /* movsx r0,m1 */
  {MIR_EXT16, "r r", "X 0F BF r0 R1", 0},   /* movsx r0,r1 */
  {MIR_EXT16, "r m1", "X 0F BF r0 m1", 0},  /* movsx r0,m1 */
  {MIR_EXT32, "r r", "X 63 r0 R1", 0},      /* movsx r0,r1 */
  {MIR_EXT32, "r m2", "X 63 r0 m1", 0},     /* movsx r0,m1 */
  {MIR_UEXT8, "r r", "Y 0F B6 r0 S1", 0},   /* movzx r0,r1 */
  {MIR_UEXT8, "r m0", "X 0F B6 r0 m1", 0},  /* movzx r0,m1 */
  {MIR_UEXT16, "r r", "X 0F B7 r0 R1", 0},  /* movzx r0,r1 */
  {MIR_UEXT16, "r m1", "X 0F B7 r0 m1", 0}, /* movzx r0,m1 */
  {MIR_UEXT32, "r r", "Y 8B r0 R1", 0},     /* mov r0,r1 */
  {MIR_UEXT32, "r m2", "Y 8B r0 m1", 0},    /* mov r0,m1 */

  /* The scalar converts below MERGE into the destination (bits above the
     result are preserved), so a bare cvt makes the result falsely depend on
     the destination register's PREVIOUS writer -- in call-heavy FP code that
     is the previous call's return-value chain, which serializes calls the
     OoO core could otherwise overlap (2.6-3.2x on sin/cos-heavy loops vs
     gcc -O0 at identical dynamic instruction counts).  Break the dependency
     the way gcc and clang do: zero the destination first (pxor dst,dst).
     The tied "r 0" F2D/D2F forms keep the bare encoding: dst==src is a REAL
     dependency, and the pxor would destroy the source. */
  {MIR_I2F, "r r", "66 Y 0F EF r0 R0; F3 X 0F 2A r0 R1", 0},  /* pxor r0,r0; cvtsi2ss r0,r1 */
  {MIR_I2F, "r m3", "66 Y 0F EF r0 R0; F3 X 0F 2A r0 m1", 0}, /* pxor r0,r0; cvtsi2ss r0,m1 */
  {MIR_I2D, "r r", "66 Y 0F EF r0 R0; F2 X 0F 2A r0 R1", 0},  /* pxor r0,r0; cvtsi2sd r0,r1 */
  {MIR_I2D, "r m3", "66 Y 0F EF r0 R0; F2 X 0F 2A r0 m1", 0}, /* pxor r0,r0; cvtsi2sd r0,m1 */
  {MIR_I2LD, "mld r", "X 89 r1 mt; DF /5 mt; DB /7 m0", 0}, /*mov -16(sp),r1;fild -16(sp);fstp m0 */

  {MIR_F2I, "r r", "F3 X 0F 2C r0 R1", 0},  /* cvttss2si r0,r1 */
  {MIR_F2I, "r mf", "F3 X 0F 2C r0 m1", 0}, /* cvttss2si r0,m1 */
  {MIR_D2I, "r r", "F2 X 0F 2C r0 R1", 0},  /* cvttsd2si r0,r1 */
  {MIR_D2I, "r md", "F2 X 0F 2C r0 m1", 0}, /* cvttsd2si r0,m1 */

  /* 0F 6E puts the xmm in ModRM.reg / the GPR in rm; 0F 7E the same. */
  {MIR_I2FB, "r r", "66 Y 0F 6E r0 R1", 0}, /* movd xmm0,r1 */
  {MIR_I2DB, "r r", "66 X 0F 6E r0 R1", 0}, /* movq xmm0,r1 */
  {MIR_F2IB, "r r", "66 Y 0F 7E r1 R0", 0}, /* movd r0,xmm1 (zero-extends) */
  {MIR_D2IB, "r r", "66 X 0F 7E r1 R0", 0}, /* movq r0,xmm1 */

  {MIR_F2D, "r 0", "F3 Y 0F 5A r0 R1", 0},                    /* cvtss2sd r0,r0 */
  {MIR_F2D, "r r", "66 Y 0F EF r0 R0; F3 Y 0F 5A r0 R1", 0},  /* pxor r0,r0; cvtss2sd r0,r1 */
  {MIR_F2D, "r mf", "66 Y 0F EF r0 R0; F3 Y 0F 5A r0 m1", 0}, /* pxor r0,r0; cvtss2sd r0,m1 */
                                            /* fld m1;fstpl -16(sp);movsd r0,-16(sp): */
  {MIR_LD2D, "r mld", "DB /5 m1; DD /3 mt; F2 Y 0F 10 r0 mt", 0},

  {MIR_D2F, "r 0", "F2 Y 0F 5A r0 R1", 0},                    /* cvtsd2ss r0,r0 */
  {MIR_D2F, "r r", "66 Y 0F EF r0 R0; F2 Y 0F 5A r0 R1", 0},  /* pxor r0,r0; cvtsd2ss r0,r1 */
  {MIR_D2F, "r md", "66 Y 0F EF r0 R0; F2 Y 0F 5A r0 m1", 0}, /* pxor r0,r0; cvtsd2ss r0,m1 */
  /* fld m1;fstps -16(sp);movss r0, -16(sp): */
  {MIR_LD2F, "r mld", "DB /5 m1; D9 /3 mt; F3 Y 0F 10 r0 mt", 0},

  /* movss -16(sp), r1; flds -16(sp); fstp m0: */
  {MIR_F2LD, "mld r", "F3 Y 0F 11 r1 mt; D9 /0 mt; DB /7 m0", 0},
  {MIR_F2LD, "mld mf", "D9 /0 m1; DB /7 m0", 0}, /* flds m1; fstp m0 */
  /* movsd -16(sp), r1; fldl -16(sp); fstp m0: */
  {MIR_D2LD, "mld r", "F2 Y 0F 11 r1 mt; DD /0 mt; DB /7 m0", 0},
  {MIR_D2LD, "mld md", "DD /0 m1; DB /7 m0", 0}, /* fldl m1; fstp m0 */

  /* lea r0, 15(r1); and r0, r0, -16; sub sp, r0; mov r0, sp: */
  {MIR_ALLOCA, "r r", "Y 8D r0 adF; X 81 /4 R0 VFFFFFFF0; X 2B h04 R0; X 8B r0 H04", 0},
  {MIR_ALLOCA, "r i2", "X 81 /5 H04 I1; X 8B r0 H04", 0}, /* sub sp, i2; mov r0, sp */

  {MIR_BSTART, "r", "X 8B r0 H4", 0}, /* r0 = sp */
  {MIR_BEND, "r", "X 8B h4 R0", 0},   /* sp = r0 */

  {MIR_NEG, "r 0", "X F7 /3 R1", 0},   /* neg r0 */
  {MIR_NEG, "m3 0", "X F7 /3 m1", 0},  /* neg m0 */
  {MIR_NEGS, "r 0", "Y F7 /3 R1", 0},  /* neg r0 */
  {MIR_NEGS, "m2 0", "Y F7 /3 m1", 0}, /* neg m0 */

  {MIR_FNEG, "r 0", "Y 0F 57 r0 c0000000080000000", 0},    /* xorps r0,80000000 */
  {MIR_DNEG, "r 0", "66 Y 0F 57 r0 c8000000000000000", 0}, /* xorpd r0,0x8000000000000000 */
  {MIR_LDNEG, "mld mld", "DB /5 m1; D9 E0; DB /7 m0", 0},  /* fld m1; fchs; fstp m0 */
  {MIR_FSQRT, "r r", "F3 Y 0F 51 r0 R1", 0},                /* sqrtss r0,r1 */
  {MIR_DSQRT, "r r", "F2 Y 0F 51 r0 R1", 0},                /* sqrtsd r0,r1 */

  IOP (MIR_ADD, "03", "01", "83 /0", "81 /0") /* x86_64 int additions */

  {MIR_ADD, "r r r", "X 8D r0 ap", 0},   /* lea r0,(r1,r2)*/
  {MIR_ADD, "r r i2", "X 8D r0 ap", 0},  /* lea r0,i2(r1)*/
  {MIR_ADDS, "r r r", "Y 8D r0 ap", 0},  /* lea r0,(r1,r2)*/
  {MIR_ADDS, "r r i2", "Y 8D r0 ap", 0}, /* lea r0,i2(r1)*/

  IOP (MIR_SUB, "2B", "29", "83 /5", "81 /5") /* x86_64 int subtractions */

  IOP (MIR_ADDO, "03", "01", "83 /0", "81 /0") /* x86_64 int additions with ovfl flag */
  IOP (MIR_SUBO, "2B", "29", "83 /5", "81 /5") /* x86_64 int subtractions with ovfl flag */

#define IMULL(ICODE, ICODES)                                     \
  {ICODE, "r 0 r", "X 0F AF r0 R2", 0},      /* imul r0,r1*/     \
    {ICODE, "r 0 m3", "X 0F AF r0 m2", 0},   /* imul r0,m1*/     \
    {ICODE, "r r i2", "X 69 r0 R1 I2", 0},   /* imul r0,r1,i32*/ \
    {ICODE, "r m3 i2", "X 69 r0 m1 I2", 0},  /* imul r0,m1,i32*/ \
    {ICODES, "r 0 r", "Y 0F AF r0 R2", 0},   /* imul r0,r1*/     \
    {ICODES, "r 0 m2", "Y 0F AF r0 m2", 0},  /* imul r0,m1*/     \
    {ICODES, "r r i2", "Y 69 r0 R1 I2", 0},  /* imul r0,r1,i32*/ \
    {ICODES, "r m2 i2", "Y 69 r0 m1 I2", 0}, /* imul r0,m1,i32*/

  IMULL (MIR_MUL, MIR_MULS)

    {MIR_MUL, "r r s", "X 8D r0 ap", 0}, /* lea r0,(,r1,s2)*/
  {MIR_MULS, "r r s", "Y 8D r0 ap", 0},  /* lea r0,(,r1,s2)*/

  IMULL (MIR_MULO, MIR_MULOS)

    {MIR_UMULO, "h0 0 r", "X F7 /4 R2", 0}, /* mul rax,r1*/
  {MIR_UMULO, "h0 0 m3", "X F7 /4 m2", 0},  /* mul rax,m1*/
  {MIR_UMULOS, "h0 0 r", "Y F7 /4 R2", 0},  /* mul rax,r1*/
  {MIR_UMULOS, "h0 0 m2", "Y F7 /4 m2", 0}, /* mul rax,m1*/

  {MIR_DIV, "h0 h0 r", "X 99; X F7 /7 R2", 0},  /* cqo; idiv r2*/
  {MIR_DIV, "h0 h0 m3", "X 99; X F7 /7 m2", 0}, /* cqo; idiv m2*/
  {MIR_DIVS, "h0 h0 r", "99; Y F7 /7 R2", 0},   /* cdq; idiv r2*/
  {MIR_DIVS, "h0 h0 m2", "99; Y F7 /7 m2", 0},  /* cdq; idiv m2*/

  {MIR_UDIV, "h0 h0 r", "31 D2; X F7 /6 R2", 0},   /* xorl edx,edx; div r2*/
  {MIR_UDIV, "h0 h0 m3", "31 D2; X F7 /6 m2", 0},  /* xorl edx,edx; div m2*/
  {MIR_UDIVS, "h0 h0 r", "31 D2; Y F7 /6 R2", 0},  /* xorl edx,edx; div r2*/
  {MIR_UDIVS, "h0 h0 m2", "31 D2; Y F7 /6 m2", 0}, /* xorl edx,edx; div m2*/

  {MIR_MOD, "h2 h0 r", "X 99; X F7 /7 R2", 0},  /* cqo; idiv r2*/
  {MIR_MOD, "h2 h0 m3", "X 99; X F7 /7 m2", 0}, /* cqo; idiv m2*/
  {MIR_MODS, "h2 h0 r", "99; Y F7 /7 R2", 0},   /* cdq; idiv r2*/
  {MIR_MODS, "h2 h0 m2", "99; Y F7 /7 m2", 0},  /* cdq; idiv m2*/

  {MIR_UMOD, "h2 h0 r", "31 D2; X F7 /6 R2", 0},   /* xorl edx,edx; div r2*/
  {MIR_UMOD, "h2 h0 m3", "31 D2; X F7 /6 m2", 0},  /* xorl edx,edx; div m2*/
  {MIR_UMODS, "h2 h0 r", "31 D2; Y F7 /6 R2", 0},  /* xorl edx,edx; div r2*/
  {MIR_UMODS, "h2 h0 m2", "31 D2; Y F7 /6 m2", 0}, /* xorl edx,edx; div m2*/

  IOP (MIR_AND, "23", "21", "83 /4", "81 /4")                                            /*ands*/
  IOP (MIR_OR, "0B", "09", "83 /1", "81 /1") IOP (MIR_XOR, "33", "31", "83 /6", "81 /6") /*(x)ors*/

  FOP (MIR_FADD, "F3 Y 0F 58") DOP (MIR_DADD, "F2 Y 0F 58") FOP (MIR_FSUB, "F3 Y 0F 5C") /**/
  DOP (MIR_DSUB, "F2 Y 0F 5C") FOP (MIR_FMUL, "F3 Y 0F 59") DOP (MIR_DMUL, "F2 Y 0F 59") /**/
  FOP (MIR_FDIV, "F3 Y 0F 5E") DOP (MIR_DDIV, "F2 Y 0F 5E")                              /**/

  LDOP (MIR_LDADD, "DE C1") LDOP (MIR_LDSUB, "DE E9") /* long double adds/subs */
  LDOP (MIR_LDMUL, "DE C9") LDOP (MIR_LDDIV, "DE F9") /* long double muls/divs */

  SHOP (MIR_LSH, "D3 /4", "C1 /4") SHOP (MIR_RSH, "D3 /7", "C1 /7") /* arithm shifts */
  SHOP (MIR_URSH, "D3 /5", "C1 /5")                                 /* logical shifts */

  SHOPS (MIR_LSHS, "D3 /4", "C1 /4") SHOPS (MIR_RSHS, "D3 /7", "C1 /7") /* arithm shifts */
  SHOPS (MIR_URSHS, "D3 /5", "C1 /5")                                   /* logical shifts */

  CMP (MIR_EQ, "0F 94") CMP (MIR_NE, "0F 95") CMP (MIR_LT, "0F 9C")   /* 1.int cmps */
  CMP (MIR_ULT, "0F 92") CMP (MIR_LE, "0F 9E") CMP (MIR_ULE, "0F 96") /* 2.int cmps */
  CMP (MIR_GT, "0F 9F") CMP (MIR_UGT, "0F 97") CMP (MIR_GE, "0F 9D")  /* 3.int cmps */
  CMP (MIR_UGE, "0F 93")                                              /* 4.int cmps */

  CMPS (MIR_EQS, "0F 94") CMPS (MIR_NES, "0F 95") CMPS (MIR_LTS, "0F 9C")   /* 1.short cmps */
  CMPS (MIR_ULTS, "0F 92") CMPS (MIR_LES, "0F 9E") CMPS (MIR_ULES, "0F 96") /* 2.short cmps */
  CMPS (MIR_GTS, "0F 9F") CMPS (MIR_UGTS, "0F 97") CMPS (MIR_GES, "0F 9D")  /* 3.short cmps */
  CMPS (MIR_UGES, "0F 93")                                                  /* 4.short cmps */

  FEQ (MIR_FEQ, "V0", "0F 9B") DEQ (MIR_DEQ, "V0", "0F 9B")   /* 1. fp cmps */
  LDEQ (MIR_LDEQ, "V0", "0F 9B") FEQ (MIR_FNE, "V1", "0F 9A") /* 2. fp cmps */
  DEQ (MIR_DNE, "V1", "0F 9A") LDEQ (MIR_LDNE, "V1", "0F 9A") /* 3. fp cmps */

  FCMP (MIR_FLT, "0F 92") DCMP (MIR_DLT, "0F 92") LDCMP (MIR_LDLT, "0F 92") /*4*/
  FCMP (MIR_FLE, "0F 96") DCMP (MIR_DLE, "0F 96") LDCMP (MIR_LDLE, "0F 96") /*5*/
  FCMP (MIR_FGT, "0F 97") DCMP (MIR_DGT, "0F 97") LDCMP (MIR_LDGT, "0F 97") /*6*/
  FCMP (MIR_FGE, "0F 93") DCMP (MIR_DGE, "0F 93") LDCMP (MIR_LDGE, "0F 93") /*7*/

  {MIR_JMP, "L", "E9 L0", 0}, /* 32-bit offset jmp */
  {MIR_JMP, "l", "EB l0", 0}, /* 8-bit offset jmp */

  {MIR_LADDR, "r L", "X 8D r0 q L1", 0}, /* ip-relative addressing */
  {MIR_JMPI, "r", "Y FF /4 R0", 0},      /* jmp *r */
  {MIR_JMPI, "m3", "Y FF /4 m0", 0},     /* jmp *m0 */

  /* lea table_offset(rip),r11; jmp *(r11,r,8); TableContent */
  {MIR_SWITCH, "r $", "X 8D hB T; Y FF /4 mT", 0},

  BRS (MIR_BT, "75") BRS (MIR_BF, "74")     /* short branches */
  BR (MIR_BT, "0F 85") BR (MIR_BF, "0F 84") /* branches */

  {MIR_BO, "l", "70 l0", 0},   /* 8-bit offset jmp on signed overflow */
  {MIR_UBO, "l", "72 l0", 0},  /* 8-bit offset jmp on unsigned overflow */
  {MIR_BNO, "l", "71 l0", 0},  /* 8-bit offset jmp on signed non-overflow */
  {MIR_UBNO, "l", "73 l0", 0}, /* 8-bit offset jmp on unsigned non-overflow */

  {MIR_BO, "L", "0F 80 L0", 0},   /* 32-bit offset jmp on signed overflow */
  {MIR_UBO, "L", "0F 82 L0", 0},  /* 32-bit offset jmp on unsigned overflow */
  {MIR_BNO, "L", "0F 81 L0", 0},  /* 32-bit offset jmp on signed non-overflow */
  {MIR_UBNO, "L", "0F 83 L0", 0}, /* 32-bit offset jmp on unsigned non-overflow */

  BCMPS (MIR_BEQ, "74") BCMPS (MIR_BNE, "75")  /* 1. int compare and branch */
  BCMPS (MIR_BLT, "7C") BCMPS (MIR_UBLT, "72") /* 2. int compare and branch */
  BCMPS (MIR_BLE, "7E") BCMPS (MIR_UBLE, "76") /* 3. int compare and branch */
  BCMPS (MIR_BGT, "7F") BCMPS (MIR_UBGT, "77") /* 4. int compare and branch */
  BCMPS (MIR_BGE, "7D") BCMPS (MIR_UBGE, "73") /* 5. int compare and branch */

  SBCMPS (MIR_BEQS, "74") SBCMPS (MIR_BNES, "75")  /* 1. short compare and branch */
  SBCMPS (MIR_BLTS, "7C") SBCMPS (MIR_UBLTS, "72") /* 2. short compare and branch */
  SBCMPS (MIR_BLES, "7E") SBCMPS (MIR_UBLES, "76") /* 3. short compare and branch */
  SBCMPS (MIR_BGTS, "7F") SBCMPS (MIR_UBGTS, "77") /* 4. short compare and branch */
  SBCMPS (MIR_BGES, "7D") SBCMPS (MIR_UBGES, "73") /* 5. short compare and branch */

  BCMP (MIR_BEQ, "0F 84") BCMP (MIR_BNE, "0F 85")  /* 1. int compare and branch */
  BCMP (MIR_BLT, "0F 8C") BCMP (MIR_UBLT, "0F 82") /* 2. int compare and branch */
  BCMP (MIR_BLE, "0F 8E") BCMP (MIR_UBLE, "0F 86") /* 3. int compare and branch */
  BCMP (MIR_BGT, "0F 8F") BCMP (MIR_UBGT, "0F 87") /* 4. int compare and branch */
  BCMP (MIR_BGE, "0F 8D") BCMP (MIR_UBGE, "0F 83") /* 5. int compare and branch */

  SBCMP (MIR_BEQS, "0F 84") SBCMP (MIR_BNES, "0F 85")  /* 1. short compare and branch */
  SBCMP (MIR_BLTS, "0F 8C") SBCMP (MIR_UBLTS, "0F 82") /* 2. short compare and branch */
  SBCMP (MIR_BLES, "0F 8E") SBCMP (MIR_UBLES, "0F 86") /* 3. short compare and branch */
  SBCMP (MIR_BGTS, "0F 8F") SBCMP (MIR_UBGTS, "0F 87") /* 4. short compare and branch */
  SBCMP (MIR_BGES, "0F 8D") SBCMP (MIR_UBGES, "0F 83") /* 5. short compare and branch */

#if 0 /* it is switched off because we change the following insn in machinize pass: */
  FBCMP (MIR_FBLT, "0F 82") DBCMP (MIR_DBLT, "0F 82")   /* 1. fp cmp and branch */
  LDBCMP (MIR_LDBLT, "0F 82") FBCMP (MIR_FBLE, "0F 86") /* 2. fp cmp and branch */
  DBCMP (MIR_DBLE, "0F 86") LDBCMP (MIR_LDBLE, "0F 86") /* 3. fp cmp and branch */
#endif

  FBCMPS (MIR_FBGT, "77") DBCMPS (MIR_DBGT, "77")   /* fp cmp and short branch */
  LDBCMPS (MIR_LDBGT, "77") FBCMPS (MIR_FBGE, "73") /* fp cmp and short branch */
  DBCMPS (MIR_DBGE, "73") LDBCMPS (MIR_LDBGE, "73") /* fp cmp and short branch */

  FBCMP (MIR_FBGT, "0F 87") DBCMP (MIR_DBGT, "0F 87")   /* fp cmp and branch */
  LDBCMP (MIR_LDBGT, "0F 87") FBCMP (MIR_FBGE, "0F 83") /* fp cmp and branch */
  DBCMP (MIR_DBGE, "0F 83") LDBCMP (MIR_LDBGE, "0F 83") /* fp cmp and branch */

  /* we don't have short branch patterns for NE as the label will be in two branches: */
  {MIR_FBEQ, "l r r", "Y 0F 2E r1 R2; 7A v2; 74 l0", 0},    /* ucomiss r0,r1;jp l;je rel32 l: */
  {MIR_DBEQ, "l r r", "66 Y 0F 2E r1 R2; 7A v2; 74 l0", 0}, /* ucomisd r0,r1;jp l;je rel32 l: */
  /* fld m2;fld m1;fucomip st,st1;fstp st;jp l;je rel32 l: */
  {MIR_LDBEQ, "l mld mld", "DB /5 m2; DB /5 m1; DF E9; DD D8; 7A v2; 74 l0", 0},

  {MIR_FBEQ, "L r r", "Y 0F 2E r1 R2; 7A v6; 0F 84 L0", 0},    /* ucomiss r0,r1;jp L;je rel32 L: */
  {MIR_DBEQ, "L r r", "66 Y 0F 2E r1 R2; 7A v6; 0F 84 L0", 0}, /* ucomisd r0,r1;jp L;je rel32 L: */
  /* fld m2;fld m1;fucomip st,st1;fstp st;jp L;je rel32 L: */
  {MIR_LDBEQ, "L mld mld", "DB /5 m2; DB /5 m1; DF E9; DD D8; 7A v6; 0F 84 L0", 0},
  {MIR_FBNE, "L r r", "Y 0F 2E r1 R2; 0F 8A L0; 0F 85 L0", 0}, /* ucomiss r0,r1;jp rel32;jne rel32*/
  {MIR_DBNE, "L r r", "66 Y 0F 2E r1 R2; 0F 8A L0; 0F 85 L0",
   0}, /* ucomisd r0,r1;jp rel32;jne rel32*/
  /* fld m2;fld m1;fucomip st,st1;fstp st;jp rel32;jne rel32 */
  {MIR_LDBNE, "L mld mld", "DB /5 m2; DB /5 m1; DF E9; DD D8; 0F 8A L0; 0F 85 L0", 0},

  /* MIR_INLINE and MIR_INLAY are machinized into MIR_CALL: */
  {MIR_CALL, "X i3 $", "FF /2 P1", 0},  /* call *rel32(rip)  */
  {MIR_CALL, "X r $", "Y FF /2 R1", 0}, /* call *r1 */
  {MIR_RET, "$", "C3", 0},              /* ret ax, dx, xmm0, xmm1, st0, st1  */

  {MIR_JCALL, "X i3 $", "FF /4 P1", 0},  /* jmp *rel32(rip)  */
  {MIR_JCALL, "X r $", "Y FF /4 R1", 0}, /* jmp *r */
  {MIR_JRET, "r $", "Y FF /4 R0", 0},    /* jmp *r  */
};

static void target_get_early_clobbered_hard_regs (MIR_insn_t insn, MIR_reg_t *hr1, MIR_reg_t *hr2) {
  MIR_insn_code_t code = insn->code;

  *hr1 = *hr2 = MIR_NON_VAR;
  if (code == MIR_DIV || code == MIR_UDIV || code == MIR_DIVS || code == MIR_UDIVS
      || code == MIR_MOD || code == MIR_UMOD || code == MIR_MODS || code == MIR_UMODS
      || code == MIR_UMULO || code == MIR_UMULOS || code == MIR_UMULH || code == MIR_SMULH) {
    *hr1 = DX_HARD_REG;
  } else if (code == MIR_FEQ || code == MIR_FNE || code == MIR_DEQ || code == MIR_DNE
             || code == MIR_LDEQ || code == MIR_LDNE) {
    *hr1 = R8_HARD_REG;
    *hr2 = R9_HARD_REG;
  } else if (code == MIR_FLT || code == MIR_FLE || code == MIR_FGT || code == MIR_FGE
             || code == MIR_DLT || code == MIR_DLE || code == MIR_DGT || code == MIR_DGE
             || code == MIR_LDLT || code == MIR_LDLE || code == MIR_LDGT || code == MIR_LDGE) {
    *hr1 = R8_HARD_REG;
  } else if (code == MIR_VCMHI32 || code == MIR_VFCMGT32 || code == MIR_VFCMGE32
             || code == MIR_VSSHR64I) {
    *hr1 = V128_SCRATCH_HARD_REG1;
  } else if (code == MIR_VUMINV32 || code == MIR_VFCVTZS32 || code == MIR_VSMULL32LO
             || code == MIR_VSMULL32HI) {
    *hr1 = V128_SCRATCH_HARD_REG1;
    *hr2 = V128_SCRATCH_HARD_REG2;
  }
}

// constraint: esp can not be index

static int int8_p (int64_t v) { return INT8_MIN <= v && v <= INT8_MAX; }
static int MIR_UNUSED uint8_p (int64_t v) { return 0 <= v && v <= UINT8_MAX; }
static int int16_p (int64_t v) { return INT16_MIN <= v && v <= INT16_MAX; }
static int MIR_UNUSED uint16_p (int64_t v) { return 0 <= v && v <= UINT16_MAX; }
static int int32_p (int64_t v) { return INT32_MIN <= v && v <= INT32_MAX; }
static int MIR_UNUSED uint32_p (int64_t v) { return 0 <= v && v <= UINT32_MAX; }

static int dec_value (int ch) { return '0' <= ch && ch <= '9' ? ch - '0' : -1; }

static uint64_t read_dec (const char **ptr) {
  int v;
  const char *p;
  uint64_t res = 0;

  for (p = *ptr; (v = dec_value (*p)) >= 0; p++) {
    gen_assert ((res >> 60) == 0);
    res = res * 10 + v;
  }
  gen_assert (p != *ptr);
  *ptr = p - 1;
  return res;
}

static int pattern_index_cmp (const void *a1, const void *a2) {
  int i1 = *(const int *) a1, i2 = *(const int *) a2;
  int c1 = (int) patterns[i1].code, c2 = (int) patterns[i2].code;

  return c1 != c2 ? c1 - c2 : (long) i1 - (long) i2;
}

static int get_max_insn_size (gen_ctx_t gen_ctx, const char *replacement);

static void patterns_init (gen_ctx_t gen_ctx) {
  MIR_alloc_t alloc = gen_alloc (gen_ctx);
  int i, ind, n = sizeof (patterns) / sizeof (struct pattern);
  MIR_insn_code_t prev_code, code;
  insn_pattern_info_t *info_addr;
  insn_pattern_info_t pinfo = {0, 0};

  VARR_CREATE (int, pattern_indexes, alloc, 0);
  for (i = 0; i < n; i++) {
    patterns[i].max_insn_size = get_max_insn_size (gen_ctx, patterns[i].replacement);
#if 0
    fprintf (stderr, "size of \"%s\" = %d\n", patterns[i].replacement,
	     patterns[i].max_insn_size);
#endif
    VARR_PUSH (int, pattern_indexes, i);
  }
  qsort (VARR_ADDR (int, pattern_indexes), n, sizeof (int), pattern_index_cmp);
  VARR_CREATE (insn_pattern_info_t, insn_pattern_info, alloc, 0);
  for (i = 0; i < MIR_INSN_BOUND; i++) VARR_PUSH (insn_pattern_info_t, insn_pattern_info, pinfo);
  info_addr = VARR_ADDR (insn_pattern_info_t, insn_pattern_info);
  for (prev_code = MIR_INSN_BOUND, i = 0; i < n; i++) {
    ind = VARR_GET (int, pattern_indexes, i);
    if ((code = patterns[ind].code) != prev_code) {
      if (i != 0) info_addr[prev_code].num = i - info_addr[prev_code].start;
      info_addr[code].start = i;
      prev_code = code;
    }
  }
  assert (prev_code != MIR_INSN_BOUND);
  info_addr[prev_code].num = n - info_addr[prev_code].start;
}

static int64_t int_value (gen_ctx_t gen_ctx, const MIR_op_t *op) {
  gen_assert (op->mode == MIR_OP_REF || op->mode == MIR_OP_INT || op->mode == MIR_OP_UINT);
  return (op->mode != MIR_OP_REF ? op->u.i : (int64_t) get_ref_value (gen_ctx, op));
}

static int pattern_match_p (gen_ctx_t gen_ctx, const struct pattern *pat, MIR_insn_t insn,
                            int try_short_jump_p) {
  MIR_context_t ctx = gen_ctx->ctx;
  size_t nop, nops = MIR_insn_nops (ctx, insn);
  const char *p;
  char ch, start_ch;
  MIR_op_mode_t mode;
  MIR_op_t original;
  const MIR_op_t *op_ref;
  MIR_reg_t hr;

  for (nop = 0, p = pat->pattern; *p != 0; p++, nop++) {
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '$') return TRUE;
    if (MIR_call_code_p (insn->code) && nop >= nops) return FALSE;
    gen_assert (nop < nops);
    op_ref = &insn->ops[nop];
    switch (start_ch = *p) {
    case 'X': break;
    case 'r':
      if (op_ref->mode != MIR_OP_VAR) return FALSE;
      break;
    case 't':
      if (op_ref->mode != MIR_OP_VAR
          || !(AX_HARD_REG == op_ref->u.var || op_ref->u.var == CX_HARD_REG
               || op_ref->u.var == DX_HARD_REG || op_ref->u.var == BX_HARD_REG))
        return FALSE;
      break;
    case 'h':
      if (op_ref->mode != MIR_OP_VAR) return FALSE;
      ch = *++p;
      gen_assert ('0' <= ch && ch <= '9');
      hr = ch - '0';
      ch = *++p;
      if ('0' <= ch && ch <= '9')
        hr = hr * 10 + ch - '0';
      else
        --p;
      if (op_ref->u.var != hr) return FALSE;
      break;
    case 'z':
      if ((op_ref->mode != MIR_OP_INT && op_ref->mode != MIR_OP_UINT) || op_ref->u.i != 0)
        return FALSE;
      break;
    case 'i': {
      if (op_ref->mode != MIR_OP_INT && op_ref->mode != MIR_OP_UINT && op_ref->mode != MIR_OP_REF)
        return FALSE;
      ch = *++p;
      gen_assert ('0' <= ch && ch <= '3');
      int64_t n = int_value (gen_ctx, op_ref);
      if ((ch == '0' && !int8_p (n)) || (ch == '1' && !int16_p (n)) || (ch == '2' && !int32_p (n)))
        return FALSE;
      break;
    }
    case 's':
      if ((op_ref->mode != MIR_OP_INT && op_ref->mode != MIR_OP_UINT)
          || (op_ref->u.i != 1 && op_ref->u.i != 2 && op_ref->u.i != 4 && op_ref->u.i != 8))
        return FALSE;
      break;
    case 'c': {
      uint64_t dec_val;
      p++;
      dec_val = read_dec (&p);
      if ((op_ref->mode != MIR_OP_INT && op_ref->mode != MIR_OP_UINT) || op_ref->u.u != dec_val)
        return FALSE;
      break;
    }
    case 'm': {
      MIR_type_t type, type2, type3 = MIR_T_BOUND;
      int u_p, s_p;

      u_p = s_p = TRUE;
      ch = *++p;
      switch (ch) {
      case 'f':
        type = MIR_T_F;
        type2 = MIR_T_BOUND;
        break;
      case 'd':
        type = MIR_T_D;
        type2 = MIR_T_BOUND;
        break;
      case 'v':
        type = MIR_T_V128;
        type2 = MIR_T_BOUND;
        break;
      case 'l':
        ch = *++p;
        gen_assert (ch == 'd');
        type = MIR_T_LD;
        type2 = MIR_T_BOUND;
        break;
      case 'u':
      case 's':
        u_p = ch == 'u';
        s_p = ch == 's';
        ch = *++p;
        /* falls through */
      default:
        gen_assert ('0' <= ch && ch <= '3');
        if (ch == '0') {
          type = u_p ? MIR_T_U8 : MIR_T_I8;
          type2 = u_p && s_p ? MIR_T_I8 : MIR_T_BOUND;
        } else if (ch == '1') {
          type = u_p ? MIR_T_U16 : MIR_T_I16;
          type2 = u_p && s_p ? MIR_T_I16 : MIR_T_BOUND;
        } else if (ch == '2') {
          type = u_p ? MIR_T_U32 : MIR_T_I32;
          type2 = u_p && s_p ? MIR_T_I32 : MIR_T_BOUND;
#if MIR_PTR32
          if (u_p) type3 = MIR_T_P;
#endif
        } else {
          type = u_p ? MIR_T_U64 : MIR_T_I64;
          type2 = u_p && s_p ? MIR_T_I64 : MIR_T_BOUND;
#if MIR_PTR64
          type3 = MIR_T_P;
#endif
        }
      }
      /* LD pseudos always get memory: */
      if (type == MIR_T_LD && op_ref->mode == MIR_OP_VAR && op_ref->u.var > MAX_HARD_REG) break;
      if (op_ref->mode != MIR_OP_VAR_MEM) return FALSE;
      if (op_ref->u.var_mem.type != type && op_ref->u.var_mem.type != type2
          && op_ref->u.var_mem.type != type3)
        return FALSE;
      if (op_ref->u.var_mem.index != MIR_NON_VAR && op_ref->u.var_mem.scale != 1
          && op_ref->u.var_mem.scale != 2 && op_ref->u.var_mem.scale != 4
          && op_ref->u.var_mem.scale != 8)
        return FALSE;
      if (!int32_p (op_ref->u.var_mem.disp)) return FALSE;
      break;
    }
    case 'L': break;
    case 'l':
      if (op_ref->mode != MIR_OP_LABEL) return FALSE;
      if (!try_short_jump_p) return FALSE; /* we are in size estimation mode */
      int64_t disp = ((int64_t) get_label_disp (gen_ctx, op_ref->u.label)
                      - (int64_t) VARR_LENGTH (uint8_t, result_code));
      /* short->long (+1 for long jump prefix +3 for offset), minimal jump is 2 bytes: */
      disp = disp < 0 ? disp - (pat->max_insn_size + 4) : disp - 2;
      if (-128 <= disp && disp < 128) break;
      return FALSE;
    case '0':
    case '1':
    case '2':
    case '3':
    case '4':
    case '5':
    case '6':
    case '7':
    case '8':
    case '9': {
      size_t n = start_ch - '0';
      gen_assert (n < nop);
      original = insn->ops[n];
      mode = op_ref->mode;
      if (mode == MIR_OP_UINT) mode = MIR_OP_INT;
      if (original.mode != mode && (original.mode != MIR_OP_UINT || mode != MIR_OP_INT))
        return FALSE;
      gen_assert (mode == MIR_OP_VAR || mode == MIR_OP_INT || mode == MIR_OP_FLOAT
                  || mode == MIR_OP_DOUBLE || mode == MIR_OP_LDOUBLE || mode == MIR_OP_VAR_MEM
                  || mode == MIR_OP_LABEL);
      if (mode == MIR_OP_VAR && op_ref->u.var != original.u.var)
        return FALSE;
      else if (mode == MIR_OP_INT && op_ref->u.i != original.u.i)
        return FALSE;
      else if (mode == MIR_OP_FLOAT && op_ref->u.f != original.u.f)
        return FALSE;
      else if (mode == MIR_OP_DOUBLE && op_ref->u.d != original.u.d)
        return FALSE;
      else if (mode == MIR_OP_LDOUBLE && op_ref->u.ld != original.u.ld)
        return FALSE;
      else if (mode == MIR_OP_LABEL && op_ref->u.label != original.u.label)
        return FALSE;
      else if (mode == MIR_OP_VAR_MEM
               && (op_ref->u.var_mem.type != original.u.var_mem.type
                   || op_ref->u.var_mem.disp != original.u.var_mem.disp
                   || op_ref->u.var_mem.base != original.u.var_mem.base
                   || op_ref->u.var_mem.index != original.u.var_mem.index
                   || (op_ref->u.var_mem.index != MIR_NON_VAR
                       && op_ref->u.var_mem.scale != original.u.var_mem.scale)))
        return FALSE;
      break;
    }
    default: gen_assert (FALSE);
    }
  }
  gen_assert (nop == nops);
  return TRUE;
}

static int find_insn_pattern (gen_ctx_t gen_ctx, MIR_insn_t insn, int *size) {
  int i, ind;
  const struct pattern *pat;
  insn_pattern_info_t info = VARR_GET (insn_pattern_info_t, insn_pattern_info, insn->code);

  for (i = 0; i < info.num; i++) {
    ind = VARR_GET (int, pattern_indexes, info.start + i);
    pat = &patterns[ind];
    if (pattern_match_p (gen_ctx, pat, insn, size == NULL)) {
      if (size != NULL) *size = patterns[ind].max_insn_size;
      return ind;
    }
  }
  return -1;
}

static void patterns_finish (gen_ctx_t gen_ctx) {
  VARR_DESTROY (int, pattern_indexes);
  VARR_DESTROY (insn_pattern_info_t, insn_pattern_info);
}

static int hex_value (int ch) {
  return '0' <= ch && ch <= '9' ? ch - '0' : 'A' <= ch && ch <= 'F' ? ch - 'A' + 10 : -1;
}

static uint64_t read_hex (const char **ptr) {
  int v;
  const char *p;
  uint64_t res = 0;

  for (p = *ptr; (v = hex_value (*p)) >= 0; p++) {
    gen_assert ((res >> 60) == 0);
    res = res * 16 + v;
  }
  gen_assert (p != *ptr);
  *ptr = p - 1;
  return res;
}

static void setup_r (int *rex, int *r, int v) {
  gen_assert ((rex == NULL || *rex < 0) && *r < 0 && v >= 0 && v <= MAX_HARD_REG);
  if (v >= 16) v -= 16;
  if (v >= 8) {
    if (rex != NULL) *rex = 1;
    v -= 8;
  }
  *r = v;
}

static void setup_rm_byte (int *rex, int *high, int *r, int v) {
  gen_assert ((rex == NULL || *rex < 0) && *r < 0 && v >= 0 && v <= MAX_HARD_REG);
  if (v >= 16) v -= 16;
  if (v >= 4) {
    if (rex != NULL) *rex = 1;
  }
  if (v >= 8) {
    if (high != NULL) *high = 1;
    v -= 8;
  }
  *r = v;
}

static void setup_reg (int *rex_reg, int *reg, int v) { setup_r (rex_reg, reg, v); }

static void setup_rm (int *rex_b, int *rm, int v) { setup_r (rex_b, rm, v); }

static void setup_mod (int *mod, int v) {
  gen_assert (*mod < 0 && v >= 0 && v <= 3);
  *mod = v;
}

static void setup_scale (int *scale, int v) {
  gen_assert (*scale < 0 && v >= 0 && v <= 3);
  *scale = v;
}

static void setup_base (int *rex_b, int *base, int v) { setup_r (rex_b, base, v); }

static void setup_index (int *rex_i, int *index, int v) { setup_r (rex_i, index, v); }

static void setup_rip_rel_addr (MIR_disp_t rip_disp, int *mod, int *rm, int64_t *disp32) {
  gen_assert (*mod < 0 && *rm < 0 && *disp32 < 0);
  setup_rm (NULL, rm, 5);
  gen_assert (int32_p (rip_disp));
  setup_mod (mod, 0);
  *disp32 = (uint32_t) rip_disp;
}

static void setup_mem (MIR_mem_t mem, int *mod, int *rm, int *scale, int *base, int *rex_b,
                       int *index, int *rex_x, int *disp8, int64_t *disp32) {
  MIR_disp_t disp = mem.disp;

  gen_assert (*disp8 < 0 && *disp32 < 0 && mem.index != SP_HARD_REG);
  if (mem.index == MIR_NON_VAR && mem.base == MIR_NON_VAR) { /* SIB: disp only */
    setup_rm (NULL, rm, 4);
    *disp32 = (uint32_t) disp;
    setup_base (NULL, base, BP_HARD_REG);
    setup_index (NULL, index, SP_HARD_REG);
  } else if (mem.index == MIR_NON_VAR && mem.base != SP_HARD_REG && mem.base != R12_HARD_REG) {
    setup_rm (rex_b, rm, mem.base);
    if (disp == 0 && mem.base != BP_HARD_REG && mem.base != R13_HARD_REG) {
      setup_mod (mod, 0);
    } else if (int8_p (disp)) {
      setup_mod (mod, 1);
      *disp8 = (uint8_t) disp;
    } else {
      setup_mod (mod, 2);
      *disp32 = (uint32_t) disp;
    }
  } else if (mem.index == MIR_NON_VAR) { /* SIB: only base = sp or r12 */
    setup_rm (NULL, rm, 4);
    setup_index (NULL, index, SP_HARD_REG);
    setup_base (rex_b, base, mem.base);
    if (disp == 0) {
      setup_mod (mod, 0);
    } else if (int8_p (disp)) {
      setup_mod (mod, 1);
      *disp8 = (uint8_t) disp;
    } else {
      setup_mod (mod, 2);
      *disp32 = (uint32_t) disp;
    }
  } else if (mem.base == MIR_NON_VAR) { /* SIB: index with scale only */
    setup_rm (NULL, rm, 4);
    setup_index (rex_x, index, mem.index);
    setup_base (NULL, base, BP_HARD_REG);
    setup_mod (mod, 0);
    *disp32 = (uint32_t) disp;
    setup_scale (scale, mem.scale == 1 ? 0 : mem.scale == 2 ? 1 : mem.scale == 4 ? 2 : 3);
  } else { /* SIB: base and index */
    setup_rm (NULL, rm, 4);
    setup_base (rex_b, base, mem.base);
    setup_index (rex_x, index, mem.index);
    setup_scale (scale, mem.scale == 1 ? 0 : mem.scale == 2 ? 1 : mem.scale == 4 ? 2 : 3);
    if (disp == 0 && mem.base != BP_HARD_REG && mem.base != R13_HARD_REG) {
      setup_mod (mod, 0);
    } else if (int8_p (disp)) {
      setup_mod (mod, 1);
      *disp8 = (uint8_t) disp;
    } else {
      setup_mod (mod, 2);
      *disp32 = (uint32_t) disp;
    }
  }
}

static void put_byte (struct gen_ctx *gen_ctx, int byte) { VARR_PUSH (uint8_t, result_code, byte); }

static void put_uint64 (struct gen_ctx *gen_ctx, uint64_t v, int nb) {
  for (; nb > 0; nb--) {
    put_byte (gen_ctx, v & 0xff);
    v >>= 8;
  }
}

static void set_int64 (uint8_t *addr, int64_t v, int nb) {
  for (; nb > 0; nb--) {
    *addr++ = v & 0xff;
    v >>= 8;
  }
}

static int64_t get_int64 (uint8_t *addr, int nb) {
  int64_t v = 0;
  int i, sh = (8 - nb) * 8;

  for (i = nb - 1; i >= 0; i--) v = (v << 8) | addr[i];
  if (sh > 0) v = (v << sh) >> sh; /* make it signed */
  return v;
}

static size_t add_to_const_pool (struct gen_ctx *gen_ctx, uint64_t v) {
  uint64_t *addr = VARR_ADDR (uint64_t, const_pool);
  size_t n, len = VARR_LENGTH (uint64_t, const_pool);

  for (n = 0; n < len; n++)
    if (addr[n] == v) return n;
  VARR_PUSH (uint64_t, const_pool, v);
  return len;
}

static int setup_imm_addr (struct gen_ctx *gen_ctx, uint64_t v, int *mod, int *rm, int64_t *disp32,
                           int call_p, MIR_item_t func_item) {
  const_ref_t cr;
  size_t n;

  n = add_to_const_pool (gen_ctx, v);
  setup_rip_rel_addr (0, mod, rm, disp32);
  cr.call_p = call_p;
  cr.func_item = func_item;
  cr.pc = 0;
  cr.next_insn_disp = 0;
  cr.const_num = n;
  cr.hi = 0;
  VARR_PUSH (const_ref_t, const_refs, cr);
  return (int) VARR_LENGTH (const_ref_t, const_refs) - 1;
}

static int get_max_insn_size (gen_ctx_t gen_ctx MIR_UNUSED, const char *replacement) {
  if (strcmp (replacement, "@packed-f32") == 0) return 512;
  if (strcmp (replacement, "@mmx-shift") == 0) return 32;
  if (strcmp (replacement, "@v128") == 0) return 64;
  if (strcmp (replacement, "@vraw") == 0) return 160;
  const char *p, *insn_str;
  int size = 0;

  for (insn_str = replacement;; insn_str = p + 1) {
    char ch, start_ch;
    int opcode0_p = FALSE, opcode1_p = FALSE, opcode2_p = FALSE;
    int rex_p = FALSE, modrm_p = FALSE, addr_p = FALSE, prefix_p = FALSE;
    int disp8_p = FALSE, imm8_p = FALSE, disp32_p = FALSE, imm32_p = FALSE, imm64_p = FALSE;
    int switch_table_addr_p = FALSE;

    for (p = insn_str; (ch = *p) != '\0' && ch != ';'; p++) {
      if (hex_value (ch = *p) >= 0) {
        hex_value (ch = *++p);
        if (!opcode0_p)
          opcode0_p = TRUE;
        else if (!opcode1_p)
          opcode1_p = TRUE;
        else {
          gen_assert (!opcode2_p);
          opcode2_p = TRUE;
        }
        p++;
      }
      if ((ch = *p) == 0 || ch == ';') break;
      switch ((start_ch = ch = *p)) {
      case ' ':
      case '\t': break;
      case 'X':
      case 'Y':
      case 'Z':
        if (opcode0_p) {
          gen_assert (!opcode1_p);
          prefix_p = opcode0_p;
          opcode0_p = FALSE;
        }
        rex_p = TRUE;
        break;
      case 'r':
      case 'R':
      case 'S':
        ch = *++p;
        gen_assert ('0' <= ch && ch <= '9');
        modrm_p = TRUE;
        break;
      case 'm':
        ch = *++p;
        modrm_p = TRUE;
        addr_p = TRUE;
        if (ch == 's') {
          ++p; read_hex (&p); disp8_p = TRUE;
        } else if (ch == 't') { /* -16(%rsp) */
          disp8_p = TRUE;
        } else if (ch == 'T') {
          disp8_p = TRUE;
        } else {
          gen_assert ('0' <= ch && ch <= '2');
          disp32_p = TRUE;
        }
        break;
      case 'a':
        ch = *++p;
        addr_p = TRUE;
        if (ch == 'p') {
          disp32_p = TRUE;
        } else if (ch == 'd') {
          ++p;
          uint64_t disp = read_hex (&p);
          if (int8_p (disp))
            disp8_p = TRUE;
          else
            disp32_p = TRUE;
        } else {
          gen_assert (ch == 'm');
        }
        break;
      case 'i':
      case 'I':
      case 'J':
        ch = *++p;
        gen_assert ('0' <= ch && ch <= '7');
        if (start_ch == 'i') {
          imm8_p = TRUE;
        } else if (start_ch == 'I') {
          imm32_p = TRUE;
        } else {
          imm64_p = TRUE;
        }
        break;
      case 'T': switch_table_addr_p = modrm_p = TRUE; break;
      case 'q': modrm_p = TRUE; break;
      case 'l': disp8_p = TRUE; goto label_rest;
      case 'L':
        disp32_p = TRUE;
      label_rest:
        ch = *++p;
        gen_assert ('0' <= ch && ch <= '2');
        break;
      case 'P':
        ch = *++p;
        gen_assert ('0' <= ch && ch <= '7');
        modrm_p = TRUE;
        disp32_p = TRUE;
        break;
      case '/':
        ch = *++p;
        gen_assert ('0' <= ch && ch <= '7');
        modrm_p = TRUE;
        break;
      case '+':
        ch = *++p;
        if (ch == 'h') {
          ch = *++p;
        } else {
          gen_assert ('0' <= ch && ch <= '2');
        }
        opcode0_p = TRUE;
        break;
      case 'c':  // ???
        ++p;
        read_hex (&p);
        gen_assert (!disp32_p);
        disp32_p = TRUE;
        break;
      case 'h':
        ++p;
        read_hex (&p);
        modrm_p = TRUE;
        break;
      case 'H':
        ++p;
        read_hex (&p);
        modrm_p = TRUE;
        break;
      case 'v':
      case 'V':
        ++p;
        read_hex (&p);
        if (start_ch == 'v') {
          imm8_p = TRUE;
        } else {
          imm32_p = TRUE;
        }
        break;
      default: gen_assert (FALSE);
      }
    }
    if (prefix_p) size++;
    if (rex_p) size++;
    if (opcode0_p) size++;
    if (opcode1_p) size++;
    if (opcode2_p) size++;
    if (modrm_p) size++;
    if (addr_p) size++;
    if (disp8_p) size++;
    if (disp32_p) size += 4;
    if (imm8_p) size++;
    if (imm32_p) size += 4;
    if (imm64_p) size += 8;
    if (switch_table_addr_p) size += 4;
    if (ch == '\0') break;
  }
  return size;
}

static void packed_f32_mem_code (gen_ctx_t gen_ctx, unsigned opcode, unsigned reg,
                                 unsigned base, MIR_disp_t disp, int wide) {
  gen_assert (reg < 16 && base < 16 && disp == (int32_t) disp);
  unsigned rex = 0x40 | (wide ? 8 : 0) | ((reg >> 3) << 2) | (base >> 3);
  if (rex != 0x40) put_byte (gen_ctx, rex);
  if (opcode > 0xff) put_byte (gen_ctx, opcode >> 8);
  put_byte (gen_ctx, opcode & 0xff);
  int small = disp >= -128 && disp <= 127;
  put_byte (gen_ctx, (small ? 0x40 : 0x80) | ((reg & 7) << 3) | (base & 7));
  if ((base & 7) == 4) put_byte (gen_ctx, 0x24);
  put_uint64 (gen_ctx, (uint64_t) disp, small ? 1 : 4);
}

static void packed_f32_spill (gen_ctx_t gen_ctx, MIR_op_t op, unsigned reg, int load) {
  gen_assert (op.mode == MIR_OP_VAR_MEM && op.u.var_mem.index == MIR_NON_VAR);
  gen_assert (op.u.var_mem.type == MIR_T_I64 || op.u.var_mem.type == MIR_T_U64);
  unsigned base = op.u.var_mem.base;
  gen_assert (base == FP_HARD_REG || base == SP_HARD_REG);
  packed_f32_mem_code (gen_ctx, load ? 0x8b : 0x89, reg, base,
                      op.u.var_mem.disp + (base == SP_HARD_REG ? 72 : 0), TRUE);
}

static void packed_f32_rr_code (gen_ctx_t gen_ctx, unsigned prefix, unsigned opcode,
                               unsigned dst, unsigned src) {
  if (prefix) put_byte (gen_ctx, prefix);
  const unsigned rex = 0x40 | ((dst >> 3) << 2) | (src >> 3);
  if (rex != 0x40) put_byte (gen_ctx, rex);
  put_byte (gen_ctx, 0x0f); put_byte (gen_ctx, opcode);
  put_byte (gen_ctx, 0xc0 | ((dst & 7) << 3) | (src & 7));
}

static void packed_f32_shift_code (gen_ctx_t gen_ctx, unsigned subop,
                                  unsigned reg, unsigned amount) {
  put_byte (gen_ctx, 0x66);
  if (reg >= 8) put_byte (gen_ctx, 0x41);
  put_byte (gen_ctx, 0x0f); put_byte (gen_ctx, 0x72);
  put_byte (gen_ctx, 0xc0 | (subop << 3) | (reg & 7));
  put_byte (gen_ctx, amount);
}

static void out_scalar_f32 (gen_ctx_t gen_ctx, MIR_insn_t insn) {
  gen_assert (insn->nops == 4);
  put_byte (gen_ctx, 0x9c);
  const uint8_t reserve[] = {0x48, 0x8d, 0x64, 0x24, 0xc0};
  for (size_t n = 0; n < sizeof reserve; ++n) put_byte (gen_ctx, reserve[n]);
  for (unsigned n = 1; n < 4; ++n)
    if (insn->ops[n].mode == MIR_OP_VAR)
      packed_f32_mem_code (gen_ctx, 0x89, insn->ops[n].u.var, SP_HARD_REG, (n - 1) * 8, TRUE);
  for (unsigned n = 1; n < 4; ++n) {
    if (insn->ops[n].mode == MIR_OP_VAR) continue;
    packed_f32_spill (gen_ctx, insn->ops[n], 10, TRUE);
    packed_f32_mem_code (gen_ctx, 0x89, 10, SP_HARD_REG, (n - 1) * 8, TRUE);
  }
  packed_f32_mem_code (gen_ctx, 0x0fae, 3, SP_HARD_REG, 48, FALSE);
  packed_f32_mem_code (gen_ctx, 0x8b, 10, SP_HARD_REG, 16, FALSE);
  const uint8_t control[] = {0x41, 0x81, 0xe2, 0x00, 0x60, 0x00, 0x00,
                             0x41, 0x81, 0xca, 0x80, 0x1f, 0x00, 0x00};
  for (size_t n = 0; n < sizeof control; ++n) put_byte (gen_ctx, control[n]);
  packed_f32_mem_code (gen_ctx, 0x89, 10, SP_HARD_REG, 16, FALSE);
  packed_f32_mem_code (gen_ctx, 0x0fae, 2, SP_HARD_REG, 16, FALSE);
  const unsigned tmp = TEMP_FLOAT_HARD_REG1 - XMM0_HARD_REG;
  const int to_int = insn->code == MIR_F32TOI32 || insn->code == MIR_F32TOI32Z;
  unsigned opcode;
  switch (insn->code) {
  case MIR_F32ADD: opcode = 0x58; break;
  case MIR_F32SUB: opcode = 0x5c; break;
  case MIR_F32MUL: opcode = 0x59; break;
  case MIR_F32DIV: opcode = 0x5e; break;
  case MIR_F32SQRT: opcode = 0x51; break;
  case MIR_I32TOF32: opcode = 0x2a; break;
  case MIR_F32TOI32: opcode = 0x2d; break;
  case MIR_F32TOI32Z: opcode = 0x2c; break;
  default: gen_assert (FALSE); opcode = 0; break;
  }
  if (insn->code <= MIR_F32DIV) {
    put_byte (gen_ctx, 0xf3);
    packed_f32_mem_code (gen_ctx, 0x0f10, tmp, SP_HARD_REG, 0, FALSE);
  }
  put_byte (gen_ctx, 0xf3);
  packed_f32_mem_code (gen_ctx, 0x0f00 | opcode, to_int ? 10 : tmp,
                      SP_HARD_REG, insn->code <= MIR_F32DIV ? 8 : 0, FALSE);
  if (to_int) packed_f32_mem_code (gen_ctx, 0x89, 10, SP_HARD_REG, 0, FALSE);
  else {
    put_byte (gen_ctx, 0xf3);
    packed_f32_mem_code (gen_ctx, 0x0f11, tmp, SP_HARD_REG, 0, FALSE);
  }
  packed_f32_mem_code (gen_ctx, 0x0fae, 3, SP_HARD_REG, 40, FALSE);
  packed_f32_mem_code (gen_ctx, 0x0fae, 2, SP_HARD_REG, 48, FALSE);
  packed_f32_mem_code (gen_ctx, 0x8b, 10, SP_HARD_REG, 40, FALSE);
  const uint8_t mask[] = {0x41, 0x83, 0xe2, 0x3f};
  for (size_t n = 0; n < sizeof mask; ++n) put_byte (gen_ctx, mask[n]);
  packed_f32_mem_code (gen_ctx, 0x89, 10, SP_HARD_REG, 4, FALSE);
  MIR_op_t out = insn->ops[0];
  unsigned reg = out.mode == MIR_OP_VAR ? out.u.var : 10;
  packed_f32_mem_code (gen_ctx, 0x8b, reg, SP_HARD_REG, 0, TRUE);
  if (out.mode != MIR_OP_VAR) packed_f32_spill (gen_ctx, out, reg, FALSE);
  const uint8_t release[] = {0x48, 0x8d, 0x64, 0x24, 0x40, 0x9d};
  for (size_t n = 0; n < sizeof release; ++n) put_byte (gen_ctx, release[n]);
}

static void out_packed_f32 (gen_ctx_t gen_ctx, MIR_insn_t insn) {
  const int convert = insn->code == MIR_I32X2TOF32;
  const int reciprocal = insn->code == MIR_F32X4RCP || insn->code == MIR_F32X4RSQRT;
  const int unary = convert || reciprocal || insn->code == MIR_F32X4SQRT;
  const unsigned outputs = convert ? 2 : 3;
  gen_assert (insn->nops == (convert ? 4 : unary ? 6 : 8));
  put_byte (gen_ctx, 0x9c); /* pushfq */
  const uint8_t reserve[] = {0x48, 0x8d, 0x64, 0x24, 0xc0}; /* lea rsp,[rsp-64] */
  for (size_t n = 0; n < sizeof reserve; ++n) put_byte (gen_ctx, reserve[n]);
  for (unsigned n = outputs; n < insn->nops; ++n) {
    MIR_op_t op = insn->ops[n];
    if (op.mode != MIR_OP_VAR) continue;
    gen_assert (op.u.var < 16 && op.u.var != SP_HARD_REG);
    packed_f32_mem_code (gen_ctx, 0x89, op.u.var, SP_HARD_REG, (n + 1 == insn->nops ? 4 : n - outputs) * 8, TRUE);
  }
  for (unsigned n = outputs; n < insn->nops; ++n) {
    if (insn->ops[n].mode == MIR_OP_VAR) continue;
    packed_f32_spill (gen_ctx, insn->ops[n], 10, TRUE);
    packed_f32_mem_code (gen_ctx, 0x89, 10, SP_HARD_REG, (n + 1 == insn->nops ? 4 : n - outputs) * 8, TRUE);
  }
  packed_f32_mem_code (gen_ctx, 0x0fae, 3, SP_HARD_REG, 48, FALSE); /* stmxcsr */
  packed_f32_mem_code (gen_ctx, 0x8b, 10, SP_HARD_REG, 32, FALSE);
  const uint8_t control[] = {0x41, 0x81, 0xe2, 0x00, 0x60, 0x00, 0x00, /* and r10d,6000 */
                             0x41, 0x81, 0xca, 0x80, 0x1f, 0x00, 0x00}; /* or r10d,1f80 */
  for (size_t n = 0; n < sizeof control; ++n) put_byte (gen_ctx, control[n]);
  packed_f32_mem_code (gen_ctx, 0x89, 10, SP_HARD_REG, 32, FALSE);
  packed_f32_mem_code (gen_ctx, 0x0fae, 2, SP_HARD_REG, 32, FALSE); /* ldmxcsr */
  unsigned a = TEMP_FLOAT_HARD_REG1 - XMM0_HARD_REG;
  unsigned b = TEMP_FLOAT_HARD_REG2 - XMM0_HARD_REG;
  if (convert) {
    /* MOVQ clears the unused upper lanes, so CVTDQ2PS raises no extra flags. */
    put_byte (gen_ctx, 0xf3);
    packed_f32_mem_code (gen_ctx, 0x0f7e, a, SP_HARD_REG, 0, FALSE);
  } else packed_f32_mem_code (gen_ctx, 0x0f10, a, SP_HARD_REG, 0, FALSE);
  if (reciprocal && curr_func_item->u.func->x86_native_reciprocal_p) {
    packed_f32_rr_code (gen_ctx, 0, insn->code == MIR_F32X4RSQRT ? 0x52 : 0x53, a, a);
  } else if (reciprocal) {
    if (insn->code == MIR_F32X4RSQRT) packed_f32_rr_code (gen_ctx, 0, 0x51, a, a);
    packed_f32_rr_code (gen_ctx, 0x66, 0x76, b, b); /* pcmpeqd b,b */
    packed_f32_shift_code (gen_ctx, 2, b, 25);     /* psrld b,25 */
    packed_f32_shift_code (gen_ctx, 6, b, 23);     /* pslld b,23: 0x3f800000 */
    packed_f32_rr_code (gen_ctx, 0, 0x5e, b, a);  /* divps b,a */
    a = b;
  } else {
    if (unary) b = a;
    else packed_f32_mem_code (gen_ctx, 0x0f10, b, SP_HARD_REG, 16, FALSE);
    unsigned arithmetic;
    switch (insn->code) {
    case MIR_F32X4ADD: arithmetic = 0x58; break;
    case MIR_F32X4MUL: arithmetic = 0x59; break;
    case MIR_F32X4SUB: arithmetic = 0x5c; break;
    case MIR_F32X4DIV: arithmetic = 0x5e; break;
    case MIR_F32X4SQRT: arithmetic = 0x51; break;
    case MIR_I32X2TOF32: arithmetic = 0x5b; break; /* cvtdq2ps */
    default: gen_assert (FALSE); arithmetic = 0; break;
    }
    packed_f32_rr_code (gen_ctx, 0, arithmetic, a, b);
  }
  packed_f32_mem_code (gen_ctx, 0x0f11, a, SP_HARD_REG, 0, FALSE);
  packed_f32_mem_code (gen_ctx, 0x0fae, 3, SP_HARD_REG, 40, FALSE);
  packed_f32_mem_code (gen_ctx, 0x0fae, 2, SP_HARD_REG, 48, FALSE);
  packed_f32_mem_code (gen_ctx, 0x8b, 10, SP_HARD_REG, 40, FALSE);
  put_byte (gen_ctx, 0x41); put_byte (gen_ctx, 0x83); put_byte (gen_ctx, 0xe2);
  put_byte (gen_ctx, 0x3f); /* and r10d,3f */
  packed_f32_mem_code (gen_ctx, 0x89, 10, SP_HARD_REG, 40, TRUE);
  for (unsigned n = 0; n < outputs; ++n) {
    MIR_op_t op = insn->ops[n];
    unsigned reg = op.mode == MIR_OP_VAR ? op.u.var : 10;
    gen_assert (op.mode != MIR_OP_VAR || (reg < 16 && reg != 10 && reg != 11
                                        && reg != SP_HARD_REG && reg != FP_HARD_REG));
    packed_f32_mem_code (gen_ctx, 0x8b, reg, SP_HARD_REG, n + 1 == outputs ? 40 : n * 8, TRUE);
    if (op.mode != MIR_OP_VAR) packed_f32_spill (gen_ctx, op, reg, FALSE);
  }
  const uint8_t release[] = {0x48, 0x8d, 0x64, 0x24, 0x40, 0x9d}; /* lea rsp,[rsp+64]; popfq */
  for (size_t n = 0; n < sizeof release; ++n) put_byte (gen_ctx, release[n]);
}

/* One SSE instruction with a register ModRM: [prefix] [REX] opcode (0F xx, 0F 38 xx or 0F 3A xx)
   modrm [imm8]. */
static void v128_rr (gen_ctx_t gen_ctx, unsigned prefix, unsigned opcode, int w, unsigned reg,
                     unsigned rm, int imm8) {
  gen_assert (reg < 16 && rm < 16);
  if (prefix != 0) put_byte (gen_ctx, prefix);
  unsigned rex = 0x40 | (w ? 8 : 0) | ((reg >> 3) << 2) | (rm >> 3);
  if (rex != 0x40) put_byte (gen_ctx, rex);
  if (opcode > 0xffff) put_byte (gen_ctx, opcode >> 16);
  put_byte (gen_ctx, (opcode >> 8) & 0xff);
  put_byte (gen_ctx, opcode & 0xff);
  put_byte (gen_ctx, 0xc0 | ((reg & 7) << 3) | (rm & 7));
  if (imm8 >= 0) put_byte (gen_ctx, imm8);
}

/* A scalar double FMA3 instruction (VEX.LIG.66.0F38.W1 op /r): reg = reg op (vvvv, rm) by the form. */
static void vex_fma_sd (gen_ctx_t gen_ctx, unsigned opcode, unsigned reg, unsigned vvvv, unsigned rm) {
  gen_assert (reg < 16 && vvvv < 16 && rm < 16);
  put_byte (gen_ctx, 0xc4);
  put_byte (gen_ctx, (((~reg >> 3) & 1) << 7) | (1 << 6) | (((~rm >> 3) & 1) << 5) | 0x02);
  put_byte (gen_ctx, 0x80 | ((~vvvv & 15) << 3) | 0x01);
  put_byte (gen_ctx, opcode);
  put_byte (gen_ctx, 0xc0 | ((reg & 7) << 3) | (rm & 7));
}

static unsigned v128_xmm (MIR_op_t op) {
  gen_assert (op.mode == MIR_OP_VAR && op.u.var >= XMM0_HARD_REG && op.u.var <= XMM15_HARD_REG);
  return op.u.var - XMM0_HARD_REG;
}

static unsigned v128_gpr (MIR_op_t op) {
  gen_assert (op.mode == MIR_OP_VAR && op.u.var <= R15_HARD_REG);
  return op.u.var;
}

static unsigned v128_imm (MIR_op_t op, unsigned mask) {
  gen_assert (op.mode == MIR_OP_INT || op.mode == MIR_OP_UINT);
  return (unsigned) op.u.u & mask;
}

/* ---- AArch64 NEON words (MIR_VRAW*: a front end's own vector code) lowered to AVX on x86-64 ----
   Each word, its register fields zero, is decoded and done as AVX (VEX.128) code with the same
   result: the NEON forms a PowerPC VMX front end uses (AVX2 for the variable shifts, FMA3 for fmla,
   F16C for fcvtn). Anything else is an error (the front end's compile declined). The V128 scratch
   registers are early-clobbered at these insns; constants come from the pool (VEX operands need no
   alignment). */
enum { VX_PP_NONE = 0, VX_PP_66 = 1, VX_PP_F3 = 2, VX_PP_F2 = 3 };
enum { VX_0F = 1, VX_0F38 = 2, VX_0F3A = 3 };

/* reg = op (vvvv, rm) by the instruction's form; imm8 < 0: none. */
static void vx (gen_ctx_t gen_ctx, unsigned pp, unsigned map, int w, unsigned opcode, unsigned reg,
                unsigned vvvv, unsigned rm, int imm8) {
  gen_assert (reg < 16 && vvvv < 16 && rm < 16);
  put_byte (gen_ctx, 0xc4);
  put_byte (gen_ctx, (((~reg >> 3) & 1) << 7) | (1 << 6) | (((~rm >> 3) & 1) << 5) | map);
  put_byte (gen_ctx, (w ? 0x80 : 0) | ((~vvvv & 15) << 3) | pp);
  put_byte (gen_ctx, opcode);
  put_byte (gen_ctx, 0xc0 | ((reg & 7) << 3) | (rm & 7));
  if (imm8 >= 0) put_byte (gen_ctx, imm8);
}

/* The same with a 128-bit constant (lo, hi) from the pool as the rm operand (rip-relative). */
static void vx_const (gen_ctx_t gen_ctx, unsigned pp, unsigned map, int w, unsigned opcode,
                      unsigned reg, unsigned vvvv, uint64_t lo, uint64_t hi, int imm8) {
  int mod, rm, n;
  int64_t disp32;
  gen_assert (reg < 16 && vvvv < 16);
  n = setup_imm_addr (gen_ctx, lo, &mod, &rm, &disp32, FALSE, NULL);
  VARR_ADDR (const_ref_t, const_refs)[n].hi = hi;
  put_byte (gen_ctx, 0xc4);
  put_byte (gen_ctx, (((~reg >> 3) & 1) << 7) | (1 << 6) | (1 << 5) | map);
  put_byte (gen_ctx, (w ? 0x80 : 0) | ((~vvvv & 15) << 3) | pp);
  put_byte (gen_ctx, opcode);
  put_byte (gen_ctx, 0x05 | ((reg & 7) << 3)); /* mod 00, rm 101: rip + disp32 */
  VARR_ADDR (const_ref_t, const_refs)[n].pc = VARR_LENGTH (uint8_t, result_code);
  put_uint64 (gen_ctx, 0, 4);
  if (imm8 >= 0) put_byte (gen_ctx, imm8);
  VARR_ADDR (const_ref_t, const_refs)[n].next_insn_disp = VARR_LENGTH (uint8_t, result_code);
}

static uint64_t vx_splat64 (uint32_t v) { return (uint64_t) v << 32 | v; }
/* Integer ops VEX.66.0F / 0F38 (d = a op b), packed single VEX.0F. */
#define VXI(op, d, a, b) vx (gen_ctx, VX_PP_66, VX_0F, 0, op, d, a, b, -1)
#define VXI38(op, d, a, b) vx (gen_ctx, VX_PP_66, VX_0F38, 0, op, d, a, b, -1)
#define VXF(op, d, a, b) vx (gen_ctx, VX_PP_NONE, VX_0F, 0, op, d, a, b, -1)
/* d = a op splat(v) (the constant the second operand). */
#define VXI_K(op, d, a, v) vx_const (gen_ctx, VX_PP_66, VX_0F, 0, op, d, a, vx_splat64 (v), vx_splat64 (v), -1)
#define VXI38_K(op, d, a, v) vx_const (gen_ctx, VX_PP_66, VX_0F38, 0, op, d, a, vx_splat64 (v), vx_splat64 (v), -1)
#define VXF_K(op, d, a, v) vx_const (gen_ctx, VX_PP_NONE, VX_0F, 0, op, d, a, vx_splat64 (v), vx_splat64 (v), -1)
/* d = the constant. */
#define VX_LOAD_K(d, lo, hi) vx_const (gen_ctx, VX_PP_F3, VX_0F, 0, 0x6f, d, 0, lo, hi, -1)
/* Shifts by an immediate: 66 0F 71/72/73 /ext ib (vvvv the destination). */
#define VX_SHIFT(op, ext, d, a, imm) vx (gen_ctx, VX_PP_66, VX_0F, 0, op, ext, d, a, imm)
#define VX_ZERO(x) VXI (0xef, x, x, x)
#define VX_ONES(x) VXI (0x76, x, x, x)
/* d = mask's sign ? b : a (vblendvps). */
#define VX_BLENDV(d, a, b, mask) vx (gen_ctx, VX_PP_66, VX_0F3A, 0, 0x4a, d, a, b, (int) ((mask) << 4))

static void vraw_unknown (gen_ctx_t gen_ctx, uint32_t word) {
  char text[96];
  snprintf (text, sizeof text, "a NEON word with no x86-64 lowering: %08x", (unsigned) word);
  MIR_get_error_func (gen_ctx->ctx) (MIR_invalid_insn_error, text);
}

/* NEON's v3 integer ops, by size (8, 16, 32 bits; 0: none): the one-instruction forms (0F38 ones
   marked 0x100). */
static int vraw_v3_simple (uint32_t base, unsigned size, unsigned *opcode) {
  static const struct { uint32_t base; unsigned op[4]; } t[] = {
    {0x4E208400u, {0xfc, 0xfd, 0xfe, 0xd4}}, /* add */
    {0x6E208400u, {0xf8, 0xf9, 0xfa, 0xfb}}, /* sub */
    {0x6E200C00u, {0xdc, 0xdd, 0, 0}},       /* uqadd */
    {0x4E200C00u, {0xec, 0xed, 0, 0}},       /* sqadd */
    {0x6E202C00u, {0xd8, 0xd9, 0, 0}},       /* uqsub */
    {0x4E202C00u, {0xe8, 0xe9, 0, 0}},       /* sqsub */
    {0x6E206400u, {0xde, 0x13e, 0x13f, 0}},  /* umax */
    {0x4E206400u, {0x13c, 0xee, 0x13d, 0}},  /* smax */
    {0x6E206C00u, {0xda, 0x13a, 0x13b, 0}},  /* umin */
    {0x4E206C00u, {0x138, 0xea, 0x139, 0}},  /* smin */
    {0x6E201400u, {0xe0, 0xe3, 0, 0}},       /* urhadd */
    {0x6E208C00u, {0x74, 0x75, 0x76, 0x129}}, /* cmeq */
    {0x4E203400u, {0x64, 0x65, 0x66, 0x137}}, /* cmgt */
    {0x4E003800u, {0x60, 0x61, 0x62, 0x6c}}, /* zip1 */
    {0x4E007800u, {0x68, 0x69, 0x6a, 0x6d}}, /* zip2 */
  };
  for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
    if (t[i].base == base) {
      *opcode = t[i].op[size];
      return *opcode != 0;
    }
  return FALSE;
}

static void out_vraw (gen_ctx_t gen_ctx, MIR_insn_t insn) {
  const MIR_op_t *ops = insn->ops;
  const unsigned s1 = V128_SCRATCH_HARD_REG1 - XMM0_HARD_REG;
  const unsigned s2 = V128_SCRATCH_HARD_REG2 - XMM0_HARD_REG;
  unsigned d = 0, n = 0, m = 0, g = 0, opcode, size;
  uint32_t w;
  gen_assert (!gen_ctx->x86_guest_xmm);
  switch (insn->code) {
  case MIR_VRAW0: d = v128_xmm (ops[0]); w = (uint32_t) ops[1].u.u; break;
  case MIR_VRAW1: d = v128_xmm (ops[0]); n = v128_xmm (ops[1]); w = (uint32_t) ops[2].u.u; break;
  case MIR_VRAW2:
    d = v128_xmm (ops[0]); n = v128_xmm (ops[1]); m = v128_xmm (ops[2]); w = (uint32_t) ops[3].u.u;
    break;
  case MIR_VRAW1T: d = v128_xmm (ops[0]); n = v128_xmm (ops[2]); w = (uint32_t) ops[3].u.u; break;
  case MIR_VRAW2T:
    d = v128_xmm (ops[0]); n = v128_xmm (ops[2]); m = v128_xmm (ops[3]); w = (uint32_t) ops[4].u.u;
    break;
  case MIR_VRAWTOI: g = v128_gpr (ops[0]); n = v128_xmm (ops[1]); w = (uint32_t) ops[2].u.u; break;
  case MIR_VRAWFROMI: d = v128_xmm (ops[0]); g = v128_gpr (ops[1]); w = (uint32_t) ops[2].u.u; break;
  case MIR_VRAWFROMIT: d = v128_xmm (ops[0]); g = v128_gpr (ops[2]); w = (uint32_t) ops[3].u.u; break;
  default: gen_assert (FALSE); return;
  }
  if (!gen_ctx->x86_vector_scratch)
    MIR_get_error_func (gen_ctx->ctx) (MIR_invalid_insn_error,
                                       "NEON words on x86-64 need MIR_gen_set_x86_vector_scratch");

  /* ---- Three registers, exact (FP, tbl, the logical groups) ---- */
  switch (w & 0xFFE0FC00u) {
  case 0x4E20D400u: VXF (0x58, d, n, m); return; /* fadd */
  case 0x4EA0D400u: VXF (0x5c, d, n, m); return; /* fsub */
  case 0x6E20DC00u: VXF (0x59, d, n, m); return; /* fmul */
  case 0x6E20FC00u: VXF (0x5e, d, n, m); return; /* fdiv */
  case 0x6E20D400u: vx (gen_ctx, VX_PP_F2, VX_0F, 0, 0x7c, d, n, m, -1); return; /* faddp: haddps */
  case 0x4E20E400u: vx (gen_ctx, VX_PP_NONE, VX_0F, 0, 0xc2, d, n, m, 0x00); return; /* fcmeq: EQ_OQ */
  case 0x6E20E400u: vx (gen_ctx, VX_PP_NONE, VX_0F, 0, 0xc2, d, n, m, 0x1d); return; /* fcmge: GE_OQ */
  case 0x6EA0E400u: vx (gen_ctx, VX_PP_NONE, VX_0F, 0, 0xc2, d, n, m, 0x1e); return; /* fcmgt: GT_OQ */
  case 0x4E20CC00u: /* fmla (tied): d += n * m, fused */
    gen_assert (insn->code == MIR_VRAW2T);
    vx (gen_ctx, VX_PP_66, VX_0F38, 0, 0xb8, d, n, m, -1); /* vfmadd231ps */
    return;
  case 0x4E20F400u: /* fmax: a NaN's (either) propagated; max(+0, -0) +0 */
  case 0x4EA0F400u: { /* fmin: min(+0, -0) -0 */
    const int max_p = w == 0x4E20F400u;
    VXF (max_p ? 0x5f : 0x5d, s1, n, m);
    VXF (max_p ? 0x5f : 0x5d, s2, m, n);
    VXF (max_p ? 0x54 : 0x56, s1, s1, s2);                            /* andps / orps */
    vx (gen_ctx, VX_PP_NONE, VX_0F, 0, 0xc2, s2, n, m, 0x03);         /* cmpunordps */
    VXF (0x58, d, n, m);                                              /* addps: the NaN */
    VX_BLENDV (d, s1, d, s2);
    return;
  }
  case 0x4E000000u: /* tbl (one register): an index 16 or more 0 */
    VXI_K (0xdc, s1, m, 0x70707070u); /* paddusb: 16-255 -> 0x80 up */
    VXI38 (0x00, d, n, s1);           /* pshufb */
    return;
  case 0x4E201C00u: VXI (0xdb, d, n, m); return; /* and */
  case 0x4E601C00u: VXI (0xdf, d, m, n); return; /* bic: n & ~m (pandn: ~vvvv & rm) */
  case 0x4EA01C00u: VXI (0xeb, d, n, m); return; /* orr */
  case 0x6E201C00u: VXI (0xef, d, n, m); return; /* eor */
  case 0x6E601C00u: /* bsl (tied): d ? n : m bitwise */
    gen_assert (insn->code == MIR_VRAW2T);
    VXI (0xef, s1, n, m);
    VXI (0xdb, s1, s1, d);
    VXI (0xef, d, s1, m);
    return;
  default: break;
  }
  /* ext: n's bytes from imm on, then m's */
  if ((w & 0xFFE08400u) == 0x6E000000u) {
    vx (gen_ctx, VX_PP_66, VX_0F3A, 0, 0x0f, d, m, n, (int) ((w >> 11) & 15)); /* palignr */
    return;
  }
  /* ---- v3 integer ops by size ---- */
  size = (w >> 22) & 3;
  if ((w & 0x0000FC00u) != 0 && ((w >> 10) & 0x3f) != 0x01) {
    const uint32_t base = w & 0xFF20FC00u;
    if (vraw_v3_simple (base, size, &opcode)) {
      if (opcode & 0x100) VXI38 (opcode & 0xff, d, n, m);
      else VXI (opcode, d, n, m);
      return;
    }
    switch (base) {
    case 0x6E200C00u: /* uqadd .4s: the sum, all ones where it wrapped */
      if (size != 2) break;
      VXI (0xfe, s1, n, m);
      VXI38 (0x3f, s2, s1, n);  /* pmaxud */
      VXI (0x76, s2, s2, s1);   /* no wrap */
      VXI_K (0xef, s2, s2, 0xffffffffu);
      VXI (0xeb, d, s1, s2);
      return;
    case 0x6E202C00u: /* uqsub .4s */
      if (size != 2) break;
      VXI38 (0x3f, s1, n, m);
      VXI (0x76, s1, s1, n);    /* n >= m */
      VXI (0xfa, d, n, m);
      VXI (0xdb, d, d, s1);
      return;
    case 0x4E200C00u: /* sqadd .4s: overflowed lanes the bound the sum's sign says */
    case 0x4E202C00u: { /* sqsub .4s */
      const int sub_p = base == 0x4E202C00u;
      if (size != 2) break;
      VXI (0xef, s2, n, m);
      VXI (sub_p ? 0xfa : 0xfe, s1, n, m);
      VXI (0xef, d, n, s1);
      if (sub_p) VXI (0xdb, d, d, s2); /* (n ^ m) & (n ^ s) */
      else VXI (0xdf, d, s2, d);       /* ~(n ^ m) & (n ^ s) */
      VX_SHIFT (0x72, 4, s2, s1, 31);  /* psrad */
      VXI_K (0xef, s2, s2, 0x80000000u);
      VX_BLENDV (d, s1, s2, d);
      return;
    }
    case 0x6E201400u: /* urhadd .4s: (n | m) - ((n ^ m) >> 1) */
    case 0x4E201400u: /* srhadd */
      if (base == 0x4E201400u && size < 2) { /* by bias: the unsigned average */
        const uint32_t bias = size == 0 ? 0x80808080u : 0x80008000u;
        VXI_K (0xef, s1, n, bias);
        VXI_K (0xef, s2, m, bias);
        VXI (size == 0 ? 0xe0 : 0xe3, d, s1, s2);
        VXI_K (0xef, d, d, bias);
        return;
      }
      if (size != 2) break;
      VXI (0xeb, s1, n, m);
      VXI (0xef, s2, n, m);
      VX_SHIFT (0x72, base == 0x4E201400u ? 4 : 2, s2, s2, 1);
      VXI (0xfa, d, s1, s2);
      return;
    case 0x6E203400u: { /* cmhi: n > m unsigned = !(max(n, m) == m) */
      static const unsigned maxu[3] = {0xde, 0x13e, 0x13f}, eq[3] = {0x74, 0x75, 0x76};
      if (size > 2) break;
      if (maxu[size] & 0x100) VXI38 (maxu[size] & 0xff, s1, n, m);
      else VXI (maxu[size], s1, n, m);
      VXI (eq[size], s1, s1, m);
      VXI_K (0xef, d, s1, 0xffffffffu);
      return;
    }
    case 0x6E204400u: /* ushl .4s */
    case 0x4E204400u: { /* sshl .4s: by each lane's signed low byte; negative: right */
      if (size != 2) break;
      VX_SHIFT (0x72, 6, s1, m, 24);
      VX_SHIFT (0x72, 4, s1, s1, 24);                                         /* the count */
      VXI38_K (0x0a, s2, s1, 0xffffffffu);                                    /* psignd: -count */
      VXI38 (base == 0x4E204400u ? 0x46 : 0x45, s2, n, s2);                   /* vpsravd / vpsrlvd */
      VXI38 (0x47, d, n, s1);                                                 /* vpsllvd */
      VX_BLENDV (d, d, s2, s1);
      return;
    }
    default: break;
    }
  }
  /* ---- Two registers ---- */
  switch (w & 0xFFFFFC00u) {
  case 0x6E200800u: /* rev32 .16b */
    vx_const (gen_ctx, VX_PP_66, VX_0F38, 0, 0x00, d, n, 0x0405060700010203ull, 0x0c0d0e0f08090a0bull, -1);
    return;
  case 0x6E600800u: /* rev32 .8h */
    vx (gen_ctx, VX_PP_F2, VX_0F, 0, 0x70, d, 0, n, 0xb1);
    vx (gen_ctx, VX_PP_F3, VX_0F, 0, 0x70, d, 0, d, 0xb1);
    return;
  case 0x6E205800u: VXI_K (0xef, d, n, 0xffffffffu); return;  /* not */
  case 0x4EA09800u: VX_ZERO (s1); VXI (0x76, d, n, s1); return; /* cmeq #0 .4s */
  case 0x6EA0B800u: VXI38_K (0x0a, d, n, 0xffffffffu); return; /* neg .4s: psignd by -1 */
  case 0x0F10A400u: vx (gen_ctx, VX_PP_66, VX_0F38, 0, 0x23, d, 0, n, -1); return; /* sxtl .4s */
  case 0x0F08A400u: vx (gen_ctx, VX_PP_66, VX_0F38, 0, 0x20, d, 0, n, -1); return; /* sxtl .8h */
  case 0x4F10A400u: /* sxtl2 .4s */
  case 0x4F08A400u: /* sxtl2 .8h */
    vx (gen_ctx, VX_PP_66, VX_0F, 0, 0x70, s1, 0, n, 0xee);
    vx (gen_ctx, VX_PP_66, VX_0F38, 0, w == 0x4F10A400u ? 0x23 : 0x20, d, 0, s1, -1);
    return;
  case 0x6F10A400u: VX_ZERO (s1); VXI (0x69, d, n, s1); return; /* uxtl2 .4s: punpckhwd */
  case 0x0E212800u: /* xtn .8b */
  case 0x0E612800u: /* xtn .4h */
    vx_const (gen_ctx, VX_PP_66, VX_0F38, 0, 0x00, d, n,
              w == 0x0E212800u ? 0x0e0c0a0806040200ull : 0x0d0c090805040100ull, 0x8080808080808080ull, -1);
    return;
  case 0x4E212800u: /* xtn2 .16b (tied) */
  case 0x4E612800u: /* xtn2 .8h */
    gen_assert (insn->code == MIR_VRAW1T);
    vx_const (gen_ctx, VX_PP_66, VX_0F38, 0, 0x00, s1, n,
              w == 0x4E212800u ? 0x0e0c0a0806040200ull : 0x0d0c090805040100ull, 0x8080808080808080ull, -1);
    VXI (0x6c, d, d, s1); /* punpcklqdq */
    return;
  case 0x0E614800u: VX_ZERO (s1); VXI (0x6b, d, n, s1); return; /* sqxtn .4h: packssdw */
  case 0x4E614800u: /* sqxtn2 .8h (tied) */
    gen_assert (insn->code == MIR_VRAW1T);
    VXI (0x6b, s1, n, n);
    VXI (0x6c, d, d, s1);
    return;
  case 0x6E31A800u: /* uminv .16b: byte 0, the others 0 */
  case 0x6E30A800u: { /* umaxv */
    const unsigned op = w == 0x6E31A800u ? 0xda : 0xde;
    VX_SHIFT (0x73, 3, s1, n, 8);
    VXI (op, s1, s1, n);
    VX_SHIFT (0x73, 3, s2, s1, 4);
    VXI (op, s1, s1, s2);
    VX_SHIFT (0x73, 3, s2, s1, 2);
    VXI (op, s1, s1, s2);
    VX_SHIFT (0x73, 3, s2, s1, 1);
    VXI (op, s1, s1, s2);
    VX_SHIFT (0x73, 7, d, s1, 15);
    VX_SHIFT (0x73, 3, d, d, 15);
    return;
  }
  case 0x4E219800u: vx (gen_ctx, VX_PP_66, VX_0F3A, 0, 0x08, d, 0, n, 9); return;  /* frintm */
  case 0x4EA18800u: vx (gen_ctx, VX_PP_66, VX_0F3A, 0, 0x08, d, 0, n, 10); return; /* frintp */
  case 0x4EA19800u: vx (gen_ctx, VX_PP_66, VX_0F3A, 0, 0x08, d, 0, n, 11); return; /* frintz */
  case 0x4E218800u: vx (gen_ctx, VX_PP_66, VX_0F3A, 0, 0x08, d, 0, n, 8); return;  /* frintn */
  case 0x6EA0F800u: VXF_K (0x57, d, n, 0x80000000u); return;                       /* fneg */
  case 0x6EA1F800u: VXF (0x51, d, 0, n); return;                                   /* fsqrt */
  case 0x0E216800u: vx (gen_ctx, VX_PP_66, VX_0F3A, 0, 0x1d, n, 0, d, 4); return;   /* fcvtn .4h: vcvtps2ph */
  default: break;
  }
  /* Integer to float (scvtf/ucvtf, fixed point too) and back (fcvtzs/fcvtzu) */
  {
    int to_float = -1, sign = 0;
    unsigned fbits = 0;
    if ((w & 0xFFFFFC00u) == 0x4E21D800u || (w & 0xFFFFFC00u) == 0x6E21D800u)
      to_float = 1, sign = (w & 0xFFFFFC00u) == 0x4E21D800u;
    else if ((w & 0xFFFFFC00u) == 0x4EA1B800u || (w & 0xFFFFFC00u) == 0x6EA1B800u)
      to_float = 0, sign = (w & 0xFFFFFC00u) == 0x4EA1B800u;
    else if ((w & 0xDF80FC00u) == 0x4F00E400u && ((w >> 16) & 0x60) == 0x20)
      to_float = 1, sign = !(w & 0x20000000u), fbits = 64 - ((w >> 16) & 0x7f);
    else if ((w & 0xDF80FC00u) == 0x4F00FC00u && ((w >> 16) & 0x60) == 0x20)
      to_float = 0, sign = !(w & 0x20000000u), fbits = 64 - ((w >> 16) & 0x7f);
    if (to_float == 1) {
      if (sign) {
        VXF (0x5b, d, 0, n); /* cvtdq2ps */
      } else { /* the high and low halfwords apart, exact, then one rounding in the sum */
        VX_SHIFT (0x72, 2, s1, n, 16);
        VXF (0x5b, s1, 0, s1);
        VXF_K (0x59, s1, s1, 0x47800000u); /* * 65536.0f */
        VXI_K (0xdb, s2, n, 0x0000ffffu);
        VXF (0x5b, s2, 0, s2);
        VXF (0x58, d, s1, s2);
      }
      if (fbits) VXF_K (0x59, d, d, (uint32_t) (127 - fbits) << 23); /* * 2^-fbits */
      return;
    }
    if (to_float == 0) {
      unsigned src = n;
      if (fbits) {
        VXF_K (0x59, d, n, (uint32_t) (127 + fbits) << 23); /* * 2^fbits */
        src = d;
      }
      if (sign) { /* saturated: 2^31 and up INT32_MAX, a NaN 0 */
        VX_LOAD_K (s1, vx_splat64 (0x4f000000u), vx_splat64 (0x4f000000u));
        vx (gen_ctx, VX_PP_NONE, VX_0F, 0, 0xc2, s1, s1, src, 0x02); /* 2^31 <= x */
        vx (gen_ctx, VX_PP_NONE, VX_0F, 0, 0xc2, s2, src, src, 0x07); /* ordered */
        vx (gen_ctx, VX_PP_F3, VX_0F, 0, 0x5b, d, 0, src, -1);         /* cvttps2dq */
        VXI (0xef, d, d, s1);
        VXI (0xdb, d, d, s2);
      } else { /* below 0 and NaN 0, 2^32 and up all ones */
        VX_ZERO (s2);
        VXF (0x5f, s1, src, s2);                                         /* max (x, 0): NaN 0 */
        VXF_K (0x5c, s2, s1, 0x4f000000u);                               /* - 2^31 */
        vx (gen_ctx, VX_PP_F3, VX_0F, 0, 0x5b, s2, 0, s2, -1);
        VXI_K (0xef, s2, s2, 0x80000000u);
        vx (gen_ctx, VX_PP_F3, VX_0F, 0, 0x5b, d, 0, s1, -1);            /* its sign: 2^31 and up */
        VX_BLENDV (d, d, s2, d);
        vx_const (gen_ctx, VX_PP_NONE, VX_0F, 0, 0xc2, s2, s1, vx_splat64 (0x4f800000u),
                  vx_splat64 (0x4f800000u), 0x1d);                       /* x >= 2^32 */
        VXI (0xeb, d, d, s2);
      }
      return;
    }
  }
  /* Shifts by an immediate (.4s) */
  if ((w & 0xFFC0FC00u) == 0x4F005400u && ((w >> 16) & 0x60) == 0x20) { /* shl */
    VX_SHIFT (0x72, 6, d, n, (int) (((w >> 16) & 0x7f) - 32));
    return;
  }
  if ((w & 0xFFC0FC00u) == 0x6F000400u && ((w >> 16) & 0x60) == 0x20) { /* ushr */
    VX_SHIFT (0x72, 2, d, n, (int) (64 - ((w >> 16) & 0x7f)));
    return;
  }
  /* dup (element): by imm5's lowest set bit */
  if ((w & 0xFFE0FC00u) == 0x4E000400u) {
    const unsigned imm5 = (w >> 16) & 31;
    if (imm5 & 1) {
      const uint64_t b = (imm5 >> 1) * 0x0101010101010101ull;
      vx_const (gen_ctx, VX_PP_66, VX_0F38, 0, 0x00, d, n, b, b, -1);
    } else if (imm5 & 2) {
      const unsigned k = imm5 >> 2;
      const uint64_t b = (uint64_t) ((2 * k) | (2 * k + 1) << 8) * 0x0001000100010001ull;
      vx_const (gen_ctx, VX_PP_66, VX_0F38, 0, 0x00, d, n, b, b, -1);
    } else if (imm5 & 4) {
      vx (gen_ctx, VX_PP_66, VX_0F, 0, 0x70, d, 0, n, (int) ((imm5 >> 3) * 0x55));
    } else if (imm5 & 8) {
      const unsigned k = imm5 >> 4;
      vx (gen_ctx, VX_PP_66, VX_0F, 0, 0x70, d, 0, n, (int) ((2 * k) | (2 * k + 1) << 2 | (2 * k) << 4 | (2 * k + 1) << 6));
    } else {
      vraw_unknown (gen_ctx, w);
    }
    return;
  }
  /* ins (element), one word lane to another (tied) */
  if ((w & 0xFFE08400u) == 0x6E000400u && ((w >> 16) & 7) == 4) {
    const unsigned di = (w >> 19) & 3, si = (w >> 13) & 3;
    gen_assert (insn->code == MIR_VRAW1T);
    vx (gen_ctx, VX_PP_66, VX_0F3A, 0, 0x21, d, d, n, (int) (si << 6 | di << 4)); /* insertps */
    return;
  }
  /* movi .4s (a byte shifted) and fmov .4s (an FP immediate) */
  if ((w & 0xFFF80C00u) == 0x4F000400u) {
    const unsigned cmode = (w >> 12) & 15, imm8 = ((w >> 16) & 7) << 5 | ((w >> 5) & 31);
    uint32_t v;
    if (cmode == 15) {
      const unsigned b = (imm8 >> 6) & 1;
      const uint32_t exp8 = (uint32_t) (!b) << 7 | (b ? 0x7c : 0) | ((imm8 >> 4) & 3);
      v = (uint32_t) (imm8 >> 7) << 31 | exp8 << 23 | (uint32_t) (imm8 & 15) << 19;
    } else if (cmode <= 6 && !(cmode & 1)) {
      v = (uint32_t) imm8 << (cmode / 2 * 8);
    } else {
      vraw_unknown (gen_ctx, w);
      return;
    }
    VX_LOAD_K (d, vx_splat64 (v), vx_splat64 (v));
    return;
  }
  /* To general registers */
  if (insn->code == MIR_VRAWTOI) {
    switch (w & 0xFFFFFC00u) {
    case 0x4E183C00u: vx (gen_ctx, VX_PP_66, VX_0F3A, 1, 0x16, n, 0, g, 1); return; /* umov x, v.d[1]: pextrq */
    case 0x0E1C3C00u: vx (gen_ctx, VX_PP_66, VX_0F3A, 0, 0x16, n, 0, g, 3); return; /* umov w, v.s[3]: pextrd */
    case 0x1E260000u: vx (gen_ctx, VX_PP_66, VX_0F, 0, 0x7e, n, 0, g, -1); return;  /* fmov w, s: movd */
    case 0x9E660000u: vx (gen_ctx, VX_PP_66, VX_0F, 1, 0x7e, n, 0, g, -1); return;  /* fmov x, d: movq */
    default: vraw_unknown (gen_ctx, w); return;
    }
  }
  /* From general registers */
  if (insn->code == MIR_VRAWFROMI || insn->code == MIR_VRAWFROMIT) {
    switch (w & 0xFFFFFC00u) {
    case 0x9E670000u: vx (gen_ctx, VX_PP_66, VX_0F, 1, 0x6e, d, 0, g, -1); return; /* fmov d, x: movq */
    case 0x4E181C00u: vx (gen_ctx, VX_PP_66, VX_0F3A, 1, 0x22, d, d, g, 1); return; /* ins v.d[1], x */
    case 0x4E1C1C00u: vx (gen_ctx, VX_PP_66, VX_0F3A, 0, 0x22, d, d, g, 3); return; /* ins v.s[3], w */
    case 0x4E040C00u: /* dup .4s, w */
      vx (gen_ctx, VX_PP_66, VX_0F, 0, 0x6e, d, 0, g, -1);
      vx (gen_ctx, VX_PP_66, VX_0F, 0, 0x70, d, 0, d, 0);
      return;
    case 0x4E010C00u: /* dup .16b, w */
      vx (gen_ctx, VX_PP_66, VX_0F, 0, 0x6e, d, 0, g, -1);
      VX_ZERO (s1);
      VXI38 (0x00, d, d, s1);
      return;
    case 0x4E020C00u: /* dup .8h, w */
      vx (gen_ctx, VX_PP_66, VX_0F, 0, 0x6e, d, 0, g, -1);
      vx (gen_ctx, VX_PP_F2, VX_0F, 0, 0x70, d, 0, d, 0);
      vx (gen_ctx, VX_PP_66, VX_0F, 0, 0x70, d, 0, d, 0);
      return;
    default: vraw_unknown (gen_ctx, w); return;
    }
  }
  vraw_unknown (gen_ctx, w);
}
#undef VXI
#undef VXI38
#undef VXF
#undef VXI_K
#undef VXI38_K
#undef VXF_K
#undef VX_LOAD_K
#undef VX_SHIFT
#undef VX_ZERO
#undef VX_ONES
#undef VX_BLENDV

static void out_v128 (gen_ctx_t gen_ctx, MIR_insn_t insn) {
  const MIR_op_t *ops = insn->ops;
  const unsigned s1 = V128_SCRATCH_HARD_REG1 - XMM0_HARD_REG;
  const unsigned s2 = V128_SCRATCH_HARD_REG2 - XMM0_HARD_REG;
  unsigned d, b, n;
  gen_assert (!gen_ctx->x86_guest_xmm);
  switch (insn->code) {
  case MIR_FPCTL: { /* lea rsp,[rsp-16]; stmxcsr [rsp]; mov r32,[rsp]; lea rsp,[rsp+16] */
    const unsigned g = v128_gpr (ops[0]);
    static const uint8_t reserve[] = {0x48, 0x8d, 0x64, 0x24, 0xf0, 0x0f, 0xae, 0x1c, 0x24};
    static const uint8_t release[] = {0x48, 0x8d, 0x64, 0x24, 0x10};
    for (size_t k = 0; k < sizeof reserve; k++) put_byte (gen_ctx, reserve[k]);
    if (g >= 8) put_byte (gen_ctx, 0x44);
    put_byte (gen_ctx, 0x8b);
    put_byte (gen_ctx, 0x04 | ((g & 7) << 3));
    put_byte (gen_ctx, 0x24);
    for (size_t k = 0; k < sizeof release; k++) put_byte (gen_ctx, release[k]);
    return;
  }
  case MIR_FPCTLSET: { /* lea rsp,[rsp-16]; mov [rsp],r32; ldmxcsr [rsp]; lea rsp,[rsp+16] */
    const unsigned g = v128_gpr (ops[0]);
    static const uint8_t reserve[] = {0x48, 0x8d, 0x64, 0x24, 0xf0};
    static const uint8_t load_release[] = {0x0f, 0xae, 0x14, 0x24, 0x48, 0x8d, 0x64, 0x24, 0x10};
    for (size_t k = 0; k < sizeof reserve; k++) put_byte (gen_ctx, reserve[k]);
    if (g >= 8) put_byte (gen_ctx, 0x44);
    put_byte (gen_ctx, 0x89);
    put_byte (gen_ctx, 0x04 | ((g & 7) << 3));
    put_byte (gen_ctx, 0x24);
    for (size_t k = 0; k < sizeof load_release; k++) put_byte (gen_ctx, load_release[k]);
    return;
  }
  case MIR_DRINTI: /* roundsd: the MXCSR rounding */
    v128_rr (gen_ctx, 0x66, 0x0f3a0b, FALSE, v128_xmm (ops[0]), v128_xmm (ops[1]), 0x4);
    return;
  case MIR_DFMA:   /* d = a * c + b: vfmadd231sd (B9) / vfmadd213sd (A9) */
  case MIR_DFNMS: { /* d = a * c - b: vfmsub231sd (BB) / vfmsub213sd (AB) */
    if (!gen_ctx->x86_vector_scratch) /* the third reload's register must be one never allocated */
      MIR_get_error_func (gen_ctx->ctx) (MIR_invalid_insn_error, "DFMA on x86-64 needs MIR_gen_set_x86_vector_scratch");
    const unsigned a = v128_xmm (ops[1]), c = v128_xmm (ops[2]), bb = v128_xmm (ops[3]);
    const int sub = insn->code == MIR_DFNMS;
    d = v128_xmm (ops[0]);
    if (d == bb) {
      vex_fma_sd (gen_ctx, sub ? 0xbb : 0xb9, d, a, c); /* d = a * c +- d */
    } else if (d == c) {
      vex_fma_sd (gen_ctx, sub ? 0xab : 0xa9, d, a, bb); /* d = a * d +- b */
    } else {
      if (d != a) v128_rr (gen_ctx, 0x66, 0x0f28, FALSE, d, a, -1); /* movapd d,a */
      vex_fma_sd (gen_ctx, sub ? 0xab : 0xa9, d, c, bb); /* d = c * d +- b */
    }
    return;
  }
  case MIR_VDUP32:
    d = v128_xmm (ops[0]);
    v128_rr (gen_ctx, 0x66, 0x0f6e, FALSE, d, v128_gpr (ops[1]), -1); /* movd d,r32 */
    v128_rr (gen_ctx, 0x66, 0x0f70, FALSE, d, d, 0);                  /* pshufd d,d,0 */
    return;
  case MIR_VUMINV32: {
    const unsigned a = v128_xmm (ops[1]);
    v128_rr (gen_ctx, 0x66, 0x0f70, FALSE, s1, a, 0x4e);    /* pshufd s1,a,{2,3,0,1} */
    v128_rr (gen_ctx, 0x66, 0x0f383b, FALSE, s1, a, -1);    /* pminud s1,a */
    v128_rr (gen_ctx, 0x66, 0x0f70, FALSE, s2, s1, 0xb1);   /* pshufd s2,s1,{1,0,3,2} */
    v128_rr (gen_ctx, 0x66, 0x0f383b, FALSE, s1, s2, -1);   /* pminud s1,s2 */
    v128_rr (gen_ctx, 0x66, 0x0f7e, FALSE, s1, v128_gpr (ops[0]), -1); /* movd r32,s1 */
    return;
  }
  case MIR_VFSQRT32: v128_rr (gen_ctx, 0, 0x0f51, FALSE, v128_xmm (ops[0]), v128_xmm (ops[1]), -1); return;
  case MIR_VSCVTF32: v128_rr (gen_ctx, 0, 0x0f5b, FALSE, v128_xmm (ops[0]), v128_xmm (ops[1]), -1); return;
  case MIR_VFRINTX32: /* roundps: the MXCSR rounding, inexact raised */
    v128_rr (gen_ctx, 0x66, 0x0f3a08, FALSE, v128_xmm (ops[0]), v128_xmm (ops[1]), 0x4);
    return;
  case MIR_VFRINTZ32: /* roundps: toward zero, inexact suppressed */
    v128_rr (gen_ctx, 0x66, 0x0f3a08, FALSE, v128_xmm (ops[0]), v128_xmm (ops[1]), 0xb);
    return;
  case MIR_VFCVTZS32: { /* cvttps2dq, saturated: 2^31 and up -> INT32_MAX, NaN -> 0 */
    const unsigned a = v128_xmm (ops[1]), x = (d = v128_xmm (ops[0])) == s1 ? s2 : s1;
    gen_assert (TEMP_INT_HARD_REG1 == R10_HARD_REG);
    put_byte (gen_ctx, 0x41); put_byte (gen_ctx, 0xba);               /* mov r10d,0x4f000000 */
    put_uint64 (gen_ctx, 0x4f000000, 4);
    v128_rr (gen_ctx, 0x66, 0x0f6e, FALSE, x, R10_HARD_REG, -1);    /* movd x,r10d */
    v128_rr (gen_ctx, 0x66, 0x0f70, FALSE, x, x, 0);                /* pshufd x,x,0 */
    v128_rr (gen_ctx, 0, 0x0fc2, FALSE, x, a, 2);                   /* cmpleps x,a */
    if (d != a) {
      v128_rr (gen_ctx, 0xf3, 0x0f5b, FALSE, d, a, -1);             /* cvttps2dq d,a */
      v128_rr (gen_ctx, 0x66, 0x0fef, FALSE, d, x, -1);             /* pxor d,x */
      v128_rr (gen_ctx, 0, 0x0f28, FALSE, x, a, -1);                /* movaps x,a */
    } else {
      const unsigned y = x == s1 ? s2 : s1;
      v128_rr (gen_ctx, 0, 0x0f28, FALSE, y, a, -1);                /* movaps y,a */
      v128_rr (gen_ctx, 0xf3, 0x0f5b, FALSE, d, a, -1);             /* cvttps2dq d,a */
      v128_rr (gen_ctx, 0x66, 0x0fef, FALSE, d, x, -1);             /* pxor d,x */
      v128_rr (gen_ctx, 0, 0x0f28, FALSE, x, y, -1);                /* movaps x,y */
    }
    v128_rr (gen_ctx, 0, 0x0fc2, FALSE, x, x, 7);                   /* cmpordps x,x */
    v128_rr (gen_ctx, 0x66, 0x0fdb, FALSE, d, x, -1);               /* pand d,x */
    return;
  }
  case MIR_VEXTLO64: /* movq r64,x */
    v128_rr (gen_ctx, 0x66, 0x0f7e, TRUE, v128_xmm (ops[1]), v128_gpr (ops[0]), -1);
    return;
  case MIR_VEXTHI64: /* pextrq r64,x,1 */
    v128_rr (gen_ctx, 0x66, 0x0f3a16, TRUE, v128_xmm (ops[1]), v128_gpr (ops[0]), 1);
    return;
  case MIR_VEXTLOD: /* movq d,x (the upper half zeroed) */
    v128_rr (gen_ctx, 0xf3, 0x0f7e, FALSE, v128_xmm (ops[0]), v128_xmm (ops[1]), -1);
    return;
  case MIR_VEXT32: /* pextrd r32,x,lane */
    v128_rr (gen_ctx, 0x66, 0x0f3a16, FALSE, v128_xmm (ops[1]), v128_gpr (ops[0]),
             (int) v128_imm (ops[2], 3));
    return;
  case MIR_VSIGNMASK32: /* movmskps r32,x */
    v128_rr (gen_ctx, 0, 0x0f50, FALSE, v128_gpr (ops[0]), v128_xmm (ops[1]), -1);
    return;
  case MIR_VSMULL32LO:
  case MIR_VSMULL32HI: { /* each input's two lanes to its lanes 0 and 2; pmuldq */
    const int sel = insn->code == MIR_VSMULL32LO ? 0x50 : 0xfa;
    const unsigned x = (d = v128_xmm (ops[0])) == s1 ? s2 : s1;
    v128_rr (gen_ctx, 0x66, 0x0f70, FALSE, x, v128_xmm (ops[2]), sel);
    v128_rr (gen_ctx, 0x66, 0x0f70, FALSE, d, v128_xmm (ops[1]), sel);
    v128_rr (gen_ctx, 0x66, 0x0f3828, FALSE, d, x, -1);
    return;
  }
  default: break;
  }
  gen_assert (MIR_op_eq_p (gen_ctx->ctx, ops[0], ops[1]));
  d = v128_xmm (ops[0]);
  unsigned prefix = 0x66, opcode = 0;
  switch (insn->code) {
  case MIR_VSHL32I: opcode = 0x0f72; b = 6; n = v128_imm (ops[2], 31); goto shift;
  case MIR_VUSHR32I: opcode = 0x0f72; b = 2; n = v128_imm (ops[2], 31); goto shift;
  case MIR_VSSHR32I: opcode = 0x0f72; b = 4; n = v128_imm (ops[2], 31); goto shift;
  case MIR_VSHL64I: opcode = 0x0f73; b = 6; n = v128_imm (ops[2], 63); goto shift;
  case MIR_VUSHR64I: opcode = 0x0f73; b = 2; n = v128_imm (ops[2], 63);
  shift: /* b is the ModRM reg field: the shift's kind */
    if (n != 0) v128_rr (gen_ctx, 0x66, opcode, FALSE, b, d, (int) n);
    return;
  case MIR_VSSHR64I: /* no psraq: ((x >>> n) ^ s) - s, s = 1 << (63 - n) */
    n = v128_imm (ops[2], 63);
    if (n == 0) return;
    v128_rr (gen_ctx, 0x66, 0x0f76, FALSE, s1, s1, -1);     /* pcmpeqd s1,s1 */
    v128_rr (gen_ctx, 0x66, 0x0f73, FALSE, 6, s1, 63);      /* psllq s1,63 */
    v128_rr (gen_ctx, 0x66, 0x0f73, FALSE, 2, s1, (int) n); /* psrlq s1,n */
    v128_rr (gen_ctx, 0x66, 0x0f73, FALSE, 2, d, (int) n);  /* psrlq d,n */
    v128_rr (gen_ctx, 0x66, 0x0fef, FALSE, d, s1, -1);      /* pxor d,s1 */
    v128_rr (gen_ctx, 0x66, 0x0ffb, FALSE, d, s1, -1);      /* psubq d,s1 */
    return;
  case MIR_VCMHI32: /* a >u b = ~(min (a, b) == a) */
    b = v128_xmm (ops[2]);
    v128_rr (gen_ctx, 0x66, 0x0f6f, FALSE, s1, b, -1);      /* movdqa s1,b */
    v128_rr (gen_ctx, 0x66, 0x0f383b, FALSE, s1, d, -1);    /* pminud s1,a */
    v128_rr (gen_ctx, 0x66, 0x0f76, FALSE, s1, d, -1);      /* pcmpeqd s1,a */
    v128_rr (gen_ctx, 0x66, 0x0f76, FALSE, d, d, -1);       /* pcmpeqd d,d */
    v128_rr (gen_ctx, 0x66, 0x0fef, FALSE, d, s1, -1);      /* pxor d,s1 */
    return;
  case MIR_VFCMGT32:
  case MIR_VFCMGE32: /* a > b = b < a, a >= b = b <= a (false where unordered) */
    v128_rr (gen_ctx, 0, 0x0f28, FALSE, s1, v128_xmm (ops[2]), -1);
    v128_rr (gen_ctx, 0, 0x0fc2, FALSE, s1, d, insn->code == MIR_VFCMGT32 ? 1 : 2);
    v128_rr (gen_ctx, 0, 0x0f28, FALSE, d, s1, -1);
    return;
  case MIR_VFCMEQ32: v128_rr (gen_ctx, 0, 0x0fc2, FALSE, d, v128_xmm (ops[2]), 0); return;
  case MIR_VSHUF32: /* shufps */
    v128_rr (gen_ctx, 0, 0x0fc6, FALSE, d, v128_xmm (ops[2]), (int) v128_imm (ops[3], 255));
    return;
  case MIR_VINSLO64:
  case MIR_VINSHI64: /* pinsrq d,r64,half */
    v128_rr (gen_ctx, 0x66, 0x0f3a22, TRUE, d, v128_gpr (ops[2]), insn->code == MIR_VINSHI64);
    return;
  case MIR_VINS32: /* pinsrd d,r32,lane */
    v128_rr (gen_ctx, 0x66, 0x0f3a22, FALSE, d, v128_gpr (ops[2]), (int) v128_imm (ops[3], 3));
    return;
  case MIR_VINSLOD: v128_rr (gen_ctx, 0xf2, 0x0f10, FALSE, d, v128_xmm (ops[2]), -1); return; /* movsd */
  case MIR_VAND: opcode = 0x0fdb; break;
  case MIR_VOR: opcode = 0x0feb; break;
  case MIR_VXOR: opcode = 0x0fef; break;
  case MIR_VANDN: opcode = 0x0fdf; break; /* pandn: ~a & b */
  case MIR_VADD32: opcode = 0x0ffe; break;
  case MIR_VSUB32: opcode = 0x0ffa; break;
  case MIR_VCMEQ32: opcode = 0x0f76; break;
  case MIR_VCMGT32: opcode = 0x0f66; break;
  case MIR_VADD64: opcode = 0x0fd4; break;
  case MIR_VSUB64: opcode = 0x0ffb; break;
  case MIR_VCMGT64: opcode = 0x0f3837; break;
  case MIR_VZIP1_32: opcode = 0x0f62; break; /* punpckldq */
  case MIR_VZIP2_32: opcode = 0x0f6a; break; /* punpckhdq */
  case MIR_VFADD32: prefix = 0; opcode = 0x0f58; break;
  case MIR_VFSUB32: prefix = 0; opcode = 0x0f5c; break;
  case MIR_VFMUL32: prefix = 0; opcode = 0x0f59; break;
  case MIR_VFDIV32: prefix = 0; opcode = 0x0f5e; break;
  case MIR_VFADD32S: prefix = 0xf3; opcode = 0x0f58; break;
  case MIR_VFSUB32S: prefix = 0xf3; opcode = 0x0f5c; break;
  case MIR_VFMUL32S: prefix = 0xf3; opcode = 0x0f59; break;
  case MIR_VFDIV32S: prefix = 0xf3; opcode = 0x0f5e; break;
  case MIR_VFSQRT32S: prefix = 0xf3; opcode = 0x0f51; break; /* sqrtss: lanes 1-3 kept */
  default: gen_assert (FALSE); return;
  }
  v128_rr (gen_ctx, prefix, opcode, FALSE, d, v128_xmm (ops[2]), -1);
}

static void out_insn (gen_ctx_t gen_ctx, MIR_insn_t insn, const char *replacement,
                      void **jump_addrs) {
  MIR_context_t ctx = gen_ctx->ctx;
  const char *p, *insn_str;
  label_ref_t lr;
  int switch_table_addr_start_offset = -1;
  if (target_stack_operand_insn_p (insn)) {
    if (insn->code <= MIR_F32TOI32Z) out_scalar_f32 (gen_ctx, insn);
    else out_packed_f32 (gen_ctx, insn);
    return;
  }
  if (strcmp (replacement, "@v128") == 0) {
    out_v128 (gen_ctx, insn);
    return;
  }
  if (strcmp (replacement, "@vraw") == 0) {
    out_vraw (gen_ctx, insn);
    return;
  }
  if (strcmp (replacement, "@mmx-shift") == 0) {
    /* SSE2's register-count form requires an XMM qword. */
    const MIR_reg_t scratch = insn->ops[0].u.var == TEMP_DOUBLE_HARD_REG1
      ? TEMP_DOUBLE_HARD_REG2 : TEMP_DOUBLE_HARD_REG1;
    const char *opcode = NULL;
    switch (insn->code) {
    case MIR_MMX_PSRLW: opcode = "D1"; break;
    case MIR_MMX_PSRAW: opcode = "E1"; break;
    case MIR_MMX_PSLLW: opcode = "F1"; break;
    case MIR_MMX_PSRLD: opcode = "D2"; break;
    case MIR_MMX_PSRAD: opcode = "E2"; break;
    case MIR_MMX_PSLLD: opcode = "F2"; break;
    case MIR_MMX_PSRLQ: opcode = "D3"; break;
    case MIR_MMX_PSLLQ: opcode = "F3"; break;
    default: gen_assert (FALSE); return;
    }
    char expanded[128];
    snprintf (expanded, sizeof (expanded),
      "66 Y 0F 6E h%X R2; 66 Y 0F %s r0 H%X", scratch, opcode, scratch);
    out_insn (gen_ctx, insn, expanded, jump_addrs);
    return;
  }

  if (insn->code == MIR_ALLOCA
      && (insn->ops[1].mode == MIR_OP_INT || insn->ops[1].mode == MIR_OP_UINT))
    insn->ops[1].u.u = (insn->ops[1].u.u + 15) & -16;
  for (insn_str = replacement;; insn_str = p + 1) {
    char ch, start_ch;
    int d1, d2;
    int opcode0 = -1, opcode1 = -1, opcode2 = -1;
    int rex_w = -1, rex_r = -1, rex_x = -1, rex_b = -1, rex_0 = -1;
    int mod = -1, reg = -1, rm = -1;
    int scale = -1, index = -1, base = -1;
    int prefix = -1, disp8 = -1, imm8 = -1, lb = -1;
    int64_t disp32 = -1, imm32 = -1;
    int imm64_p = FALSE;
    uint64_t imm64 = 0, v;
    const MIR_op_t *op_ref;
    int const_ref_num = -1, label_ref_num = -1, switch_table_addr_p = FALSE;

    for (p = insn_str; (ch = *p) != '\0' && ch != ';'; p++) {
      if ((d1 = hex_value (ch = *p)) >= 0) {
        d2 = hex_value (ch = *++p);
        gen_assert (d2 >= 0);
        if (opcode0 == -1)
          opcode0 = d1 * 16 + d2;
        else if (opcode1 == -1)
          opcode1 = d1 * 16 + d2;
        else {
          gen_assert (opcode2 == -1);
          opcode2 = d1 * 16 + d2;
        }
        p++;
      }
      if ((ch = *p) == 0 || ch == ';') break;
      switch ((start_ch = ch = *p)) {
      case ' ':
      case '\t': break;
      case 'X':
        if (opcode0 >= 0) {
          gen_assert (opcode1 < 0);
          prefix = opcode0;
          opcode0 = -1;
        }
        rex_w = 1;
        break;
      case 'Y':
        if (opcode0 >= 0) {
          gen_assert (opcode1 < 0);
          prefix = opcode0;
          opcode0 = -1;
        }
        rex_w = 0;
        break;
      case 'Z':
        if (opcode0 >= 0) {
          gen_assert (opcode1 < 0);
          prefix = opcode0;
          opcode0 = -1;
        }
        rex_w = 0;
        rex_0 = 0;
        break;
      case 'r':
      case 'R':
      case 'S':
        ch = *++p;
        gen_assert ('0' <= ch && ch <= '9' && (size_t) (ch - '0') < insn->nops);
        op_ref = &insn->ops[ch - '0'];
        gen_assert (op_ref->mode == MIR_OP_VAR);
        if (start_ch == 'r')
          setup_reg (&rex_r, &reg, op_ref->u.var);
        else if (start_ch == 'R') {
          setup_rm (&rex_b, &rm, op_ref->u.var);
          setup_mod (&mod, 3);
        } else if (start_ch == 'S') {
          setup_rm_byte (&rex_0, &rex_b, &rm, op_ref->u.var);
          setup_mod (&mod, 3);
        }
        break;
      case 'm':
        ch = *++p;
        if (ch == 's') {
          ++p; v = read_hex (&p); gen_assert (v <= 127);
          setup_rm (NULL, &rm, 4);
          setup_index (NULL, &index, SP_HARD_REG);
          setup_base (&rex_b, &base, SP_HARD_REG);
          setup_mod (&mod, 1); disp8 = (uint8_t) v;
        } else if (ch == 't') { /* -16(%rsp) */
          setup_rm (NULL, &rm, 4);
          setup_index (NULL, &index, SP_HARD_REG);
          setup_base (&rex_b, &base, SP_HARD_REG);
          setup_mod (&mod, 1);
          disp8 = (uint8_t) -16;
        } else if (ch == 'T') {
          MIR_op_t mem;

          op_ref = &insn->ops[0];
          gen_assert (op_ref->mode == MIR_OP_VAR);
          mem = _MIR_new_var_mem_op (ctx, MIR_T_I64, 0, R11_HARD_REG, op_ref->u.var, 8);
          setup_mem (mem.u.var_mem, &mod, &rm, &scale, &base, &rex_b, &index, &rex_x, &disp8,
                     &disp32);
        } else {
          gen_assert ('0' <= ch && ch <= '2');
          op_ref = &insn->ops[ch - '0'];
          gen_assert (op_ref->mode == MIR_OP_VAR_MEM);
          setup_mem (op_ref->u.var_mem, &mod, &rm, &scale, &base, &rex_b, &index, &rex_x, &disp8,
                     &disp32);
        }
        break;
      case 'a': {
        MIR_mem_t mem;
        MIR_op_t op2;

        ch = *++p;
        op_ref = &insn->ops[1];
        gen_assert (op_ref->mode == MIR_OP_VAR);
        mem.type = MIR_T_I8;
        if (ch == 'p') {
          op2 = insn->ops[2];
          mem.base = op_ref->u.var;
          mem.scale = 1;
          if (op2.mode == MIR_OP_VAR) {
            mem.index = op2.u.var;
            mem.disp = 0;
          } else {
            gen_assert (op2.mode == MIR_OP_INT || op2.mode == MIR_OP_UINT
                        || op2.mode == MIR_OP_REF);
            mem.index = MIR_NON_VAR;
            mem.disp = int_value (gen_ctx, &op2);
          }
        } else if (ch == 'd') {
          mem.base = op_ref->u.var;
          mem.index = MIR_NON_VAR;
          mem.scale = 1;
          ++p;
          mem.disp = read_hex (&p);
        } else {
          gen_assert (ch == 'm');
          op2 = insn->ops[2];
          mem.index = op_ref->u.var;
          mem.base = MIR_NON_VAR;
          mem.disp = 0;
          gen_assert ((op2.mode == MIR_OP_INT || op2.mode == MIR_OP_UINT)
                      && (op2.u.i == 1 || op2.u.i == 2 || op2.u.i == 4 || op2.u.i == 8));
          mem.scale = (MIR_scale_t) op2.u.i;
        }
        setup_mem (mem, &mod, &rm, &scale, &base, &rex_b, &index, &rex_x, &disp8, &disp32);
        break;
      }
      case 'i':
      case 'I':
      case 'J':
        ch = *++p;
        gen_assert ('0' <= ch && ch <= '7');
        op_ref = &insn->ops[ch - '0'];
        gen_assert (op_ref->mode == MIR_OP_INT || op_ref->mode == MIR_OP_UINT
                    || op_ref->mode == MIR_OP_REF);
        int64_t n = int_value (gen_ctx, op_ref);
        if (start_ch == 'i') {
          gen_assert (int8_p (n));
          imm8 = (uint8_t) n;
        } else if (start_ch == 'I') {
          gen_assert (int32_p (n));
          imm32 = (uint32_t) n;
        } else {
          imm64_p = TRUE;
          imm64 = (uint64_t) n;
        }
        break;
      case 'T': {
        gen_assert (!switch_table_addr_p && switch_table_addr_start_offset < 0);
        switch_table_addr_p = TRUE;
        mod = 0;
        rm = 5;
        break;
      }
      case 'q':
        mod = 0;
        rm = 5;
        break;
      case 'l':
        gen_assert (disp32 < 0 && disp8 < 0);
        lr.short_p = TRUE;
        disp8 = 0;
        goto label_rest;
      case 'L':
        gen_assert (disp32 < 0 && disp8 < 0);
        lr.short_p = FALSE;
        disp32 = 0; /* To reserve the space */
      label_rest:
        ch = *++p;
        gen_assert ('0' <= ch && ch <= '2');
        op_ref = &insn->ops[ch - '0'];
        gen_assert (op_ref->mode == MIR_OP_LABEL);
        lr.abs_addr_p = FALSE;
        lr.label_val_disp = lr.next_insn_disp = 0;
        if (jump_addrs == NULL)
          lr.u.label = op_ref->u.label;
        else
          lr.u.jump_addr = jump_addrs[0];
        gen_assert (label_ref_num < 0);
        label_ref_num = (int) VARR_LENGTH (label_ref_t, label_refs);
        VARR_PUSH (label_ref_t, label_refs, lr);
        break;
      case 'P':
        ch = *++p;
        gen_assert ('0' <= ch && ch <= '7');
        op_ref = &insn->ops[ch - '0'];
        gen_assert (op_ref->mode == MIR_OP_INT || op_ref->mode == MIR_OP_UINT
                    || op_ref->mode == MIR_OP_REF);
        v = (uint64_t) int_value (gen_ctx, op_ref);
        gen_assert (const_ref_num < 0 && disp32 < 0);
        MIR_item_t func_item
          = op_ref->mode != MIR_OP_REF || op_ref->u.ref->item_type != MIR_func_item ? NULL
                                                                                    : op_ref->u.ref;
        const_ref_num = setup_imm_addr (gen_ctx, v, &mod, &rm, &disp32, TRUE, func_item);
        break;
      case '/':
        ch = *++p;
        gen_assert ('0' <= ch && ch <= '7');
        setup_reg (NULL, &reg, ch - '0');
        break;
      case '+': {
        int hreg;
        ch = *++p;
        if (ch == 'h') {
          ch = *++p;
          hreg = hex_value (*p++);
          gen_assert (hreg >= 0);
        } else {
          gen_assert ('0' <= ch && ch <= '2');
          op_ref = &insn->ops[ch - '0'];
          gen_assert (op_ref->mode == MIR_OP_VAR);
          hreg = op_ref->u.var;
        }
        setup_reg (&rex_b, &lb, hreg);
        break;
      }
      case 'c':
        ++p;
        v = read_hex (&p);
        gen_assert (const_ref_num < 0 && disp32 < 0);
        const_ref_num = setup_imm_addr (gen_ctx, v, &mod, &rm, &disp32, FALSE, NULL);
        break;
      case 'h':
        ++p;
        v = read_hex (&p);
        gen_assert (v <= 31);
        if (gen_ctx->x86_guest_xmm && v == XMM4_HARD_REG) v = XMM12_HARD_REG;
        setup_reg (&rex_r, &reg, (int) v);
        break;
      case 'H':
        ++p;
        v = read_hex (&p);
        gen_assert (v <= 31);
        if (gen_ctx->x86_guest_xmm && v == XMM4_HARD_REG) v = XMM12_HARD_REG;
        setup_rm (&rex_b, &rm, (int) v);
        setup_mod (&mod, 3);
        break;
      case 'v':
      case 'V':
        ++p;
        v = read_hex (&p);
        if (start_ch == 'v') {
          gen_assert (uint8_p (v));
          imm8 = (int) v;
        } else {
          gen_assert (uint32_p (v));
          imm32 = v;
        }
        break;
      default: gen_assert (FALSE);
      }
    }
    if (prefix >= 0) put_byte (gen_ctx, prefix);

    if (rex_w > 0 || rex_r >= 0 || rex_x >= 0 || rex_b >= 0 || rex_0 >= 0) {
      if (rex_w < 0) rex_w = 0;
      if (rex_r < 0) rex_r = 0;
      if (rex_x < 0) rex_x = 0;
      if (rex_b < 0) rex_b = 0;
      gen_assert (rex_w <= 1 && rex_r <= 1 && rex_x <= 1 && rex_b <= 1);
      put_byte (gen_ctx, 0x40 | (rex_w << 3) | (rex_r << 2) | (rex_x << 1) | rex_b);
    }

    gen_assert (opcode0 >= 0 && lb <= 7);
    /* A register in the opcode (+r) goes in its last byte: bswap's 0F C8+r (in the first byte it was
       lost in 0F's low bits, every bswap one of rax or r8). */
    if (lb >= 0) {
      if (opcode2 >= 0)
        opcode2 |= lb;
      else if (opcode1 >= 0)
        opcode1 |= lb;
      else
        opcode0 |= lb;
    }
    put_byte (gen_ctx, opcode0);

    if (opcode1 >= 0) put_byte (gen_ctx, opcode1);
    if (opcode2 >= 0) put_byte (gen_ctx, opcode2);

    if (mod >= 0 || reg >= 0 || rm >= 0) {
      if (mod < 0) mod = 0;
      if (reg < 0) reg = 0;
      if (rm < 0) rm = 0;
      gen_assert (mod <= 3 && reg <= 7 && rm <= 7);
      put_byte (gen_ctx, (mod << 6) | (reg << 3) | rm);
    }
    if (scale >= 0 || base >= 0 || index >= 0) {
      if (scale < 0) scale = 0;
      if (base < 0) base = 0;
      if (index < 0) index = 0;
      gen_assert (scale <= 3 && base <= 7 && index <= 7);
      put_byte (gen_ctx, (scale << 6) | (index << 3) | base);
    }
    if (const_ref_num >= 0)
      VARR_ADDR (const_ref_t, const_refs)[const_ref_num].pc = VARR_LENGTH (uint8_t, result_code);
    if (label_ref_num >= 0) VARR_ADDR (label_ref_t, label_refs)
    [label_ref_num].label_val_disp = VARR_LENGTH (uint8_t, result_code);
    if (disp8 >= 0) put_byte (gen_ctx, disp8);
    if (disp32 >= 0) put_uint64 (gen_ctx, disp32, 4);
    if (imm8 >= 0) put_byte (gen_ctx, imm8);
    if (imm32 >= 0) put_uint64 (gen_ctx, imm32, 4);
    if (imm64_p) put_uint64 (gen_ctx, imm64, 8);

    if (switch_table_addr_p) {
      switch_table_addr_start_offset = (int) VARR_LENGTH (uint8_t, result_code);
      put_uint64 (gen_ctx, 0, 4);
    }

    if (label_ref_num >= 0) VARR_ADDR (label_ref_t, label_refs)
    [label_ref_num].next_insn_disp = VARR_LENGTH (uint8_t, result_code);

    if (const_ref_num >= 0) VARR_ADDR (const_ref_t, const_refs)
    [const_ref_num].next_insn_disp = VARR_LENGTH (uint8_t, result_code);
    if (ch == '\0') break;
  }
  if (switch_table_addr_start_offset < 0) return;
  while (VARR_LENGTH (uint8_t, result_code) % 8 != 0) put_byte (gen_ctx, 0); /* align the table */
  gen_assert (insn->code == MIR_SWITCH
              && (int) VARR_LENGTH (uint8_t, result_code) > switch_table_addr_start_offset);
  set_int64 (&VARR_ADDR (uint8_t, result_code)[switch_table_addr_start_offset],
             (int64_t) VARR_LENGTH (uint8_t, result_code) - switch_table_addr_start_offset - 4, 4);
  for (size_t i = 1; i < insn->nops; i++) {
    gen_assert (insn->ops[i].mode == MIR_OP_LABEL);
    lr.abs_addr_p = TRUE;
    lr.label_val_disp = VARR_LENGTH (uint8_t, result_code);
    if (jump_addrs == NULL)
      lr.u.label = insn->ops[i].u.label;
    else
      lr.u.jump_addr = jump_addrs[i - 1];
    VARR_PUSH (label_ref_t, label_refs, lr);
    put_uint64 (gen_ctx, 0, 8);
  }
}

static uint8_t MIR_UNUSED get_short_jump_opcode (uint8_t *long_jump_opcode) {
  gen_assert (long_jump_opcode[0] == 0x0F && long_jump_opcode[1] > 0x10);
  return long_jump_opcode[1] - 0x10;
}

static int target_memory_ok_p (gen_ctx_t gen_ctx MIR_UNUSED, MIR_op_t *op_ref) {
  if (op_ref->mode != MIR_OP_VAR_MEM) return FALSE;
  if (op_ref->u.var_mem.index != MIR_NON_VAR && op_ref->u.var_mem.scale != 1
      && op_ref->u.var_mem.scale != 2 && op_ref->u.var_mem.scale != 4
      && op_ref->u.var_mem.scale != 8)
    return FALSE;
  return int32_p (op_ref->u.var_mem.disp);
}

static int target_insn_ok_p (gen_ctx_t gen_ctx, MIR_insn_t insn) {
  if (target_stack_operand_insn_p (insn)) {
    for (size_t n = 0; n < insn->nops; ++n)
      if (insn->ops[n].mode != MIR_OP_VAR) return FALSE;
    return TRUE;
  }
  return find_insn_pattern (gen_ctx, insn, NULL) >= 0;
}

static void translate_init (gen_ctx_t gen_ctx) {
  VARR_TRUNC (uint8_t, result_code, 0);
  VARR_TRUNC (uint64_t, const_pool, 0);
  VARR_TRUNC (const_ref_t, const_refs, 0);
  VARR_TRUNC (label_ref_t, label_refs, 0);
  VARR_TRUNC (uint64_t, abs_address_locs, 0);
}

static uint8_t *translate_finish (gen_ctx_t gen_ctx, size_t *len) {
  /* Setting up labels */
  for (size_t i = 0; i < VARR_LENGTH (label_ref_t, label_refs); i++) {
    label_ref_t lr = VARR_GET (label_ref_t, label_refs, i);

    if (lr.abs_addr_p) {
      set_int64 (&VARR_ADDR (uint8_t, result_code)[lr.label_val_disp],
                 (int64_t) get_label_disp (gen_ctx, lr.u.label), 8);
      VARR_PUSH (uint64_t, abs_address_locs, lr.label_val_disp);
    } else if (lr.short_p) {
      int64_t disp = (int64_t) get_label_disp (gen_ctx, lr.u.label) - (int64_t) lr.next_insn_disp;
      gen_assert (-128 <= disp && disp < 128);
      set_int64 (&VARR_ADDR (uint8_t, result_code)[lr.label_val_disp], disp, 1);
    } else {
      set_int64 (&VARR_ADDR (uint8_t, result_code)[lr.label_val_disp],
                 (int64_t) get_label_disp (gen_ctx, lr.u.label) - (int64_t) lr.next_insn_disp, 4);
    }
  }
  if (curr_func_item->u.func->x86_position_independent_p && VARR_LENGTH (uint64_t, abs_address_locs) != 0)
    MIR_get_error_func (gen_ctx->ctx) (MIR_invalid_insn_error,
                                       "position-independent code with an absolute address (a switch's table)");
  while (VARR_LENGTH (uint8_t, result_code) % 16 != 0) /* Align the pool */
    VARR_PUSH (uint8_t, result_code, 0);
  for (size_t i = 0; i < VARR_LENGTH (const_ref_t, const_refs); i++) { /* Add pool constants */
    const_ref_t cr = VARR_GET (const_ref_t, const_refs, i);

    set_int64 (VARR_ADDR (uint8_t, result_code) + cr.pc,
               VARR_LENGTH (uint8_t, result_code) - cr.next_insn_disp, 4);
    put_uint64 (gen_ctx, VARR_GET (uint64_t, const_pool, cr.const_num), 8);
    put_uint64 (gen_ctx, cr.hi, 8); /* keep 16 bytes align (or a 128-bit constant's high half) */
  }
  *len = VARR_LENGTH (uint8_t, result_code);
  return VARR_ADDR (uint8_t, result_code);
}

static void target_split_insns (gen_ctx_t gen_ctx MIR_UNUSED) {}

#define LOOP_ALIGN 8

static const char *nop_pats[] = {
  "",
  "\x90" /* 1:nop */,
  "\x66\x90", /* 2: xchg ax,ax */
  "\x0f\x1f\xc0" /* 3:nopl eax */,
  "\x48\x0f\x1f\xc0" /* 4:nop rax */,
  "\x0f\x1f\x44\x00\x00" /* 5: nopl 0x0(%rax,%rax,1) */,
  "\x66\x0f\x1f\x44\x00\x00" /* 6: nopw   0x0(%rax,%rax,1) */,
  "\x0f\x1f\x80\x00\x00\x00\x00" /* 7: nopl 0x0(%rax) */,
};

static uint8_t *target_translate (gen_ctx_t gen_ctx, size_t *len) {
  MIR_context_t ctx = gen_ctx->ctx;
  MIR_insn_t insn;
  int ind, max_insn_size;
  size_t curr_size, n;

  gen_assert (curr_func_item->item_type == MIR_func_item);
  translate_init (gen_ctx);
  curr_size = 0;
  VARR_TRUNC (int, insn_pattern_indexes, 0);
  for (insn = DLIST_HEAD (MIR_insn_t, curr_func_item->u.func->insns); insn != NULL;
       insn = DLIST_NEXT (MIR_insn_t, insn)) {
    if (insn->code == MIR_LABEL) {
      if (gen_nested_loop_label_p (gen_ctx, insn)) curr_size += LOOP_ALIGN;
      set_label_disp (gen_ctx, insn, curr_size); /* estimation */
    } else if (insn->code != MIR_USE) {
      ind = find_insn_pattern (gen_ctx, insn, &max_insn_size);
      if (ind < 0) {
        fprintf (stderr, "Fatal failure in matching insn:");
        MIR_output_insn (ctx, stderr, insn, curr_func_item->u.func, TRUE);
        exit (1);
      }
      curr_size += max_insn_size;
      if (insn->code == MIR_SWITCH) curr_size += (insn->nops - 1) * 8; /* label addresses */
      VARR_PUSH (int, insn_pattern_indexes, ind);
    }
  }
  for (n = 0, insn = DLIST_HEAD (MIR_insn_t, curr_func_item->u.func->insns); insn != NULL;
       insn = DLIST_NEXT (MIR_insn_t, insn)) {
    if (insn->code == MIR_LABEL) {
      if (gen_nested_loop_label_p (gen_ctx, insn)) {
        int padn = LOOP_ALIGN - (int) (VARR_LENGTH (uint8_t, result_code) % LOOP_ALIGN);
        if (padn == LOOP_ALIGN) padn = 0;
        gen_assert ((size_t) padn < sizeof (nop_pats) / sizeof (char *));
        if (padn != 0) VARR_PUSH_ARR (uint8_t, result_code, (uint8_t *) nop_pats[padn], padn);
      }
      set_label_disp (gen_ctx, insn, VARR_LENGTH (uint8_t, result_code));
    } else if (insn->code == MIR_USE) {
      MIR_func_t func = curr_func_item->u.func;
      if (func->machine_code_marker != NULL && insn->nops >= 2
          && ((insn->ops[0].mode == MIR_OP_UINT
               && (insn->ops[0].u.u == MIR_USE_PROFILE_MARKER
                   || insn->ops[0].u.u == MIR_USE_CODE_MARKER))
              || (insn->ops[0].mode == MIR_OP_INT
                  && ((uint64_t) insn->ops[0].u.i == MIR_USE_PROFILE_MARKER
                      || (uint64_t) insn->ops[0].u.i == MIR_USE_CODE_MARKER)))) {
        uint64_t id;
        if (insn->ops[1].mode == MIR_OP_UINT) id = insn->ops[1].u.u;
        else if (insn->ops[1].mode == MIR_OP_INT) id = (uint64_t) insn->ops[1].u.i;
        else continue;
        func->machine_code_marker (func->machine_code_marker_data, id,
                                   VARR_LENGTH (uint8_t, result_code), MIR_NON_VAR, insn);
      }
    } else {
      MIR_func_t func = curr_func_item->u.func;
      if (func->machine_code_marker != NULL)
        for (size_t opn = 0; opn < insn->nops; ++opn)
          if (insn->ops[opn].mode == MIR_OP_VAR_MEM
              && insn->ops[opn].u.var_mem.code_marker != 0) {
            /* The marked access's insn (the client tells an access from a recipe, a MIR_USE, by it). */
            func->machine_code_marker (func->machine_code_marker_data,
                insn->ops[opn].u.var_mem.code_marker - 1,
                VARR_LENGTH (uint8_t, result_code), insn->ops[opn].u.var_mem.base, insn);
            break;
          }
      ind = VARR_GET (int, insn_pattern_indexes, n++);
      if (MIR_branch_code_p (insn->code)) /* possible replacement change */
        ind = find_insn_pattern (gen_ctx, insn, NULL);
      gen_assert (ind >= 0);
#ifndef NDEBUG
      size_t len_before = VARR_LENGTH (uint8_t, result_code);
#endif
      out_insn (gen_ctx, insn, patterns[ind].replacement, NULL);
#ifndef NDEBUG
      size_t insn_len = VARR_LENGTH (uint8_t, result_code) - len_before;
      if (insn_len > (size_t) patterns[ind].max_insn_size && insn->code != MIR_SWITCH) {
        fprintf (stderr, "\"%s\" max size(%d) < real size(%d)\n", patterns[ind].replacement,
                 patterns[ind].max_insn_size, (int) insn_len);
        gen_assert (FALSE);
      }
#endif
    }
  }
  return translate_finish (gen_ctx, len);
}

static void store_call_ref (gen_ctx_t gen_ctx, MIR_item_t ref_func_item, uint8_t *call_addr) {
  call_ref_t call_ref;

  if (MIR_get_func_redef_permission_p (gen_ctx->ctx)) return;
  call_ref.ref_func_item = ref_func_item;
  call_ref.call_addr = call_addr;
  VARR_PUSH (call_ref_t, gen_ctx->target_ctx->call_refs, call_ref);
}

static void change_calls (gen_ctx_t gen_ctx, uint8_t *base) {
  MIR_context_t ctx = gen_ctx->ctx;
  /* changing calls to rel32 calls (none in position-independent code: copied, a rel32 would miss): */
  if (curr_func_item != NULL && curr_func_item->item_type == MIR_func_item
      && curr_func_item->u.func->x86_position_independent_p)
    return;
  for (size_t i = 0; i < VARR_LENGTH (const_ref_t, const_refs); i++) {
    const_ref_t cr = VARR_GET (const_ref_t, const_refs, i);
    if (!cr.call_p) continue;
    gen_assert (base[cr.pc - 2] == 0xff);
    gen_assert (base[cr.pc - 1] == 0x15 || base[cr.pc - 1] == 0x25);
    if (cr.func_item != NULL) store_call_ref (gen_ctx, cr.func_item, (uint8_t *) base + cr.pc - 2);
    uint64_t v = VARR_GET (uint64_t, const_pool, cr.const_num);
    int64_t off = (int64_t) v - (int64_t) (base + cr.next_insn_disp);
    if (!int32_p (off)) continue;
    uint8_t rel_insn[] = {0x40, 0xe8, 0, 0, 0, 0};   /* rex call rel32 */
    if (base[cr.pc - 1] == 0x25) rel_insn[1] = 0xe9; /* rex jmp rel32 */
    set_int64 (rel_insn + 2, off, 4);
    _MIR_change_code (ctx, (uint8_t *) base + cr.pc - 2, (uint8_t *) rel_insn, 6);
  }
}

static void target_rebase (gen_ctx_t gen_ctx, uint8_t *base) {
  MIR_code_reloc_t reloc;

  VARR_TRUNC (MIR_code_reloc_t, relocs, 0);
  for (size_t i = 0; i < VARR_LENGTH (uint64_t, abs_address_locs); i++) {
    reloc.offset = VARR_GET (uint64_t, abs_address_locs, i);
    reloc.value = base + get_int64 (base + reloc.offset, 8);
    VARR_PUSH (MIR_code_reloc_t, relocs, reloc);
  }
  _MIR_update_code_arr (gen_ctx->ctx, base, VARR_LENGTH (MIR_code_reloc_t, relocs),
                        VARR_ADDR (MIR_code_reloc_t, relocs));
  change_calls (gen_ctx, base);
  gen_setup_lrefs (gen_ctx, base);
}

static void target_change_to_direct_calls (MIR_context_t ctx) {
  gen_ctx_t gen_ctx = *gen_ctx_loc (ctx);
  size_t len = VARR_LENGTH (call_ref_t, gen_ctx->target_ctx->call_refs);
  if (len == 0) return;
  call_ref_t *call_refs_addr = VARR_ADDR (call_ref_t, gen_ctx->target_ctx->call_refs);
  for (size_t i = 0; i < len; i++) {
    MIR_item_t ref_func_item = call_refs_addr[i].ref_func_item;
    MIR_func_t ref_func = ref_func_item->u.func;
    uint8_t *addr_loc, *addr_before, *addr = ref_func->machine_code;
    uint8_t *call_addr = call_refs_addr[i].call_addr;
    int32_t off = *(int32_t *) (call_addr + 2);
    int call32_p = FALSE;
    if (call_addr[0] == 0xff) { /* call *rel32(rip) */
      addr_loc = call_addr + 6 + off;
      addr_before = (uint8_t *) *(uint64_t *) addr_loc;
      if (addr_before == addr) continue;
      _MIR_change_code (ctx, addr_loc, (uint8_t *) &addr, sizeof (uint64_t));
    } else { /* rex call rel32(rip) */
      gen_assert (call_addr[0] == 0x40);
      addr_loc = call_addr;
      addr_before = call_addr + 6 + off;
      int64_t new_off = addr - (call_addr + 6);
      if (addr_before == addr || !int32_p (new_off)) {
        DEBUG (2, {
          fprintf (stderr,
                   "Failing to make direct 32-bit call of func %s at 0x%llx (addr: before=0x%llx, "
                   "after=0x%llx)\n",
                   ref_func->name, (unsigned long long) addr_loc, (unsigned long long) addr_before,
                   (unsigned long long) addr);
        });
        continue;
      }
      off = (int32_t) new_off;
      _MIR_change_code (ctx, addr_loc + 2, (uint8_t *) &off, sizeof (uint32_t));
      call32_p = TRUE;
    }
    DEBUG (2, {
      fprintf (stderr,
               "Making direct %s-bit call of func %s at 0x%llx (addr: before=0x%llx, "
               "after=0x%llx)\n",
               (call32_p ? "32" : "64"), ref_func->name, (unsigned long long) addr_loc,
               (unsigned long long) addr_before, (unsigned long long) addr);
    });
  }
  VARR_TRUNC (call_ref_t, gen_ctx->target_ctx->call_refs, 0);
}

struct target_bb_version {
  uint8_t *base;
  label_ref_t branch_ref; /* label cand used for jump to this bb version */
};

static void target_init_bb_version_data (target_bb_version_t data) {
  data->base = NULL; /* we don't know origin branch */
}

static void target_bb_translate_start (gen_ctx_t gen_ctx) {
  VARR_TRUNC (uint8_t, result_code, 0);
  VARR_TRUNC (uint64_t, const_pool, 0);
  VARR_TRUNC (const_ref_t, const_refs, 0);
  VARR_TRUNC (label_ref_t, label_refs, 0);
  VARR_TRUNC (uint64_t, abs_address_locs, 0);
}

static void target_bb_insn_translate (gen_ctx_t gen_ctx, MIR_insn_t insn, void **jump_addrs) {
  if (insn->code == MIR_LABEL) return;
  int ind = find_insn_pattern (gen_ctx, insn, &ind); /* &ind for no short jumps */
  gen_assert (ind >= 0);
  out_insn (gen_ctx, insn, patterns[ind].replacement, jump_addrs);
}

static void target_output_jump (gen_ctx_t gen_ctx, void **jump_addrs) {
  out_insn (gen_ctx, temp_jump, patterns[temp_jump_pat_ind].replacement, jump_addrs);
}

static uint8_t *target_bb_translate_finish (gen_ctx_t gen_ctx, size_t *len) {
  while (VARR_LENGTH (uint8_t, result_code) % 16 != 0) /* Align the pool */
    VARR_PUSH (uint8_t, result_code, 0);
  for (size_t i = 0; i < VARR_LENGTH (const_ref_t, const_refs); i++) { /* Add pool constants */
    const_ref_t cr = VARR_GET (const_ref_t, const_refs, i);

    set_int64 (VARR_ADDR (uint8_t, result_code) + cr.pc,
               VARR_LENGTH (uint8_t, result_code) - cr.next_insn_disp, 4);
    put_uint64 (gen_ctx, VARR_GET (uint64_t, const_pool, cr.const_num), 8);
    put_uint64 (gen_ctx, cr.hi, 8); /* keep 16 bytes align (or a 128-bit constant's high half) */
  }
  *len = VARR_LENGTH (uint8_t, result_code);
  return VARR_ADDR (uint8_t, result_code);
}

static void setup_rel32 (gen_ctx_t gen_ctx, label_ref_t *lr, uint8_t *base, void *addr) {
  MIR_context_t ctx = gen_ctx->ctx;
  int64_t offset = (int64_t) addr - (int64_t) (base + lr->next_insn_disp);
  int32_t rel32 = (int32_t) offset;

  if (lr->abs_addr_p || !(INT32_MIN <= offset && offset <= INT32_MAX)) {
    fprintf (stderr, "too big offset (%lld) in setup_rel32", (long long) offset);
    exit (1);
  }
  _MIR_change_code (ctx, (uint8_t *) base + lr->label_val_disp, (uint8_t *) &rel32, 4);
}

static void target_bb_rebase (gen_ctx_t gen_ctx, uint8_t *base) {
  MIR_context_t ctx = gen_ctx->ctx;
  MIR_code_reloc_t reloc;

  /* Setting up relative labels */
  for (size_t i = 0; i < VARR_LENGTH (label_ref_t, label_refs); i++) {
    label_ref_t lr = VARR_GET (label_ref_t, label_refs, i);
    if (lr.abs_addr_p) {
      _MIR_change_code (ctx, (uint8_t *) base + lr.label_val_disp, (uint8_t *) &lr.u.jump_addr, 8);
    } else {
      setup_rel32 (gen_ctx, &lr, base, lr.u.jump_addr);
    }
  }
  change_calls (gen_ctx, base);
  VARR_TRUNC (MIR_code_reloc_t, relocs, 0);
  for (size_t i = 0; i < VARR_LENGTH (uint64_t, abs_address_locs); i++) {
    reloc.offset = VARR_GET (uint64_t, abs_address_locs, i);
    reloc.value = base + get_int64 (base + reloc.offset, 8);
    VARR_PUSH (MIR_code_reloc_t, relocs, reloc);
  }
  _MIR_update_code_arr (gen_ctx->ctx, base, VARR_LENGTH (MIR_code_reloc_t, relocs),
                        VARR_ADDR (MIR_code_reloc_t, relocs));
}

static void target_setup_succ_bb_version_data (gen_ctx_t gen_ctx, uint8_t *base) {
  if (VARR_LENGTH (label_ref_t, label_refs)
      != VARR_LENGTH (target_bb_version_t, target_succ_bb_versions))
    /* We can have more one possible branch from original insn
       (e.g. SWITCH, FBNE).  If it is so, we will make jumps only
       through BB thunk. */
    return;
  for (size_t i = 0; i < VARR_LENGTH (target_bb_version_t, target_succ_bb_versions); i++) {
    target_bb_version_t data = VARR_GET (target_bb_version_t, target_succ_bb_versions, i);
    if (data == NULL) continue;
    data->branch_ref = VARR_GET (label_ref_t, label_refs, i);
    data->base = base;
  }
}

static void target_redirect_bb_origin_branch (gen_ctx_t gen_ctx, target_bb_version_t data,
                                              void *addr) {
  MIR_context_t ctx = gen_ctx->ctx;

  if (data->base == NULL) return;
  if (data->branch_ref.abs_addr_p) {
    _MIR_change_code (ctx, (uint8_t *) data->base + data->branch_ref.label_val_disp,
                      (uint8_t *) &addr, 8);
  } else {
    setup_rel32 (gen_ctx, &data->branch_ref, data->base, addr);
  }
  data->base = NULL;
}

static void target_init (gen_ctx_t gen_ctx) {
  MIR_alloc_t alloc = gen_alloc (gen_ctx);
  MIR_context_t ctx = gen_ctx->ctx;

  gen_ctx->target_ctx = gen_malloc (gen_ctx, sizeof (struct target_ctx));
  VARR_CREATE (uint8_t, result_code, alloc, 0);
  VARR_CREATE (int, insn_pattern_indexes, alloc, 0);
  VARR_CREATE (uint64_t, const_pool, alloc, 0);
  VARR_CREATE (const_ref_t, const_refs, alloc, 0);
  VARR_CREATE (label_ref_t, label_refs, alloc, 0);
  VARR_CREATE (uint64_t, abs_address_locs, alloc, 0);
  VARR_CREATE (MIR_code_reloc_t, relocs, alloc, 0);
  VARR_CREATE (call_ref_t, gen_ctx->target_ctx->call_refs, alloc, 0);
  MIR_type_t res = MIR_T_D;
  MIR_var_t args[] = {{MIR_T_D, "src", 0}};
  _MIR_register_unspec_insn (gen_ctx->ctx, MOVDQA_CODE, "movdqa", 1, &res, 1, FALSE, args);
  patterns_init (gen_ctx);
  temp_jump = MIR_new_insn (ctx, MIR_JMP, MIR_new_label_op (ctx, NULL));
  temp_jump_pat_ind = find_insn_pattern (gen_ctx, temp_jump, NULL);
}

static void target_finish (gen_ctx_t gen_ctx) {
  MIR_alloc_t alloc = gen_alloc (gen_ctx);
  patterns_finish (gen_ctx);
  _MIR_free_insn (gen_ctx->ctx, temp_jump);
  VARR_DESTROY (uint8_t, result_code);
  VARR_DESTROY (int, insn_pattern_indexes);
  VARR_DESTROY (uint64_t, const_pool);
  VARR_DESTROY (const_ref_t, const_refs);
  VARR_DESTROY (label_ref_t, label_refs);
  VARR_DESTROY (uint64_t, abs_address_locs);
  VARR_DESTROY (MIR_code_reloc_t, relocs);
  VARR_DESTROY (call_ref_t, gen_ctx->target_ctx->call_refs);
  MIR_free (alloc, gen_ctx->target_ctx);
  gen_ctx->target_ctx = NULL;
}
