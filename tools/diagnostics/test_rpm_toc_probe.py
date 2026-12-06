"""验证实际插入函数的读取范围、写入缺失、请求门控与拍屏数据完整性。"""
from pathlib import Path
import importlib.util
import json
import os
import subprocess
import sys
import tempfile
r=Path(__file__).resolve().parent;project=r.parents[1]
guard=project/'scripts/ci/apply_nonapple_guards.py'
if not guard.exists():guard=r/'apply_nonapple_guards.py'
spec=importlib.util.spec_from_file_location('rpm_patch',guard);m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
root=Path(sys.argv[1]) if len(sys.argv)>1 else r/'fixture'
bsd=m.find(root,'bsd/kern/bsd_init.c').read_text(encoding='utf-8')
lret=m.find(root,'osfmk/arm64/loader_return.c').read_text(encoding='utf-8')
assert lret.count(m.MEIZU_RPM_TOC_BLOCK)==1 and bsd.count(m.MEIZU_RPM_TOC_CALL)==bsd.count(m.MEIZU_RPM_TOC_DECL)==1
assert bsd.count('\tkminit();\n\tloader_checkpoint(175);\n'+m.MEIZU_RPM_TOC_CALL)==1
block=m.MEIZU_RPM_TOC_BLOCK
assert block.count('return *(volatile uint32_t *)(base + offset);')==1
assert block.count('__asm__ volatile ("dsb sy" ::: "memory");')==1
model=block.replace('return *(volatile uint32_t *)(base + offset);','return model_read32(base, offset);')
model=model.replace('__asm__ volatile ("dsb sy" ::: "memory");','model_barrier();')
preamble=r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
typedef uintptr_t vm_offset_t;
static uint64_t loader_stub_slot[4];
static uint8_t memory[0x7000],original[0x7000];
static uint32_t expected[64];
static unsigned mappings,reads,barriers,stops,numbers,lines,map_fail,change;
static char captured[24][64];
static uint64_t number_values[8];
static const char *number_labels[8];
static vm_offset_t ml_io_map(uint64_t pa,uint64_t bytes)
{assert(pa==0x778000 && bytes==0x7000);++mappings;return map_fail?0:(uintptr_t)memory;}
static uint32_t model_read32(vm_offset_t base,uint32_t offset)
{
 assert(base==(uintptr_t)memory && reads<128);
 assert(offset==0x6f00+(reads%64)*4 && offset+4<=sizeof(memory));
 assert(barriers==(reads<64?1U:2U));
 uint32_t value;memcpy(&value,memory+offset,4);
 if(reads>=64 && (reads%64)<change)value^=1;
 ++reads;return value;
}
static void model_barrier(void){assert(barriers<3);++barriers;}
static void loader_log_number(const char *label,uint64_t value)
{assert(numbers<8);number_labels[numbers]=label;number_values[numbers++]=value;}
static void loader_log_line(const char *text)
{assert(lines<24 && strlen(text)<sizeof(captured[0]));strcpy(captured[lines++],text);}
static void loader_checkpoint(uint64_t n){assert(n==556);++stops;}
'''
main=r'''
int main(void){
 uint64_t requests[]={0,175,553,554,555,556,557,UINT64_MAX};unsigned cases=0;
 for(unsigned q=0;q<8;++q)for(map_fail=0;map_fail<2;++map_fail)
 for(change=0;change<=64;change+=32){
  mappings=reads=barriers=stops=numbers=lines=0;
  memset(memory,0xa5,sizeof(memory));
  for(unsigned i=0;i<64;++i){expected[i]=0x12345678U^(i*0x1020304U);memcpy(memory+0x6f00+i*4,&expected[i],4);}
  memcpy(original,memory,sizeof(memory));loader_stub_slot[2]=requests[q];
  uint64_t slot_before[4];memcpy(slot_before,loader_stub_slot,sizeof(slot_before));
  meizu_rpm_toc_readonly_probe();
  assert(!memcmp(memory,original,sizeof(memory)) && !memcmp(slot_before,loader_stub_slot,sizeof(slot_before)));
  if(requests[q]!=556){assert(!mappings && !reads && !barriers && !stops && !numbers && !lines);}
  else{
   assert(mappings==1 && stops==1 && !strcmp(captured[0],"rpm toc begin\n"));
   assert(!strcmp(number_labels[0],"rpm pa ") && number_values[0]==0x778000);
   assert(!strcmp(number_labels[1],"rpm span ") && number_values[1]==0x7000);
   assert(!strcmp(number_labels[2],"rpm mapped ") && number_values[2]==!map_fail);
   if(map_fail){assert(!reads && !barriers && lines==1 && numbers==3);}
   else{
    assert(reads==128 && barriers==3 && lines==17 && numbers==5);
    assert(!strcmp(number_labels[3],"rpm diffs ") && number_values[3]==change);
    assert(!strcmp(number_labels[4],"rpm words ") && number_values[4]==64);
    for(unsigned row=0;row<16;++row){
     char prefix[6];snprintf(prefix,sizeof(prefix),"rpm%x ",row);
     const char *line=captured[row+1];assert(!strncmp(line,prefix,5) && strlen(line)==41 && line[40]=='\n');
     for(unsigned col=0;col<4;++col){
      char token[9];memcpy(token,line+5+col*9,8);token[8]=0;
      assert(strtoul(token,NULL,16)==expected[row*4+col]);
     }
    }
   }
  }
  ++cases;
 }
 printf("PASS actual RPM TOC probe: %u cases, request556 only, 128 bounded read32, three barriers, no input writes, map failure, exact 64-word viewport\n",cases);
 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='rpm-toc-probe-') as folder:
    folder=Path(folder);bp=folder/'bsd.c';lp=folder/'loader.c'
    bp.write_text(bsd.replace(m.MEIZU_RPM_TOC_DECL,'',1).replace(m.MEIZU_RPM_TOC_CALL,'',1),encoding='utf-8')
    lp.write_text(lret.replace(block,'',1),encoding='utf-8')
    assert m.add_meizu_rpm_toc_readonly(bp,lp)
    assert bp.read_text(encoding='utf-8')==bsd and lp.read_text(encoding='utf-8')==lret
    assert not m.add_meizu_rpm_toc_readonly(bp,lp)
    code=folder/'model.c';code.write_text(preamble+model+main,encoding='utf-8')
    exe=folder/('model.exe' if os.name=='nt' else 'model')
    compiler=json.loads(os.environ.get('MEIZU_DIAGNOSTIC_COMPILER','["cc"]'))
    sanitizers=os.environ.get('MEIZU_DIAGNOSTIC_SANITIZERS','address,undefined')
    subprocess.run(compiler+['-std=c11','-Wall','-Wextra','-Werror','-g','-fsanitize='+sanitizers,str(code),'-o',str(exe)],check=True,timeout=60)
    subprocess.run([str(exe)],check=True,timeout=20)
