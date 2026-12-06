"""运行实际安装模块与558入口；旧556/557另行逐字回放，不能放宽其检查。"""
from pathlib import Path
import importlib.util
import json
import os
import subprocess
import sys
import tempfile

r = Path(__file__).resolve().parent; project = r.parents[1]
guard = project / 'scripts/ci/apply_nonapple_guards.py'
if not guard.exists(): guard = r / 'apply_nonapple_guards.py'
spec = importlib.util.spec_from_file_location('version_patch', guard)
m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
root = Path(sys.argv[1]) if len(sys.argv) > 1 else r / 'fixture'
bp = m.find(root, 'bsd/kern/bsd_init.c'); lp = m.find(root, 'osfmk/arm64/loader_return.c')
bsd = bp.read_text(encoding='utf-8'); lr = lp.read_text(encoding='utf-8')
assert lr.count(m.MEIZU_RPM_VERSION_BLOCK) == lr.count(m.MEIZU_RPM_VERSION_INCLUDE) == 1
assert bsd.count(m.MEIZU_RPM_VERSION_CALL) == bsd.count(m.MEIZU_RPM_VERSION_DECL) == 1
assert '\tkminit();\n\tloader_checkpoint(175);\n' + m.MEIZU_RPM_TOC_CALL + m.MEIZU_RPM_INDEX_CALL + m.MEIZU_RPM_VERSION_CALL in bsd
installed = m.find(root, 'osfmk/arm64/rpm_version_once.c').parent
files = m.find(root, 'osfmk/conf/files.arm64').read_text(encoding='utf-8')
for name in ('rpm_glink_layout.c', 'rpm_glink_frame.c', 'rpm_version_once.c'):
    assert files.count('osfmk/arm64/' + name + '\t\tstandard\n') == 1
source = project / 'kernel/storage/emmc'
if not source.is_dir(): source = r / 'repo/kernel/storage/emmc'
for name in ('rpm_glink_layout', 'rpm_glink_frame', 'rpm_version_once'):
    for ext in ('.c', '.h'):
        assert (installed / (name + ext)).read_bytes() == (source / (name + ext)).read_bytes()
test = project / 'tests/diagnostics/test_rpm_version_once.c'
if not test.exists(): test = r / 'test_version_once.c'

