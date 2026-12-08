"""联合真实563入口，核对ACK后只读等待和后续帧摘录。"""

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
spec = importlib.util.spec_from_file_location("post_scan_patch", guard)
module_patch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module_patch)
fixture = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "fixture"
bsd_path = module_patch.find(fixture, "bsd/kern/bsd_init.c")
loader_path = module_patch.find(fixture, "osfmk/arm64/loader_return.c")
bsd = bsd_path.read_text(encoding="utf-8")
loader = loader_path.read_text(encoding="utf-8")
assert loader.count(module_patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK) == 1
assert loader.count('#include "rpm_post_ack_scan.h"\n') == 1
assert bsd.count(module_patch.MEIZU_RPM_VERSION_RX_SCAN_DECL) == 1
assert bsd.count(module_patch.MEIZU_RPM_VERSION_RX_SCAN_CALL) == 1

installed = module_patch.find(fixture, "osfmk/arm64/rpm_post_ack_scan.c").parent
source = project / "kernel/storage/emmc"
if not source.is_dir():
    source = root / "repo/kernel/storage/emmc"
for name in ("rpm_post_ack_scan.c", "rpm_post_ack_scan.h"):
    assert (installed / name).read_bytes() == (source / name).read_bytes()
files = module_patch.find(fixture, "osfmk/conf/files.arm64").read_text(encoding="utf-8")
for path in (
    "osfmk/arm64/rpm_version_rx_scan.c",
    "osfmk/arm64/rpm_open_ack2.c",
    "osfmk/arm64/rpm_post_ack_scan.c",
):
    assert files.count(path + "\t\tstandard\n") == 1

# 全新最小XNU树必须一次安装三层模块及其头文件。
with tempfile.TemporaryDirectory(prefix="fresh-xnu563-") as fresh_folder:
    fresh = Path(fresh_folder)
    (fresh / "osfmk/arm64").mkdir(parents=True)
    (fresh / "osfmk/conf").mkdir(parents=True)
    (fresh / "bsd/kern").mkdir(parents=True)
    files_path = fresh / "osfmk/conf/files.arm64"
    files_path.write_text("osfmk/arm64/rpm_rx_scan.c\t\tstandard\n", encoding="utf-8")
    bsd_fresh = fresh / "bsd/kern/bsd_init.c"
    bsd_fresh.write_text(
        module_patch.MEIZU_RPM_RX_SCAN_DECL + module_patch.MEIZU_RPM_RX_SCAN_CALL,
        encoding="utf-8",
    )
    loader_fresh = fresh / "osfmk/arm64/loader_return.c"
    loader_fresh.write_text(module_patch.MEIZU_RPM_RX_SCAN_INCLUDE, encoding="utf-8")
    assert module_patch.install_meizu_rpm_version_rx_scan(fresh, source_root=source)
    assert module_patch.add_meizu_rpm_version_rx_scan(bsd_fresh, loader_fresh)
    files_fresh = files_path.read_text(encoding="utf-8")
    assert "osfmk/arm64/rpm_post_ack_scan.c\t\tstandard\n" in files_fresh
    loader_fresh_text = loader_fresh.read_text(encoding="utf-8")
    for header in (
        "rpm_version_rx_scan.h",
        "rpm_open_ack2.h",
        "rpm_post_ack_scan.h",
    ):
        assert f'#include "{header}"\n' in loader_fresh_text

