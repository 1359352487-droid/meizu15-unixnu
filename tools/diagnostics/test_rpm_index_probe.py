"""实际557函数联合已安装目录解析器，验证只读范围、无写、失败门控与采样报告。"""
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
spec=importlib.util.spec_from_file_location('index_patch',guard);m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m)
root=Path(sys.argv[1]) if len(sys.argv)>1 else r/'fixture'
bsd=m.find(root,'bsd/kern/bsd_init.c').read_text(encoding='utf-8');lr=m.find(root,'osfmk/arm64/loader_return.c').read_text(encoding='utf-8')
module=m.find(root,'osfmk/arm64/rpm_glink_layout.c');header=m.find(root,'osfmk/arm64/rpm_glink_layout.h')
files=m.find(root,'osfmk/conf/files.arm64').read_text(encoding='utf-8')
assert files.count('osfmk/arm64/rpm_glink_layout.c\t\tstandard\n')==1
assert lr.count(m.MEIZU_RPM_INDEX_BLOCK)==lr.count(m.MEIZU_RPM_INDEX_INCLUDE)==1
assert bsd.count(m.MEIZU_RPM_INDEX_CALL)==bsd.count(m.MEIZU_RPM_INDEX_DECL)==1
assert '\tkminit();\n\tloader_checkpoint(175);\n'+m.MEIZU_RPM_TOC_CALL+m.MEIZU_RPM_INDEX_CALL in bsd
fixture=project/'tests/fixtures/meizu15-rpm-toc-used-prefix128.bin'
if not fixture.exists():fixture=r/'repo/tests/fixtures/meizu15-rpm-toc-used-prefix128.bin'
prefix=fixture.read_bytes();assert len(prefix)==128
import hashlib
expected=__import__('struct').pack('<II',0x67727430,10)
assert prefix[:8]==expected
preamble=r'''
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include "rpm_glink_layout.h"
typedef uintptr_t vm_offset_t;
#define VM_PROT_READ 1
static uint64_t loader_stub_slot[4];
static uint8_t memory[0x7000],before[0x7000];
static unsigned scenario,map_fail,maps,reads,toc_reads,index_reads,barriers,stops,lines,numbers;
static uint32_t txdesc,rxdesc;
static char captured[8][64];static const char *labels[16];static uint64_t values[16];
static uint32_t expected_indices[3][4];
static vm_offset_t ml_io_map_with_prot(uint64_t pa,uint64_t bytes,int prot)
{assert(pa==0x778000 && bytes==0x7000 && prot==VM_PROT_READ);++maps;return map_fail?0:(uintptr_t)memory;}
static void set32(unsigned offset,uint32_t value){memcpy(memory+offset,&value,4);}
static uint32_t meizu_rpm_toc_read32(vm_offset_t base,uint32_t offset)
{
 assert(base==(uintptr_t)memory && reads<204);uint32_t value;++reads;
 if(offset>=0x6f00 && offset<0x7000){
  unsigned pass=toc_reads/64,word=toc_reads%64;
  assert(offset==0x6f00+word*4 && pass<=2);
  assert(barriers==(pass==0?1U:pass==1?2U:10U));
  memcpy(&value,memory+offset,4);
  if(scenario==1 && pass==1 && word==0)value^=1;
  if(scenario==9 && pass==2 && word==63)value^=1;
  ++toc_reads;return value;
 }
 unsigned sample=index_reads/4,column=index_reads%4;assert(sample<3 && toc_reads==128);
 assert(offset==(column<2?txdesc:rxdesc)+(column%2)*4 && barriers==4+sample*2);
 value=expected_indices[sample][column];++index_reads;return value;
}
static void meizu_rpm_toc_barrier(void){assert(barriers<11);++barriers;}
static void loader_log_line(const char *s){assert(lines<8 && strlen(s)<64);strcpy(captured[lines++],s);}
static void loader_log_number(const char *s,uint64_t n){assert(numbers<16);labels[numbers]=s;values[numbers++]=n;}
static void loader_checkpoint(uint64_t n){assert(n==557);++stops;}
static uint64_t number(const char *s){for(unsigned i=0;i<numbers;i++)if(!strcmp(labels[i],s))return values[i];assert(0);return 0;}
'''
data='static const uint8_t observed_prefix[128]={'+','.join(str(x) for x in prefix)+'};\n'
main=r'''
int main(void){
 uint64_t requests[]={0,556,557,558,UINT64_MAX};unsigned cases=0;
 for(unsigned q=0;q<5;q++)for(map_fail=0;map_fail<2;map_fail++)for(scenario=0;scenario<11;scenario++){
  maps=reads=toc_reads=index_reads=barriers=stops=lines=numbers=0;
  memset(memory,0xa5,sizeof(memory));memcpy(memory+0x6f00,observed_prefix,128);txdesc=0x200;rxdesc=0x900;
  if(scenario==2)set32(0x6f00,0);
  if(scenario==3)set32(0x6f04,21);
  if(scenario==4)set32(0x6f10,0xfffffff8U);
  if(scenario==5)set32(0x6f00+8+2*12,0x61703272U);
  if(scenario==10){txdesc=0x5200;rxdesc=0x5900;set32(0x6f0c,txdesc);set32(0x6f18,rxdesc);}
  memset(expected_indices,0,sizeof(expected_indices));
  if(scenario==6)expected_indices[1][0]=1784;
  if(scenario==7)expected_indices[2][3]=1;
  if(scenario==8){expected_indices[1][3]=8;expected_indices[2][3]=16;}
  memcpy(before,memory,sizeof(memory));loader_stub_slot[2]=requests[q];
  uint64_t slot[4];memcpy(slot,loader_stub_slot,sizeof(slot));
  meizu_rpm_index_readonly_probe();
  assert(!memcmp(before,memory,sizeof(memory)) && !memcmp(slot,loader_stub_slot,sizeof(slot)));
  if(requests[q]!=557)assert(!maps && !reads && !barriers && !stops && !lines && !numbers);
  else{
   assert(maps==1 && stops==1 && !strcmp(captured[0],"rpm idx begin\n"));
   assert(number("rpm pa ")==0x778000 && number("rpm span ")==0x7000 && number("rpm mapped ")==!map_fail);
   if(map_fail)assert(!reads && !barriers && numbers==3 && lines==1);
   else if(scenario==1){assert(reads==128 && barriers==3 && numbers==4 && lines==1 && number("rpm toc diffs ")==1);}
   else if(scenario>=2 && scenario<=5){assert(reads==128 && barriers==3 && numbers==5 && lines==1 && number("rpm parse ")!=0);}
   else{
    assert(reads==204 && toc_reads==192 && index_reads==12 && barriers==11 && numbers==12 && lines==4);
    assert(number("rpm parse ")==0 && number("rpm tx desc ")==txdesc && number("rpm rx desc ")==rxdesc);
    assert(number("rpm tx size ")==1784 && number("rpm rx size ")==1784);
    assert(number("rpm idx range ")==!(scenario==6 || scenario==7));
    assert(number("rpm toc postdiff ")==(scenario==9));
    unsigned expected_changes=0;
    for(unsigned sample=0;sample<3;sample++){
     char prefix[6];snprintf(prefix,sizeof(prefix),"idx%x ",sample);const char *line=captured[sample+1];
     assert(!strncmp(line,prefix,5) && strlen(line)==41 && line[40]=='\n');
     for(unsigned col=0;col<4;col++){
      char token[9];memcpy(token,line+5+9*col,8);token[8]=0;
      assert(strtoul(token,NULL,16)==expected_indices[sample][col]);
      if(sample && expected_indices[sample][col]!=expected_indices[0][col])expected_changes++;
     }
    }
    assert(number("rpm idx diffs ")==expected_changes);
   }
  }
  ++cases;
 }
 printf("PASS actual RPM index557: %u cases, real installed parser, read-only map, 204 bounded reads, zero writes, invalid/changed TOC gate, three index snapshots, post-TOC and exact viewport\n",cases);
 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='rpm-index557-') as folder:
    folder=Path(folder);bp=folder/'bsd.c';lp=folder/'loader.c'
    bp.write_text(bsd.replace(m.MEIZU_RPM_INDEX_DECL,'',1).replace(m.MEIZU_RPM_INDEX_CALL,'',1),encoding='utf-8')
    lp.write_text(lr.replace(m.MEIZU_RPM_INDEX_INCLUDE,'',1).replace(m.MEIZU_RPM_INDEX_BLOCK,'',1),encoding='utf-8')
    assert m.add_meizu_rpm_index_readonly(bp,lp)
    assert bp.read_text(encoding='utf-8')==bsd and lp.read_text(encoding='utf-8')==lr
    assert not m.add_meizu_rpm_index_readonly(bp,lp)
    code=folder/'model.c';code.write_text(preamble+data+m.MEIZU_RPM_INDEX_BLOCK+main,encoding='utf-8')
    exe=folder/('model.exe' if os.name=='nt' else 'model')
    compiler=json.loads(os.environ.get('MEIZU_DIAGNOSTIC_COMPILER','["cc"]'))
    sanitizer=os.environ.get('MEIZU_DIAGNOSTIC_SANITIZERS','address,undefined')
    subprocess.run(compiler+['-std=c11','-Wall','-Wextra','-Werror','-g','-fsanitize='+sanitizer,'-I'+str(header.parent),str(code),str(module),'-o',str(exe)],check=True,timeout=60)
    subprocess.run([str(exe)],check=True,timeout=20)
