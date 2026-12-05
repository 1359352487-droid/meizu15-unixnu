"""对实际插入块验证请求/PID门控、单码数组边界和输入只读。"""
from pathlib import Path
import importlib.util
import json
import os
import subprocess
import sys
import tempfile

r=Path(__file__).resolve().parent
project=r.parents[1]
guard=project/'scripts/ci/apply_nonapple_guards.py'
if not guard.exists():guard=r/'apply_nonapple_guards.py'
spec=importlib.util.spec_from_file_location('fault_patch',guard);m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
root=Path(sys.argv[1]) if len(sys.argv)>1 else r/'fixture'
source=m.find(root,'osfmk/kern/exception.c').read_text(encoding='utf-8')
assert source.count(m.MEIZU_EXCEPTION_BLOCK)==source.count(m.MEIZU_EXCEPTION_DECL)==1
assert source.index(m.MEIZU_EXCEPTION_BLOCK)<source.index('return exception_triage_thread(exception, code, codeCnt, thread);')
clean=source.replace(m.MEIZU_EXCEPTION_BLOCK,'',1).replace(m.MEIZU_EXCEPTION_DECL,'',1)
preamble=r'''
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>
#define __arm64__ 1
#define MACH_BSD 1
typedef struct {uint64_t pc,sp,x[29];uint32_t cpsr;int is64;} arm_saved_state_t;
static uint64_t loader_stub_slot[4],values[10];
static const char *prefixes[10];
static unsigned calls,logs,register_reads,deliveries;
static int pid;static arm_saved_state_t *active;
static int proc_selfpid(void){return pid;}
static arm_saved_state_t *get_user_regs(int thread){assert(thread==7);++register_reads;return active;}
static int is_saved_state64(arm_saved_state_t *s){return s->is64;}
static arm_saved_state_t *saved_state64(arm_saved_state_t *s){return s;}
static uint64_t get_saved_state_pc(arm_saved_state_t *s){return s->pc;}
static uint64_t get_saved_state_sp(arm_saved_state_t *s){return s->sp;}
static uint32_t get_saved_state_cpsr(arm_saved_state_t *s){return s->cpsr;}
static void loader_log_number(const char *p,uint64_t v){assert(logs<10);prefixes[logs]=p;values[logs++]=v;}
static void loader_checkpoint(uint64_t n){assert(n==554);++calls;}
static int exception_triage_thread(int exception,int64_t *code,unsigned codeCnt,int thread)
{(void)exception;(void)code;(void)codeCnt;assert(thread==7);++deliveries;return 0x345;}
'''
fn='static int triage(int exception,int64_t *code,unsigned codeCnt) { int thread=7;\n'+m.MEIZU_EXCEPTION_BLOCK+'return exception_triage_thread(exception,code,codeCnt,thread);}\n'
main=r'''
int main(void){
 const uint64_t requests[]={0,538,553,554,555,UINT64_MAX};unsigned cases=0;
 for(unsigned req=0;req<6;++req)for(pid=0;pid<3;++pid)
 for(unsigned state_null=0;state_null<2;++state_null)for(unsigned bit=0;bit<2;++bit)
 for(unsigned cnt=0;cnt<=2;++cnt)for(unsigned code_null=0;code_null<2;++code_null){
  arm_saved_state_t state={0},before;
  state.pc=0x100003e0cULL;state.sp=0x16fffffc0ULL;state.cpsr=0x80000000U;state.is64=(int)bit;
  state.x[0]=UINT64_MAX;state.x[1]=0x1122334455667788ULL;state.x[2]=13;state.x[16]=93;before=state;
  int64_t *codes=code_null?NULL:malloc((cnt?cnt:1)*sizeof(int64_t));
  if(codes){codes[0]=-1;if(cnt>1)codes[1]=0x100003e0cLL;}
  loader_stub_slot[2]=requests[req];uint64_t slot_before[4];memcpy(slot_before,loader_stub_slot,sizeof(slot_before));
  active=state_null?NULL:&state;calls=logs=register_reads=deliveries=0;
  assert(triage(1,codes,cnt)==0x345 && deliveries==1);
  unsigned gate=requests[req]==554 && pid==1 && cnt>0 && !code_null;
  unsigned scoped=gate && !state_null && bit;
  assert(register_reads==gate && calls==scoped && logs==scoped*10);
  assert(!memcmp(&state,&before,sizeof(state)) && !memcmp(slot_before,loader_stub_slot,sizeof(slot_before)));
  if(codes){assert(codes[0]==-1);if(cnt>1)assert(codes[1]==0x100003e0cLL);}
  if(scoped){
   uint64_t expected[]={1,UINT64_MAX,cnt>1?0x100003e0cULL:0,state.pc,state.sp,state.cpsr,state.x[0],state.x[1],state.x[2],state.x[16]};
   assert(!memcmp(values,expected,sizeof(expected)));
   const char *labels[]={"user exception ","user code0 ","user code1 ","user pc ","user sp ","user cpsr ","user x0 ","user x1 ","user x2 ","user x16 "};
   for(unsigned n=0;n<10;++n)assert(!strcmp(prefixes[n],labels[n]) && strlen(prefixes[n])<=20);
  }
  free(codes);++cases;
 }
 printf("PASS user exception554 actual block: %u cases, gated reads, one-code bounds, readonly state, original delivery result\n",cases);
 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='meizu-exception-') as folder:
    folder=Path(folder);fixture=folder/'exception.c';fixture.write_text(clean,encoding='utf-8')
    assert m.trace_meizu_user_exception(fixture) and fixture.read_text(encoding='utf-8')==source
    assert not m.trace_meizu_user_exception(fixture)
    code=folder/'model.c';code.write_text(preamble+fn+main,encoding='utf-8')
    exe=folder/('model.exe' if os.name=='nt' else 'model')
    compiler=json.loads(os.environ.get('MEIZU_DIAGNOSTIC_COMPILER','["cc"]'))
    sanitizers=os.environ.get('MEIZU_DIAGNOSTIC_SANITIZERS','address,undefined')
    subprocess.run(compiler+['-std=c11','-Wall','-Wextra','-Werror','-g','-fsanitize='+sanitizers,str(code),'-o',str(exe)],check=True,timeout=60)
    subprocess.run([str(exe)],check=True,timeout=20)
