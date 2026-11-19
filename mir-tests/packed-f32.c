/* Focused host MIR test, independent of the emulator and EL1 mappings.
   Build with the same MIR sources/library as the candidate, then run serially.
   The native functions have no C calls. Compare against the scalar native MIR
   primitives and the MIR interpreter, including forced spills/aliases/large frames.
   Optional arguments: generator debug file, then an existing directory for raw
   machine-code captures. All output files are created exclusively. */
#include "mir.h"
#include "mir-gen.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if !defined(__aarch64__) && !defined(__x86_64__)
int main(void) {
    puts("packed F32: skipped (native backend requires AArch64 or x86-64)");
    return 0;
}
#else
#define WORDS 4352
#define LANES 4
#define SHAPES 19
#define OPERATIONS 8
static const MIR_insn_code_t packed_codes[OPERATIONS] = {
    MIR_F32X4ADD,MIR_F32X4MUL,MIR_F32X4SUB,MIR_F32X4DIV,MIR_F32X4SQRT,MIR_I32X2TOF32,
    MIR_F32X4RCP,MIR_F32X4RSQRT};
static const MIR_insn_code_t scalar_codes[OPERATIONS] = {
    MIR_F32ADD,MIR_F32MUL,MIR_F32SUB,MIR_F32DIV,MIR_F32SQRT,MIR_I32TOF32,
    MIR_F32DIV,MIR_F32DIV};
#define LIVE_FP 48
#define LIVE_INT 48
#define LIVE_INT_START 4272
struct host_fp { uint64_t control, status; };
static struct host_fp read_host_fp(void) {
    struct host_fp s={0,0};
#if defined(__aarch64__)
    __asm__ volatile("mrs %0,fpcr\nmrs %1,fpsr" : "=r"(s.control),"=r"(s.status) :: "memory");
#elif defined(__x86_64__)
    uint32_t v; __asm__ volatile("stmxcsr %0" : "=m"(v) :: "memory"); s.control=v;
#else
#error This test requires a native packed F32 backend
#endif
    return s;
}
static void write_host_fp(struct host_fp s) {
#if defined(__aarch64__)
    __asm__ volatile("msr fpcr,%0\nmsr fpsr,%1" :: "r"(s.control),"r"(s.status) : "memory");
#else
    uint32_t v=(uint32_t)s.control; __asm__ volatile("ldmxcsr %0" :: "m"(v) : "memory");
#endif
}
static struct host_fp distinct_host_fp(unsigned rc) {
#if defined(__aarch64__)
    return (struct host_fp){((uint64_t)(rc^3)<<22)|(1u<<24)|(1u<<25),0x0800001f};
#else
    return (struct host_fp){0x9fff|((rc^3)<<13),0};
#endif
}
static uint64_t random_word(void) {
    static uint64_t state=UINT64_C(0x61a43c599124dabc);
    state^=state<<13;state^=state>>7;state^=state<<17;return state;
}
static uint32_t finite_word(void) {
    uint32_t v=(uint32_t)random_word();
    return (v&0x807fffff)|((1+((v>>23)%254))<<23);
}
struct builder { MIR_context_t ctx; MIR_item_t f; unsigned next; };
static MIR_reg_t typed_reg(struct builder *b,MIR_type_t type) {
    char name[32];snprintf(name,sizeof name,"v%u",b->next++);
    return MIR_new_func_reg(b->ctx,b->f->u.func,type,name);
}
static MIR_reg_t reg(struct builder *b) { return typed_reg(b,MIR_T_I64); }
static MIR_op_t r(struct builder *b,MIR_reg_t v){return MIR_new_reg_op(b->ctx,v);}
static MIR_op_t imm(struct builder *b,uint64_t v){return MIR_new_uint_op(b->ctx,v);}
static void insn2(struct builder *b,MIR_insn_code_t op,MIR_op_t a,MIR_op_t c) {
    MIR_append_insn(b->ctx,b->f,MIR_new_insn(b->ctx,op,a,c));
}
static void insn3(struct builder *b,MIR_insn_code_t op,MIR_op_t a,MIR_op_t c,MIR_op_t d) {
    MIR_append_insn(b->ctx,b->f,MIR_new_insn(b->ctx,op,a,c,d));
}
static MIR_op_t memory(struct builder *b,MIR_reg_t packet,unsigned word) {
    return MIR_new_mem_op(b->ctx,MIR_T_I64,word*8,packet,0,1);
}
static void force_slot(struct builder *b,MIR_reg_t value,MIR_op_t *addresses,unsigned *count) {
    MIR_reg_t addr=reg(b);
    insn2(b,MIR_ADDR,r(b,addr),r(b,value));
    addresses[(*count)++]=r(b,addr);
}
/* shape: 0 scalar reference; 1 packed; 2 aliased; 3 forced slots;
          4 forced slots + 48 live values; 5 forced slots + >32KiB frame;
          6 live F32/F64 bank; 7..13 output-use masks 0..6 (mask 7 is shape 1);
          14 FP bank with pre-compound negation and no MIR_USE scheduling marker;
          15 distinct packed outputs flowing through two branch joins;
          16 integer bank saturation; 17 saturation plus >32KiB spill frame;
          18 output aliases include the control carrier (also for unary SQRT). */
