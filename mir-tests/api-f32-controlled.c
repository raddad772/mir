#include "mir-gen.h"
#include <fenv.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#pragma STDC FENV_ACCESS ON
static MIR_op_t reg(MIR_context_t c, MIR_item_t f, const char *s) {
  return MIR_new_reg_op(c, MIR_reg(c,s,f->u.func));
}
int main(void) {
  unsigned checks=0;
  for(unsigned level=0;level<4;++level) {
    MIR_context_t c=MIR_init();MIR_module_t m=MIR_new_module(c,"controlled");
    MIR_item_t funcs[8];MIR_type_t type=MIR_T_I64;
    for(unsigned n=0;n<8;++n) {
      char name[16];snprintf(name,sizeof name,"op%u",n);
      funcs[n]=MIR_new_func(c,name,1,&type,3,MIR_T_I64,"a",MIR_T_I64,"b",MIR_T_I64,"control");
      MIR_reg_t dst=MIR_new_func_reg(c,funcs[n]->u.func,MIR_T_I64,"dst");
      MIR_append_insn(c,funcs[n],MIR_new_insn(c,MIR_F32ADD+n,MIR_new_reg_op(c,dst),
        reg(c,funcs[n],"a"),reg(c,funcs[n],"b"),reg(c,funcs[n],"control")));
      MIR_append_insn(c,funcs[n],MIR_new_ret_insn(c,1,MIR_new_reg_op(c,dst)));MIR_finish_func(c);
    }
    MIR_finish_module(c);MIR_load_module(c,m);MIR_gen_init(c);MIR_gen_set_optimize_level(c,level);
    MIR_link(c,MIR_set_gen_interface,NULL);
    for(unsigned n=0;n<8;++n) {
      uint64_t (*fn)(uint64_t,uint64_t,uint64_t)=MIR_gen(c,funcs[n]);
      for(unsigned rc=0;rc<4;++rc) {
        const uint32_t a[]={0x3f800000,0x3f800000,0x3f800001,0x3f800000,0x41100000,16777217,0x3fc00000,0xbfc00000};
        const uint32_t b[]={0x33800000,0x33800000,0x3f800001,0x40400000,0,0,0,0};
        const uint32_t expected[]={rc==2?0x3f800001:0x3f800000,0x3f7fffff,
          rc==2?0x3f800003:0x3f800002,rc==0||rc==2?0x3eaaaaab:0x3eaaaaaa,
          0x40400000,rc==2?0x4b800001:0x4b800000,rc==0||rc==2?2:1,0xffffffff};
        const uint32_t flags=n==1||n==4?0:32;
        feclearexcept(FE_ALL_EXCEPT);fesetround(FE_DOWNWARD);feraiseexcept(FE_DIVBYZERO);
        const uint64_t got=fn(a[n],b[n],rc<<13),want=expected[n]|((uint64_t)flags<<32);
        if(got!=want || fegetround()!=FE_DOWNWARD || fetestexcept(FE_ALL_EXCEPT)!=FE_DIVBYZERO) {
          fprintf(stderr,"level=%u op=%u rc=%u got=%016"PRIx64" want=%016"PRIx64" env=%x\n",level,n,rc,got,want,fetestexcept(FE_ALL_EXCEPT));return 1;
        }
        ++checks;
      }
    }
    MIR_gen_finish(c);MIR_finish(c);
  }
  printf("MIR controlled FP: %u native checks passed; host FP state preserved\n",checks);return 0;
}
