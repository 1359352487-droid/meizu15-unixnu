"""联合真实RX模块与实际559入口，核对只读快照、入口门控和拍屏摘要。"""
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
spec = importlib.util.spec_from_file_location('rx_patch', guard)
m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
root = Path(sys.argv[1]) if len(sys.argv) > 1 else r / 'fixture'
bp = m.find(root, 'bsd/kern/bsd_init.c'); lp = m.find(root, 'osfmk/arm64/loader_return.c')
bsd = bp.read_text(encoding='utf-8'); lr = lp.read_text(encoding='utf-8')
assert lr.count(m.MEIZU_RPM_RX_SCAN_BLOCK) == lr.count(m.MEIZU_RPM_RX_SCAN_INCLUDE) == 1
assert bsd.count(m.MEIZU_RPM_RX_SCAN_CALL) == bsd.count(m.MEIZU_RPM_RX_SCAN_DECL) == 1
assert ('\tkminit();\n\tloader_checkpoint(175);\n' + m.MEIZU_RPM_TOC_CALL +
        m.MEIZU_RPM_INDEX_CALL + m.MEIZU_RPM_VERSION_CALL + m.MEIZU_RPM_RX_SCAN_CALL) in bsd
installed = m.find(root, 'osfmk/arm64/rpm_rx_scan.c').parent
source = project / 'kernel/storage/emmc'
if not source.is_dir(): source = r / 'repo/kernel/storage/emmc'
for name in ('rpm_rx_scan.c', 'rpm_rx_scan.h'):
    assert (installed / name).read_bytes() == (source / name).read_bytes()
files = m.find(root, 'osfmk/conf/files.arm64').read_text(encoding='utf-8')
assert files.count('osfmk/arm64/rpm_rx_scan.c\t\tstandard\n') == 1

preamble = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rpm_rx_scan.h"
typedef uintptr_t vm_offset_t;
#define VM_PROT_READ 1
static uint64_t loader_stub_slot[4];
static _Alignas(8) uint8_t memory[0x7000];
static unsigned scenario, maps, queries, reads, barriers, numbers, lines;
static uint32_t probe_result, probe_stage;
static char frame_line[64];
static void wr32(uint32_t off,uint32_t v){memcpy(memory+off,&v,4);}
static void model_barrier(void){++barriers;}
static void loader_log_line(const char *s){
 if(!strcmp(s,"rpm rx begin\n")){++lines;return;}
 if(!strncmp(s,"rx0 ",4)){++lines;strcpy(frame_line,s);return;}
 assert(0);
}
static void loader_log_number(const char *s,uint64_t n){
 if(!strcmp(s,"rpm result "))probe_result=(uint32_t)n;
 if(!strcmp(s,"rpm stage "))probe_stage=(uint32_t)n;
 ++numbers;
}
static void loader_checkpoint(uint64_t n){assert(n==559);}
static bool PE_parse_boot_argn(const char *key,void *out,unsigned bytes){
 const char *keys[]={"adsp","adsp_step","modem","modem_step","wifi","wifi_step"};
 assert(queries<6 && !strcmp(key,keys[queries]) && bytes==4);++queries;*(int*)out=0;
 return scenario==1 && queries==6;
}
static vm_offset_t ml_io_map_with_prot(uint64_t pa,uint64_t bytes,int protect){
 assert(pa==0x778000 && bytes==0x7000 && protect==1);++maps;
 return scenario==2?0:(uintptr_t)memory;
}
'''
main = r'''
int main(int argc,char **argv){
 assert(argc==2);scenario=(unsigned)strtoul(argv[1],NULL,10);
 wr32(0x6f00,0x67727430);wr32(0x6f04,2);
 wr32(0x6f08,0x61703272);wr32(0x6f0c,0x200);wr32(0x6f10,0x6f8);
 wr32(0x6f14,0x72326170);wr32(0x6f18,0x900);wr32(0x6f1c,0x6f8);
 wr32(0x904,8);wr32(0x908,0x00010000);wr32(0x90c,0);
 loader_stub_slot[2]=559;meizu_rpm_rx_scan_probe();
 if(scenario==1){
  assert(maps==0 && queries==6 && probe_result==(uint32_t)-77 && lines==1);
 }else if(scenario==2){
  assert(maps==1 && probe_result==(uint32_t)-78 && lines==1);
 }else{
  assert(maps==1 && queries==6 && probe_result==0 && probe_stage==6);
  assert(lines==2 && !strcmp(frame_line,"rx0 0000 0001 00000000 00000008\n"));
  unsigned old_maps=maps,old_queries=queries,old_reads=reads,old_lines=lines;
  meizu_rpm_rx_scan_probe();
  assert(maps==old_maps && queries==old_queries && reads==old_reads);
  assert(lines==old_lines+1 && probe_result==(uint32_t)-76);
 }
 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='rpm-rx559-') as folder:
    folder = Path(folder); b = folder / 'bsd.c'; l = folder / 'loader.c'
    b.write_text(bsd.replace(m.MEIZU_RPM_RX_SCAN_DECL, '', 1).replace(m.MEIZU_RPM_RX_SCAN_CALL, '', 1), encoding='utf-8')
    l.write_text(lr.replace(m.MEIZU_RPM_RX_SCAN_INCLUDE, '', 1).replace(m.MEIZU_RPM_RX_SCAN_BLOCK, '', 1), encoding='utf-8')
    assert m.add_meizu_rpm_rx_scan(b, l)
    assert b.read_text(encoding='utf-8') == bsd and l.read_text(encoding='utf-8') == lr
    assert not m.add_meizu_rpm_rx_scan(b, l)
    compiler = json.loads(os.environ.get('MEIZU_DIAGNOSTIC_COMPILER', '["cc"]'))
    sanitizer = os.environ.get('MEIZU_DIAGNOSTIC_SANITIZERS', 'address,undefined')
    flags = ['-std=c11', '-Wall', '-Wextra', '-Werror', '-g', '-fsanitize=' + sanitizer, '-I' + str(installed)]
    modules = [str(installed / n) for n in ('rpm_glink_layout.c', 'rpm_rx_scan.c')]
    tests = [project / 'tests/diagnostics/test_rpm_rx_scan.c',
             r / 'repo/tests/diagnostics/test_rpm_rx_scan.c',
             r / 'tests/test_rpm_rx_scan.c']
    test = next((path for path in tests if path.exists()), None); assert test
    exe = folder / ('module.exe' if os.name == 'nt' else 'module')
    subprocess.run(compiler + flags + [str(test)] + modules + ['-o', str(exe)], check=True, timeout=90)
    subprocess.run([str(exe)], check=True, timeout=20)
    block = m.MEIZU_RPM_RX_SCAN_BLOCK
    token = '__asm__ volatile ("dsb sy" ::: "memory");'
    assert block.count(token) == 1
    code = folder / 'wrapper.c'
    code.write_text(preamble + block.replace(token, 'model_barrier();') + main, encoding='utf-8')
    subprocess.run(compiler + flags + [str(code)] + modules + ['-o', str(exe)], check=True, timeout=90)
    for scenario in (0, 1, 2):
        subprocess.run([str(exe), str(scenario)], check=True, timeout=20)
print('PASS 实际559入口：正常、竞争参数拒绝、映射失败、单次门与重入；RX模块11组，源码逐字还原且旧顺序保留。')