static unsigned output_mask(unsigned shape) { return shape>=7 && shape<=13 ? shape-7 : 7; }
static MIR_item_t make_function(MIR_context_t ctx,unsigned operation,unsigned shape,unsigned iterations) {
    const int reciprocal=packed_codes[operation]==MIR_F32X4RCP ||
        packed_codes[operation]==MIR_F32X4RSQRT;
    char name[48];snprintf(name,sizeof name,"packed_%u_%u",operation,shape);
    MIR_new_module(ctx,name);
    struct builder b={ctx,MIR_new_func(ctx,name,0,NULL,1,MIR_T_P,"packet"),0};
    MIR_reg_t packet=MIR_reg(ctx,"packet",b.f->u.func),remaining=0;
    MIR_label_t loop=NULL;
    if(iterations) {
        remaining=reg(&b);loop=MIR_new_label(ctx);
        insn2(&b,MIR_MOV,r(&b,remaining),imm(&b,iterations));
        MIR_append_insn(ctx,b.f,loop);
    }
    unsigned pressure=(shape==5 || shape==17)?4200:shape==4?48:0, count=0;
    MIR_op_t *addresses=calloc(pressure+8,sizeof *addresses);
    MIR_reg_t *live=calloc(pressure+1,sizeof *live);
    if(!addresses||!live)abort();
    /* Create padding first, so the explicit carrier slots can lie beyond imm12. */
    for(unsigned n=0;n<pressure;++n) {
        live[n]=reg(&b);insn2(&b,MIR_MOV,r(&b,live[n]),memory(&b,packet,16+n));
        force_slot(&b,live[n],addresses,&count);
    }
    MIR_reg_t int_live[LIVE_INT];
    MIR_op_t int_uses[LIVE_INT];
    if(shape==16 || shape==17) {
        for(unsigned n=0;n<LIVE_INT;++n) {
            int_live[n]=reg(&b);
            insn2(&b,MIR_MOV,r(&b,int_live[n]),memory(&b,packet,LIVE_INT_START+n));
            int_uses[n]=r(&b,int_live[n]);
        }
        /* Repeated live uses make these carriers more profitable than the
           one-use packed inputs/results, forcing the latter into assigned slots.
           Taking MIR_ADDR alone merely creates surrounding loads/stores. */
        for(unsigned n=0;n<16;++n)
            MIR_append_insn(ctx,b.f,MIR_new_insn_arr(ctx,MIR_USE,LIVE_INT,int_uses));
    }
    MIR_reg_t fp_live[LIVE_FP];
    if(shape==6 || shape==14) {
        MIR_op_t uses[LIVE_FP];
        for(unsigned n=0;n<LIVE_FP;++n) {
            MIR_type_t type=n&1?MIR_T_F:MIR_T_D;
            fp_live[n]=typed_reg(&b,type);
            insn2(&b,n&1?MIR_FMOV:MIR_DMOV,r(&b,fp_live[n]),
                MIR_new_mem_op(ctx,type,(16+n)*8,packet,0,1));
            if(shape==14)insn2(&b,n&1?MIR_FNEG:MIR_DNEG,r(&b,fp_live[n]),r(&b,fp_live[n]));
            uses[n]=r(&b,fp_live[n]);
        }
        /* Require loads before the compound and retain every value afterward.
           More than a physical bank forces FP reloads as well as live registers. */
        if(shape==6)MIR_append_insn(ctx,b.f,MIR_new_insn_arr(ctx,MIR_USE,LIVE_FP,uses));
    }
    MIR_reg_t inputs[5],outputs[3];
    for(unsigned n=0;n<5;++n) {
        inputs[n]=reg(&b);insn2(&b,MIR_MOV,r(&b,inputs[n]),memory(&b,packet,n));
    }
    for(unsigned n=0;n<3;++n)outputs[n]=shape==2?inputs[n]:
        shape==18?inputs[n==0?4:n-1]:reg(&b);
    if(shape>=3 && shape<=5) {
        for(unsigned n=0;n<5;++n)force_slot(&b,inputs[n],addresses,&count);
        for(unsigned n=0;n<3;++n)force_slot(&b,outputs[n],addresses,&count);
    }
    if(count)MIR_append_insn(ctx,b.f,MIR_new_insn_arr(ctx,MIR_USE,count,addresses));
#if defined(__aarch64__)
    MIR_reg_t token=reg(&b),nzcv=reg(&b);
    insn2(&b,MIR_PSTATE_SET,r(&b,token),imm(&b,0xa0000000));
#endif
    if(shape && packed_codes[operation]==MIR_I32X2TOF32) {
        MIR_append_insn(ctx,b.f,MIR_new_insn(ctx,MIR_I32X2TOF32,r(&b,outputs[0]),
            r(&b,outputs[2]),r(&b,inputs[0]),r(&b,inputs[4])));
        // Keep the common three-word observation packet, including alias tests.
        // The inactive high half must be cleared AFTER consuming the inputs.
        insn2(&b,MIR_MOV,r(&b,outputs[1]),imm(&b,0));
    } else if(shape) {
        MIR_op_t ops[8];
        for(unsigned n=0;n<3;++n)ops[n]=r(&b,outputs[n]);
        for(unsigned n=0;n<5;++n)ops[n+3]=r(&b,inputs[n]);
        const int unary=reciprocal || packed_codes[operation]==MIR_F32X4SQRT;
        if(unary)ops[5]=r(&b,inputs[4]);
        MIR_append_insn(ctx,b.f,MIR_new_insn_arr(ctx,packed_codes[operation],unary?6:8,ops));
    } else {
        for(unsigned n=0;n<3;++n)insn2(&b,MIR_MOV,r(&b,outputs[n]),imm(&b,0));
        for(unsigned n=0;n<(packed_codes[operation]==MIR_I32X2TOF32?2:LANES);++n) {
            MIR_reg_t a=reg(&b),c=reg(&b),value=reg(&b),bits=reg(&b),flags=reg(&b);
            if(n&1) {
                insn3(&b,MIR_URSH,r(&b,a),r(&b,inputs[n/2]),imm(&b,32));
                insn3(&b,MIR_URSH,r(&b,c),r(&b,inputs[2+n/2]),imm(&b,32));
            } else {
                insn2(&b,MIR_UEXT32,r(&b,a),r(&b,inputs[n/2]));
                insn2(&b,MIR_UEXT32,r(&b,c),r(&b,inputs[2+n/2]));
            }
            // The frontend aliases the ignored b operand to a for unary forms.
            // Match that in timing loops; correctness cases still vary ignored b.
            const int unary_benchmark=iterations && (scalar_codes[operation]==MIR_F32SQRT ||
                scalar_codes[operation]==MIR_I32TOF32);
            if(reciprocal) {
                MIR_reg_t denominator=a,one=reg(&b);
                if(packed_codes[operation]==MIR_F32X4RSQRT) {
                    MIR_reg_t root=reg(&b),root_flags=reg(&b);denominator=reg(&b);
                    MIR_append_insn(ctx,b.f,MIR_new_insn(ctx,MIR_F32SQRT,
                        r(&b,root),r(&b,a),r(&b,iterations?a:c),r(&b,inputs[4])));
                    insn2(&b,MIR_UEXT32,r(&b,denominator),r(&b,root));
                    insn3(&b,MIR_URSH,r(&b,root_flags),r(&b,root),imm(&b,32));
                    insn3(&b,MIR_OR,r(&b,outputs[2]),r(&b,outputs[2]),r(&b,root_flags));
                }
                insn2(&b,MIR_MOV,r(&b,one),imm(&b,0x3f800000));
                MIR_append_insn(ctx,b.f,MIR_new_insn(ctx,MIR_F32DIV,
                    r(&b,value),r(&b,one),r(&b,denominator),r(&b,inputs[4])));
            } else MIR_append_insn(ctx,b.f,MIR_new_insn(ctx,scalar_codes[operation],
                r(&b,value),r(&b,a),r(&b,unary_benchmark?a:c),r(&b,inputs[4])));
            insn2(&b,MIR_UEXT32,r(&b,bits),r(&b,value));
            if(n&1)insn3(&b,MIR_LSH,r(&b,bits),r(&b,bits),imm(&b,32));
            insn3(&b,MIR_OR,r(&b,outputs[n/2]),r(&b,outputs[n/2]),r(&b,bits));
            insn3(&b,MIR_URSH,r(&b,flags),r(&b,value),imm(&b,32));
            insn3(&b,MIR_OR,r(&b,outputs[2]),r(&b,outputs[2]),r(&b,flags));
        }
    }
    // Guest RCP/RSQRT suppress exceptions. Match dead flag output in timing
    // loops; correctness tests still validate the primitive's combined flags.
    if(iterations && reciprocal)insn2(&b,MIR_MOV,r(&b,outputs[2]),imm(&b,0));
#if defined(__aarch64__)
    insn2(&b,MIR_PSTATE_GET,r(&b,nzcv),r(&b,token));
    insn2(&b,MIR_MOV,memory(&b,packet,9),r(&b,nzcv));
#endif
    for(unsigned n=0;n<3;++n)if(output_mask(shape)&(1u<<n))
        insn2(&b,MIR_MOV,memory(&b,packet,5+n),r(&b,outputs[n]));
    if(shape==15) {
        /* Both phis share the same producer instruction, but different result
           operands. A single value number for that producer must not make the
           two XOR expressions equal on the taken arm. */
        MIR_reg_t condition=reg(&b),a=reg(&b),c=reg(&b),x=reg(&b),y=reg(&b);
        MIR_label_t taken=MIR_new_label(ctx),joined=MIR_new_label(ctx);
        insn3(&b,MIR_AND,r(&b,condition),r(&b,inputs[4]),imm(&b,0x2000));
        MIR_append_insn(ctx,b.f,MIR_new_insn(ctx,MIR_BT,MIR_new_label_op(ctx,taken),r(&b,condition)));
        insn2(&b,MIR_MOV,r(&b,a),r(&b,outputs[0]));
        insn2(&b,MIR_MOV,r(&b,c),r(&b,outputs[0]));
        MIR_append_insn(ctx,b.f,MIR_new_insn(ctx,MIR_JMP,MIR_new_label_op(ctx,joined)));
        MIR_append_insn(ctx,b.f,taken);
        insn2(&b,MIR_MOV,r(&b,a),r(&b,outputs[1]));
        insn2(&b,MIR_MOV,r(&b,c),r(&b,outputs[2]));
        MIR_append_insn(ctx,b.f,joined);
        insn3(&b,MIR_XOR,r(&b,x),r(&b,a),imm(&b,UINT64_C(0x319f5708a2c46be0)));
        insn3(&b,MIR_XOR,r(&b,y),r(&b,c),imm(&b,UINT64_C(0x319f5708a2c46be0)));
        insn2(&b,MIR_MOV,memory(&b,packet,10),r(&b,x));
        insn2(&b,MIR_MOV,memory(&b,packet,11),r(&b,y));
    }

    if(shape==16 || shape==17) {
        for(unsigned n=0;n<16;++n)
            MIR_append_insn(ctx,b.f,MIR_new_insn_arr(ctx,MIR_USE,LIVE_INT,int_uses));
        MIR_reg_t checksum=reg(&b);
        insn2(&b,MIR_MOV,r(&b,checksum),imm(&b,0));
        for(unsigned n=0;n<LIVE_INT;++n)
            insn3(&b,MIR_ADD,r(&b,checksum),r(&b,checksum),r(&b,int_live[n]));
        insn2(&b,MIR_MOV,memory(&b,packet,12),r(&b,checksum));
    }

    if(shape==6 || shape==14)for(unsigned n=0;n<LIVE_FP;++n) {
        MIR_type_t type=n&1?MIR_T_F:MIR_T_D;
        insn2(&b,n&1?MIR_FMOV:MIR_DMOV,
            MIR_new_mem_op(ctx,type,(10+n)*8,packet,0,1),r(&b,fp_live[n]));
    }
    MIR_reg_t sum=reg(&b);insn2(&b,MIR_MOV,r(&b,sum),imm(&b,0));
    for(unsigned n=0;n<pressure;++n)insn3(&b,MIR_ADD,r(&b,sum),r(&b,sum),r(&b,live[n]));
    insn2(&b,MIR_MOV,memory(&b,packet,8),r(&b,sum));
    if(iterations) {
        insn3(&b,MIR_SUB,r(&b,remaining),r(&b,remaining),imm(&b,1));
        MIR_append_insn(ctx,b.f,MIR_new_insn(ctx,MIR_BNE,MIR_new_label_op(ctx,loop),
            r(&b,remaining),imm(&b,0)));
    }
    MIR_append_insn(ctx,b.f,MIR_new_ret_insn(ctx,0));
    MIR_finish_func(ctx);MIR_finish_module(ctx);
    free(addresses);free(live);return b.f;
}
/* Independent integer-only model for the conversion family. It checks the
   scalar reference too, rather than treating agreement between host FP paths as
   sufficient evidence of correct guest rounding and precision flags. */
