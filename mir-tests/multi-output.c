/* Arithmetic/NZCV outputs must remain distinct through GVN, phis and memory
   forwarding. Independent 32-bit wrap/overflow and sign-extension oracle, opt0..3, edge and
   randomized operands, direct consumers, joins, store/load forwarding and dead
   result/flags outputs and aliased inputs/outputs. Checks native and interpreter.
   Optional argument: existing directory for exclusive raw generated code.
   No C calls inside the generated functions. */
#include "mir.h"
#include "mir-gen.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(__aarch64__)
int main(void) { puts("requires AArch64 NZCV backend"); return 0; }
#else
enum { SHAPES = 6 };
struct builder { MIR_context_t ctx; MIR_item_t f; unsigned next; };
static MIR_reg_t reg(struct builder *b) {
    char name[32];snprintf(name,sizeof name,"v%u",b->next++);
    return MIR_new_func_reg(b->ctx,b->f->u.func,MIR_T_I64,name);
}
static MIR_op_t r(struct builder *b,MIR_reg_t v) { return MIR_new_reg_op(b->ctx,v); }
static MIR_op_t u(struct builder *b,uint64_t v) { return MIR_new_uint_op(b->ctx,v); }
static MIR_op_t mem(struct builder *b,MIR_reg_t packet,unsigned word) {
    return MIR_new_mem_op(b->ctx,MIR_T_I64,word*8,packet,0,1);
}
static void two(struct builder *b,MIR_insn_code_t op,MIR_op_t a,MIR_op_t c) {
    MIR_append_insn(b->ctx,b->f,MIR_new_insn(b->ctx,op,a,c));
}
static void three(struct builder *b,MIR_insn_code_t op,MIR_op_t a,MIR_op_t c,MIR_op_t d) {
    MIR_append_insn(b->ctx,b->f,MIR_new_insn(b->ctx,op,a,c,d));
}
static const uint64_t magic=UINT64_C(0x42ba67109c53ed82);
static MIR_item_t function(MIR_context_t ctx,unsigned sub,unsigned shape) {
    char name[32];snprintf(name,sizeof name,"multi_%u_%u",sub,shape);
    MIR_new_module(ctx,name);
    struct builder b={ctx,MIR_new_func(ctx,name,0,NULL,1,MIR_T_P,"packet"),0};
    MIR_reg_t p=MIR_reg(ctx,"packet",b.f->u.func),a=reg(&b),c=reg(&b),value=reg(&b),flags=reg(&b);
    two(&b,MIR_MOV,r(&b,a),mem(&b,p,0));two(&b,MIR_MOV,r(&b,c),mem(&b,p,1));
    if(shape==5){value=a;flags=c;} /* Both outputs reuse the consumed inputs. */
    MIR_append_insn(ctx,b.f,MIR_new_insn(ctx,sub?MIR_SUB32NZCV:MIR_ADD32NZCV,
        r(&b,value),r(&b,flags),r(&b,a),r(&b,c)));
    if (shape==3 || shape==4) {
        MIR_reg_t selected=shape==3?value:flags, x=reg(&b);
        two(&b,MIR_MOV,mem(&b,p,shape==3?3:4),r(&b,selected));
        three(&b,MIR_XOR,r(&b,x),r(&b,selected),u(&b,magic));
        two(&b,MIR_MOV,mem(&b,p,shape==3?5:6),r(&b,x));
        MIR_append_insn(ctx,b.f,MIR_new_ret_insn(ctx,0));
        MIR_finish_func(ctx);MIR_finish_module(ctx);return b.f;
    }
    two(&b,MIR_MOV,mem(&b,p,3),r(&b,value));two(&b,MIR_MOV,mem(&b,p,4),r(&b,flags));
    MIR_reg_t x=reg(&b),y=reg(&b),v=reg(&b),w=reg(&b);
    if(shape==1) {
        MIR_reg_t cond=reg(&b);MIR_label_t taken=MIR_new_label(ctx),end=MIR_new_label(ctx);
        two(&b,MIR_MOV,r(&b,cond),mem(&b,p,2));
        MIR_append_insn(ctx,b.f,MIR_new_insn(ctx,MIR_BT,MIR_new_label_op(ctx,taken),r(&b,cond)));
        two(&b,MIR_MOV,r(&b,v),r(&b,value));
        MIR_append_insn(ctx,b.f,MIR_new_insn(ctx,MIR_JMP,MIR_new_label_op(ctx,end)));
        MIR_append_insn(ctx,b.f,taken);two(&b,MIR_MOV,r(&b,v),r(&b,flags));
        MIR_append_insn(ctx,b.f,end);two(&b,MIR_MOV,r(&b,w),r(&b,value));
    } else if(shape==2) {
        two(&b,MIR_MOV,mem(&b,p,7),r(&b,value));
        two(&b,MIR_MOV,r(&b,v),mem(&b,p,7));
        two(&b,MIR_MOV,mem(&b,p,7),r(&b,flags));
        two(&b,MIR_MOV,r(&b,w),mem(&b,p,7));
    } else {
        two(&b,MIR_MOV,r(&b,v),r(&b,value));two(&b,MIR_MOV,r(&b,w),r(&b,flags));
    }
    three(&b,MIR_XOR,r(&b,x),r(&b,v),u(&b,magic));
    three(&b,MIR_XOR,r(&b,y),r(&b,w),u(&b,magic));
    two(&b,MIR_MOV,mem(&b,p,5),r(&b,x));two(&b,MIR_MOV,mem(&b,p,6),r(&b,y));
    MIR_append_insn(ctx,b.f,MIR_new_ret_insn(ctx,0));
    MIR_finish_func(ctx);MIR_finish_module(ctx);return b.f;
}
static uint64_t next_random(void) {
    static uint64_t value=UINT64_C(0x102ac568d3b947fe);
    value^=value<<13;value^=value>>7;value^=value<<17;return value;
}
int main(int argc, char **argv) {
    unsigned per_level[4]={0};
    unsigned failures=0;unsigned long executions=0;
    const uint32_t edge[]={0,1,UINT32_MAX,0x7fffffff,0x80000000,0x80000001,0x12345678,0xabcdef01};
    for(unsigned level=0;level<=3;++level)for(unsigned sub=0;sub<2;++sub) {
        MIR_context_t ctx=MIR_init(),ictx=MIR_init();MIR_item_t funcs[SHAPES],ifuncs[SHAPES];
        for(unsigned shape=0;shape<SHAPES;++shape) {
            funcs[shape]=function(ctx,sub,shape);ifuncs[shape]=function(ictx,sub,shape);
            MIR_load_module(ctx,funcs[shape]->module);MIR_load_module(ictx,ifuncs[shape]->module);
        }
        MIR_link(ictx,MIR_set_interp_interface,NULL);
        MIR_gen_init(ctx);MIR_gen_set_optimize_level(ctx,level);MIR_link(ctx,MIR_set_gen_interface,NULL);
        for(unsigned n=0;n<1024;++n)for(unsigned condition=0;condition<2;++condition) {
            uint32_t a=n<64?edge[n%8]:(uint32_t)next_random();
            uint32_t b=n<64?edge[n/8]:(uint32_t)next_random();
            uint32_t value=sub?a-b:a+b;
            /* The target-specific compound explicitly promises sign extension in mir.h. */
            uint64_t arithmetic=(uint64_t)(int64_t)(int32_t)value;
            unsigned carry=sub?a>=b:((uint64_t)a+b)>>32;
            unsigned overflow=((sub?(a^b):~(a^b))&(a^value))>>31;
            uint64_t flags=(value&UINT32_C(0x80000000))|((uint64_t)(value==0)<<30)
                |((uint64_t)carry<<29)|((uint64_t)overflow<<28);
            uint64_t source_a=(next_random()<<32)|a,source_b=(next_random()<<32)|b;
            for(unsigned shape=0;shape<SHAPES;++shape) {
                uint64_t packet[8]={source_a,source_b,condition,UINT64_C(0xabcdef9876543210),
                    UINT64_C(0x1020304050607080),UINT64_C(0xffeeddccaa998877),
                    UINT64_C(0x123456789abcdef0),UINT64_C(0x33445566778899aa)};
                uint64_t expected[8],interpreted[8];
                memcpy(expected,packet,sizeof packet);memcpy(interpreted,packet,sizeof packet);
                uint64_t x=shape==1&&condition?flags:arithmetic;
                uint64_t y=shape==1?arithmetic:flags;
                if(shape!=4){expected[3]=arithmetic;expected[5]=x^magic;}
                if(shape!=3){expected[4]=flags;expected[6]=y^magic;}
                if(shape==2)expected[7]=flags;
                ((void(*)(uint64_t *))funcs[shape]->addr)(packet);
                MIR_val_t arg={.u=(uint64_t)(uintptr_t)interpreted};
                MIR_interp_arr(ictx,ifuncs[shape],NULL,1,&arg);
                if(memcmp(packet,expected,sizeof packet)||memcmp(interpreted,expected,sizeof packet)) {
                    ++failures; ++per_level[level];
                    if(per_level[level]<=4)for(unsigned word=0;word<8;++word)
                        if(packet[word]!=expected[word]||interpreted[word]!=expected[word]) {
                            fprintf(stderr,"multi-output mismatch opt=%u sub=%u shape=%u case=%u cond=%u word=%u native=%016"PRIx64" interp=%016"PRIx64" expected=%016"PRIx64"\n",
                                level,sub,shape,n,condition,word,packet[word],interpreted[word],expected[word]);
                            break;
                        }
                }
                ++executions;
            }
        }
        if (argc>1) for(unsigned shape=0;shape<SHAPES;++shape) {
            char path[1024];snprintf(path,sizeof path,"%s/opt%u-sub%u-shape%u.bin",argv[1],level,sub,shape);
            FILE *file=fopen(path,"wbx");MIR_func_t f=funcs[shape]->u.func;
            if(!file||fwrite(f->machine_code,1,f->machine_code_len,file)!=f->machine_code_len||fclose(file))abort();
        }
        MIR_gen_finish(ctx);MIR_finish(ctx);MIR_finish(ictx);
    }
    for(unsigned level=0;level<4;++level)printf("opt=%u failures=%u\n",level,per_level[level]);
    printf("multi-output executions=%lu failures=%u\n",executions,failures);
    return failures?1:0;
}
#endif
