"""联合真实562入口，核对双OPEN_ACK、交付、RX消费和失败门。"""

from pathlib import Path
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import tempfile


root = Path(__file__).resolve().parent
project = root.parents[1]
guard = project / "scripts/ci/apply_nonapple_guards.py"
if not guard.exists():
    guard = root / "apply_nonapple_guards.py"
spec = importlib.util.spec_from_file_location("open_ack_patch", guard)
module_patch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module_patch)
fixture = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "fixture"
bsd_path = module_patch.find(fixture, "bsd/kern/bsd_init.c")
loader_path = module_patch.find(fixture, "osfmk/arm64/loader_return.c")
bsd = bsd_path.read_text(encoding="utf-8")
loader = loader_path.read_text(encoding="utf-8")
assert loader.count(module_patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK) == 1
assert loader.count('#include "rpm_open_ack2.h"\n') == 1
assert bsd.count(module_patch.MEIZU_RPM_VERSION_RX_SCAN_DECL) == 1
assert bsd.count(module_patch.MEIZU_RPM_VERSION_RX_SCAN_CALL) == 1
ordered = (
    "\tkminit();\n\tloader_checkpoint(175);\n"
    + module_patch.MEIZU_RPM_TOC_CALL
    + module_patch.MEIZU_RPM_INDEX_CALL
    + module_patch.MEIZU_RPM_VERSION_CALL
    + module_patch.MEIZU_RPM_RX_SCAN_CALL
    + module_patch.MEIZU_RPM_VERSION_RX_SCAN_CALL
)
assert ordered in bsd

installed = module_patch.find(fixture, "osfmk/arm64/rpm_open_ack2.c").parent
source = project / "kernel/storage/emmc"
if not source.is_dir():
    source = root / "repo/kernel/storage/emmc"
for name in ("rpm_open_ack2.c", "rpm_open_ack2.h"):
    assert (installed / name).read_bytes() == (source / name).read_bytes()
files = module_patch.find(fixture, "osfmk/conf/files.arm64").read_text(encoding="utf-8")
assert files.count("osfmk/arm64/rpm_open_ack2.c\t\tstandard\n") == 1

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
    )
]
tests = [
    project / "tests/diagnostics/test_rpm_open_ack2.c",
    root / "repo/tests/diagnostics/test_rpm_open_ack2.c",
]
test = next((path for path in tests if path.exists()), None)
assert test

# 从最小“全新XNU”输入验证两个模块和头文件不会因已有561条目而漏装。
with tempfile.TemporaryDirectory(prefix="fresh-xnu562-") as fresh_folder:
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
    assert module_patch.install_meizu_rpm_version_rx_scan(
        fresh, source_root=source
    )
    assert module_patch.add_meizu_rpm_version_rx_scan(bsd_fresh, loader_fresh)
    files_fresh = files_path.read_text(encoding="utf-8")
    assert "osfmk/arm64/rpm_version_rx_scan.c\t\tstandard\n" in files_fresh
    assert "osfmk/arm64/rpm_open_ack2.c\t\tstandard\n" in files_fresh
    bsd_fresh_text = bsd_fresh.read_text(encoding="utf-8")
    assert bsd_fresh_text.count(module_patch.MEIZU_RPM_VERSION_RX_SCAN_DECL) == 1
    assert bsd_fresh_text.count(module_patch.MEIZU_RPM_VERSION_RX_SCAN_CALL) == 1
    loader_fresh_text = loader_fresh.read_text(encoding="utf-8")
    assert '#include "rpm_version_rx_scan.h"\n' in loader_fresh_text
    assert '#include "rpm_open_ack2.h"\n' in loader_fresh_text
    assert loader_fresh_text.count(module_patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK) == 1