static uint32_t integer_float_bits(uint32_t bits,unsigned rc,uint64_t *flags) {
    const unsigned negative=bits>>31;
    const uint32_t magnitude=negative?0u-bits:bits;
    if(!magnitude)return 0;
    unsigned exponent=0;
    for(uint32_t v=magnitude;v>>=1;)++exponent;
    uint32_t mantissa;
    if(exponent<=23)mantissa=magnitude<<(23-exponent);
    else {
        const unsigned shift=exponent-23;
        const uint32_t tail=magnitude&((1u<<shift)-1),half=1u<<(shift-1);
        mantissa=magnitude>>shift;
        if(tail) {
            *flags|=32;
            if((rc==0&&(tail>half||(tail==half&&(mantissa&1)))) ||
               (rc==1&&negative)||(rc==2&&!negative))++mantissa;
            if(mantissa==(1u<<24)){mantissa>>=1;++exponent;}
        }
    }
    return (negative<<31)|((127+exponent)<<23)|(mantissa&0x7fffff);
}
static unsigned failures;
static void run_native(void (*fn)(uint64_t *),uint64_t *packet,unsigned rc) {
    struct host_fp original=read_host_fp(),expected=distinct_host_fp(rc);
    write_host_fp(expected);fn(packet);struct host_fp actual=read_host_fp();write_host_fp(original);
    if(actual.control!=expected.control||actual.status!=expected.status) {
        if(failures++<8)fprintf(stderr,"host FP state leaked: %"PRIx64"/%"PRIx64" vs %"PRIx64"/%"PRIx64"\n",
            actual.control,actual.status,expected.control,expected.status);
    }
#if defined(__aarch64__)
    if(packet[9]!=0xa0000000) {
        if(failures++<8)fprintf(stderr,"NZCV changed: %"PRIx64"\n",packet[9]);
    }
#endif
}
/* Operation-level benchmark: identical register carriers and bank packing, with
   the scalar or packed primitive inside the generated loop. No call per iteration.
   It deliberately excludes emulator dispatch, rare guards and guest scheduling;
   application speed still requires an independent end-to-end benchmark. */