preamble = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rpm_version_once.h"
typedef uintptr_t vm_offset_t;
#define VM_PROT_READ 1
#define VM_PROT_WRITE 2
#define NSEC_PER_USEC 1000
static uint64_t loader_stub_slot[4],clock_ns;
static _Alignas(8) uint8_t memory[0x7000],original[0x7000];
static uint32_t bell;
static unsigned scenario,maps,queries,stops,barriers,reply;
static unsigned results,final_seen;static uint64_t final_result,final_sidefx;
static uint32_t rd(unsigned off){uint32_t v;memcpy(&v,memory+off,4);return v;}
static void wr(unsigned off,uint32_t v){memcpy(memory+off,&v,4);}
static void loader_log_line(const char *s){assert(!strcmp(s,"rpm ver begin\n"));}
static void loader_log_number(const char *s,uint64_t n){
 if(!strcmp(s,"rpm result ")){final_result=n;++results;}
 if(!strcmp(s,"rpm sidefx "))final_sidefx=n;
 if(!strcmp(s,"rpm peer seen ")){final_seen=(unsigned)n;}
}
static void loader_checkpoint(uint64_t n){assert(n==558);++stops;}
static bool PE_parse_boot_argn(const char *key,void *out,unsigned bytes){
 const char *keys[]={"adsp","adsp_step","modem","modem_step","wifi","wifi_step"};
 assert(queries<6 && !strcmp(key,keys[queries]) && bytes==sizeof(int));
 ++queries;*(int *)out=0;return scenario>=10 && scenario<=15 && queries==scenario-9;
}
static vm_offset_t ml_io_map_with_prot(uint64_t pa,uint64_t span,int prot){
 assert(prot==3 && maps<2);++maps;
 if(maps==1){assert(pa==0x778000 && span==0x7000);return scenario==2?0:(uintptr_t)memory;}
 assert(pa==0x17911008 && span==4);return scenario==3?0:(uintptr_t)&bell;
}
static uint64_t mach_absolute_time(void){
 if(bell && !reply && scenario!=4){
  assert(rd(0x208)==0x00010000 && rd(0x20c)==0 && rd(0x204)==8);
  wr(0x200,8);wr(0x904,8);wr(0x908,0x00010001);wr(0x90c,0);reply=1;
 }
 return clock_ns;
}
static void absolutetime_to_nanoseconds(uint64_t time,uint64_t *out){*out=time;}
static void delay_for_interval(uint32_t n,uint32_t scale){assert(n && n<=1000 && scale==1000);clock_ns+=(uint64_t)n*scale;}
static void model_barrier(void){++barriers;}
'''
main = r'''
int main(int argc,char **argv){
 assert(argc==2);scenario=(unsigned)strtoul(argv[1],NULL,10);
 wr(0x6f00,0x67727430);wr(0x6f04,2);
 wr(0x6f08,0x61703272);wr(0x6f0c,0x200);wr(0x6f10,0x6f8);
 wr(0x6f14,0x72326170);wr(0x6f18,0x900);wr(0x6f1c,0x6f8);
 if(scenario==5)wr(0x200,8);
 memcpy(original,memory,sizeof(memory));loader_stub_slot[2]=scenario==1?557:558;
 meizu_rpm_version_once_probe();
 if(scenario==1){assert(!maps && !queries && !stops && !results && !barriers && !bell);}
 else {
  assert(stops==1 && results==1);
  if(scenario>=10){assert(!maps && !barriers && !bell && !final_sidefx && final_result==(uint32_t)-67);}
  else if(scenario==2 || scenario==3){assert(maps==scenario-1 && !bell && !final_sidefx && !barriers);assert(final_result==(uint32_t)(scenario==2?-68:-69));}
  else if(scenario==5){assert(final_result==(uint32_t)RPM_VONCE_STATE && !bell && !final_sidefx);}
  else {assert(maps==2 && queries==6 && bell==1 && final_sidefx==1);
   if(scenario==4){assert(final_result==(uint32_t)RPM_VONCE_TIMEOUT && !final_seen && clock_ns==2000000000ULL);}
   else {assert(!final_result && final_seen && reply);}
   assert(rd(0x204)==8 && rd(0x208)==0x00010000 && rd(0x20c)==0 && rd(0x900)==0);
  }
  unsigned previous_maps=maps,previous_queries=queries,previous_barriers=barriers;
  uint8_t saved[sizeof(memory)];memcpy(saved,memory,sizeof(saved));
  meizu_rpm_version_once_probe();
  assert(stops==2 && results==2 && final_result==(uint32_t)-66 && !final_sidefx && !final_seen);
  assert(maps==previous_maps && queries==previous_queries && barriers==previous_barriers && !memcmp(memory,saved,sizeof(memory)));
 }
 for(unsigned i=0;i<sizeof(memory);i++){
  unsigned allowed=(i>=0x204 && i<0x210) || (reply && ((i>=0x200 && i<0x204)||(i>=0x904 && i<0x910)));
  if(!allowed)assert(memory[i]==original[i]);
 }
 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='rpm-version558-') as folder:
    folder = Path(folder); b = folder / 'bsd.c'; l = folder / 'loader.c'
    b.write_text(bsd.replace(m.MEIZU_RPM_VERSION_DECL, '', 1).replace(m.MEIZU_RPM_VERSION_CALL, '', 1), encoding='utf-8')
    l.write_text(lr.replace(m.MEIZU_RPM_VERSION_INCLUDE, '', 1).replace(m.MEIZU_RPM_VERSION_BLOCK, '', 1), encoding='utf-8')
    assert m.add_meizu_rpm_version_once(b, l)
    assert b.read_text(encoding='utf-8') == bsd and l.read_text(encoding='utf-8') == lr
    assert not m.add_meizu_rpm_version_once(b, l)
    compiler = json.loads(os.environ.get('MEIZU_DIAGNOSTIC_COMPILER', '["cc"]'))
    sanitizer = os.environ.get('MEIZU_DIAGNOSTIC_SANITIZERS', 'address,undefined')
    flags = ['-std=c11', '-Wall', '-Wextra', '-Werror', '-g', '-fsanitize=' + sanitizer, '-I' + str(installed)]
    modules = [str(installed / n) for n in ('rpm_glink_layout.c', 'rpm_glink_frame.c', 'rpm_version_once.c')]
    exe = folder / ('module.exe' if os.name == 'nt' else 'module')
    subprocess.run(compiler + flags + [str(test)] + modules + ['-o', str(exe)], check=True, timeout=90)
    subprocess.run([str(exe)], check=True, timeout=20)
    block = m.MEIZU_RPM_VERSION_BLOCK
    token = '__asm__ volatile ("dsb sy" ::: "memory");'
    assert block.count(token) == 3
    code = folder / 'wrapper.c'; code.write_text(preamble + block.replace(token, 'model_barrier();') + main, encoding='utf-8')
    subprocess.run(compiler + flags + [str(code)] + modules + ['-o', str(exe)], check=True, timeout=90)
    for scenario in [0, 1, 2, 3, 4, 5, 10, 11, 12, 13, 14, 15]:
        subprocess.run([str(exe), str(scenario)], check=True, timeout=20)
print('PASS 实际558入口：12组场景，单次原子门、六参数拒绝、映射失败、应答/超时、零接收消费；源码逐字还原与模块来源一致。')