compiler = json.loads(os.environ.get("MEIZU_DIAGNOSTIC_COMPILER", '["cc"]'))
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
        "rpm_open_ack2.c",
        "rpm_post_ack_scan.c",
    )
]
tests = [
    project / "tests/diagnostics/test_rpm_post_ack_scan.c",
    root / "repo/tests/diagnostics/test_rpm_post_ack_scan.c",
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
#include "rpm_post_ack_scan.h"
typedef uintptr_t vm_offset_t;
#define VM_PROT_READ 1
#define VM_PROT_WRITE 2
#define NSEC_PER_USEC 1000
static uint64_t loader_stub_slot[4];
static _Alignas(8) uint8_t memory[0x7000];
static uint32_t bell,scenario,maps,queries,notifies,delays;
static uint64_t clock_value;
static unsigned lines,numbers;
static uint32_t result_value,ack_result,post_result,observed,used,frames;
static int model_barrier(void);
static void model_delay(uint32_t us);
static void wr32(uint32_t off,uint32_t v){assert(off+4<=sizeof(memory));memcpy(memory+off,&v,4);}
static uint32_t rd32(uint32_t off){uint32_t v;assert(off+4<=sizeof(memory));memcpy(&v,memory+off,4);return v;}
static void put_open(uint32_t off,uint16_t channel,const char *name,uint32_t bytes){
 wr32(0x908+off,(uint32_t)channel<<16|2);wr32(0x90c+off,bytes);
 memcpy(memory+0x908+off+8,name,bytes);
}
static void loader_log_line(const char *s){
 if(!strcmp(s,"rpm post begin\n")){++lines;return;}
 if(s[0]=='r'&&s[1]=='x'&&s[2]>='0'&&s[2]<='5'&&s[3]==' '){++lines;return;}
 assert(0);
}
static void loader_log_number(const char *s,uint64_t n){
 if(!strcmp(s,"rpm combo result "))result_value=(uint32_t)n;
 if(!strcmp(s,"rpm ack result "))ack_result=(uint32_t)n;
 if(!strcmp(s,"rpm post result "))post_result=(uint32_t)n;
 if(!strcmp(s,"rpm post observed "))observed=(uint32_t)n;
 if(!strcmp(s,"rpm post used "))used=(uint32_t)n;
 if(!strcmp(s,"rpm post frames "))frames=(uint32_t)n;
 ++numbers;
}
static void loader_checkpoint(uint64_t n){assert(n==563);}
static bool PE_parse_boot_argn(const char *key,void *out,unsigned bytes){
 const char *keys[]={"adsp","adsp_step","modem","modem_step","wifi","wifi_step"};
 assert(queries<6&&!strcmp(key,keys[queries])&&bytes==4);++queries;*(int*)out=0;
 return scenario==4&&queries==1;
}
static vm_offset_t ml_io_map_with_prot(uint64_t pa,uint64_t bytes,int protect){
 assert(protect==(VM_PROT_READ|VM_PROT_WRITE));++maps;
 if(maps==1){assert(pa==0x778000&&bytes==0x7000);return scenario==2?0:(uintptr_t)memory;}
 assert(maps==2&&pa==0x17911008&&bytes==4);return scenario==3?0:(uintptr_t)&bell;
}
static uint64_t mach_absolute_time(void){return clock_value*1000;}
static void absolutetime_to_nanoseconds(uint64_t ns,uint64_t *out){*out=ns;}
static void meizu_remote_notify(void){
 ++notifies;
 if(scenario==5)return;
 if(notifies==1){
  wr32(0x200,8);wr32(0x904,64);
  wr32(0x908,0x00010000);wr32(0x90c,0);
  wr32(0x910,0x00010001);wr32(0x914,0);
  put_open(16,2,"rpm_requests",13);put_open(40,3,"glink_ssr",10);
 }else wr32(0x200,24);
}
'''

main = r'''
static int model_barrier(void){return 0;}
static void model_delay(uint32_t us){
 assert(us>0&&us<=1000);++delays;clock_value+=us;
 if(scenario==0&&notifies==2&&delays==1){
  wr32(0x904,72);wr32(0x948,13);wr32(0x94c,0);wr32(0x950,0);
 }
}
static void reset(uint32_t cp){
 memset(memory,0,sizeof(memory));bell=0;maps=queries=notifies=delays=0;
 clock_value=100;lines=numbers=0;result_value=ack_result=post_result=observed=used=frames=0;
 loader_stub_slot[2]=cp;
 wr32(0x6f00,0x67727430);wr32(0x6f04,2);
 wr32(0x6f08,0x61703272);wr32(0x6f0c,0x200);wr32(0x6f10,0x6f8);
 wr32(0x6f14,0x72326170);wr32(0x6f18,0x900);wr32(0x6f1c,0x6f8);
}
int main(int argc,char **argv){
 assert(argc==2);scenario=(uint32_t)strtoul(argv[1],NULL,10);reset(scenario==6?562:563);
 meizu_rpm_post_ack_scan_probe();
 if(scenario==0){
  assert(result_value==0&&ack_result==0&&post_result==0);
  assert(observed==1&&used==8&&frames==1&&lines==2);
  assert(rd32(0x204)==24&&rd32(0x900)==64&&rd32(0x904)==72);
 }else if(scenario==1){
  assert(result_value==0&&ack_result==0&&post_result==0);
  assert(observed==0&&used==0&&frames==0&&lines==1);
  assert(rd32(0x204)==24&&rd32(0x900)==64&&rd32(0x904)==64);
 }else if(scenario==2){
  assert(maps==1&&result_value==(uint32_t)-84);
 }else if(scenario==3){
  assert(maps==2&&result_value==(uint32_t)-85);
 }else if(scenario==4){
  assert(!maps&&queries==1&&result_value==(uint32_t)-83);
 }else if(scenario==5){
  assert(result_value==(uint32_t)RPM_VONCE_TIMEOUT);
 }else if(scenario==6){
  assert(!result_value&&!maps&&!queries&&!numbers&&!lines);
 }else assert(0);
 return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="rpm-post-scan563-") as folder:
    folder = Path(folder)
    executable = folder / ("module.exe" if os.name == "nt" else "module")
    subprocess.run(
        compiler + flags + [str(test)] + modules + ["-o", str(executable)],
        check=True,
        timeout=120,
    )
    subprocess.run([str(executable)], check=True, timeout=20)

    wrapper_source = folder / "wrapper.c"
    block = module_patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
    asm_barrier = '__asm__ volatile ("dsb sy" ::: "memory");'
    block = block.replace(asm_barrier, "model_barrier();")
    block = block.replace(
        "*(volatile uint32_t *)io->doorbell = 1;", "meizu_remote_notify();"
    ).replace(
        "meizu_rpm_combo_notify(void *context)\n{\n"
        "    struct meizu_rpm_combo_io *io = context;\n",
        "meizu_rpm_combo_notify(void *context)\n{\n"
        "    struct meizu_rpm_combo_io *io = context;\n    (void)io;\n",
    )
    block = block.replace(
        "delay_for_interval(microseconds, NSEC_PER_USEC);",
        "model_delay(microseconds);",
    )
    wrapper_source.write_text(preamble + block + main, encoding="utf-8")
    subprocess.run(
        compiler + flags + [str(wrapper_source)] + modules + ["-o", str(executable)],
        check=True,
        timeout=120,
    )
    for scenario_number in range(7):
        subprocess.run([str(executable), str(scenario_number)], check=True, timeout=20)

print(
    "PASS 实际563入口：双ACK后300ms只读等待、READ_NOTIF摘录、空队列超时；"
    "模块3组、7个真实入口路径和全新XNU三层模块安装通过。"
)