static uint64_t nanoseconds(void) {
    struct timespec ts;if(clock_gettime(CLOCK_MONOTONIC,&ts))abort();
    return (uint64_t)ts.tv_sec*UINT64_C(1000000000)+(uint64_t)ts.tv_nsec;
}
static int benchmark(unsigned iterations,const char *directory) {
    if(iterations<1000)return 2;
    uint64_t *packet=calloc(WORDS,sizeof *packet),reference[3];
    if(!packet)abort();
    const unsigned order[]={1,0,0,1,0,1,1,0}; // ABBA then BAAB
    for(unsigned operation=0;operation<OPERATIONS;++operation) {
        MIR_context_t ctx=MIR_init();MIR_item_t funcs[2];
        for(unsigned shape=0;shape<2;++shape) {
            funcs[shape]=make_function(ctx,operation,shape,iterations);
            MIR_load_module(ctx,funcs[shape]->module);
        }
        MIR_gen_init(ctx);MIR_gen_set_optimize_level(ctx,2);MIR_link(ctx,MIR_set_gen_interface,NULL);
        for(unsigned shape=0;shape<2;++shape) {
            size_t size=strlen(directory)+64;char *path=malloc(size);if(!path)abort();
            snprintf(path,size,"%s/bench-op-%u-shape-%u.bin",directory,operation,shape);
            FILE *code=fopen(path,"wbx");MIR_func_t fn=funcs[shape]->u.func;
            if(!code||!fn->machine_code_len||
                fwrite(fn->machine_code,1,fn->machine_code_len,code)!=fn->machine_code_len||fclose(code))return 2;
            snprintf(path,size,"%s/bench-op-%u-shape-%u.mir",directory,operation,shape);
            FILE *source=fopen(path,"wx");free(path);if(!source)return 2;
            MIR_output_item(ctx,source,funcs[shape]);if(fclose(source))return 2;
            printf("benchmark-code op=%u mode=%s bytes=%zu\n",operation,shape?"packed":"scalar",fn->machine_code_len);
        }
        packet[0]=UINT64_C(0x400000013f800001);packet[1]=UINT64_C(0x4080000140400001);
        packet[2]=UINT64_C(0x3f0000013f7ffffe);packet[3]=UINT64_C(0x4100000140a00001);
        packet[4]=0x1f80;
        // Warm both versions; compare exact results and host-state preservation.
        run_native((void(*)(uint64_t *))funcs[0]->addr,packet,0);memcpy(reference,packet+5,sizeof reference);
        run_native((void(*)(uint64_t *))funcs[1]->addr,packet,0);
        if(memcmp(reference,packet+5,sizeof reference))++failures;
        for(unsigned round=0;round<sizeof order/sizeof *order;++round) {
            const unsigned shape=order[round];
            const uint64_t begin=nanoseconds();
            run_native((void(*)(uint64_t *))funcs[shape]->addr,packet,0);
            const uint64_t elapsed=nanoseconds()-begin;
            if(memcmp(reference,packet+5,sizeof reference))++failures;
            printf("benchmark op=%u mode=%s round=%u iterations=%u elapsed_ns=%"PRIu64" failures=%u\n",
                operation,shape?"packed":"scalar",round,iterations,elapsed,failures);fflush(stdout);
        }
        MIR_gen_finish(ctx);MIR_finish(ctx);
        if(failures)break;
    }
    free(packet);return failures?1:0;
}
int main(int argc,char **argv) {
    if(argc==4&&!strcmp(argv[1],"--benchmark")) {
        char *end;unsigned long count=strtoul(argv[2],&end,10);
        if(*end||count>UINT32_MAX)return 2;
        return benchmark((unsigned)count,argv[3]);
    }
    if(argc>3)return 2;
    FILE *debug=argc>=2?fopen(argv[1],"wx"):NULL;
    if(argc>=2&&!debug)return 2;
    uint64_t *packet=calloc(WORDS,sizeof *packet),*reference=calloc(WORDS,sizeof *reference);
    uint64_t *interpreter=calloc(WORDS,sizeof *interpreter);
    if(!packet||!reference||!interpreter)abort();
    unsigned long executions=0;
    for(unsigned level=0;level<=3;++level)for(unsigned operation=0;operation<OPERATIONS;++operation) {
        MIR_context_t ctx=MIR_init(),ictx=MIR_init();
        MIR_item_t funcs[SHAPES];for(unsigned shape=0;shape<SHAPES;++shape)funcs[shape]=make_function(ctx,operation,shape,0);
        MIR_item_t ifunc=make_function(ictx,operation,1,0);
        MIR_load_module(ictx,ifunc->module);MIR_link(ictx,MIR_set_interp_interface,NULL);
        for(unsigned shape=0;shape<SHAPES;++shape)MIR_load_module(ctx,funcs[shape]->module);
        MIR_gen_init(ctx);MIR_gen_set_optimize_level(ctx,level);
        if(debug){MIR_gen_set_debug_file(ctx,debug);MIR_gen_set_debug_level(ctx,1);}
        MIR_link(ctx,MIR_set_gen_interface,NULL);
        for(unsigned shape=0;shape<SHAPES;++shape) {
            printf("compiled level=%u op=%u shape=%u bytes=%zu\n",level,operation,shape,funcs[shape]->u.func->machine_code_len);
            if(argc==3) {
                size_t size=strlen(argv[2])+64;
                char *path=malloc(size);
                if(!path)abort();
                snprintf(path,size,"%s/level-%u-op-%u-shape-%u.bin",argv[2],level,operation,shape);
                FILE *code=fopen(path,"wbx");free(path);
                MIR_func_t fn=funcs[shape]->u.func;
                if(!code||!fn->machine_code_len
                   ||fwrite(fn->machine_code,1,fn->machine_code_len,code)!=fn->machine_code_len
                   ||fclose(code))return 2;
            }
        }
        fflush(stdout);
        for(unsigned rc=0;rc<4;++rc)for(unsigned test=0;test<1024;++test) {
            for(unsigned n=0;n<4;++n)reference[n]=((uint64_t)finite_word()<<32)|finite_word();
            const uint64_t edges[]={0,UINT64_C(0x8000000080000000),UINT64_C(0x3f800000bf800000),
                UINT64_C(0x0080000000800000),UINT64_C(0x7f7fffffff7fffff),UINT64_C(0x3380000033800000),
                UINT64_C(0x3f0000003f000000),UINT64_C(0x3f800001bf800001)};
            if(test<64)for(unsigned n=0;n<4;++n)reference[n]=edges[(test/(n&1?8:1)+n/2)%8];
            if(packed_codes[operation]==MIR_I32X2TOF32) {
                const uint32_t integers[]={0,1,0xffffffffu,0x01000001,0xfeffffffu,
                    0x7fffffffu,0x80000000u,0x80000001u};
                reference[0]=test<64?(uint64_t)integers[test%8]|((uint64_t)integers[test/8]<<32):random_word();
            }
            reference[4]=0x1f80|(rc<<13);
            for(unsigned n=16;n<WORDS;++n)reference[n]=random_word();
            run_native((void(*)(uint64_t *))funcs[0]->addr,reference,rc);
            if(packed_codes[operation]==MIR_I32X2TOF32) {
                uint64_t flags=0;
                const uint32_t lo=integer_float_bits((uint32_t)reference[0],rc,&flags);
                const uint32_t hi=integer_float_bits((uint32_t)(reference[0]>>32),rc,&flags);
                const uint64_t expected=(uint64_t)lo|((uint64_t)hi<<32);
                if((reference[5]!=expected||reference[6]!=0||reference[7]!=flags)&&failures++<8)
                    fprintf(stderr,"integer conversion oracle mismatch level=%u rc=%u test=%u input=%016"PRIx64
                        " result=%016"PRIx64"/%016"PRIx64" flags=%"PRIu64"/%"PRIu64"\n",
                        level,rc,test,reference[0],reference[5],expected,reference[7],flags);
            }
            memcpy(interpreter,reference,WORDS*8);
            struct host_fp saved=read_host_fp(),expected=distinct_host_fp(rc);
            write_host_fp(expected);
            MIR_val_t arg={.u=(uint64_t)(uintptr_t)interpreter};
            MIR_interp_arr(ictx,ifunc,NULL,1,&arg);
            struct host_fp actual=read_host_fp();write_host_fp(saved);
            if((actual.control!=expected.control||actual.status!=expected.status)&&failures++<8)
                fprintf(stderr,"interpreter leaked host FP state level=%u op=%u rc=%u test=%u\n",
                    level,operation,rc,test);
            if(memcmp(reference+5,interpreter+5,3*8)&&failures++<8)
                fprintf(stderr,"interpreter mismatch level=%u op=%u rc=%u test=%u\n",level,operation,rc,test);
            for(unsigned shape=1;shape<SHAPES;++shape) {
                memcpy(packet,reference,WORDS*8);
                for(unsigned n=5;n<10;++n)packet[n]=UINT64_C(0xa5a5a5a5a5a5a5a5);
                run_native((void(*)(uint64_t *))funcs[shape]->addr,packet,rc);
                uint64_t sum=0;unsigned count=(shape==5 || shape==17)?4200:shape==4?48:0;
                for(unsigned n=0;n<count;++n)sum+=reference[16+n];
                int mismatch=packet[8]!=sum;
                uint64_t expected_outputs[3];
                for(unsigned n=0;n<3;++n) {
                    expected_outputs[n]=(output_mask(shape)&(1u<<n))?reference[5+n]:UINT64_C(0xa5a5a5a5a5a5a5a5);
                    mismatch|=packet[5+n]!=expected_outputs[n];
                }
                if(shape==6 || shape==14)for(unsigned n=0;n<LIVE_FP;++n) {
                    uint64_t mask=n&1?UINT64_C(0xffffffff):UINT64_MAX;
                    uint64_t sign=shape==14?(n&1?UINT64_C(0x80000000):UINT64_C(0x8000000000000000)):0;
                    if(((packet[10+n]^reference[16+n]^sign)&mask)&&failures++<8)
                        fprintf(stderr,"live FP value clobbered level=%u op=%u rc=%u test=%u slot=%u\n",
                            level,operation,rc,test,n);
                }
                if(shape==15) {
                    const uint64_t magic=UINT64_C(0x319f5708a2c46be0);
                    const uint64_t a=reference[(rc&1)?6:5],b=reference[(rc&1)?7:5];
                    if((packet[10]!=(a^magic)||packet[11]!=(b^magic))&&failures++<8)
                        fprintf(stderr,"multi-output join mismatch level=%u op=%u rc=%u test=%u a=%016"PRIx64"/%016"PRIx64" b=%016"PRIx64"/%016"PRIx64"\n",
                            level,operation,rc,test,packet[10],a^magic,packet[11],b^magic);
                }
                if(shape==16 || shape==17) {
                    uint64_t checksum=0;
                    for(unsigned n=0;n<LIVE_INT;++n)checksum+=reference[LIVE_INT_START+n];
                    if(packet[12]!=checksum && failures++<8)
                        fprintf(stderr,"live integer value clobbered level=%u op=%u shape=%u rc=%u test=%u\n",
                            level,operation,shape,rc,test);
                }
                if(mismatch&&failures++<8) {
                    fprintf(stderr,"mismatch level=%u op=%u shape=%u rc=%u test=%u\n",level,operation,shape,rc,test);
                    for(unsigned n=5;n<9;++n)fprintf(stderr,"  word%u=%016"PRIx64" expected=%016"PRIx64"\n",
                        n,packet[n],n==8?sum:expected_outputs[n-5]);
                }
                ++executions;
            }
        }
        MIR_gen_finish(ctx);MIR_finish(ctx);MIR_finish(ictx);
        if(failures)break;
    }
    if(debug)fclose(debug);
    printf("packed F32 executions=%lu failures=%u\n",executions,failures);
    free(packet);free(reference);free(interpreter);return failures?1:0;
}

#endif