preamble = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rpm_open_ack2.h"
typedef uintptr_t vm_offset_t;
#define VM_PROT_READ 1
#define VM_PROT_WRITE 2
#define NSEC_PER_USEC 1000
static uint64_t loader_stub_slot[4];
static _Alignas(8) uint8_t memory[0x7000];
static uint32_t bell,scenario,maps,queries,reads,barriers,delays,notifies;
static uint64_t clock_value;
static unsigned lines,numbers;
static uint32_t result_value,ack_complete,ack_delivered;
static uint32_t tx_after,rx_after,open_names;
static int model_barrier(void);
static void wr32(uint32_t off,uint32_t v){assert(off+4<=sizeof(memory));memcpy(memory+off,&v,4);}
static uint32_t rd32(uint32_t off){uint32_t v;assert(off+4<=sizeof(memory));memcpy(&v,memory+off,4);return v;}
static void put_open(uint32_t off,uint16_t channel,const char *name,uint32_t bytes){
 wr32(0x908+off,(uint32_t)channel<<16|2);wr32(0x90c+off,bytes);
 memcpy(memory+0x908+off+8,name,bytes);
}
static void loader_log_line(const char *s){
 if(!strcmp(s,"rpm ack begin\n")){++lines;return;}
 if(s[0]=='r'&&s[1]=='x'&&s[2]>='0'&&s[2]<='5'&&s[3]==' '){++lines;return;}
 if(!strncmp(s,"rx2 open ",9)||!strncmp(s,"rx3 open ",9)){++lines;return;}
 assert(0);
}
static void loader_log_number(const char *s,uint64_t n){
 if(!strcmp(s,"rpm combo result "))result_value=(uint32_t)n;
 if(!strcmp(s,"rpm ack complete "))ack_complete=(uint32_t)n;
 if(!strcmp(s,"rpm ack delivered "))ack_delivered=(uint32_t)n;
 if(!strcmp(s,"rpm ack tx after "))tx_after=(uint32_t)n;
 if(!strcmp(s,"rpm ack rx after "))rx_after=(uint32_t)n;
 if(!strcmp(s,"rpm open names "))open_names=(uint32_t)n;
 ++numbers;
}
static void loader_checkpoint(uint64_t n){assert(n==562);}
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
static void delay_for_interval(uint32_t us,uint32_t scale){
 assert(scale==NSEC_PER_USEC&&us>0&&us<=1000);++delays;clock_value+=us;
 if(scenario==5&&delays>5)clock_value+=1000;
}
static void remote_notify(void){
 ++notifies;
 if(scenario==1)return;
 if(notifies==1){
  wr32(0x200,8);wr32(0x904,64);
  wr32(0x908,0x00010000);wr32(0x90c,0);
  wr32(0x910,0x00010001);wr32(0x914,0);
  put_open(16,2,"rpm_requests",13);put_open(40,3,"glink_ssr",10);
 }else if(scenario!=5){wr32(0x200,24);}
}
'''

main = r'''
static void reset(uint32_t cp){
 memset(memory,0,sizeof(memory));bell=0;maps=queries=reads=barriers=delays=notifies=0;
 clock_value=100;lines=numbers=0;result_value=ack_complete=ack_delivered=tx_after=rx_after=open_names=0;
 loader_stub_slot[2]=cp;
 wr32(0x6f00,0x67727430);wr32(0x6f04,2);
 wr32(0x6f08,0x61703272);wr32(0x6f0c,0x200);wr32(0x6f10,0x6f8);
 wr32(0x6f14,0x72326170);wr32(0x6f18,0x900);wr32(0x6f1c,0x6f8);
}
static int model_barrier(void){++barriers;return 0;}
int main(int argc,char **argv){
 assert(argc==2);scenario=(uint32_t)strtoul(argv[1],NULL,10);reset(scenario==6?561:562);
 if(scenario==0){
  meizu_rpm_open_ack2_probe();
  assert(maps==2&&queries==6&&result_value==0);
  assert(ack_complete==1&&ack_delivered==1&&tx_after==24&&rx_after==64);
  assert(open_names==2&&rd32(0x204)==24&&rd32(0x900)==64);
  assert(rd32(0x210)==0x00020004&&rd32(0x218)==0x00030004&&notifies==2);
  unsigned prior_maps=maps,prior_queries=queries,prior_notifies=notifies;
  meizu_rpm_open_ack2_probe();
  assert(maps==prior_maps&&queries==prior_queries&&notifies==prior_notifies&&result_value==(uint32_t)-86);
 }else if(scenario==1){
  /* 无远端回复；VERSION超时后不写ACK且不消费RX。 */
  wr32(0x904,0);meizu_rpm_open_ack2_probe();
  assert(result_value==(uint32_t)RPM_VONCE_TIMEOUT&&rd32(0x204)==8&&rd32(0x900)==0);
  assert(notifies==1);
 }else if(scenario==2){
  meizu_rpm_open_ack2_probe();assert(maps==1&&result_value==(uint32_t)-84);
 }else if(scenario==3){
  meizu_rpm_open_ack2_probe();assert(maps==2&&result_value==(uint32_t)-85);
 }else if(scenario==4){
  meizu_rpm_open_ack2_probe();assert(!maps&&queries==1&&result_value==(uint32_t)-83);
 }else if(scenario==5){
  meizu_rpm_open_ack2_probe();
  assert(result_value==(uint32_t)RPM_OPEN_ACK2_DELIVERY_TIMEOUT);
  assert(rd32(0x204)==24&&rd32(0x900)==0&&ack_delivered==0);
 }else if(scenario==6){
  meizu_rpm_open_ack2_probe();assert(!maps&&!queries&&!numbers&&!lines);
 }else assert(0);
 return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="rpm-open-ack562-") as folder:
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
        loader.replace(module_patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK, "", 1),
        encoding="utf-8",
    )
    assert module_patch.add_meizu_rpm_version_rx_scan(
        rewritten_bsd, rewritten_loader
    )
    assert rewritten_bsd.read_text(encoding="utf-8") == bsd
    assert rewritten_loader.read_text(encoding="utf-8") == loader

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
    assert block.count(asm_barrier) == 3
    wrapper_source.write_text(
        preamble
        + block.replace(asm_barrier, "model_barrier();").replace(
            "*(volatile uint32_t *)io->doorbell = 1;", "remote_notify();"
        ).replace(
            "meizu_rpm_combo_notify(void *context)\n{\n"
            "    struct meizu_rpm_combo_io *io = context;\n",
            "meizu_rpm_combo_notify(void *context)\n{\n"
            "    struct meizu_rpm_combo_io *io = context;\n    (void)io;\n",
        )
        + main,
        encoding="utf-8",
    )
    subprocess.run(
        compiler + flags + [str(wrapper_source)] + modules + ["-o", str(executable)],
        check=True,
        timeout=120,
    )
    for scenario_number in range(7):
        subprocess.run([str(executable), str(scenario_number)], check=True, timeout=20)

print(
    "PASS 实际562入口：两条OPEN_ACK、单TX发布/通知、RPM交付门、64字节RX消费门；"
    "模块8组、6个真实入口路径及源码逐字绑定通过。"
)
