/* Functional DSE coverage for bulk universal liveness.
   Compare native and interpreter with independent memory effects, including
   partial-width overlap, disjoint locations, diamonds, loops and local allocas.
   Alias annotations are consistent with every executed address relationship.
   Optional argument: existing directory for exclusive raw generated code. */
#include "mir.h"
#include "mir-gen.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct config { unsigned local, shape, alias, offset; };
struct builder { MIR_context_t ctx; MIR_item_t f; unsigned next; };
static MIR_reg_t reg(struct builder *b) {
  char name[32]; snprintf(name,sizeof name,"v%u",b->next++);
  return MIR_new_func_reg(b->ctx,b->f->u.func,MIR_T_I64,name);
}
static MIR_op_t r(struct builder *b,MIR_reg_t v) { return MIR_new_reg_op(b->ctx,v); }
static MIR_op_t u(struct builder *b,uint64_t v) { return MIR_new_uint_op(b->ctx,v); }
static MIR_op_t mem(struct builder *b,MIR_reg_t base,unsigned offset,MIR_type_t type,
                    MIR_alias_t alias) {
  return MIR_new_alias_mem_op(b->ctx,type,offset,base,0,1,alias,0);
}
static void two(struct builder *b,MIR_insn_code_t code,MIR_op_t a,MIR_op_t c) {
  MIR_append_insn(b->ctx,b->f,MIR_new_insn(b->ctx,code,a,c));
}
static void three(struct builder *b,MIR_insn_code_t code,MIR_op_t a,MIR_op_t c,MIR_op_t d) {
  MIR_append_insn(b->ctx,b->f,MIR_new_insn(b->ctx,code,a,c,d));
}
static void label(struct builder *b,MIR_label_t l) { MIR_append_insn(b->ctx,b->f,l); }
static MIR_item_t function(MIR_context_t ctx,struct config cfg,unsigned index) {
  char name[48]; snprintf(name,sizeof name,"live_%u",index); MIR_new_module(ctx,name);
  struct builder b={ctx,MIR_new_func(ctx,name,0,NULL,1,MIR_T_P,"packet"),0};
  MIR_reg_t packet=MIR_reg(ctx,"packet",b.f->u.func);
  MIR_reg_t p=reg(&b),a=reg(&b),c=reg(&b),condition=reg(&b),observed=reg(&b);
  MIR_reg_t sum=reg(&b),counter=reg(&b),first=reg(&b),last=reg(&b),temp=reg(&b);
  MIR_alias_t store_alias=(cfg.alias==1||cfg.alias==2)?MIR_alias(ctx,"p"):0;
  MIR_alias_t load_alias=cfg.alias==2?MIR_alias(ctx,"q"):store_alias;
  MIR_alias_t separate=cfg.alias==3?MIR_alias(ctx,"separate_refs"):0;
  MIR_op_t first_store=mem(&b,p,0,MIR_T_I64,store_alias);
  MIR_op_t query_load=mem(&b,p,cfg.offset,MIR_T_U32,load_alias);
  /* Only these two references share the nonalias name, and are actually
     disjoint. The later write to p uses no nonalias promise. */
  first_store.u.mem.nonalias=separate;query_load.u.mem.nonalias=separate;
  two(&b,MIR_MOV,r(&b,a),mem(&b,packet,0,MIR_T_I64,0));
  two(&b,MIR_MOV,r(&b,c),mem(&b,packet,8,MIR_T_I64,0));
  two(&b,MIR_MOV,r(&b,condition),mem(&b,packet,16,MIR_T_I64,0));
  if(cfg.local) {
    two(&b,MIR_ALLOCA,r(&b,p),u(&b,16));
    for(unsigned offset=0;offset<16;offset+=8) {
      two(&b,MIR_MOV,r(&b,temp),mem(&b,packet,32+offset,MIR_T_I64,0));
      two(&b,MIR_MOV,mem(&b,p,offset,MIR_T_I64,0),r(&b,temp));
    }
  } else three(&b,MIR_ADD,r(&b,p),r(&b,packet),u(&b,32));
  two(&b,MIR_MOV,r(&b,counter),u(&b,0));
  two(&b,MIR_MOV,r(&b,sum),u(&b,0));
  MIR_label_t loop=MIR_new_label(ctx),skip=MIR_new_label(ctx);
  label(&b,loop);
  three(&b,MIR_ADD,r(&b,first),r(&b,a),r(&b,counter));
  three(&b,MIR_ADD,r(&b,last),r(&b,c),r(&b,counter));
  two(&b,MIR_MOV,first_store,r(&b,first));
  two(&b,MIR_MOV,r(&b,observed),u(&b,0));
  if(cfg.shape==1)
    MIR_append_insn(ctx,b.f,MIR_new_insn(ctx,MIR_BF,MIR_new_label_op(ctx,skip),r(&b,condition)));
  two(&b,MIR_MOV,r(&b,observed),query_load);
  label(&b,skip);
  three(&b,MIR_ADD,r(&b,sum),r(&b,sum),r(&b,observed));
  two(&b,MIR_MOV,mem(&b,p,0,MIR_T_I64,store_alias),r(&b,last));
  if(cfg.shape==2) {
    three(&b,MIR_ADD,r(&b,counter),r(&b,counter),u(&b,1));
    MIR_append_insn(ctx,b.f,MIR_new_insn(ctx,MIR_UBLT,MIR_new_label_op(ctx,loop),
                                     r(&b,counter),u(&b,4)));
  }
  if(cfg.local) for(unsigned offset=0;offset<16;offset+=8) {
    two(&b,MIR_MOV,r(&b,temp),mem(&b,p,offset,MIR_T_I64,0));
    two(&b,MIR_MOV,mem(&b,packet,32+offset,MIR_T_I64,0),r(&b,temp));
  }
  two(&b,MIR_MOV,mem(&b,packet,24,MIR_T_I64,0),r(&b,sum));
  MIR_append_insn(ctx,b.f,MIR_new_ret_insn(ctx,0));
  MIR_finish_func(ctx);MIR_finish_module(ctx);return b.f;
}
static uint64_t random_word(void) {
  static uint64_t state=UINT64_C(0xbe42f19d803ac657);
  state^=state<<13;state^=state>>7;state^=state<<17;return state;
}
static void reference(uint64_t packet[8],struct config cfg) {
  unsigned char bytes[16];memcpy(bytes,packet+4,sizeof bytes);
  uint64_t sum=0;
  for(unsigned n=0;n<(cfg.shape==2?4u:1u);++n) {
    uint64_t a=packet[0]+n,b=packet[1]+n; uint32_t observed=0;
    memcpy(bytes,&a,8);
    if(cfg.shape!=1||packet[2]) memcpy(&observed,bytes+cfg.offset,4);
    sum+=observed;memcpy(bytes,&b,8);
  }
  memcpy(packet+4,bytes,sizeof bytes);packet[3]=sum;
}
int main(int argc,char **argv) {
  struct config configs[68];unsigned count=0,failures=0;uint64_t executions=0;
  for(unsigned local=0;local<2;++local)for(unsigned shape=0;shape<3;++shape)
    for(unsigned alias=0;alias<4;++alias)for(unsigned offset=0;offset<16;offset+=4) {
      if((alias==2||alias==3)&&offset<8)continue; /* Promised disjoint references. */
      if(alias==3&&shape==2)continue; /* Use exactly two annotated static references. */
      configs[count++]=(struct config){local,shape,alias,offset};
    }
  if(count!=68)abort();
  for(unsigned level=0;level<4;++level) {
    MIR_context_t ctx=MIR_init(),ictx=MIR_init();
    MIR_item_t native[68],interpreted[68];
    for(unsigned f=0;f<count;++f) {
      native[f]=function(ctx,configs[f],f);interpreted[f]=function(ictx,configs[f],f);
      MIR_load_module(ctx,native[f]->module);MIR_load_module(ictx,interpreted[f]->module);
    }
    MIR_link(ictx,MIR_set_interp_interface,NULL);
    MIR_gen_init(ctx);MIR_gen_set_optimize_level(ctx,level);MIR_link(ctx,MIR_set_gen_interface,NULL);
    for(unsigned f=0;f<count;++f) {
      for(unsigned n=0;n<256;++n)for(unsigned condition=0;condition<2;++condition) {
        uint64_t packet[8],expected[8],oracle[8];
        for(unsigned k=0;k<8;++k)packet[k]=random_word();
        /* Keep MIR signed additions in range; the memory data remains unrestricted. */
        packet[0]&=UINT64_C(0x7ffffffffffffffc);packet[1]&=UINT64_C(0x7ffffffffffffffc);packet[2]=condition;
        if(n<8)packet[0]=(const uint64_t[]){0,1,0x12345678,0x7fffffff,
            UINT64_C(0xffffffff),UINT64_C(0x100000000),UINT64_C(0x123456789abcdef),
            UINT64_C(0x7ffffffffffffffc)}[n];
        memcpy(expected,packet,sizeof packet);memcpy(oracle,packet,sizeof packet);
        reference(expected,configs[f]);
        ((void(*)(uint64_t *))native[f]->addr)(packet);
        MIR_val_t arg={.u=(uint64_t)(uintptr_t)oracle};
        MIR_interp_arr(ictx,interpreted[f],NULL,1,&arg);
        if(memcmp(packet,expected,sizeof packet)||memcmp(oracle,expected,sizeof packet)) {
          if(failures++<8)for(unsigned k=0;k<8;++k)
            if(packet[k]!=expected[k]||oracle[k]!=expected[k]) {
              fprintf(stderr,"liveness mismatch opt=%u case=%u local=%u shape=%u alias=%u offset=%u n=%u cond=%u word=%u native=%016"PRIx64" interp=%016"PRIx64" expected=%016"PRIx64"\n",
                level,f,configs[f].local,configs[f].shape,configs[f].alias,configs[f].offset,
                n,condition,k,packet[k],oracle[k],expected[k]);break;
            }
        }
        ++executions;
      }
      if(argc>1) {
        char path[1024];snprintf(path,sizeof path,"%s/opt%u-case%u.bin",argv[1],level,f);
        FILE *file=fopen(path,"wbx");MIR_func_t fn=native[f]->u.func;
        if(!file||!fn->machine_code_len||
           fwrite(fn->machine_code,1,fn->machine_code_len,file)!=fn->machine_code_len||
           fclose(file))abort();
      }
    }
    MIR_gen_finish(ctx);MIR_finish(ctx);MIR_finish(ictx);
  }
  printf("memory liveness executions=%"PRIu64" failures=%u\n",executions,failures);
  return failures?1:0;
}
