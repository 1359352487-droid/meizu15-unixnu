"""联合真实组合模块与实际560入口，核对发送门、预存RX和拍屏摘要。"""
from pathlib import Path
import importlib.util
import json
import os
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parent
project = root.parents[1]
guard = project / "scripts/ci/apply_nonapple_guards.py"
if not guard.exists():
    guard = root / "apply_nonapple_guards.py"
spec = importlib.util.spec_from_file_location("combo_patch", guard)
module_patch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module_patch)
fixture = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "fixture"
bsd_path = module_patch.find(fixture, "bsd/kern/bsd_init.c")
loader_path = module_patch.find(fixture, "osfmk/arm64/loader_return.c")
bsd = bsd_path.read_text(encoding="utf-8")
loader = loader_path.read_text(encoding="utf-8")
assert loader.count(module_patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK) == 1
assert loader.count(module_patch.MEIZU_RPM_VERSION_RX_SCAN_INCLUDE) == 1
assert bsd.count(module_patch.MEIZU_RPM_VERSION_RX_SCAN_CALL) == 1
assert bsd.count(module_patch.MEIZU_RPM_VERSION_RX_SCAN_DECL) == 1
ordered = (
    "\tkminit();\n\tloader_checkpoint(175);\n"
    + module_patch.MEIZU_RPM_TOC_CALL
    + module_patch.MEIZU_RPM_INDEX_CALL
    + module_patch.MEIZU_RPM_VERSION_CALL
    + module_patch.MEIZU_RPM_RX_SCAN_CALL
    + module_patch.MEIZU_RPM_VERSION_RX_SCAN_CALL
)
assert ordered in bsd

installed = module_patch.find(fixture, "osfmk/arm64/rpm_version_rx_scan.c").parent
source = project / "kernel/storage/emmc"
if not source.is_dir():
    source = root / "repo/kernel/storage/emmc"
for name in ("rpm_version_rx_scan.c", "rpm_version_rx_scan.h"):
    assert (installed / name).read_bytes() == (source / name).read_bytes()
files = module_patch.find(fixture, "osfmk/conf/files.arm64").read_text(encoding="utf-8")
assert files.count("osfmk/arm64/rpm_version_rx_scan.c\t\tstandard\n") == 1

compiler = json.loads(
    os.environ.get(
        "MEIZU_DIAGNOSTIC_COMPILER",
        json.dumps(
            [
                r"D:\codex-wenjian\2026-12-05"
                r"\mz15-codex-threads-01a22d28-facf-7061-3"
                r"\work\portable-toolchain\ziglang\zig.exe",
                "cc",
            ]
        ),
    )
)
flags = [
    "-std=c11",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-g",
    "-fsanitize=address,undefined",
    "-I" + str(installed),
]
modules = [
    str(installed / name)
    for name in (
        "rpm_glink_layout.c",
        "rpm_glink_frame.c",
        "rpm_version_once.c",
        "rpm_rx_scan.c",
        "rpm_version_rx_scan.c",
    )
]
tests = [
    project / "tests/diagnostics/test_rpm_version_rx_scan.c",
    root / "repo/tests/diagnostics/test_rpm_version_rx_scan.c",
    root / "test_rpm_version_rx_scan.c",
]
test = next((path for path in tests if path.exists()), None)
assert test

