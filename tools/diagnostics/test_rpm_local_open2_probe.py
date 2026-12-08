"""联合真实564入口，核对本地OPEN批次、交付与匹配ACK消费。"""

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
spec = importlib.util.spec_from_file_location("local_open_patch", guard)
patch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(patch)
fixture = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "fixture"
bsd = patch.find(fixture, "bsd/kern/bsd_init.c").read_text(encoding="utf-8")
loader = patch.find(fixture, "osfmk/arm64/loader_return.c").read_text(encoding="utf-8")
assert loader.count(patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK) == 1
assert loader.count('#include "rpm_local_open2.h"\n') == 1
assert bsd.count(patch.MEIZU_RPM_VERSION_RX_SCAN_DECL) == 1
assert bsd.count(patch.MEIZU_RPM_VERSION_RX_SCAN_CALL) == 1
installed = patch.find(fixture, "osfmk/arm64/rpm_local_open2.c").parent
source = project / "kernel/storage/emmc"
if not source.is_dir():
    source = root / "repo/kernel/storage/emmc"
for name in ("rpm_local_open2.c", "rpm_local_open2.h"):
    assert (installed / name).read_bytes() == (source / name).read_bytes()
files = patch.find(fixture, "osfmk/conf/files.arm64").read_text(encoding="utf-8")
assert files.count("osfmk/arm64/rpm_local_open2.c\t\tstandard\n") == 1

