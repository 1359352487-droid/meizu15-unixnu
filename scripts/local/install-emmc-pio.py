#!/usr/bin/env python3
"""Install the local Meizu eMMC diagnostic sources and checkpoint hooks."""

import argparse
from pathlib import Path
import shutil


def edit(text, anchor, insertion):
    if anchor + insertion in text:
        return text
    if text.count(anchor) != 1:
        raise SystemExit(f"Expected one XNU source anchor: {anchor!r}")
    return text.replace(anchor, anchor + insertion, 1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("xnu", type=Path)
    args = parser.parse_args()
    project = Path(__file__).resolve().parents[2]
    source = project / "kernel/storage/emmc"
    arm64 = args.xnu / "osfmk/arm64"
    bsd = args.xnu / "bsd/kern/bsd_init.c"
    loader = arm64 / "loader_return.c"
    config = (args.xnu / "osfmk/conf/files.arm64").read_text()
    for name in ("emmc_pio.c", "emmc_sdcc1_cmd.c"):
        if f"osfmk/arm64/{name}" not in config:
            raise SystemExit(f"{name} is missing from the local XNU build")
    bsd_text = edit(bsd.read_text(),
                    "extern void meizu_emmc_clock400k_probe(void);\n",
                    "extern void meizu_emmc_inherited_probe(void);\n")
    bsd_text = edit(bsd_text,
                    "\tif (loader_stub_slot[2] == 577) meizu_emmc_clock400k_probe();\n",
                    "\tif (loader_stub_slot[2] == 580) meizu_emmc_inherited_probe();\n")
    bsd_text = edit(bsd_text,
                    "extern void meizu_emmc_inherited_probe(void);\n",
                    "extern void meizu_emmc_inherited_snapshot(void);\n")
    bsd_text = edit(bsd_text,
                    "\tif (loader_stub_slot[2] == 580) meizu_emmc_inherited_probe();\n",
                    "\tif (loader_stub_slot[2] == 596) meizu_emmc_inherited_snapshot();\n")
    loader_text = loader.read_text()
    loader_text = edit(loader_text, "static uint64_t loader_last_checkpoint;\n",
                       "static void meizu_root_progress(uint64_t n);\n")
    loader_text = edit(loader_text, "\tloader_last_checkpoint = n;\n",
                       "\tif (loader_stub_slot[2] == 534) meizu_root_progress(n);\n")
    # 535 needs both the selected path and the actual return value in the photo.
    loader_text = edit(loader_text, "\tif (loader_stub_slot[2] == 534) meizu_root_progress(n);\n",
                       "\tif (loader_stub_slot[2] == 535) meizu_root_progress(n);\n")
    loader_text = edit(loader_text, "\tif (loader_stub_slot[2] == 535) meizu_root_progress(n);\n",
                       "\tif (loader_stub_slot[2] == 536) meizu_root_progress(n);\n")
    calls = args.xnu / "bsd/dev/arm/systemcalls.c"
    calls_text = edit(calls.read_text(), "extern uint64_t loader_stub_slot[4];\n",
                      "extern uint64_t loader_probe_values[17];\n")
    calls_text = edit(calls_text, '\t\tloader_log_number("user x2 ", saved_state64(state)->x[2]);\n',
                      '\t\tif (loader_stub_slot[2] == 536) {\n'
                      '\t\t\tloader_probe_values[10] = (uint32_t)pid;\n'
                      '\t\t\tloader_probe_values[11] = syscode;\n'
                      '\t\t\tloader_probe_values[12] = saved_state64(state)->pc;\n'
                      '\t\t\tloader_probe_values[13] = saved_state64(state)->x[0];\n'
                      '\t\t\tloader_probe_values[14] = saved_state64(state)->x[1];\n'
                      '\t\t\tloader_probe_values[15] = saved_state64(state)->x[2];\n'
                      '\t\t\tloader_probe_values[16] = 536;\n'
                      '\t\t}\n')
    if calls_text != calls.read_text():
        calls.write_text(calls_text)
    kern_exec = args.xnu / "bsd/kern/kern_exec.c"
    exec_text = edit(kern_exec.read_text(), "extern uint64_t loader_stub_slot[4];\n",
                     "extern uint64_t loader_probe_values[17];\n")
    exec_text = edit(exec_text, '\t\tloader_log_number("init exec errno ", (uint32_t)error);\n',
                     '\t\tif (loader_stub_slot[2] == 535) {\n'
                     '\t\t\tloader_probe_values[14] = strcmp(path, "/sbin/launchd") == 0 ? 1 : 2;\n'
                     '\t\t\tloader_probe_values[15] = (uint32_t)error;\n'
                     '\t\t\tloader_probe_values[16] = 535;\n'
                     '\t\t}\n')
    if exec_text != kern_exec.read_text():
        kern_exec.write_text(exec_text)
    include = '\n#include "meizu_emmc_inherited.inc"\n'
    if include not in loader_text:
        loader_text += include
    for name in ("meizu_emmc_inherited.inc", "emmc_pio.h", "emmc_pio.c", "emmc_sdcc1_cmd.c", "emmc_sdcc1_cmd.h"):
        shutil.copyfile(source / name, arm64 / name)
    bsd_include = '#include "meizu_ro_probe.inc"\n'
    if bsd_include not in bsd_text:
        anchor = 'kern_return_t\nbsd_autoconf(void)\n'
        if bsd_text.count(anchor) != 1:
            raise SystemExit("missing bsd_autoconf anchor")
        bsd_text = bsd_text.replace(anchor, bsd_include + anchor)
    shutil.copyfile(source / "meizu_ro_probe.inc", bsd.parent / "meizu_ro_probe.inc")
    bsd.write_text(bsd_text)
    loader.write_text(loader_text)


if __name__ == "__main__":
    main()