preamble = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rpm_version_rx_scan.h"
typedef uintptr_t vm_offset_t;
#define VM_PROT_READ 1
#define VM_PROT_WRITE 2
#define NSEC_PER_USEC 1000
static uint64_t loader_stub_slot[4];
static _Alignas(8) uint8_t memory[0x7000];
static uint32_t bell, scenario, maps, queries, reads, barriers, delay_count;
static uint64_t clock_value;
static unsigned lines, numbers;
static uint32_t probe_result, probe_stage, probe_version_result, probe_scan_result;
static uint32_t probe_used, probe_captured, probe_frames, probe_bad_offset;
static char frame_line[64];
static void model_barrier(void){++barriers;}
static void wr32(uint32_t off,uint32_t v){assert(off+4<=sizeof(memory));memcpy(memory+off,&v,4);}
static uint32_t rd32(uint32_t off){uint32_t v;assert(off+4<=sizeof(memory));memcpy(&v,memory+off,4);return v;}
static void loader_log_line(const char *s){
 if(!strcmp(s,"rpm combo begin\n")){++lines;return;}
 if(s[0]=='r'&&s[1]=='x'&&s[2]>='0'&&s[2]<='5'&&s[3]==' '){
  ++lines;if(s[2]=='0')strcpy(frame_line,s);return;
 }
 assert(0);
}
static void loader_log_number(const char *s,uint64_t n){
 if(!strcmp(s,"rpm combo result "))probe_result=(uint32_t)n;
 if(!strcmp(s,"rpm combo stage "))probe_stage=(uint32_t)n;
 if(!strcmp(s,"rpm ver result "))probe_version_result=(uint32_t)n;
 if(!strcmp(s,"rpm scan result "))probe_scan_result=(uint32_t)n;
 if(!strcmp(s,"rpm scan used "))probe_used=(uint32_t)n;
 if(!strcmp(s,"rpm scan captured "))probe_captured=(uint32_t)n;
 if(!strcmp(s,"rpm scan frames "))probe_frames=(uint32_t)n;
 if(!strcmp(s,"rpm scan bad off "))probe_bad_offset=(uint32_t)n;
 ++numbers;
}
static void loader_checkpoint(uint64_t n){assert(n==560);}
static bool PE_parse_boot_argn(const char *key,void *out,unsigned bytes){
 const char *keys[]={"adsp","adsp_step","modem","modem_step","wifi","wifi_step"};
 assert(queries<6 && !strcmp(key,keys[queries]) && bytes==4);++queries;*(int*)out=0;
 return scenario==5 && queries==1;
}
static vm_offset_t ml_io_map_with_prot(uint64_t pa,uint64_t bytes,int protect){
 assert(protect==(VM_PROT_READ|VM_PROT_WRITE));++maps;
 if(maps==1){assert(pa==0x778000&&bytes==0x7000);return scenario==2?0:(uintptr_t)memory;}
 assert(maps==2&&pa==0x17911008&&bytes==4);return scenario==3?0:(uintptr_t)&bell;
}
static uint64_t mach_absolute_time(void){return clock_value*1000;}
static void absolutetime_to_nanoseconds(uint64_t ns,uint64_t *out){*out=ns;}
static void delay_for_interval(uint32_t us,uint32_t scale){
 assert(scale==NSEC_PER_USEC&&us>0&&us<=1000&&delay_count<2001);
 ++delay_count;clock_value+=us;
}
'''

main = r'''
static void reset(uint32_t cp){
 memset(memory,0,sizeof(memory));bell=0;maps=queries=reads=barriers=delay_count=0;
 clock_value=100;lines=numbers=0;probe_result=probe_stage=probe_version_result=probe_scan_result=0;
 probe_used=probe_captured=probe_frames=probe_bad_offset=0;frame_line[0]=0;
 loader_stub_slot[2]=cp;
 wr32(0x6f00,0x67727430);wr32(0x6f04,2);
 wr32(0x6f08,0x61703272);wr32(0x6f0c,0x200);wr32(0x6f10,0x6f8);
 wr32(0x6f14,0x72326170);wr32(0x6f18,0x900);wr32(0x6f1c,0x6f8);
}
static void fill_versions(uint32_t count){for(uint32_t i=0;i<count;i++){wr32(0x908+i*8,0x00010000);wr32(0x90c+i*8,0);}}
int main(int argc,char **argv){
 assert(argc==2);scenario=(uint32_t)strtoul(argv[1],NULL,10);
 reset(scenario==4?559:560);
 if(scenario==0||scenario==1){
  /* 远端不回包，VERSION阶段以模拟时钟超时；随后仍只读扫描空队列。 */
  meizu_rpm_version_rx_scan_probe();
  assert(maps==2&&queries==6&&lines==1);
  assert(probe_result==(uint32_t)RPM_VONCE_TIMEOUT);
  assert(probe_version_result==(uint32_t)RPM_VONCE_TIMEOUT);
  assert(probe_scan_result==0&&probe_used==0&&probe_frames==0);
  assert(rd32(0x204)==8&&rd32(0x900)==0);
 }else if(scenario==2){
  meizu_rpm_version_rx_scan_probe();
  assert(maps==1&&queries==6&&probe_result==(uint32_t)-84&&lines==1);
 }else if(scenario==3){
  meizu_rpm_version_rx_scan_probe();
  assert(maps==2&&queries==6&&probe_result==(uint32_t)-85&&lines==1);
 }else if(scenario==4){
  meizu_rpm_version_rx_scan_probe();
  assert(!maps&&!queries&&!lines&&!numbers);
 }else if(scenario==5){
  meizu_rpm_version_rx_scan_probe();
  assert(!maps&&queries==1&&probe_result==(uint32_t)-83&&lines==1);
 }else if(scenario==6){
  fill_versions(80);wr32(0x904,640);
  meizu_rpm_version_rx_scan_probe();
  assert(maps==2&&queries==6&&lines==7);
  assert(probe_result==(uint32_t)RPM_VONCE_STATE);
  assert(probe_version_result==(uint32_t)RPM_VONCE_STATE);
  assert(probe_scan_result==0&&probe_used==640&&probe_captured==640&&probe_frames==80);
  assert(rd32(0x900)==0&&strcmp(frame_line,"rx0 0000 0001 00000000 00000008\n")==0);
 }else if(scenario==7){
  fill_versions(1);wr32(0x910,5);wr32(0x914,0);wr32(0x904,16);
  meizu_rpm_version_rx_scan_probe();
  assert(maps==2&&queries==6&&lines==2);
  assert(probe_result==(uint32_t)RPM_RX_SCAN_PROTOCOL);
  assert(probe_scan_result==(uint32_t)RPM_RX_SCAN_PROTOCOL&&probe_bad_offset==8);
 }else assert(0);
 if(scenario==0){
  unsigned old_maps=maps,old_queries=queries,old_lines=lines,old_numbers=numbers,old_reads=reads;
  meizu_rpm_version_rx_scan_probe();
  assert(maps==old_maps&&queries==old_queries&&reads==old_reads);
  assert(lines==old_lines+1&&numbers>old_numbers&&probe_result==(uint32_t)-82);
 }
 return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="rpm-combo560-") as folder:
    folder = Path(folder)
    rewritten_bsd = folder / "bsd.c"
    rewritten_loader = folder / "loader.c"
    rewritten_bsd.write_text(
        bsd.replace(module_patch.MEIZU_RPM_VERSION_RX_SCAN_DECL, "", 1).replace(
            module_patch.MEIZU_RPM_VERSION_RX_SCAN_CALL, "", 1
        ),
        encoding="utf-8",
    )
    rewritten_loader.write_text(
        loader.replace(module_patch.MEIZU_RPM_VERSION_RX_SCAN_INCLUDE, "", 1).replace(
            module_patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK, "", 1
        ),
        encoding="utf-8",
    )
    assert module_patch.add_meizu_rpm_version_rx_scan(
        rewritten_bsd, rewritten_loader
    )
    assert rewritten_bsd.read_text(encoding="utf-8") == bsd
    assert rewritten_loader.read_text(encoding="utf-8") == loader
    assert not module_patch.add_meizu_rpm_version_rx_scan(
        rewritten_bsd, rewritten_loader
    )

    executable = folder / ("module.exe" if os.name == "nt" else "module")
    subprocess.run(
        compiler + flags + [str(test)] + modules + ["-o", str(executable)],
        check=True,
        timeout=120,
    )
    subprocess.run([str(executable)], check=True, timeout=20)

    wrapper_source = folder / "wrapper.c"
    wrapper_block = module_patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
    asm_barrier = '__asm__ volatile ("dsb sy" ::: "memory");'
    assert wrapper_block.count(asm_barrier) == 3
    wrapper_source.write_text(
        preamble + wrapper_block.replace(asm_barrier, "model_barrier();") + main,
        encoding="utf-8",
    )
    subprocess.run(
        compiler + flags + [str(wrapper_source)] + modules + ["-o", str(executable)],
        check=True,
        timeout=120,
    )
    for scenario_number in range(8):
        subprocess.run(
            [str(executable), str(scenario_number)], check=True, timeout=20
        )

print(
    "PASS 实际560入口：超时空队列、预存640字节、畸形、竞争参数、"
    "映射失败、门控与重入；模块9组及源码逐字绑定通过。"
)