compiler = json.loads(os.environ.get("MEIZU_DIAGNOSTIC_COMPILER", '["cc"]'))
flags = [
    "-std=c11", "-Wall", "-Wextra", "-Werror", "-g",
    "-fsanitize=address,undefined", "-I" + str(installed),
]
modules = [
    str(installed / name)
    for name in (
        "rpm_glink_layout.c", "rpm_glink_frame.c", "rpm_version_once.c",
        "rpm_rx_scan.c", "rpm_version_rx_scan.c", "rpm_open_ack2.c",
        "rpm_local_open2.c",
    )
]
tests = [
    project / "tests/diagnostics/test_rpm_local_open2.c",
    root / "repo/tests/diagnostics/test_rpm_local_open2.c",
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
#include "rpm_local_open2.h"
typedef uintptr_t vm_offset_t;
#define VM_PROT_READ 1
#define VM_PROT_WRITE 2
#define NSEC_PER_USEC 1000
static uint64_t loader_stub_slot[4];
static _Alignas(8) uint8_t memory[0x7000];
static uint32_t bell,scenario,maps,queries,notifies,delays;
static uint64_t clock_value;
static unsigned lines,numbers;
static uint32_t result_value,ready,acks,tx_after,rx_after;
static int model_barrier(void);
static void model_delay(uint32_t us);
static void wr32(uint32_t off,uint32_t v){assert(off+4<=sizeof(memory));memcpy(memory+off,&v,4);}
static void put_open(uint32_t off,uint16_t channel,const char *name,uint32_t bytes){
 wr32(0x908+off,(uint32_t)channel<<16|2);wr32(0x90c+off,bytes);
 memcpy(memory+0x908+off+8,name,bytes);
}
static void loader_log_line(const char *s){if(!strcmp(s,"rpm local begin\n"))++lines;else assert(0);}
static void loader_log_number(const char *s,uint64_t n){
 if(!strcmp(s,"rpm combo result "))result_value=(uint32_t)n;
 if(!strcmp(s,"rpm local ready "))ready=(uint32_t)n;
 if(!strcmp(s,"rpm local acks "))acks=(uint32_t)n;
 if(!strcmp(s,"rpm local tx after "))tx_after=(uint32_t)n;
 if(!strcmp(s,"rpm local rx after "))rx_after=(uint32_t)n;
 ++numbers;
}
static void loader_checkpoint(uint64_t n){assert(n==564);}
static bool PE_parse_boot_argn(const char *key,void *out,unsigned bytes){
 const char *keys[]={"adsp","adsp_step","modem","modem_step","wifi","wifi_step"};
 assert(queries<6&&!strcmp(key,keys[queries])&&bytes==4);++queries;*(int*)out=0;
 return scenario==5&&queries==1;
}
static vm_offset_t ml_io_map_with_prot(uint64_t pa,uint64_t bytes,int protect){
 assert(protect==(VM_PROT_READ|VM_PROT_WRITE));++maps;
 if(maps==1){assert(pa==0x778000&&bytes==0x7000);return scenario==3?0:(uintptr_t)memory;}
 assert(maps==2&&pa==0x17911008&&bytes==4);return scenario==4?0:(uintptr_t)&bell;
}
static uint64_t mach_absolute_time(void){return clock_value*1000;}
static void absolutetime_to_nanoseconds(uint64_t ns,uint64_t *out){*out=ns;}
static void remote_notify(void){
 ++notifies;
 if(scenario==6)return;
 if(notifies==1){
  wr32(0x200,8);wr32(0x904,64);
  wr32(0x908,0x00010000);wr32(0x90c,0);
  wr32(0x910,0x00010001);wr32(0x914,0);
  put_open(16,2,"rpm_requests",13);put_open(40,3,"glink_ssr",10);
 }else if(notifies==2)wr32(0x200,24);
 else{
  wr32(0x200,72);
  if(scenario==0){wr32(0x904,80);wr32(0x948,0x000b0004);wr32(0x94c,0);wr32(0x950,0x000c0004);wr32(0x954,0);}
  if(scenario==1){wr32(0x904,72);wr32(0x948,0x000b0004);wr32(0x94c,0);}
 }
}
'''

main = r'''
static int model_barrier(void){return 0;}
static void model_delay(uint32_t us){
 assert(us>0&&us<=1000);++delays;clock_value+=us;
 if(scenario==1&&notifies==3&&rd32_placeholder(0x900)==72){
  wr32(0x904,80);wr32(0x950,0x000c0004);wr32(0x954,0);
 }
}
static uint32_t rd32_placeholder(uint32_t off){uint32_t v;memcpy(&v,memory+off,4);return v;}
static void reset(uint32_t cp){
 memset(memory,0,sizeof(memory));bell=0;maps=queries=notifies=delays=0;clock_value=100;
 lines=numbers=0;result_value=ready=acks=tx_after=rx_after=0;loader_stub_slot[2]=cp;
 wr32(0x6f00,0x67727430);wr32(0x6f04,2);wr32(0x6f08,0x61703272);
 wr32(0x6f0c,0x200);wr32(0x6f10,0x6f8);wr32(0x6f14,0x72326170);
 wr32(0x6f18,0x900);wr32(0x6f1c,0x6f8);
}
int main(int argc,char **argv){
 assert(argc==2);scenario=(uint32_t)strtoul(argv[1],NULL,10);reset(scenario==7?563:564);
 meizu_rpm_local_open2_probe();
 if(scenario==0||scenario==1){
  assert(result_value==0&&ready==1&&acks==2&&tx_after==72&&rx_after==80);
  assert(rd32_placeholder(0x220)==0x000b0002&&rd32_placeholder(0x238)==0x000c0002);
  if(scenario==0){
   meizu_rpm_local_open2_probe();
   assert(result_value==(uint32_t)-119);
  }
 }else if(scenario==2){
  assert(result_value==(uint32_t)RPM_LOCAL_OPEN2_ACK_TIMEOUT);
  assert(ready==0&&rd32_placeholder(0x204)==72&&rd32_placeholder(0x900)==64);
 }else if(scenario==3){
  assert(maps==1&&result_value==(uint32_t)-84);
 }else if(scenario==4){
  assert(maps==2&&result_value==(uint32_t)-85);
 }else if(scenario==5){
  assert(!maps&&queries==1&&result_value==(uint32_t)-83);
 }else if(scenario==6){
  assert(result_value==(uint32_t)RPM_VONCE_TIMEOUT&&!ready);
 }else if(scenario==7){
  assert(!result_value&&!maps&&!queries&&!numbers&&!lines);
 }else assert(0);
 return 0;
}
'''
# 避免在model_delay声明前调用。
main = main.replace(
    "static int model_barrier(void){return 0;}\nstatic void model_delay(uint32_t us){",
    "static uint32_t rd32_placeholder(uint32_t off){uint32_t v;memcpy(&v,memory+off,4);return v;}\n"
    "static int model_barrier(void){return 0;}\nstatic void model_delay(uint32_t us){",
).replace(
    "static uint32_t rd32_placeholder(uint32_t off){uint32_t v;memcpy(&v,memory+off,4);return v;}\nstatic void reset",
    "static void reset",
)

with tempfile.TemporaryDirectory(prefix="rpm-local-open564-") as folder:
    folder = Path(folder)
    executable = folder / ("module.exe" if os.name == "nt" else "module")
    subprocess.run(
        compiler + flags + [str(test)] + modules + ["-o", str(executable)],
        check=True, timeout=120,
    )
    subprocess.run([str(executable)], check=True, timeout=20)
    block = patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
    asm_barrier = '__asm__ volatile ("dsb sy" ::: "memory");'
    block = block.replace(asm_barrier, "model_barrier();")
    block = block.replace(
        "*(volatile uint32_t *)io->doorbell = 1;", "remote_notify();"
    ).replace(
        "meizu_rpm_combo_notify(void *context)\n{\n"
        "    struct meizu_rpm_combo_io *io = context;\n",
        "meizu_rpm_combo_notify(void *context)\n{\n"
        "    struct meizu_rpm_combo_io *io = context;\n    (void)io;\n",
    ).replace(
        "delay_for_interval(microseconds, NSEC_PER_USEC);",
        "model_delay(microseconds);",
    )
    wrapper = folder / "wrapper.c"
    wrapper.write_text(preamble + block + main, encoding="utf-8")
    subprocess.run(
        compiler + flags + [str(wrapper)] + modules + ["-o", str(executable)],
        check=True, timeout=120,
    )
    for number in range(8):
        subprocess.run([str(executable), str(number)], check=True, timeout=20)

print("PASS 实际564入口：本地CID 11/12 OPEN批次、TX交付、合并/拆分ACK消费；模块8组与7条入口路径通过。")
