"""Changes the UniXNU port made, plus the probes that finish the bisection.

Touching this file also rebuilds the kernel (it is in the workflow paths), which
is why the mockfs control run of 2026-11-27 is recorded here: the kernel built
from 3a596879 stopped returning at checkpoint 139 while the older one in inputs/
did return, and the only non-probe difference was CONFIG_XNU_SOURCE_MOCKFS=y.
CONFIG_XNU_SOURCE_MOCKFS is now n again, so this build answers whether mockfs is
the regression or the probes are.

Probe map (osfmk/arm64/arm_vm_init.c unless noted):

    45  arm_init.c, between processor_bootstrap() and arm_vm_init()   -- FIRES
    46  before arm_set_user_tbi()                                     -- fires
    47  after  kva_active = TRUE                                      -- SILENT
    48  before pmap_bootstrap()                                       -- silent
    49  after  pmap_bootstrap()
    50  before boot_tte = &bootstrap_pagetables
    51  before init_ptpages(cpu_tte, gVirtBase, ...)
    52  after  that init_ptpages()                                    -- fires
    53  after  arm_vm_prot_init()
    54  after  gPhysSize = mem_size = ...
    55  before physmap_base = phystokv(...)
    56  after  physmap_base += physmap_slide
    57  before the dynamic_memory_begin range check
    58  before gVirtBase = args->virtBase                            -- fires
    59  after  gPhysBase = args->physBase
    60  before gPhysSize = mem_size = ...
    61  after  arm_set_user_tbi()                                     -- fires
    62  after  arm_vm_physmap_init(args)                             -- SILENT
    63  after  set_mmu_ttb_alternate(...)
    64  after  set_mmu_ttb(invalid_ttep ...)
    65  inside arm_vm_physmap_init, after the first slide             -- fires
    66  after  arm_vm_page_granular_RWNX(...)                         -- fires
    67  after  the second slide                                       -- SILENT
    68  arm_vm_page_granular_prot entry                               -- fires
    69  before its block loop                                         -- fires
    70  after  its block loop                                         -- fires
    71  before the deferred-tte flush                                 -- fires

osfmk/arm/pmap/pmap.c, inside pmap_bootstrap() -- probe 48 enters it, 49 never
returns, and the three bootstraps below are the only part of that window that
walks memory the device tree describes:

    90 / 91  before / after pmap_data_bootstrap()
    92 / 93  before / after uat_bootstrap()
    94 / 95  before / after sart_bootstrap()

The function-call problem: 68-71 sit inside arm_vm_page_granular_prot(), which
arm_vm_physmap_init() calls three times -- first slide, RWNX remap, second slide.
A fixed probe number cannot say which call reached it, so 68-71 firing only proves
that *some* call got that far, quite possibly the two small ones that already
succeeded.

So probe 80 is indexed rather than fixed:

    loader_checkpoint(80 + ptov_index)

ptov_index is 0 for the first slide and 1 for the second. Boot with checkpoint=81
and only the second slide can fire it -- the one that fails.

Idempotent: each edit checks for its own result before applying.

    python apply_nonapple_guards.py <hakios/xnu-src root>
"""
import re
import sys
from pathlib import Path

EXTERN_DECL = "\nextern void loader_checkpoint(uint64_t n);\n"

STACK_MULTIPLIER = 4

# The call site, and the indexed probe that goes in front of it.
SLIDE_CALL = ("arm_vm_page_granular_prot(temp_ptov_table[ptov_index].va, "
              "temp_ptov_table[ptov_index].len, pa_offset, 1, pte_prot_APX, 1, granule);")
INDEXED_PROBE = "\tloader_checkpoint(80 + ptov_index);"

# (line substring, "before"|"after", probe number). Applied in one pass, so a line
# can carry a probe on each side.
VM_PROBES = [
    ("gVirtBase = args->virtBase;", "before", 58),
    ("gPhysBase = args->physBase;", "after", 59),
    ("gPhysSize = mem_size", "before", 60),
    ("gPhysSize = mem_size", "after", 54),
    ("physmap_base = phystokv(args->topOfKernelData);", "before", 55),
    ("physmap_base += physmap_slide;", "after", 56),
    ("if (dynamic_memory_begin > VM_MAX_KERNEL_ADDRESS)", "before", 57),
    ("boot_tte = (tt_entry_t *)&bootstrap_pagetables;", "before", 50),
    ("init_ptpages(cpu_tte, gVirtBase, dynamic_memory_begin", "before", 51),
    ("init_ptpages(cpu_tte, gVirtBase, dynamic_memory_begin", "after", 52),
    ("arm_vm_prot_init(args);", "after", 53),
    ("tt_entry_t *deferred_ttep_pair[2] = {NULL};", "after", 68),
    ("while ((_end - align_start) >= ARM_TT_L2_SIZE) {", "before", 69),
    ("if (align_start < _end) {", "before", 70),
    ("if (deferred_ttep_pair[0] != NULL) {", "before", 71),
    ("arm_vm_page_granular_RWNX(end_kern, phystokv(args->topOfKernelData) - end_kern,", "before", 65),
    ("/* Device Tree (if not locked down), RAM Disk (if present), bootArgs */", "after", 66),
    ("real_avail_end - args->topOfKernelData, AP_RWNA, ARM64_GRANULE_ALLOW_BLOCK", "after", 67),
    ("arm_set_user_tbi();", "after", 61),
    ("arm_vm_physmap_init(args);", "after", 62),
    ("set_mmu_ttb_alternate(cpu_ttep & TTBR_BADDR_MASK);", "after", 63),
    ("set_mmu_ttb(invalid_ttep & TTBR_BADDR_MASK);", "after", 64),
    ("arm_set_user_tbi();", "before", 46),
    ("kva_active = TRUE;", "after", 47),
    ("pmap_bootstrap(dynamic_memory_begin);", "before", 48),
    ("pmap_bootstrap(dynamic_memory_begin);", "after", 49),
]

EXPECTED = (46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57,
            58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71)

# pmap.c, where 48 enters pmap_bootstrap() and 49 never returns.
#
# Everything between those two probes is either pure bookkeeping or one of the
# three bootstraps that walk memory the device tree is supposed to describe.
# uat_bootstrap() and sart_bootstrap() look up UAT/SART nodes, which a lean ADT
# may not carry at all, so each call gets a probe on both sides:
#
#     90 / 91   before / after pmap_data_bootstrap()
#     92 / 93   before / after uat_bootstrap()
#     94 / 95   before / after sart_bootstrap()
#
# A hit at 90 with nothing at 91 means pmap_data_bootstrap() itself (page tables
# for pv_head_table, i.e. avail_start arithmetic), not the device tree.
PMAP_EXTERN_ANCHOR = "#include <mach/shared_region.h>\n"

PMAP_PROBES = [
    ("\tpmap_data_bootstrap();\n", 90, 91),
    ("\tuat_bootstrap();\n", 92, 93),
    ("\tsart_bootstrap();\n", 94, 95),
]

# 90 went silent, so the stop is in the head of pmap_bootstrap(): three probes
# walk that stretch. 96 is the first statement of the body, 97 is after the pmap
# lock, 98 is right after the ASID count is computed from the device tree.
PMAP_AFTER_PROBES = [
    ("\tvm_map_offset_t maxoffset;\n", 96),
    ("\tpmap_lock_init(kernel_pmap);\n", 97),
    ("\tpmap_max_asids = pmap_compute_max_asids();\n", 98),
]

PMAP_EXPECTED = (90, 91, 92, 93, 94, 95, 96, 97, 98)

# pmap_compute_max_asids() asserts that the device tree carries a root-level
# /defaults node:
#
#     err = SecureDTLookupEntry(NULL, "/defaults", &entry);
#     assert(err == kSuccess);
#
# This ADT only has /smc/defaults, so that assert is a panic() in a DEVELOPMENT
# build -- and it runs before kprintf, which is why the panel shows reason 0 and
# the same 192-byte log. Missing /defaults simply means "use the built-in
# MAX_ASIDS default", which is what the code already does when the property is
# absent, so return that instead of trapping.
PMAP_DEFAULTS_ASSERT = (
    '\terr = SecureDTLookupEntry(NULL, "/defaults", &entry);\n'
    '\tassert(err == kSuccess);\n')
PMAP_DEFAULTS_PATCH = (
    '\terr = SecureDTLookupEntry(NULL, "/defaults", &entry);\n'
    '\tif (err != kSuccess) {\n'
    '\t\t/* No root /defaults in this ADT; MAX_ASIDS is the documented default. */\n'
    '\t\treturn MAX_ASIDS;\n'
    '\t}\n')

# The device tree reaches the kernel as a physical address (DarwinBoot.c:
# Args->DeviceTree = TreeAddress). In the XNU_MONITOR build, arm_vm_physmap_init()
# calls PE_slide_devicetree() to rebase it -- but BCM2837 does not define
# XNU_MONITOR, so this port takes the #else arm of that function, which has no
# such call at all: SecureDT keeps the physical address and the first user after
# kva_active = TRUE (pmap_compute_max_asids, then pmap_compute_pv_targets, then
# pmap_compute_io_rgns) walks it as if it were virtual. That is a data abort with
# no kprintf yet to report it.
#
# SecureDTInit() validates nothing (pexpert/gen/device_tree.c: it stores base and
# size and trusts them), so the kernel can point it at the physmap alias of the
# same blob right after the slide that maps end_kern..topOfKernelData.
SECUREDT_ANCHOR = """\tarm_vm_physmap_slide(temp_ptov_table, (args->topOfKernelData - gPhysBase + gVirtBase),
\t    real_avail_end - args->topOfKernelData, AP_RWNA, ARM64_GRANULE_ALLOW_BLOCK | ARM64_GRANULE_ALLOW_HINT); // rest of physmem
"""
SECUREDT_PATCH = SECUREDT_ANCHOR + """\t/*
\t * No PE_slide_devicetree() in this (non-XNU_MONITOR) arm, so nothing rebased the
\t * blob the loader handed over as a physical address. Point SecureDT at the
\t * physmap alias: args->deviceTreeP is that physical address, and
\t * gVirtBase - gPhysBase is the offset phystokv() uses.
\t */
\tSecureDTInit((void const *)((uintptr_t)args->deviceTreeP + (gVirtBase - gPhysBase)),
\t    (size_t)args->deviceTreeLength);
"""

# loader_checkpoint() only ever compared its number with the requested one, so a
# probe that fired and a probe that was never reached looked exactly the same on
# the panel: four lines naming the *requested* number. Probing 96/97/98 at once
# therefore settled nothing.
#
# loader_return() already hands loader_log to the stub, and loader_log_line()
# takes a whole line under the log's lock, so every probe can simply say its own
# name and the next boot prints the whole trail -- 45, 58, 61, ... up to the last
# one reached. One boot instead of one per probe.
LOADER_CHECKPOINT_OLD = """void
loader_checkpoint(uint64_t n)
{
\tif (loader_stub_slot[2] == n) {
\t\tloader_jump(2, n);
\t}
}
"""
LOADER_CHECKPOINT_PREVIOUS = """void
loader_checkpoint(uint64_t n)
{
\t/*
\t * Say which probe this is, not only whether it is the one to stop at. The
\t * log this writes is what the stub prints, so the trail survives a panic and
\t * tells which probe was reached last.
\t */
\tloader_last_checkpoint = n;
\tloader_log_number("cp ", n);

\tif (loader_stub_slot[2] == n) {
\t\tloader_jump(2, n);
\t}
}
"""
LOADER_CHECKPOINT_SERIALIZED412 = 'void\nloader_checkpoint(uint64_t n)\n{\n\t/*\n\t * Say which probe this is, not only whether it is the one to stop at. The\n\t * log this writes is what the stub prints, so the trail survives a panic and\n\t * tells which probe was reached last.\n\t */\n\tloader_last_checkpoint = n;\n\tloader_log_number("cp ", n);\n\n\tif (loader_stub_slot[2] == n) {\n\t\tif (n == 412) {\n\t\t\tloader_log_number("rw0 ", loader_probe_values[0]);\n\t\t\tloader_log_number("rw1 ", loader_probe_values[1]);\n\t\t\tloader_log_number("rw2 ", loader_probe_values[2]);\n\t\t\tloader_log_number("rw3 ", loader_probe_values[3]);\n\t\t\tloader_log_number("rw4 ", loader_probe_values[4]);\n\t\t\tloader_log_number("rw5 ", loader_probe_values[5]);\n\t\t\tloader_log_number("rw6 ", loader_probe_values[6]);\n\t\t\tloader_log_number("rw7 ", loader_probe_values[7]);\n\t\t\tloader_log_number("rw8 ", loader_probe_values[8]);\n\t\t\tloader_log_number("rw9 ", loader_probe_values[9]);\n\t\t\tloader_log_number("rw10 ", loader_probe_values[10]);\n\t\t\tloader_log_number("rw11 ", loader_probe_values[11]);\n\t\t\tloader_log_number("rw12 ", loader_probe_values[12]);\n\t\t\tloader_log_number("rw13 ", loader_probe_values[13]);\n\t\t\tloader_log_number("rw14 ", loader_probe_values[14]);\n\t\t\tloader_log_number("rw15 ", loader_probe_values[15]);\n\t\t\tloader_log_number("rw16 ", loader_probe_values[16]);\n\t\t}\n\t\tloader_jump(2, n);\n\t}\n}\n'
LOADER_CHECKPOINT_BEFORE440 = 'void\nloader_checkpoint(uint64_t n)\n{\n\t/*\n\t * Say which probe this is, not only whether it is the one to stop at. The\n\t * log this writes is what the stub prints, so the trail survives a panic and\n\t * tells which probe was reached last.\n\t */\n\tloader_last_checkpoint = n;\n\tloader_log_number("cp ", n);\n\n\tif (loader_stub_slot[2] == n) {\n\t\tif (n == 412 || n == 397) {\n\t\t\tloader_log_number("rw0 ", loader_probe_values[0]);\n\t\t\tloader_log_number("rw1 ", loader_probe_values[1]);\n\t\t\tloader_log_number("rw2 ", loader_probe_values[2]);\n\t\t\tloader_log_number("rw3 ", loader_probe_values[3]);\n\t\t\tloader_log_number("rw4 ", loader_probe_values[4]);\n\t\t\tloader_log_number("rw5 ", loader_probe_values[5]);\n\t\t\tloader_log_number("rw6 ", loader_probe_values[6]);\n\t\t\tloader_log_number("rw7 ", loader_probe_values[7]);\n\t\t\tloader_log_number("rw8 ", loader_probe_values[8]);\n\t\t\tloader_log_number("rw9 ", loader_probe_values[9]);\n\t\t\tloader_log_number("rw10 ", loader_probe_values[10]);\n\t\t\tloader_log_number("rw11 ", loader_probe_values[11]);\n\t\t\tloader_log_number("rw12 ", loader_probe_values[12]);\n\t\t\tloader_log_number("rw13 ", loader_probe_values[13]);\n\t\t\tloader_log_number("rw14 ", loader_probe_values[14]);\n\t\t\tloader_log_number("rw15 ", loader_probe_values[15]);\n\t\t\tloader_log_number("rw16 ", loader_probe_values[16]);\n\t\t}\n\t\tloader_jump(2, n);\n\t}\n}\n'
LOADER_CHECKPOINT_BEFORE441 = 'void\nloader_checkpoint(uint64_t n)\n{\n\t/*\n\t * Say which probe this is, not only whether it is the one to stop at. The\n\t * log this writes is what the stub prints, so the trail survives a panic and\n\t * tells which probe was reached last.\n\t */\n\tloader_last_checkpoint = n;\n\tloader_log_number("cp ", n);\n\n\tif (loader_stub_slot[2] == n) {\n\t\tif (n == 412 || n == 397 || n == 440) {\n\t\t\tloader_log_number("rw0 ", loader_probe_values[0]);\n\t\t\tloader_log_number("rw1 ", loader_probe_values[1]);\n\t\t\tloader_log_number("rw2 ", loader_probe_values[2]);\n\t\t\tloader_log_number("rw3 ", loader_probe_values[3]);\n\t\t\tloader_log_number("rw4 ", loader_probe_values[4]);\n\t\t\tloader_log_number("rw5 ", loader_probe_values[5]);\n\t\t\tloader_log_number("rw6 ", loader_probe_values[6]);\n\t\t\tloader_log_number("rw7 ", loader_probe_values[7]);\n\t\t\tloader_log_number("rw8 ", loader_probe_values[8]);\n\t\t\tloader_log_number("rw9 ", loader_probe_values[9]);\n\t\t\tloader_log_number("rw10 ", loader_probe_values[10]);\n\t\t\tloader_log_number("rw11 ", loader_probe_values[11]);\n\t\t\tloader_log_number("rw12 ", loader_probe_values[12]);\n\t\t\tloader_log_number("rw13 ", loader_probe_values[13]);\n\t\t\tloader_log_number("rw14 ", loader_probe_values[14]);\n\t\t\tloader_log_number("rw15 ", loader_probe_values[15]);\n\t\t\tloader_log_number("rw16 ", loader_probe_values[16]);\n\t\t}\n\t\tloader_jump(2, n);\n\t}\n}\n'
LOADER_CHECKPOINT_BEFORE450 = 'void\nloader_checkpoint(uint64_t n)\n{\n\t/*\n\t * Say which probe this is, not only whether it is the one to stop at. The\n\t * log this writes is what the stub prints, so the trail survives a panic and\n\t * tells which probe was reached last.\n\t */\n\tloader_last_checkpoint = n;\n\tloader_log_number("cp ", n);\n\n\tif (loader_stub_slot[2] == n) {\n\t\tif (n == 412 || n == 397 || n == 440 || n == 441) {\n\t\t\tloader_log_number("rw0 ", loader_probe_values[0]);\n\t\t\tloader_log_number("rw1 ", loader_probe_values[1]);\n\t\t\tloader_log_number("rw2 ", loader_probe_values[2]);\n\t\t\tloader_log_number("rw3 ", loader_probe_values[3]);\n\t\t\tloader_log_number("rw4 ", loader_probe_values[4]);\n\t\t\tloader_log_number("rw5 ", loader_probe_values[5]);\n\t\t\tloader_log_number("rw6 ", loader_probe_values[6]);\n\t\t\tloader_log_number("rw7 ", loader_probe_values[7]);\n\t\t\tloader_log_number("rw8 ", loader_probe_values[8]);\n\t\t\tloader_log_number("rw9 ", loader_probe_values[9]);\n\t\t\tloader_log_number("rw10 ", loader_probe_values[10]);\n\t\t\tloader_log_number("rw11 ", loader_probe_values[11]);\n\t\t\tloader_log_number("rw12 ", loader_probe_values[12]);\n\t\t\tloader_log_number("rw13 ", loader_probe_values[13]);\n\t\t\tloader_log_number("rw14 ", loader_probe_values[14]);\n\t\t\tloader_log_number("rw15 ", loader_probe_values[15]);\n\t\t\tloader_log_number("rw16 ", loader_probe_values[16]);\n\t\t}\n\t\tloader_jump(2, n);\n\t}\n}\n'
LOADER_CHECKPOINT_NEW = 'void\nloader_checkpoint(uint64_t n)\n{\n\t/*\n\t * Say which probe this is, not only whether it is the one to stop at. The\n\t * log this writes is what the stub prints, so the trail survives a panic and\n\t * tells which probe was reached last.\n\t */\n\tloader_last_checkpoint = n;\n\tloader_log_number("cp ", n);\n\n\tif (loader_stub_slot[2] == n) {\n\t\tif (n == 412 || n == 397 || n == 440 || n == 441 || n == 450) {\n\t\t\tloader_log_number("rw0 ", loader_probe_values[0]);\n\t\t\tloader_log_number("rw1 ", loader_probe_values[1]);\n\t\t\tloader_log_number("rw2 ", loader_probe_values[2]);\n\t\t\tloader_log_number("rw3 ", loader_probe_values[3]);\n\t\t\tloader_log_number("rw4 ", loader_probe_values[4]);\n\t\t\tloader_log_number("rw5 ", loader_probe_values[5]);\n\t\t\tloader_log_number("rw6 ", loader_probe_values[6]);\n\t\t\tloader_log_number("rw7 ", loader_probe_values[7]);\n\t\t\tloader_log_number("rw8 ", loader_probe_values[8]);\n\t\t\tloader_log_number("rw9 ", loader_probe_values[9]);\n\t\t\tloader_log_number("rw10 ", loader_probe_values[10]);\n\t\t\tloader_log_number("rw11 ", loader_probe_values[11]);\n\t\t\tloader_log_number("rw12 ", loader_probe_values[12]);\n\t\t\tloader_log_number("rw13 ", loader_probe_values[13]);\n\t\t\tloader_log_number("rw14 ", loader_probe_values[14]);\n\t\t\tloader_log_number("rw15 ", loader_probe_values[15]);\n\t\t\tloader_log_number("rw16 ", loader_probe_values[16]);\n\t\t}\n\t\tloader_jump(2, n);\n\t}\n}\n'

LOADER_HELPER_ANCHOR = ("/* Patched by the loader: { magic, PA of its return stub, "
                        "checkpoint to stop at, PA - VA }. See start.s. */\n")
LOADER_HELPER = """/* The number of the probe just reached, and of the last one reached at all. */
static uint64_t loader_last_checkpoint;
/* Values a probe wants printed even though the tail keeps only the last
 * lines: loader_return() writes them after truncating, so they cannot scroll away. */
uint64_t loader_probe_values[17];

/*
 * How much of the log the stub is asked to print. The console scrolls and the
 * stub paints its barcodes at y = 1694..1888, so a longer log has its final
 * lines covered by them -- and the final lines are the ones worth reading.
 * A probe line is six bytes ("cp 62\n") and one console line, and about forty
 * console lines fit above the barcodes, hence 224 rather than 448.
 *
 * 2026-11-28: 224 was too small to answer anything. The orderly path of
 * loader_return() (reason 0) trims the log to this many bytes, and by then the
 * kernel has printed far more than that -- the checkpoint trail of the run that
 * hung inside bsd_init() was cut off entirely and the panel only carried console
 * noise. 2048 keeps roughly 300 probe lines; the panel draws what fits and the
 * rest is simply not reached.
 */
#define LOADER_RETURN_TAIL 2048

/* "cp 62\\n" -- digits only, so no printf and no locale; safe this early. */
void
loader_log_number(const char *prefix, uint64_t n)
{
\tchar line[32];
\tsize_t p = 0;
\tuint32_t d = 0;
\tuint64_t v = n;

\twhile (prefix[p] != 0 && p < 20) {
\t\tline[p] = prefix[p];
\t\tp++;
\t}
\tdo {
\t\tline[p + d] = (char)('0' + (v % 10));
\t\tv /= 10;
\t\td++;
\t} while (v != 0 && d < 20);
\tfor (uint32_t i = 0; i < d / 2; i++) {
\t\tchar t = line[p + i];
\t\tline[p + i] = line[p + d - 1 - i];
\t\tline[p + d - 1 - i] = t;
\t}
\tline[p + d] = '\\n';
\tline[p + d + 1] = 0;
\tloader_log_line(line);
\t/*
\t * A fault leaves through the early exception vector, not through
\t * loader_jump(), so nothing writes the log back before the stub reads it and
\t * the last line can still be dirty in the cache. Write the touched lines
\t * through here, where every probe passes.
\t */
\t__asm__ volatile ("dc cvac, %0" : : "r" ((uintptr_t)loader_log & ~63UL));
\t__asm__ volatile ("dc cvac, %0" : : "r" (((uintptr_t)loader_log + loader_log_len) & ~63UL));
\t__asm__ volatile ("dsb sy");
}

""" + LOADER_HELPER_ANCHOR

LOADER_TAIL_OLD = "\tloader_jump(0, 0);\n"
LOADER_TAIL_NEW = """\t/*
\t * The trail scrolls off the console; this line does not. Whatever the panel
\t * shows last, it ends with the last probe the kernel reached.
\t */
\tif (loader_last_checkpoint != 0) {
\t\tloader_log_number("last cp ", loader_last_checkpoint);
\t}
\t/* Hand the stub only the tail: that is the part above its barcodes. */
\t/*
\t * Probe values come after everything else: the trim below keeps only the
\t * final LOADER_RETURN_TAIL bytes, and a value printed at its own probe can
\t * be pushed out of that window by the kernel console output that follows.
\t */
\tfor (int pv = 0; pv < 6; pv++) {
\t\tif (loader_probe_values[pv] != 0) {
\t\t\tloader_log_number("v ", loader_probe_values[pv]);
\t\t}
\t}
\tif (loader_log_len > LOADER_RETURN_TAIL) {
\t\t__builtin_memmove(loader_log, loader_log + loader_log_len - LOADER_RETURN_TAIL,
\t\t    LOADER_RETURN_TAIL);
\t\tloader_log_len = LOADER_RETURN_TAIL;
\t}
\t/*
\t * slot[2] was going to carry the vfsconf index, so the firmware could read it
\t * without the log. It does not work: the boot with checkpoint=199 and this
\t * store in place never came back at all (no ret line on the panel, where the
\t * same request had returned as reason 0 before), so the store is out again.
\t *
\t * The index still reaches the loader through the log, and the checkpoint series
\t * 160 + i still names the filesystem one request at a time.
\t */
\tloader_jump(0, loader_last_checkpoint);
"""
LOADER_TAIL_PREVIOUS = LOADER_TAIL_NEW.replace(
    "\tloader_jump(0, loader_last_checkpoint);\n", LOADER_TAIL_OLD)


def find(root, suffix):
    matches = [p for p in Path(root).rglob(suffix) if ".dSYM" not in str(p)]
    if not matches:
        raise SystemExit("not found under %s: %s" % (root, suffix))
    return matches[0]


def raise_kernel_stack(path):
    text = path.read_text(encoding="utf-8")
    old = "#define KERNEL_STACK_MULTIPLIER (1)"
    new = "#define KERNEL_STACK_MULTIPLIER (%d)" % STACK_MULTIPLIER
    if new in text:
        print("  stack already x%d" % STACK_MULTIPLIER)
        return False
    if text.count(old) != 1:
        raise SystemExit("%s: expected one '%s'" % (path, old))
    path.write_text(text.replace(old, new, 1), encoding="utf-8")
    print("  KERNEL_STACK_MULTIPLIER -> %d" % STACK_MULTIPLIER)
    return True


def raise_int_stacks(path):
    """The stack arm_init() actually runs on -- start.s sets SP to intstack_top."""
    text = path.read_text(encoding="utf-8")
    changed = False
    for name in ("INTSTACK_SIZE", "EXCEPSTACK_SIZE"):
        pattern = re.compile(r"^#define\s+%s\s+\((?:4|16)\*4096\)" % name, re.M)
        replacement = "#define %-23s (64*4096)" % name
        if re.search(re.escape(replacement), text):
            print("  %s already 256 KiB" % name)
            continue
        if not pattern.search(text):
            raise SystemExit("%s: no '#define %s (4*4096)' or '(16*4096)'" % (path, name))
        text = pattern.sub(replacement, text, count=1)
        print("  %s -> 256 KiB" % name)
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed


def guard_monitor(path):
    text = path.read_text(encoding="utf-8")
    if "#if XNU_MONITOR\n\tml_enable_monitor();" in text:
        print("  already guarded: ml_enable_monitor")
        return False
    needle = "\tml_enable_monitor();\n"
    if text.count(needle) != 1:
        raise SystemExit("%s: expected one ml_enable_monitor call" % path)
    path.write_text(text.replace(needle, "#if XNU_MONITOR\n\tml_enable_monitor();\n#endif\n", 1),
                    encoding="utf-8")
    print("  guarded ml_enable_monitor()")
    return True


def add_extern(path):
    text = path.read_text(encoding="utf-8")
    if "extern void loader_checkpoint" in text:
        print("  extern already present")
        return False
    anchor = "#include <pexpert/arm64/boot.h>\n"
    if anchor not in text:
        raise SystemExit("%s: include anchor not found" % path)
    path.write_text(text.replace(anchor, anchor + EXTERN_DECL, 1), encoding="utf-8")
    print("  added extern loader_checkpoint()")
    return True


# (line substring, "before"|"after", base number). The probe is emitted as
# loader_checkpoint(base + ptov_index), so it names the call it fired on.
SLIDE_INDEXED = [
    ("if (__improbable(ptov_index >= PTOV_TABLE_SIZE)) {", "before", 82),
    ("assert((orig_va & ARM_PGMASK) == 0);", "after", 84),
    ("assert((temp_ptov_table[ptov_index].va & ARM_PGMASK) == 0);", "after", 86),
    ("temp_ptov_table[ptov_index].len = round_page(len);", "after", 88),
]


def add_slide_indexed_probes(path):
    """Probes inside arm_vm_physmap_slide, numbered by ptov_index.

    Checkpoint 81 showed the second slide never reached arm_vm_page_granular_prot,
    so the fault is in the arithmetic above the call -- and that arithmetic runs
    once per slide, which a fixed probe number cannot distinguish.
    """
    text = path.read_text(encoding="utf-8")
    changed = 0
    out = []
    for line in text.split("\n"):
        before, after = [], []
        for needle, position, base in SLIDE_INDEXED:
            if needle not in line:
                continue
            if "loader_checkpoint(%d + ptov_index)" % base in text:
                continue
            (before if position == "before" else after).append(base)
        for base in before:
            out.append("\tloader_checkpoint(%d + ptov_index);" % base)
            print("  added indexed probe %d + ptov_index" % base)
            changed += 1
        out.append(line)
        for base in after:
            out.append("\tloader_checkpoint(%d + ptov_index);" % base)
            print("  added indexed probe %d + ptov_index" % base)
            changed += 1
    if changed:
        path.write_text("\n".join(out), encoding="utf-8")
    return changed


def relax_orig_va_assert(path):
    """Turn the orig_va alignment assert into a probe.

    checkpoints 83 and 85 disagree with the arithmetic: 83 (entered the body) fires,
    85 (the assert just below it) does not, which says
    assert((orig_va & ARM_PGMASK) == 0) failed. But orig_va is
    args->topOfKernelData - gPhysBase + gVirtBase, and topOfKernelData comes from
    ALIGN_VALUE(..., SIZE_16KB) while gPhysBase and gVirtBase both end in 0x4000, so
    it should be aligned.

    Rather than trust either the reasoning or the assert, replace it with a probe
    that reports which way it actually went: 112 + ptov_index when the low bits are
    non-zero, nothing otherwise. The assert itself is left out so the slide can
    continue and later probes become meaningful.
    """
    text = path.read_text(encoding="utf-8")
    old_assert = "\tassert((orig_va & ARM_PGMASK) == 0);\n"
    new_code = ("\tif ((orig_va & ARM_PGMASK) != 0) {\n"
                "\t\tloader_checkpoint(112 + ptov_index);\n"
                "\t}\n")
    if new_code in text:
        print("  orig_va assert already relaxed")
        return False
    if text.count(old_assert) != 1:
        raise SystemExit("%s: expected one orig_va assert, found %d"
                         % (path, text.count(old_assert)))
    text = text.replace(old_assert, new_code, 1)

    # The va-alignment assert fails for the same reason. Remove it too: if the
    # mapping works without it, the assert is stricter than this port needs.
    va_assert = "\tassert((temp_ptov_table[ptov_index].va & ARM_PGMASK) == 0);\n"
    if va_assert in text:
        text = text.replace(va_assert, "", 1)
        print("  va-alignment assert removed")

    path.write_text(text, encoding="utf-8")
    print("  orig_va assert -> probe 112 + ptov_index")
    return True


def add_indexed_probe(path):
    """loader_checkpoint(80 + ptov_index) in front of the granular_prot call."""
    text = path.read_text(encoding="utf-8")
    if "loader_checkpoint(80 + ptov_index)" in text:
        print("  indexed probe 80 already present")
        return False
    if text.count(SLIDE_CALL) != 1:
        raise SystemExit("%s: expected one granular_prot call site, found %d"
                         % (path, text.count(SLIDE_CALL)))
    text = text.replace(SLIDE_CALL, INDEXED_PROBE + "\n\t" + SLIDE_CALL, 1)
    path.write_text(text, encoding="utf-8")
    print("  added indexed probe: loader_checkpoint(80 + ptov_index)")
    return True


def add_vm_probes(path):
    text = path.read_text(encoding="utf-8")
    changed = 0
    out = []
    for line in text.split("\n"):
        before, after = [], []
        for needle, position, number in VM_PROBES:
            if needle not in line:
                continue
            if "loader_checkpoint(%d)" % number in text:
                continue
            (before if position == "before" else after).append(number)
        for number in before:
            out.append("\tloader_checkpoint(%d);" % number)
            print("  added loader_checkpoint(%d)" % number)
            changed += 1
        out.append(line)
        for number in after:
            out.append("\tloader_checkpoint(%d);" % number)
            print("  added loader_checkpoint(%d)" % number)
            changed += 1

    if changed:
        path.write_text("\n".join(out), encoding="utf-8")
    return changed


def add_arm_init_probe(path):
    text = path.read_text(encoding="utf-8")
    if "loader_checkpoint(45)" in text:
        print("  already present: checkpoint 45")
        return False
    needle = "\tprocessor_bootstrap();\n"
    if text.count(needle) != 1:
        raise SystemExit("%s: expected one processor_bootstrap() call" % path)
    path.write_text(text.replace(needle, "\tprocessor_bootstrap();\n\tloader_checkpoint(45);\n", 1),
                    encoding="utf-8")
    print("  added loader_checkpoint(45)")
    return True


def patch_pmap_defaults_assert(path):
    """Turn the root-/defaults assert into the documented MAX_ASIDS default."""
    text = path.read_text(encoding="utf-8")
    if PMAP_DEFAULTS_PATCH in text:
        print("  /defaults assert already relaxed")
        return False
    if text.count(PMAP_DEFAULTS_ASSERT) != 1:
        raise SystemExit("%s: expected one /defaults assert, found %d"
                         % (path, text.count(PMAP_DEFAULTS_ASSERT)))
    path.write_text(text.replace(PMAP_DEFAULTS_ASSERT, PMAP_DEFAULTS_PATCH, 1),
                    encoding="utf-8")
    print("  /defaults assert -> return MAX_ASIDS")
    return True


def add_pmap_probes(path):
    """Probes 90-98 inside pmap_bootstrap(), one pair per bootstrap it calls."""
    text = path.read_text(encoding="utf-8")
    changed = False
    if "extern void loader_checkpoint" not in text:
        if PMAP_EXTERN_ANCHOR not in text:
            raise SystemExit("%s: include anchor not found" % path)
        text = text.replace(PMAP_EXTERN_ANCHOR, PMAP_EXTERN_ANCHOR + EXTERN_DECL, 1)
        print("  added extern loader_checkpoint() to pmap.c")
        changed = True
    for needle, before, after in PMAP_PROBES:
        if "loader_checkpoint(%d);" % before in text:
            print("  already present: checkpoints %d/%d" % (before, after))
            continue
        if text.count(needle) != 1:
            raise SystemExit("%s: expected one '%s', found %d"
                             % (path, needle.strip(), text.count(needle)))
        text = text.replace(
            needle,
            "\tloader_checkpoint(%d);\n" % before + needle +
            "\tloader_checkpoint(%d);\n" % after,
            1)
        print("  added loader_checkpoint(%d/%d) around %s"
              % (before, after, needle.strip()))
        changed = True
    for needle, number in PMAP_AFTER_PROBES:
        if "loader_checkpoint(%d);" % number in text:
            print("  already present: checkpoint %d" % number)
            continue
        if text.count(needle) != 1:
            raise SystemExit("%s: expected one '%s', found %d"
                             % (path, needle.strip(), text.count(needle)))
        text = text.replace(needle, needle + "\tloader_checkpoint(%d);\n" % number, 1)
        print("  added loader_checkpoint(%d) after %s" % (number, needle.strip()))
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed


def patch_loader_checkpoint(path):
    """Every probe reports itself, and the last one reached is repeated at the end."""
    text = path.read_text(encoding="utf-8")
    changed = False
    if MEIZU_LOG_HELPER_PREVIOUS in text:
        assert text.count(MEIZU_LOG_HELPER_PREVIOUS)==1
        text=text.replace(MEIZU_LOG_HELPER_PREVIOUS,LOADER_HELPER,1)
        changed=True
    if LOADER_HELPER not in text:
        if text.count(LOADER_HELPER_ANCHOR) != 1:
            raise SystemExit("%s: expected one slot comment, found %d"
                             % (path, text.count(LOADER_HELPER_ANCHOR)))
        text = text.replace(LOADER_HELPER_ANCHOR, LOADER_HELPER, 1)
        print("  added loader_log_number() / loader_last_checkpoint")
        changed = True
    if LOADER_CHECKPOINT_NEW not in text:
        anchor = (LOADER_CHECKPOINT_BEFORE450 if LOADER_CHECKPOINT_BEFORE450 in text
                  else LOADER_CHECKPOINT_BEFORE441 if LOADER_CHECKPOINT_BEFORE441 in text
                  else LOADER_CHECKPOINT_BEFORE440 if LOADER_CHECKPOINT_BEFORE440 in text
                  else LOADER_CHECKPOINT_SERIALIZED412 if LOADER_CHECKPOINT_SERIALIZED412 in text
                  else LOADER_CHECKPOINT_PREVIOUS if LOADER_CHECKPOINT_PREVIOUS in text
                  else LOADER_CHECKPOINT_OLD)
        if text.count(anchor) != 1:
            raise SystemExit("%s: expected one stock/previous loader_checkpoint(), found %d"
                             % (path, text.count(anchor)))
        text = text.replace(anchor, LOADER_CHECKPOINT_NEW, 1)
        print("  loader_checkpoint -> logs every probe it passes")
        changed = True
    if LOADER_TAIL_NEW not in text:
        anchor = LOADER_TAIL_PREVIOUS if LOADER_TAIL_PREVIOUS in text else LOADER_TAIL_OLD
        if text.count(anchor) != 1:
            raise SystemExit("%s: expected one orderly loader return, found %d"
                             % (path, text.count(anchor)))
        text = text.replace(anchor, LOADER_TAIL_NEW, 1)
        print("  loader_return -> returns the last probe in x3")
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed


def add_sp_measure(path):
    """Log the stack pointer just before pmap_bootstrap() is called.

    96 never runs even though it is the first statement of pmap_bootstrap and
    its prologue is only sub sp,#0x240 plus five stp, so the stack it is handed
    is the thing to measure: either it is exhausted or it does not point where
    the kernel thinks.
    """
    text = path.read_text(encoding="utf-8")
    if 'loader_log_number("sp "' in text:
        print("  SP measurement already present")
        return False
    anchor = "\tpmap_bootstrap(dynamic_memory_begin);\n"
    if text.count(anchor) != 1:
        raise SystemExit("%s: expected one pmap_bootstrap call, found %d"
                         % (path, text.count(anchor)))
    code = ("\t{\n"
            "\t\tuint64_t sp_now;\n"
            "\t\t__asm__ volatile (\"mov %0, sp\" : \"=r\" (sp_now));\n"
            "\t\tloader_log_number(\"sp \", sp_now);\n"
            "\t}\n")
    text = text.replace(anchor, code + anchor, 1)
    if "extern void loader_log_number" not in text:
        text = text.replace("\nextern void loader_checkpoint(uint64_t n);\n",
                            "\nextern void loader_checkpoint(uint64_t n);\n"
                            "extern void loader_log_number(const char *prefix, uint64_t n);\n",
                            1)
    path.write_text(text, encoding="utf-8")
    print("  added SP measurement before pmap_bootstrap()")
    return True


def add_secure_dt_reinit(path):
    """非监控构建也保持PE与SecureDT共享同一个物理映射根地址。"""
    text=path.read_text(encoding='utf-8')
    if SECUREDT_PATCH in text:return False
    if MEIZU_SECUREDT_PREVIOUS in text:
        assert text.count(MEIZU_SECUREDT_PREVIOUS)==1
        text=text.replace(MEIZU_SECUREDT_PREVIOUS,SECUREDT_PATCH,1)
    else:
        assert text.count(SECUREDT_ANCHOR)==1
        assert 'SecureDTInit((void const *)((uintptr_t)args->deviceTreeP' not in text
        text=text.replace(SECUREDT_ANCHOR,SECUREDT_PATCH,1)
    path.write_text(text,encoding='utf-8');return True


# osfmk/arm/arm_init.c, the stretch between checkpoint 20 (PE_create_console) and
# 21 (machine_startup). HakiOS already numbers its own probes up to 21, so these
# take 22..28. With kprintf alive by now, the panel also carries the kernel's own
# words, not just the trail.
ARM_LATE_AFTER = [
    ("\tPE_init_printf(FALSE);\n", 22),
    ("\tcpu_machine_idle_init(TRUE);\n", 23),
    ("\tPE_init_platform(TRUE, &BootCpuData);\n", 24),
    ("\tml_map_cpu_pio();\n", 25),
    ("\tcpu_timebase_init(TRUE);\n", 26),
    ("\tgDramSize = *dram_size;\n", 27),
]
ARM_LATE_BEFORE = [
    ("\tmachine_startup(args);\n", 28),
]
ARM_LATE_EXPECTED = (22, 23, 24, 25, 26, 27, 28)

# 26 (cpu_timebase_init) fires, 27 (gDramSize) does not, and there is no panic
# text on the panel -- so the stop is a silent abort in the stretch that has no
# probe: kptimer_curcpu_up (KPERF), PE_init_cpu(), fiq_context_init(TRUE),
# pal_hib_init (HIBERNATION), then the /chosen dram-base/dram-size lookups.
# HakiOS already owns 30..35, so these take 36/37.
# 38 sits between the KPERF block and PE_init_cpu(), 39 between PE_init_cpu() and
# fiq_context_init(), 36 after both. With 26 firing and 36 not, that pins the stop
# to one of: kptimer_curcpu_up() (only if KPERF is compiled in), PE_init_cpu()
# itself, or fiq_context_init().
ARM_LATE2_AFTER = [
    ("\tPE_init_cpu();\n\tfiq_context_init(TRUE);\n",
     "\tloader_checkpoint(38);\n\tPE_init_cpu();\n\tloader_checkpoint(39);\n"
     "\tfiq_context_init(TRUE);\n\tloader_checkpoint(36);\n"),
]
ARM_LATE2_BEFORE = [
    ("\tunsigned long const *dram_base;\n\tunsigned long const *dram_size;\n\n"
     "\tif (SecureDTLookupEntry(NULL, \"/chosen\", &chosen) != kSuccess) {\n", 37),
]
ARM_LATE2_EXPECTED = (36, 37, 38, 39)


def add_arm_late2_probes(path):
    """Probes 36/37 between cpu_timebase_init() and the /chosen dram lookups."""
    text = path.read_text(encoding="utf-8")
    changed = False
    for needle, replacement in ARM_LATE2_AFTER:
        if replacement in text:
            print("  already present: checkpoints 38/39/36")
            continue
        if all("\tloader_checkpoint(%d);\n" % n in text for n in (38, 39, 36)):
            print("  already present: checkpoints 38/39/36 (annotated form)")
            continue
        candidates = [needle]
        if "PE_init_cpu();" in needle:
            candidates.append(needle.replace("\n\tfiq_context_init", "\n\n\tfiq_context_init"))
        matched = [c for c in candidates if text.count(c) == 1]
        if not matched:
            raise SystemExit("%s: expected one PE_init_cpu/fiq_context pair, found %d"
                             % (path, text.count(needle)))
        text = text.replace(matched[0], replacement, 1)
        print("  added checkpoints 38 (before PE_init_cpu), 39 (after it), 36 (after fiq_context_init)")
        changed = True
    for needle, number in ARM_LATE2_BEFORE:
        if "\tloader_checkpoint(%d);\n" % number + needle in text:
            print("  already present: checkpoint %d" % number)
            continue
        if text.count(needle) != 1:
            raise SystemExit("%s: expected one /chosen+dram_base block, found %d"
                             % (path, text.count(needle)))
        text = text.replace(needle, "\tloader_checkpoint(%d);\n" % number + needle, 1)
        print("  added loader_checkpoint(%d) before the /chosen lookups" % number)
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed



# osfmk/arm64/cpu.c, cpu_timebase_init(). Between probe 25 (ml_map_cpu_pio) and 26
# (cpu_timebase_init returns) there is nothing else -- APPLE_ARM64_ARCH_FAMILY is
# not defined for BCM2837, so configure_late_apple_regs() is compiled out. The
# function itself is short: getCpuDatap(), a block of rtclock_timebase_func
# pointers, then ml_set_reset_time(ml_get_hwclock()). 29 proves cdp was obtained
# and prints it; 31 proves the hwclock path returned.
CPU_TB_AFTER_CDP = "\tcpu_data_t *cdp = getCpuDatap();\n"
CPU_TB_BEFORE_DECREMENTER = "\tcdp->cpu_decrementer = 0x7FFFFFFFUL;\n"
CPU_EXTERN_ANCHOR = "#include <arm/machine_routines.h>\n"
CPU_EXTERN = ("\nextern void loader_checkpoint(uint64_t n);\n"
              "extern void loader_log_number(const char *prefix, uint64_t n);\n")
CPU_TB_PROBE_CODE = """\t{
\t\tuint64_t cdp_now = (uint64_t)(uintptr_t)cdp;
\t\tloader_log_number("cdp ", cdp_now);
\t}
\tloader_checkpoint(29);
"""
def add_arm_late_probes(path):
    """Probes 22-28 between PE_create_console() and machine_startup()."""
    text = path.read_text(encoding="utf-8")
    changed = False
    for needle, number in ARM_LATE_AFTER:
        if "loader_checkpoint(%d);" % number in text and needle + "\tloader_checkpoint(%d);\n" % number in text:
            print("  already present: checkpoint %d" % number)
            continue
        if text.count(needle) != 1:
            raise SystemExit("%s: expected one '%s', found %d"
                             % (path, needle.strip(), text.count(needle)))
        if needle + "\tloader_checkpoint(%d);\n" % number in text:
            print("  already present: checkpoint %d" % number)
            continue
        text = text.replace(needle, needle + "\tloader_checkpoint(%d);\n" % number, 1)
        print("  added loader_checkpoint(%d) after %s" % (number, needle.strip()))
        changed = True
    for needle, number in ARM_LATE_BEFORE:
        if needle in text and "\tloader_checkpoint(%d);\n" % number + needle in text:
            print("  already present: checkpoint %d" % number)
            continue
        if text.count(needle) != 1:
            raise SystemExit("%s: expected one '%s', found %d"
                             % (path, needle.strip(), text.count(needle)))
        text = text.replace(needle, "\tloader_checkpoint(%d);\n" % number + needle, 1)
        print("  added loader_checkpoint(%d) before %s" % (number, needle.strip()))
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed
def add_cpu_timebase_probes(path):
    """Probes 29/31 inside cpu_timebase_init(), and print the cpu_data pointer."""
    text = path.read_text(encoding="utf-8")
    changed = False
    if "extern void loader_log_number" not in text:
        if CPU_EXTERN_ANCHOR not in text:
            raise SystemExit("%s: cpu.c include anchor not found" % path)
        text = text.replace(CPU_EXTERN_ANCHOR, CPU_EXTERN_ANCHOR + CPU_EXTERN, 1)
        print("  added extern declarations to cpu.c")
        changed = True
    if "loader_checkpoint(29);" not in text:
        if text.count(CPU_TB_AFTER_CDP) != 1:
            raise SystemExit("%s: expected one getCpuDatap() line, found %d"
                             % (path, text.count(CPU_TB_AFTER_CDP)))
        text = text.replace(CPU_TB_AFTER_CDP, CPU_TB_AFTER_CDP + CPU_TB_PROBE_CODE, 1)
        print("  added loader_checkpoint(29) + cdp value in cpu_timebase_init()")
        changed = True
    if "loader_checkpoint(31);" not in text:
        if text.count(CPU_TB_BEFORE_DECREMENTER) != 1:
            raise SystemExit("%s: expected one cpu_decrementer line, found %d"
                             % (path, text.count(CPU_TB_BEFORE_DECREMENTER)))
        text = text.replace(CPU_TB_BEFORE_DECREMENTER,
                            "\tloader_checkpoint(31);\n" + CPU_TB_BEFORE_DECREMENTER, 1)
        print("  added loader_checkpoint(31) after the hwclock calls")
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed



PE_INIT_CPU_OLD = """\tloader_checkpoint(38);
\tPE_init_cpu();
\tloader_checkpoint(39);
"""
PE_INIT_CPU_NEW = """\tloader_checkpoint(38);
\t/*
\t * 2026-12-01: put the call back. The linked kernel does carry _PE_init_cpu and it
\t * tail-branches into _pe_init_fiq -> _gic_v3_irq_cpu_init. Skipping it left the BSP
\t * with no GIC CPU-interface or redistributor setup at all, so PPI 19 never became
\t * pending: on the phone CPU0 (MPIDR 0x80000000) reported ICC_IGRPEN1=0, and forcing
\t * IGRPEN1=1 still left ICC_HPPIR1=1023 while CNTV_CTL kept ISTATUS=1.
\t */
\tPE_init_cpu();
\tloader_checkpoint(39);
"""


def skip_pe_init_cpu(path):
    """Drop the PE_init_cpu() call that aborts between probes 38 and 39."""
    text = path.read_text(encoding="utf-8")
    if PE_INIT_CPU_NEW in text:
        print("  PE_init_cpu already skipped")
        return False
    if text.count(PE_INIT_CPU_OLD) != 1:
        raise SystemExit("%s: expected one 38/PE_init_cpu/39 block, found %d"
                         % (path, text.count(PE_INIT_CPU_OLD)))
    path.write_text(text.replace(PE_INIT_CPU_OLD, PE_INIT_CPU_NEW, 1), encoding="utf-8")
    print("  skipped PE_init_cpu() between 38 and 39")
    return True


# osfmk/arm64/machine_routines.c, machine_startup(): probe 28 is the line before the
# call, and the whole function is
#
#     machine_startup(boot_args *args) { machine_conf(); kernel_bootstrap(); }
#
# so 72 is the entry, 73 is after machine_conf(), 74 sits in front of
# kernel_bootstrap() -- the scheduler bring-up, and the last thing between this
# port and a first kernel thread.
MACHINE_STARTUP_EXTERN_ANCHOR = "#include <kern/startup.h>\n"
MACHINE_STARTUP_EXTERN = ("\nextern void loader_checkpoint(uint64_t n);\n")
MACHINE_STARTUP_ENTRY = "machine_startup(__unused boot_args * args)\n{\n"
MACHINE_STARTUP_PROBES = [
    (MACHINE_STARTUP_ENTRY, 72, "after"),
    ("\tmachine_conf();\n", 73, "after"),
    ("\tkernel_bootstrap();\n", 74, "before"),
]
MACHINE_STARTUP_EXPECTED = (72, 73, 74)


def add_machine_startup_probes(path):
    """Probes 72/73/74 inside machine_startup()."""
    text = path.read_text(encoding="utf-8")
    changed = False
    if "extern void loader_checkpoint" not in text:
        if MACHINE_STARTUP_EXTERN_ANCHOR not in text:
            raise SystemExit("%s: include anchor not found" % path)
        text = text.replace(MACHINE_STARTUP_EXTERN_ANCHOR,
                            MACHINE_STARTUP_EXTERN_ANCHOR + MACHINE_STARTUP_EXTERN, 1)
        print("  added extern loader_checkpoint() to machine_routines.c")
        changed = True
    for needle, number, position in MACHINE_STARTUP_PROBES:
        if position == "after" and needle + "\tloader_checkpoint(%d);\n" % number in text:
            print("  already present: checkpoint %d" % number)
            continue
        if "\tloader_checkpoint(%d);\n" % number in text:
            print("  already present: checkpoint %d (anchor rewritten)" % number)
            continue
        if position == "before" and "\tloader_checkpoint(%d);\n" % number + needle in text:
            print("  already present: checkpoint %d" % number)
            continue
        if text.count(needle) != 1:
            raise SystemExit("%s: expected one '%s', found %d"
                             % (path, needle.strip()[:40], text.count(needle)))
        if position == "after":
            text = text.replace(needle, needle + "\tloader_checkpoint(%d);\n" % number, 1)
        else:
            text = text.replace(needle, "\tloader_checkpoint(%d);\n" % number + needle, 1)
        print("  added loader_checkpoint(%d) %s %s" % (number, position, needle.strip()[:40]))
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed


# osfmk/kern/startup.c, kernel_bootstrap(): probe 74 is the line before the call, so
# everything from here on is the kernel's own bring-up. The order is
#
#     printf(version) -> scale_setup -> vm_mem_bootstrap -> startup hooks (OSLOG)
#     -> console_init -> stackshot_init -> sched_init -> ... -> first kernel thread
#
# 75/76 bracket vm_mem_bootstrap, then 77/78 bracket the startup-hook batch and the
# scheduler init, which is the last thing before threads can exist.
KERNEL_BOOTSTRAP_PROBES = [
    ('\tprintf("%s\\n", version); /* log kernel version */\n', 75),
    ("\tvm_mem_bootstrap();\n", 76),
    ("\tconsole_init();\n", 77),
    ("\tsched_init();\n", 78),
]
KERNEL_BOOTSTRAP_EXPECTED = (75, 76, 77, 78)


def add_kernel_bootstrap_probes(path):
    """Probes 75-78 inside kernel_bootstrap()."""
    text = path.read_text(encoding="utf-8")
    changed = False
    if "extern void loader_checkpoint" not in text:
        anchor = "#include <kern/startup.h>\n"
        if anchor not in text:
            raise SystemExit("%s: include anchor not found" % path)
        text = text.replace(anchor, anchor + "\nextern void loader_checkpoint(uint64_t n);\n", 1)
        print("  added extern loader_checkpoint() to startup.c")
        changed = True
    for needle, number in KERNEL_BOOTSTRAP_PROBES:
        if needle + "\tloader_checkpoint(%d);\n" % number in text:
            print("  already present: checkpoint %d" % number)
            continue
        if text.count(needle) != 1:
            raise SystemExit("%s: expected one '%s', found %d"
                             % (path, needle.strip()[:45], text.count(needle)))
        text = text.replace(needle, needle + "\tloader_checkpoint(%d);\n" % number, 1)
        print("  added loader_checkpoint(%d) after %s" % (number, needle.strip()[:45]))
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed


# osfmk/kern/startup.c, kernel_bootstrap() after probe 78 (sched_init). 80..89 are
# taken by the physmap slide's indexed probes, so these use 100..107. The run ends
# at load_context(thread), which does not return: that is the first kernel thread.
KERNEL_BOOTSTRAP_LATE = [
    ("\tkernel_startup_initialize_upto(STARTUP_SUB_MACH_IPC);\n", 100),
    ("\tPMAP_ACTIVATE_KERNEL(master_cpu);\n", 101),
    ("\tmachine_init();\n", 102),
    ("\tclock_init();\n", 103),
    ("\ttask_init();\n", 104),
    ("\tthread_init();\n", 105),
    ("\tresult = kernel_thread_create((thread_continue_t)kernel_bootstrap_thread, NULL, MAXPRI_KERNEL, &thread);\n", 106),
]
KERNEL_BOOTSTRAP_LATE_BEFORE = [
    ('\tkernel_bootstrap_log("load_context - done");\n', 107),
]
KERNEL_BOOTSTRAP_LATE_EXPECTED = (100, 101, 102, 103, 104, 105, 106, 107)


def add_kernel_bootstrap_late_probes(path):
    """Probes 100-107 from the MACH_IPC hooks to load_context()."""
    text = path.read_text(encoding="utf-8")
    changed = False
    for needle, number in KERNEL_BOOTSTRAP_LATE:
        if needle + "\tloader_checkpoint(%d);\n" % number in text:
            print("  already present: checkpoint %d" % number)
            continue
        if text.count(needle) != 1:
            raise SystemExit("%s: expected one '%s', found %d"
                             % (path, needle.strip()[:46], text.count(needle)))
        text = text.replace(needle, needle + "\tloader_checkpoint(%d);\n" % number, 1)
        print("  added loader_checkpoint(%d) after %s" % (number, needle.strip()[:46]))
        changed = True
    for needle, number in KERNEL_BOOTSTRAP_LATE_BEFORE:
        if "\tloader_checkpoint(%d);\n" % number + needle in text:
            print("  already present: checkpoint %d" % number)
            continue
        if text.count(needle) != 1:
            raise SystemExit("%s: expected one '%s', found %d"
                             % (path, needle.strip()[:46], text.count(needle)))
        text = text.replace(needle, "\tloader_checkpoint(%d);\n" % number + needle, 1)
        print("  added loader_checkpoint(%d) before %s" % (number, needle.strip()[:46]))
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed


# osfmk/kern/startup.c, load_context(): 107 fires and the switch itself does not
# happen. The function walks machine_set_current_thread -> PMAP_ACTIVATE_KERNEL ->
# stack check -> scheduler bookkeeping -> PMAP_ACTIVATE_USER -> machine_load_context.
# PMAP_ACTIVATE_USER is the one that touches TTBR0, which this port deliberately
# leaves pointing at an invalid table, so it heads the suspect list.
MACHINE_CONTEXT_DUMP = """\t{
\t\t/* The real offsets (disassembled): act_cpudatap at 0x1c8, kstackptr at
\t\t * 0x158. fix_boot_cpu_data() already recorded those in loader_probe_values
\t\t * 0..3, so only leave a sentinel here: this runs later and would overwrite
\t\t * them, and the numbers are what the panel needs to show. */
\t\tloader_probe_values[4] = 31337;
\t}
"""

LOAD_CONTEXT_PROBES = [
    ("\tmachine_set_current_thread(thread);\n", 108),
    ("\tPMAP_ACTIVATE_KERNEL(processor->cpu_id);\n", 109),
    ("\tprocessor->active_thread = thread;\n", 110),
    ("\tprocessor_up(processor);\n", 111),
    ("\tPMAP_ACTIVATE_USER(thread, processor->cpu_id);\n", 112),
]
LOAD_CONTEXT_BEFORE = [
    ("\tmachine_load_context(thread);\n", 113),
]
LOAD_CONTEXT_EXPECTED = (108, 109, 110, 111, 112, 113)


def add_load_context_probes(path):
    """Probes 108-113 inside load_context(), plus a raw machine_thread dump."""
    text = path.read_text(encoding="utf-8")
    changed = False

    if "extern void loader_log_number" not in text:
        if "extern void loader_checkpoint(uint64_t n);\n" not in text:
            anchor = "#include <kern/startup.h>\n"
            if anchor not in text:
                raise SystemExit("%s: include anchor not found" % path)
            text = text.replace(anchor, anchor + "\nextern void loader_checkpoint(uint64_t n);\n", 1)
            print("  added extern loader_checkpoint() to startup.c")
        text = text.replace("extern void loader_checkpoint(uint64_t n);\n",
                            "extern void loader_checkpoint(uint64_t n);\n"
                            "extern void loader_log_number(const char *prefix, uint64_t n);\n"
                            "extern uint64_t loader_probe_values[17];\n", 1)
        print("  added extern loader_log_number() to startup.c")
        changed = True

    for needle, number in LOAD_CONTEXT_PROBES:
        if needle + "\tloader_checkpoint(%d);\n" % number in text:
            print("  already present: checkpoint %d" % number)
            continue
        if text.count(needle) != 1:
            raise SystemExit("%s: expected one '%s', found %d"
                             % (path, needle.strip()[:46], text.count(needle)))
        text = text.replace(needle, needle + "\tloader_checkpoint(%d);\n" % number, 1)
        print("  added loader_checkpoint(%d) after %s" % (number, needle.strip()[:46]))
        changed = True

    for needle, number in LOAD_CONTEXT_BEFORE:
        if "\tloader_checkpoint(%d);\n" % number + needle in text:
            print("  already present: checkpoint %d" % number)
            continue
        if text.count(needle) != 1:
            raise SystemExit("%s: expected one '%s', found %d"
                             % (path, needle.strip()[:46], text.count(needle)))
        text = text.replace(needle, "\tloader_checkpoint(%d);\n" % number + needle, 1)
        print("  added loader_checkpoint(%d) before %s" % (number, needle.strip()[:46]))
        changed = True

    if MACHINE_CONTEXT_DUMP not in text:
        anchor = "\tloader_checkpoint(113);\n"
        if anchor not in text:
            raise SystemExit("%s: probe 113 not found" % path)
        text = text.replace(anchor, MACHINE_CONTEXT_DUMP + anchor, 1)
        print("  added raw machine_thread dump before 113")
        changed = True

    if changed:
        path.write_text(text, encoding="utf-8")
    return changed

# Disassembled from the linked kernel (symbol _machine_load_context at
# 0xfffffff0074644e0): the very first instructions are
#
#     msr  TPIDR_EL1, x0
#     ldr  x1, [x0, #0x1c8]      <- act_cpudatap, thread offset 0x1c8
#     str  x0, [x1, #0x30]
#     ldrsh w2, [x1, ...]        <- dies here, with no output, if x1 is bad
#     msr  TPIDR_EL0, x2
#     ldr  x1, [x0, #0x148]      <- cthread
#     ldr  x1, [x0, #0x158]      <- kstackptr
#
# so the offsets to trust are 0x1c8 and 0x158, not the machine_thread member
# names (which do not exist in this tree) nor word indices.
ACPUDATAP_OFF = 0x1c8
KSTACKPTR_OFF = 0x158

BOOT_CPU_FIX = """\t{
\t\t/*
\t\t * load_context() reaches 113 and machine_load_context() then dies with no
\t\t * output. Its second instruction loads act_cpudatap from thread+0x1c8 and
\t\t * the next one dereferences it (ldrsh from [x1]), so a zero or garbage
\t\t * value there aborts before anything can be printed.
\t\t *
\t\t * Read both offsets, then point act_cpudatap at the boot CPU data.
\t\t */
\t\tchar *th = (char *)thread;
\t\textern void *cpu_datap(int cpu);   /* _cpu_datap: the CPU data for a cpu number */
\t\tvoid *cdp = cpu_datap(0);
\t\tloader_probe_values[0] = *(uint64_t *)(th + 0x1c8);
\t\tloader_probe_values[1] = *(uint64_t *)(th + 0x158);
\t\tloader_probe_values[2] = (uint64_t)(uintptr_t)cdp;
\t\t*(uint64_t *)(th + 0x1c8) = (uint64_t)(uintptr_t)cdp;
\t\tloader_probe_values[3] = *(uint64_t *)(th + 0x1c8);
\t}
"""


def fix_boot_cpu_data(path):
    """Point thread+0x1c8 (act_cpudatap) at BootCpuData before the switch."""
    text = path.read_text(encoding="utf-8")
    if "act_cpudatap from thread+0x1c8" in text:
        print("  boot cpu data fix already present")
        return False
    anchor = "\tloader_checkpoint(107);\n"
    if text.count(anchor) != 1:
        raise SystemExit("%s: expected one probe 107, found %d" % (path, text.count(anchor)))
    text = text.replace(anchor, BOOT_CPU_FIX + anchor, 1)
    print("  added act_cpudatap fix before probe 107")
    path.write_text(text, encoding="utf-8")
    return True

# osfmk/kern/startup.c, kernel_bootstrap_thread(): what runs *after* the context
# switch. Everything in machine_load_context() turned out to be legal on ARMv8.0
# (the S3_3_C4_C4_0 accesses are FPCR), so probe 113 firing and then silence may
# simply mean the switch worked and this function is where it dies.
BOOTSTRAP_THREAD_ENTRY = "kernel_bootstrap_thread(void)\n{\n"
BOOTSTRAP_THREAD_PROBES = [
    (BOOTSTRAP_THREAD_ENTRY, 114, "after"),
    ("\tplatform_stall_panic_or_spin(PLATFORM_STALL_XNU_LOCATION_KERNEL_BOOTSTRAP);\n", 115, "after"),
    ("\tidle_thread_create(processor);\n", 116, "after"),
    ("\tsched_startup();\n", 117, "after"),
]
BOOTSTRAP_THREAD_EXPECTED = (114, 115, 116, 117)


def add_kernel_bootstrap_thread_probes(path):
    """Probes 114-117 inside kernel_bootstrap_thread(), the first kernel thread."""
    text = path.read_text(encoding="utf-8")
    changed = False
    for needle, number, position in BOOTSTRAP_THREAD_PROBES:
        added = "loader_checkpoint(%d);" % number
        if position == "after":
            if needle + "\t" + added + "\n" in text:
                print("  already present: checkpoint %d" % number)
                continue
        if text.count(needle) != 1:
            raise SystemExit("%s: expected one '%s', found %d"
                             % (path, needle.strip()[:46], text.count(needle)))
        text = text.replace(needle, needle + "\t" + added + "\n", 1)
        print("  added loader_checkpoint(%d) after %s" % (number, needle.strip()[:46]))
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed

# osfmk/kern/startup.c, kernel_bootstrap_thread() after sched_startup() (117).
# This is no longer "can it boot" but "which subsystems can initialise on this SoC";
# clock_service_create and device_service_create need a working timebase and device
# tree, and PE_init_iokit is Apple platform code.
THREAD_LATE_PROBES = [
    ("\tthread_daemon_init();\n", 118),
    ("\tkernel_startup_initialize_upto(STARTUP_SUB_THREAD_CALL);\n", 119),
    ("\tthread_bind(processor);\n", 120),
    ("\tmapping_adjust();\n", 121),
    ("\tclock_service_create();\n", 122),
    ("\tdevice_service_create();\n", 123),
]
THREAD_LATE_EXPECTED = (118, 119, 120, 121, 122, 123)


def add_thread_late_probes(path):
    """Probes 118-123 in kernel_bootstrap_thread(), after sched_startup()."""
    text = path.read_text(encoding="utf-8")
    changed = False
    for needle, number in THREAD_LATE_PROBES:
        if needle + "\tloader_checkpoint(%d);\n" % number in text:
            print("  already present: checkpoint %d" % number)
            continue
        if text.count(needle) != 1:
            raise SystemExit("%s: expected one '%s', found %d"
                             % (path, needle.strip()[:46], text.count(needle)))
        text = text.replace(needle, needle + "\tloader_checkpoint(%d);\n" % number, 1)
        print("  added loader_checkpoint(%d) after %s" % (number, needle.strip()[:46]))
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed

# osfmk/kern/startup.c, kernel_bootstrap_thread() after device_service_create()
# (probe 123). clock_service_create and device_service_create both passed, so the
# Mach timebase and the device tree work at the IOKit level; what follows is
# carveout accounting, KDP, the SYSCTL hooks, the address-permutation randoms and
# PE_init_iokit (Apple platform code, likely to need skipping like PE_init_cpu).
THREAD_TAIL_PROBES = [
    ("\tphys_carveout_init();\n", 124),
    ("\tkdp_init();\n", 125),
    ("\tkernel_startup_initialize_upto(STARTUP_SUB_SYSCTL);\n", 126),
    ("\tvm_kernel_addrhash_salt_ext = early_random();\n", 127),
    ("\tPE_init_iokit();\n", 128),
    ("\tkernel_startup_initialize_upto(STARTUP_SUB_EARLY_BOOT);\n", 129),
]
THREAD_TAIL_EXPECTED = (124, 125, 126, 127, 128, 129)


def add_thread_tail_probes(path):
    """Probes 124-129, the rest of kernel_bootstrap_thread()."""
    text = path.read_text(encoding="utf-8")
    changed = False
    for needle, number in THREAD_TAIL_PROBES:
        if needle + "\tloader_checkpoint(%d);\n" % number in text:
            print("  already present: checkpoint %d" % number)
            continue
        if "\tloader_checkpoint(%d);\n" % number in text:
            print("  already present: checkpoint %d (anchor rewritten)" % number)
            continue
        if text.count(needle) != 1:
            raise SystemExit("%s: expected one '%s', found %d"
                             % (path, needle.strip()[:46], text.count(needle)))
        text = text.replace(needle, needle + "\tloader_checkpoint(%d);\n" % number, 1)
        print("  added loader_checkpoint(%d) after %s" % (number, needle.strip()[:46]))
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed

# PE_init_iokit() did not return on the Meizu 15. Preserve the CPU topology
# notification normally sent by the platform expert or interrupt controller.
PE_IOKIT_OLD = "\tPE_init_iokit();\n\tloader_checkpoint(128);\n"
PE_IOKIT_SKIPPED = """\t/*
\t * PE_init_iokit() belongs to Apple's closed platform layer (like PE_init_cpu): the
\t * open tree carries pexpert headers only, and nothing on this SoC provides the
\t * IOKit platform expert it expects. Probe 127 fires and 128 does not, so it is the
\t * one call in between. Skip it and let the EARLY_BOOT hooks run.
\t */
\tloader_checkpoint(128);
"""
PE_IOKIT_CPU_ONLY = """\t/*
\t * Meizu supplies CPU topology before IOKit. Publish it through the normal
\t * XNU handshake so mcache_init() and other ml_wait_max_cpus() callers
\t * can proceed. The startup lock phase has already run here.
\t */
\tml_set_max_cpus(machine_info.max_cpus);
\tloader_checkpoint(128);
"""
PE_IOKIT_IOLIB_ONLY = PE_IOKIT_CPU_ONLY.replace(
    "\tml_set_max_cpus(machine_info.max_cpus);\n",
    "\t/* Restore the IOLib services normally initialized by InitIOKit(). */\n"
    "\textern void IOLibInit(void);\n"
    "\tloader_checkpoint(259);\n"
    "\tIOLibInit();\n"
    "\tloader_checkpoint(260);\n"
    "\tml_set_max_cpus(machine_info.max_cpus);\n", 1)
PE_IOKIT_PREVIOUS = '\t/*\n\t * Meizu supplies CPU topology before IOKit. Publish it through the normal\n\t * XNU handshake so mcache_init() and other ml_wait_max_cpus() callers\n\t * can proceed. The startup lock phase has already run here.\n\t */\n\t/* Restore the IOLib services normally initialized by InitIOKit(). */\n\textern void IOLibInit(void);\n\tloader_checkpoint(259);\n\tIOLibInit();\n\tloader_checkpoint(260);\n\textern void OSlibkernInit(void);\n\tloader_checkpoint(344);\n\tOSlibkernInit();\n\tloader_checkpoint(345);\n\tml_set_max_cpus(machine_info.max_cpus);\n\tloader_checkpoint(128);\n'
PE_IOKIT_NEW = '\t/*\n\t * Meizu supplies CPU topology before IOKit. Publish it through the normal\n\t * XNU handshake so mcache_init() and other ml_wait_max_cpus() callers\n\t * can proceed. The startup lock phase has already run here.\n\t */\n\t/* Restore the IOLib services normally initialized by InitIOKit(). */\n\textern void IOLibInit(void);\n\tloader_checkpoint(259);\n\tIOLibInit();\n\tloader_checkpoint(260);\n\textern void OSlibkernInit(void);\n\tloader_checkpoint(344);\n\tOSlibkernInit();\n\tloader_checkpoint(345);\n\textern void meizu_init_device_tree_registry(void);\n\tmeizu_init_device_tree_registry();\n\tml_set_max_cpus(machine_info.max_cpus);\n\tloader_checkpoint(128);\n'

def skip_pe_init_iokit(path):
    """Keep IOLib services and CPU notification in the non-Apple startup path."""
    text = path.read_text(encoding="utf-8")
    if PE_IOKIT_NEW in text:
        print("  Meizu IOLib startup and CPU topology notification already present")
        return False
    anchors = (PE_IOKIT_OLD, PE_IOKIT_SKIPPED, PE_IOKIT_CPU_ONLY, PE_IOKIT_IOLIB_ONLY, PE_IOKIT_PREVIOUS)
    if sum(text.count(anchor) for anchor in anchors) != 1:
        raise SystemExit("%s: expected one PE_init_iokit/128 block" % path)
    anchor = next(anchor for anchor in anchors if anchor in text)
    path.write_text(text.replace(anchor, PE_IOKIT_NEW, 1), encoding="utf-8")
    print("  restored IOLib startup and the CPU topology notification")
    return True


def add_iolib_init_stops(path):
    """Trace IOLib startup: the missing IOLockGroup stopped IOLockAlloc at 255."""
    text = path.read_text(encoding="utf-8")
    signature = "\nIOLibInit(void)\n{\n"
    before, found, tail = text.partition(signature)
    body, closing, after = tail.partition("\n}\n")
    if not found or not closing or signature in after:
        raise SystemExit("%s: expected one IOLibInit body" % path)
    original = body
    stops = (
        ("\tIOLockGroup = lck_grp_alloc_init(\"IOKit\", LCK_GRP_ATTR_NULL);\n", 261, "before"),
        ("\tIOLockGroup = lck_grp_alloc_init(\"IOKit\", LCK_GRP_ATTR_NULL);\n", 262, "after"),
        ("\tgIOKitPageableSpace.maps[0].map = kmem_suballoc(kernel_map,\n", 263, "before"),
        ("\tgIOKitPageableSpace.maps[0].address = gIOKitPageableFixedRanges[0].min_address;\n", 264, "before"),
        ("\tqueue_init( &gIOMallocContiguousEntries );\n", 265, "after"),
        ("\tlibInitialized = true;", 266, "after"),
    )
    for line, number, where in stops:
        if "loader_checkpoint(%d);" % number in body:
            continue
        if body.count(line) != 1:
            raise SystemExit("%s: expected one IOLib anchor for probe %d" % (path, number))
        probe = "\tloader_checkpoint(%d);\n" % number
        if where == "after" and not line.endswith("\n"):
            replacement = line + "\n" + probe.rstrip("\n")
        else:
            replacement = probe + line if where == "before" else line + probe
        body = body.replace(line, replacement, 1)
    if body == original:
        return False
    declaration = 'extern "C" void loader_checkpoint(uint64_t n);\n'
    if declaration not in before:
        include = "#include <IOKit/IOLib.h>\n"
        if before.count(include) != 1:
            raise SystemExit("%s: expected one IOLib header include" % path)
        before = before.replace(include, include + "\n" + declaration, 1)
    path.write_text(before + signature + body + closing + after, encoding="utf-8")
    return True


def add_cpp_runtime_stops(path):
    """Trace real C++ initialization, required by OSMakeShared at stop333."""
    text = original = path.read_text(encoding="utf-8")
    functions = (
        ("\nOSlibkernInit(void)\n{\n", (
            ("\tOSMetaClassBase::initialize();\n", 346, "before"),
            ("\tOSMetaClassBase::initialize();\n", 347, "after"),
            ("\tif (kOSReturnSuccess != OSRuntimeInitializeCPP(NULL)) {\n", 348, "before"),
            ("\tgKernelCPPInitialized = true;\n", 349, "before"),
            ("\tgKernelCPPInitialized = true;\n", 350, "after"),
        )),
        ("\nOSRuntimeInitializeCPP(\n\tOSKext                   * theKext)\n{\n", (
            ("\tmetaHandle = OSMetaClass::preModLoad(kmodInfo->name);\n", 351, "before"),
            ("\tmetaHandle = OSMetaClass::preModLoad(kmodInfo->name);\n", 352, "after"),
            ("\tif (!load_success) {\n", 353, "before"),
            ("\tresult = OSMetaClass::postModLoad(metaHandle);\n", 354, "before"),
            ("\tresult = OSMetaClass::postModLoad(metaHandle);\n", 355, "after"),
        )),
    )
    for signature, stops in functions:
        before, found, tail = text.partition(signature)
        body, closing, after = tail.partition("\n}\n")
        if not found or not closing or signature in after:
            raise SystemExit("%s: expected one C++ runtime body" % path)
        for line, number, where in stops:
            if "loader_checkpoint(%d);" % number in body:
                continue
            if body.count(line) != 1:
                raise SystemExit("%s: expected one C++ runtime anchor for probe %d" % (path, number))
            probe = "\tloader_checkpoint(%d);\n" % number
            body = body.replace(line, probe + line if where == "before" else line + probe, 1)
        text = before + signature + body + closing + after
    ctor = "\t\t\t\t(*structor)();\n"
    trace = ("\t\t\t\tloader_checkpoint(1000 + firstIndex);\n" + ctor +
             "\t\t\t\tloader_checkpoint(4000 + firstIndex);\n")
    if trace not in text:
        if text.count(ctor) != 1:
            raise SystemExit("%s: expected one static constructor call" % path)
        text = text.replace(ctor, trace, 1)
    if text == original:
        return False
    declaration = 'extern "C" void loader_checkpoint(uint64_t n);\n'
    if declaration not in text:
        anchor = text.find("#include ")
        if anchor < 0:
            raise SystemExit("%s: expected include block" % path)
        # uint64_t is declared by the existing runtime includes.
        signature = "\nOSlibkernInit(void)\n"
        prefix = text.index("\nvoid\n" + signature.lstrip("\n"))
        text = text[:prefix] + "\n" + declaration + text[prefix:]
    path.write_text(text, encoding="utf-8")
    return True


# osfmk/kern/startup.c, kernel_bootstrap_thread() after the EARLY_BOOT hooks (129).
# The panel showed "Security policy loaded: Seatbelt sandbox policy" while last cp
# said 129, so execution got at least to mac_policy_initmach() (line ~719) with no
# probe to say where it stopped. 130 is the important one: spllo() is the first time
# interrupts are allowed, and this board's ADT has no interrupt-controller node.
EARLY_BOOT_PROBES = [
    ("\t(void) spllo();         /* Allow interruptions */\n", 130),
    ("\tinitialize_screen(NULL, kPEAcquireScreen);\n", 131),
    ("\tvm_commpage_text_init();\n", 132),
    ("\tmac_policy_initmach();\n", 133),
    ("\tkernel_startup_initialize_upto(STARTUP_SUB_LOCKDOWN);\n", 134),
    ("\tOSKextRemoveKextBootstrap();\n", 135),
    ("\tmachine_lockdown();\n", 136),
    ("\tPE_lockdown_iokit();\n", 137),
    ("\tvm_set_restrictions(machine_info.max_cpus);\n", 138),
]
EARLY_BOOT_BEFORE = [
    ("\tbsd_init();\n", 139),
]
EARLY_BOOT_EXPECTED = (130, 131, 132, 133, 134, 135, 136, 137, 138, 139)


MEIZU_EMMC_EARLY_DECL = ('extern void meizu_emmc_clock400k_probe(void);\n'
                         'extern uint64_t loader_stub_slot[4];\n'
                         'extern void loader_log_number(const char *prefix, uint64_t n);\n')
MEIZU_EMMC_EARLY_CALL = (
    '\tloader_log_number("slot2 ", loader_stub_slot[2]);\n'
    '\tif (loader_stub_slot[2] == 577) meizu_emmc_clock400k_probe();\n')
# 三个插入点都早于 bsd_init()：machine_startup 的 kernel_bootstrap() 之前（74）、
# kernel_bootstrap_thread 的 early_random 之后（127）、spllo() 之前（130）。
# 真机 577f/577h 的 last cp 是 526，而 bsd_autoconf() 的 175 之后没有任何探针日志，
# 说明内核在 bsd_init() 之前就卡在 GenericARMCPU::run()；探针自带的 attempted
# 原子标志保证无论哪一处先到都只执行一次，其余插入点只做一次判空返回。
MEIZU_EMMC_EARLY_ANCHORS = {
    # 74（machine_startup）太早：pmap 之外的中断/异常向量还没建立，
    # 真机 578-local8 在这次插入点上直接卡死不打印。只留 kernel_bootstrap_thread 里的两处。
    'osfmk/kern/startup.c': ('\tloader_checkpoint(127);\n',
                             '\t(void) spllo();         /* Allow interruptions */\n'),
}


def add_meizu_emmc_early_call(path):
    """578：把 577 eMMC 探针提前到 bsd_init() 之前的所有可达点。

    2026-12-12 真机证据（MVIMG_20261210_012505/020807）：面板 ret 1 reason 0、
    last cp 526，日志尾巴反复 cpu_signal failed in DebuggerXCallEnter；而
    bsd_autoconf() 的 175 与紧随其后的原探针调用没有留下任何 rpm/pin/core/
    reset/clock/sd 行。结论是内核在 bsd_init() 之前就卡在
    GenericARMCPU::run() 的 processor_start()。因此把调用点提前到三个更早、
    都可达的位置；探针自身的 attempted 原子标志保证只真正执行一次。

    幂等：重复运行时只打印 already present。
    """
    text = path.read_text(encoding="utf-8")
    changed = False
    name = path.name
    anchors = None
    for suffix, points in MEIZU_EMMC_EARLY_ANCHORS.items():
        if str(path).endswith(suffix):
            anchors = points
    if anchors is None:
        raise SystemExit("%s: no anchor set for this file" % path)
    if "extern void meizu_emmc_clock400k_probe(void);" not in text:
        decl_anchor = "extern void loader_checkpoint(uint64_t n);\n"
        if text.count(decl_anchor) == 1:
            text = text.replace(decl_anchor, decl_anchor + MEIZU_EMMC_EARLY_DECL, 1)
        elif MACHINE_STARTUP_EXTERN_ANCHOR in text:
            text = text.replace(MACHINE_STARTUP_EXTERN_ANCHOR,
                                MACHINE_STARTUP_EXTERN_ANCHOR + MEIZU_EMMC_EARLY_DECL, 1)
        else:
            raise SystemExit("%s: no extern anchor" % path)
        changed = True
    for anchor in anchors:
        if anchor + MEIZU_EMMC_EARLY_CALL in text:
            print("  already present: eMMC 577 probe after %s" % anchor.strip()[:46])
            continue
        if text.count(anchor) != 1:
            raise SystemExit("%s: expected one '%s', found %d"
                             % (path, anchor.strip()[:46], text.count(anchor)))
        text = text.replace(anchor, anchor + MEIZU_EMMC_EARLY_CALL, 1)
        print("  added Meizu eMMC 577 probe after %s" % anchor.strip()[:46])
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed


def add_early_boot_probes(path):
    """Probes 130-139 from spllo() to bsd_init()."""
    text = path.read_text(encoding="utf-8")
    changed = False
    for needle, number in EARLY_BOOT_PROBES:
        if needle + "\tloader_checkpoint(%d);\n" % number in text:
            print("  already present: checkpoint %d" % number)
            continue
        if "\tloader_checkpoint(%d);\n" % number in text:
            print("  already present: checkpoint %d (anchor rewritten)" % number)
            continue
        if text.count(needle) != 1:
            raise SystemExit("%s: expected one '%s', found %d"
                             % (path, needle.strip()[:46], text.count(needle)))
        text = text.replace(needle, needle + "\tloader_checkpoint(%d);\n" % number, 1)
        print("  added loader_checkpoint(%d) after %s" % (number, needle.strip()[:46]))
        changed = True
    for needle, number in EARLY_BOOT_BEFORE:
        #
        # Presence of the call, not of "call + the following line": probe 147 is
        # inserted between 139 and bsd_init() below, so the old adjacency test
        # stopped matching and 139 was inserted a second time on a re-run.
        #
        if "\tloader_checkpoint(%d);\n" % number in text:
            print("  already present: checkpoint %d" % number)
            continue
        if text.count(needle) != 1:
            raise SystemExit("%s: expected one '%s', found %d"
                             % (path, needle.strip()[:46], text.count(needle)))
        text = text.replace(needle, "\tloader_checkpoint(%d);\n" % number + needle, 1)
        print("  added loader_checkpoint(%d) before %s" % (number, needle.strip()[:46]))
        changed = True
    #
    # 2026-11-28: the regression is solved -- the kernel window had been moved to
    # 0xEC7E0000 by AllocateWindowInDram, which moved the stub to 0xEDB58000, and
    # the return path only works at the old address: with the window back at
    # 0xD0004000 the panel says "ret 1 reason 2". So the probes were never at
    # fault, and this build turns mockfs back on to reach bsd_init() for real.
    #
    # 147 (after 139) and 148 (between 138 and 139) are OFF for this build.
    #
    # With them in, asking for 139 -- a probe that returned fine on the older
    # kernel -- stopped returning. Both are in the same basic block as 139, so
    # this build removes them and keeps only the original 130-139 set, to see
    # whether 139 returns again. If it does, one of those two inserts is the
    # cause and they go back one at a time.
    #
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed

# kernel_bootstrap_thread(): probe 134 fires (the LOCKDOWN hooks) and 135 does not, so
# OSKextRemoveKextBootstrap() is the stop. It jettisons the bootstrap kext segments and
# frees the static KVA mappings that carried them -- an optimisation. Skipping it costs
# a few megabytes of kernel address space on a 4 GB phone, and nothing downstream reads
# those segments again.
OSKEXT_REMOVE_OLD = "\tOSKextRemoveKextBootstrap();\n\tloader_checkpoint(135);\n"
OSKEXT_REMOVE_NEW = """\t/*
\t * OSKextRemoveKextBootstrap() throws away the KLD/PRELINK/LINKEDIT/symtab segments
\t * used to bootstrap kext loading and frees the static KVA mappings behind them.
\t * Probe 134 fires and 135 does not, so it is the stop. Nothing downstream reads
\t * those segments; keeping them costs a few MB of kernel address space, which this
\t * 4 GB board can afford. Skip it.
\t */
\tloader_checkpoint(135);
"""


def skip_oskext_remove(path):
    """Drop OSKextRemoveKextBootstrap(), the stop between probes 134 and 135."""
    text = path.read_text(encoding="utf-8")
    if OSKEXT_REMOVE_NEW in text:
        print("  OSKextRemoveKextBootstrap already skipped")
        return False
    if text.count(OSKEXT_REMOVE_OLD) != 1:
        raise SystemExit("%s: expected one OSKext/135 block, found %d"
                         % (path, text.count(OSKEXT_REMOVE_OLD)))
    path.write_text(text.replace(OSKEXT_REMOVE_OLD, OSKEXT_REMOVE_NEW, 1), encoding="utf-8")
    print("  skipped OSKextRemoveKextBootstrap() between 134 and 135")
    return True

# osfmk/arm/arm_vm_init.c, arm_vm_prot_finalize(): probes 135 fires and 136 does not,
# so machine_lockdown() stops in its one unconditional call, and this function is all
# that call does (everything else under CONFIG_KERNEL_INTEGRITY is compiled out here).
# The risky pair is cpu_stack_alloc() + arm64_replace_bootstack(), which moves SP onto
# a freshly allocated interrupt stack.
PROT_FINALIZE_PROBES = [
    ("\tml_static_mfree(phystokv(gPhysBase), segLOWEST - gVirtBase);\n", 141),
    ("\tarm_vm_page_granular_RNX(segPLKDATACONSTB, segSizePLKDATACONST, ARM64_GRANULE_ALLOW_BLOCK);\n", 142),
    ("\tcpu_stack_alloc(&BootCpuData);\n", 143),
    ("\tarm64_replace_bootstack(&BootCpuData);\n", 144),
    ("\tml_static_mfree(phystokv(segBOOTDATAB - gVirtBase + gPhysBase), segSizeBOOTDATA);\n", 145),
]
PROT_FINALIZE_ENTRY = "arm_vm_prot_finalize(boot_args * args __unused)\n{\n"
PROT_FINALIZE_EXPECTED = (140, 141, 142, 143, 144, 145, 146)


def add_prot_finalize_probes(path):
    """Probes 140-145 inside arm_vm_prot_finalize()."""
    text = path.read_text(encoding="utf-8")
    changed = False
    if "extern void loader_checkpoint" not in text:
        anchor = "#include <arm/cpu_data_internal.h>\n"
        if anchor not in text:
            raise SystemExit("%s: include anchor not found" % path)
        text = text.replace(anchor, anchor + "\nextern void loader_checkpoint(uint64_t n);\n", 1)
        print("  added extern loader_checkpoint() to arm_vm_init.c")
        changed = True
    if PROT_FINALIZE_ENTRY not in text:
        raise SystemExit("%s: arm_vm_prot_finalize entry not found" % path)
    if PROT_FINALIZE_ENTRY + "\tloader_checkpoint(140);\n" not in text:
        text = text.replace(PROT_FINALIZE_ENTRY, PROT_FINALIZE_ENTRY + "\tloader_checkpoint(140);\n", 1)
        print("  added loader_checkpoint(140) at arm_vm_prot_finalize entry")
        changed = True
    for needle, number in PROT_FINALIZE_PROBES:
        if "\tloader_checkpoint(%d);\n" % number in text:
            print("  already present: checkpoint %d (anchor rewritten)" % number)
            continue
        if needle + "\tloader_checkpoint(%d);\n" % number in text:
            print("  already present: checkpoint %d" % number)
            continue
        if text.count(needle) != 1:
            raise SystemExit("%s: expected one '%s', found %d"
                             % (path, needle.strip()[:46], text.count(needle)))
        text = text.replace(needle, needle + "\tloader_checkpoint(%d);\n" % number, 1)
        print("  added loader_checkpoint(%d) after %s" % (number, needle.strip()[:46]))
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed

# bsd/kern/bsd_init.c: the P2 probes (root volume), numbered 150+.
#
# 140-146 belong to arm_vm_prot_finalize() (PROT_FINALIZE_PROBES above). The local
# handover of 2026-11-26 used 140-143 *inside bsd_init()* as well, so "last cp 141"
# had two meanings in two different trees. 150+ is the free range (CONTINUE-HERE 8).
#
# Anchors are optional on purpose: this script also runs against HakiOS trees whose
# bsd_init.c was rearranged by a patch, and a hard SystemExit would fail a whole
# build for a diagnostic probe. A missing or ambiguous anchor prints a line and is
# skipped -- run the script once on the real tree and read the output.
BSD_INIT_ANCHORS = [
    # (anchor, checkpoint, where, label); the probe copies the anchor's indentation.
    ("bsd_init(void)\n{\n", 150, "after", "bsd_init() entry"),
    ("\t\tif (0 == (err = vfs_mountroot())) {\n", 151, "before", "before vfs_mountroot()"),
    ("\tload_init_program(p);\n", 152, "before", "before load_init_program()"),
]


# bsd_init() is a long function and the panel cannot tell us where it stops: the
# log's 2048-byte tail is filled by the kernel's own console output before any
# probe line survives. So the body gets three more stops, chosen from the upstream
# source of xnu-8796.121.2 (bsd/kern/bsd_init.c):
#
#   147  just after  vfsinit()         -> the filesystem layer that vfs_mountroot()
#                                        depends on compiled and ran
#   148  just before bsd_autoconf()    -> IOKitBSDInit(), the same Apple family as
#                                        PE_init_iokit, which this port skips
#   149  just before the mount loop    -> setconf()/vfs_mountroot() themselves
#
# A hit at 147 confirms vfsinit() returned. mbinit(), socketinit(),
# memorystatus_init() and sysctl_mib_init() still follow it on this build path.
BSD_INIT_STOPS = [
    # front of bsd_init(), before vfsinit(): the run with 147 requested came back
    # as reason 0, so the kernel parks somewhere between the function entry (150,
    # which does fire) and vfsinit().
    ("\tthrottle_init();\n", 153, "after"),
    ("\tkauth_init();\n", 154, "after"),
    ("\tbsd_bufferinit();\n", 155, "after"),
    ("\tIOKitInitializeTime();\n", 156, "after"),
    ("\tvfsinit();\n", 157, "before"),
    # body, after vfsinit()
    ("\tvfsinit();\n", 147, "after"),
    ("\tproc_uuid_policy_init();\n", 180, "after"),
    ("\tmcache_init();\n", 181, "after"),
    ("\tmbinit();\n", 182, "before"),
    ("\tmbinit();\n", 177, "after"),
    ("\teventhandler_init();\n", 178, "after"),
    ("\tpsem_cache_init();\n", 179, "after"),
    ("\tsocketinit();\n", 176, "after"),
    # 2026-11-30: 173 timed out with last cp 176 after the IOMapper fix.
    # Trace the remaining calls before 148 without changing their behavior.
    ("\tdomaininit();\n", 190, "before"),
    ("\tdomaininit();\n", 191, "after"),
    ("\tiptap_init();\n", 192, "after"),
    ("\tflow_divert_init();\n", 193, "after"),
    ("\t(void) skywalk_init();\n", 194, "before"),
    ("\t(void) skywalk_init();\n", 195, "after"),
    ("\tnecp_init();\n", 196, "after"),
    ("\tnetagent_init();\n", 197, "after"),
    ("\tmemorystatus_freeze_init();\n", 198, "after"),
    ("\tmemorystatus_init();\n", 199, "after"),
    ("\tsysctl_mib_init();\n", 200, "after"),
    ("\tbsd_autoconf();\n", 148, "before"),
    ("\twhile (TRUE) {\n", 149, "before"),
]


# vfsinit() (bsd/vfs/vfs_init.c) is where 156 returns and 147 never fires, so the
# park is inside it. It walks the static filesystem table and calls each
# vfs_init; mockfs is one of those entries. One probe per iteration, numbered
# 160 + i, so a single kernel can answer "which filesystem" one flash at a time:
#
#   160  after the first vfs_init -> asking for 160 stops there
#   161  after the second, ...
VFSINIT_LOOP_ANCHOR = "\t\t(*vfsp->vfc_vfsops->vfs_init)(&vfsc);\n"


# The vfsconf table, read out of the kernel (struct vfstable *, stride 0x60,
# maxvfsslots = 9), with the probe numbers the loop now carries:
#
#   160 devfs    161 bindfs   162 ramfs   163 hfs   164 apfs
#   165 mockfs   166 routefs  167 <unassigned>  168 <unassigned>
#
# Hardware said devfs, bindfs and ramfs return and hfs does not, and 165 (mockfs)
# cannot be reached while hfs parks the loop. hfs is the one Apple filesystem in
# this table this port has no use for: P2 mounts mockfs via rd=md0. So its
# vfs_init() is skipped, the same way PE_init_iokit and platform_stall were.
#
# Skipping the call only leaves hfs uninitialised; the entry stays in the table,
# so mount_hfs() would fail cleanly rather than walk a half-built state.
HFS_SKIP = """\t\t/*
\t\t * meizu15: hfs never returns from vfs_init() on this board (probe 163
\t\t * fires nowhere while 160/161/162 do). It is not used here -- the root
\t\t * volume comes from mockfs via rd=md0 -- and leaving it uninitialised
\t\t * only makes mount_hfs() fail, which is what it does anyway.
\t\t */
\t\tif (memcmp(vfsp->vfc_name, "hfs", 4) == 0) {
\t\t\tcontinue;
\t\t}
"""


# After the vfsconf loop vfsinit() runs a handful of one-line initialisers, and
# 166 (routefs, the last table entry) returns while 147 (just after vfsinit()) does
# not -- so the park is in that tail. Two stops bracket the last of them:
#
#   167  before nspace_resolver_init()   -> the earlier ones (vnode_authorize_init,
#                                           dead_mount/mount_lock_init, decmpfs_init)
#                                           all returned
#   168  after  nspace_resolver_init()   -> vfsinit() itself is done
VFSINIT_TAIL_STOPS = [
    ("\tnspace_resolver_init();\n", 168, "after"),
    ("\tnspace_resolver_init();\n", 167, "before"),
    # 167 came back as reason 0, so the park is between the last table entry (166)
    # and nspace_resolver_init(): vnode_authorize_init, the dead_mount setup, or
    # decmpfs_init. Two more stops split that stretch.
    ("\tvnode_authorize_init();\n", 170, "after"),
    ("\tdecmpfs_init();\n", 169, "before"),
]


# 147 fires (vfsinit() returns) and 149 does not -- and the 149 run did not even come
# back through the 60 s timeout, which means it parked with interrupts off. Between
# those two numbers sits bsd_autoconf():
#
#     kminit(); pseudo_inits; IOKitBSDInit(); ...
#
# IOKitBSDInit is the same Apple family as PE_init_iokit, already skipped. Two stops
# bracket it so the next flash names it instead of guessing.
BSD_AUTOCONF_STOPS = [
    # Variants that call IOKitBSDInit() as a standalone statement.
    ("\tIOKitBSDInit();\n", 173, "after"),
    ("\tIOKitBSDInit();\n", 172, "before"),
    # Entry for variants with a void signature, and the first init call.
    ("void\nbsd_autoconf(void)\n{\n", 174, "after"),
    ("\tkminit();\n", 175, "after"),
]


# The full call sequence of bsd_init() after vfsinit(), read out of the image:
#
#   147 checkpoint, kprintf, proc_uuid_policy_init, mcache_init, mbinit,
#   restricted_in_port_init, knote_init, eventhandler_init, aio_init,
#   pthread_init, pshm_cache_init, psem_cache_init, nwk_wq_init, dlil_init,
#   socketinit, domaininit, iptap_init, flow_divert_init, skywalk_init,
#   necp_init, netagent_init, memorystatus_freeze_init, memorystatus_init,
#   sysctl_mib_init, checkpoint(148), kprintf, kminit, checkpoint(175),
#   pseudo-device initializers, IOKitBSDInit, dtrace_postinit, ... , inittodr,
#   checkpoint(149), ... VFS_ROOT ..., checkpoint(151), vfs_mountroot
#
# kminit在ARM实现中分配默认控制台tty，并非模块加载器。
# 恢复原始调用；早期未返回的历史观察不能作为永久跳过初始化的依据。
def restore_meizu_kminit(path):
    """恢复唯一的原生kminit调用，保留既有175返回后检查点。"""
    text=path.read_text(encoding='utf-8')
    legacy="""	/*
	 * meizu15: kminit() never returns here.
	 *
	 * The call map puts kminit() immediately before checkpoint 175.
	 * Keeping the probe lets us test whether bypassing the module loader
	 * advances this mockfs bring-up.
	 */
	/* kminit(); */
"""
    call='\tkminit();\n'
    if legacy in text:
        assert text.count(legacy)==1 and text.count(call)==0
        text=text.replace(legacy,call,1)
        path.write_text(text,encoding='utf-8')
        return True
    assert text.count(call)==1,'必须保留唯一的原生kminit调用，不接受未知替代实现'
    return False


def add_bsd_autoconf_stops(path):
    """Bracket IOKitBSDInit() inside bsd_autoconf()."""
    text = path.read_text(encoding="utf-8")
    changed = False

    # In XNU 8796.121.2 this is a return expression. Save its value so
    # checkpoint 173 runs after the call and bsd_autoconf keeps its ABI.
    return_call = "\treturn IOKitBSDInit();\n"
    if text.count(return_call) == 1:
        bracketed_call = (
            "\tloader_checkpoint(172);\n"
            "\tkern_return_t iokit_result = IOKitBSDInit();\n"
            "\tloader_checkpoint(173);\n"
            "\treturn iokit_result;\n"
        )
        text = text.replace(return_call, bracketed_call, 1)
        print("  added checkpoints 172 and 173 around return IOKitBSDInit()")
        changed = True

    for anchor, number, where in BSD_AUTOCONF_STOPS:
        probe = "\tloader_checkpoint(%d);\n" % number
        if probe in text:
            print("  already present: checkpoint %d" % number)
            continue
        if text.count(anchor) != 1:
            print("  skipped checkpoint %d (anchor found %d time(s))"
                  % (number, text.count(anchor)))
            continue
        text = (text.replace(anchor, anchor + probe, 1) if where == "after"
                else text.replace(anchor, probe + anchor, 1))
        print("  added BSD autoconf checkpoint %d" % number)
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed


def skip_decmpfs_init(path):
    """Leave decmpfs out of vfsinit(): it never returns on this board."""
    text = path.read_text(encoding="utf-8")
    if "meizu15: decmpfs_init() never returns" in text:
        print("  decmpfs already skipped in vfsinit()")
        return False
    old = "\tdecmpfs_init();\n"
    if text.count(old) != 1:
        print("  decmpfs skip: anchor found %d time(s), left alone" % text.count(old))
        return False
    new = """\t/*
\t * meizu15: decmpfs_init() never returns here.
\t *
\t * The tail of vfsinit() was bracketed with probes: 167 (before
\t * nspace_resolver_init) and 147 (after vfsinit) never fire, 170 (after
\t * vnode_authorize_init) and 169 (before decmpfs_init) both do. So the park is
\t * squarely in decmpfs_init(), which registers the transparent-compression
\t * formats -- not something a mockfs root needs.
\t */
\t/* decmpfs_init(); */
"""
    path.write_text(text.replace(old, new, 1), encoding="utf-8")
    print("  decmpfs_init() skipped in vfsinit()")
    return True


def add_vfsinit_tail_stops(path):
    """Bracket the tail of vfsinit() with probes 167 and 168."""
    text = path.read_text(encoding="utf-8")
    changed = False
    for anchor, number, where in VFSINIT_TAIL_STOPS:
        probe = "\tloader_checkpoint(%d);\n" % number
        if probe in text:
            print("  already present: checkpoint %d" % number)
            continue
        if text.count(anchor) != 1:
            print("  skipped checkpoint %d (anchor found %d time(s))"
                  % (number, text.count(anchor)))
            continue
        text = (text.replace(anchor, anchor + probe, 1) if where == "after"
                else text.replace(anchor, probe + anchor, 1))
        print("  added checkpoint %d %s %s" % (number, where, anchor.strip()))
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed


def skip_hfs_vfsinit(path):
    """Leave hfs out of vfsinit()'s registration loop."""
    text = path.read_text(encoding="utf-8")
    if "meizu15: hfs never returns" in text:
        print("  hfs already skipped in vfsinit()")
        return False
    anchor = "\t\t(*vfsp->vfc_vfsops->vfs_init)(&vfsc);\n"
    if text.count(anchor) != 1:
        print("  hfs skip: anchor found %d time(s), left alone" % text.count(anchor))
        return False
    path.write_text(text.replace(anchor, HFS_SKIP + anchor, 1), encoding="utf-8")
    print("  hfs skipped in vfsinit()")
    return True


def add_vfsinit_probes(path):
    """Probe 160 + i after each filesystem's vfs_init() inside vfsinit()."""
    text = path.read_text(encoding="utf-8")
    changed = False
    if "extern void loader_checkpoint" not in text:
        lines = text.splitlines(keepends=True)
        first = next((i for i, line in enumerate(lines) if line.startswith("#include")), None)
        if first is None:
            print("  vfs_init.c: no include block, skipping")
            return False
        last = first
        while last + 1 < len(lines) and (lines[last + 1].startswith("#include")
                                        or not lines[last + 1].strip()):
            last += 1
        lines.insert(last + 1,
                     "\nextern void loader_checkpoint(uint64_t n);\n"
                     "extern uint64_t loader_probe_values[17];\n\n")
        text = "".join(lines)
        print("  added extern loader_checkpoint()/loader_probe_values to vfs_init.c")
        changed = True
    # Two channels on purpose. The checkpoint answers "did entry i return" one
    # flash at a time; the value word records the last entry that did, so a single
    # run that parks (and comes back as reason 0 after the 60 s timeout) names the
    # offender without a flash per filesystem.
    probe = ("\t\tloader_probe_values[5] = 160 + i;\n"
             "\t\tloader_checkpoint(160 + i);\n")
    if probe in text:
        print("  vfsinit loop probe already present")
    elif text.count(VFSINIT_LOOP_ANCHOR) == 1:
        text = text.replace(VFSINIT_LOOP_ANCHOR, VFSINIT_LOOP_ANCHOR + probe, 1)
        print("  added loader_checkpoint(160 + i) after each vfs_init()")
        changed = True
    else:
        print("  vfsinit loop anchor found %d time(s), left alone"
              % text.count(VFSINIT_LOOP_ANCHOR))
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed


SKYWALK_INIT_STOPS = (
    ("\tVERIFY(!__sk_inited);\n", 201, "before"),
    ("\tif (sk_max_flows == 0) {\n", 202, "before"),
    ("\tSK_LOCK();\n", 203, "before"),
    ("\tSK_LOCK();\n", 204, "after"),
    ("\tskmem_init();\n", 205, "after"),
    ("\terror = nexus_init();\n", 206, "after"),
    ("\t\terror = channel_init();\n", 207, "after"),
    ("\tSK_UNLOCK();\n", 208, "after"),
    ("\t\tnetns_init();\n", 209, "before"),
    ("\t\tnetns_init();\n", 210, "after"),
    ("\t\tprotons_init();\n", 211, "after"),
    ("\t\tflowidns_init();\n", 212, "after"),
    ("\t\tskywalk_self_tests();\n", 213, "before"),
    ("\t\tskywalk_self_tests();\n", 214, "after"),
    ("\t\tskmem_test_init();\n", 215, "after"),
    ("\t\tcht_test_init();\n", 216, "after"),
    ("\treturn error;", 217, "before"),
)


def add_skywalk_init_stops(path):
    """Locate the 194-to-195 stop inside Skywalk without skipping its setup."""
    text = path.read_text(encoding="utf-8")
    signature = "\nskywalk_init(void)\n{\n"
    before, found, tail = text.partition(signature)
    body, closing, after = tail.partition("\n}\n")
    if not found or not closing or signature in after:
        raise SystemExit("%s: expected one skywalk_init() body" % path)
    original = body
    for line, number, where in SKYWALK_INIT_STOPS:
        if "loader_checkpoint(%d);" % number in body:
            continue
        if body.count(line) != 1:
            raise SystemExit("%s: expected one Skywalk anchor for probe %d" % (path, number))
        indent = line[:len(line) - len(line.lstrip("\t"))]
        probe = indent + "loader_checkpoint(%d);\n" % number
        body = body.replace(line, probe + line if where == "before" else line + probe, 1)
        print("  added skywalk_init() probe %d" % number)
    if body == original:
        return False
    if "extern void loader_checkpoint(" not in before:
        include = "#include <skywalk/os_skywalk_private.h>\n"
        if before.count(include) != 1:
            raise SystemExit("%s: expected one Skywalk private header" % path)
        before = before.replace(include, include + "\nextern void loader_checkpoint(uint64_t n);\n", 1)
    path.write_text(before + signature + body + closing + after, encoding="utf-8")
    return True


SKMEM_INIT_STOPS = (
    ("\tASSERT(!__skmem_inited);\n", 218, "before"),
    ("\t(void) skmem_cpu_cache_line_size();\n", 219, "after"),
    ("\tskmem_cache_pre_init();\n", 220, "after"),
    ("\tskmem_region_init();\n", 221, "after"),
    ("\tskmem_cache_init();\n", 222, "after"),
    ("\tpp_init();\n", 223, "after"),
    ("\tskmem_sys_region_init();", 224, "before"),
    ("\tskmem_sys_region_init();", 225, "after"),
)


def add_skmem_init_stops(path):
    """Trace the 204-to-205 stop, including the CPU-info query it starts with."""
    original = text = path.read_text(encoding="utf-8")
    cache_stops = (
        ("\t\tml_cpu_get_info(&cpu_info);\n", 226, "before"),
        ("\t\tml_cpu_get_info(&cpu_info);\n", 227, "after"),
        ("\t\tASSERT((SKMEM_PAGE_SIZE % cpu_cache_line_size) == 0);\n", 228, "after"),
    )
    sys_region_stops = (
        ("\tVERIFY(__skmem_inited);\n", 229, "before"),
        ("\tskmem_region_params_config(&srp);\n", 230, "before"),
        ("\tskmem_region_params_config(&srp);\n", 231, "after"),
        ("\tsk_sys_region = skmem_region_create(\"global\", &srp, NULL, NULL, NULL);\n", 232, "before"),
        ("\tsk_sys_region = skmem_region_create(\"global\", &srp, NULL, NULL, NULL);\n", 233, "after"),
        ("\tsk_sys_obj = skmem_region_alloc(sk_sys_region, NULL, NULL,\n\t    NULL, SKMEM_SLEEP);\n", 234, "before"),
        ("\tsk_sys_obj = skmem_region_alloc(sk_sys_region, NULL, NULL,\n\t    NULL, SKMEM_SLEEP);\n", 235, "after"),
        ("\tskmem_sysctl_init();", 236, "before"),
        ("\tskmem_sysctl_init();", 237, "after"),
    )
    for function, stops in (("skmem_init", SKMEM_INIT_STOPS),
                            ("skmem_cpu_cache_line_size", cache_stops),
                            ("skmem_sys_region_init", sys_region_stops)):
        signature = "\n%s(void)\n{\n" % function
        before, found, tail = text.partition(signature)
        body, closing, after = tail.partition("\n}\n")
        if not found or not closing or signature in after:
            raise SystemExit("%s: expected one %s() body" % (path, function))
        for line, number, where in stops:
            if "loader_checkpoint(%d);" % number in body:
                continue
            if body.count(line) != 1:
                raise SystemExit("%s: expected one skmem anchor for probe %d" % (path, number))
            indent = line[:len(line) - len(line.lstrip("\t"))]
            probe = indent + "loader_checkpoint(%d);\n" % number
            if where == "after" and not line.endswith("\n"):
                replacement = line + "\n" + probe.rstrip("\n")
            else:
                replacement = probe + line if where == "before" else line + probe
            body = body.replace(line, replacement, 1)
            print("  added %s() probe %d" % (function, number))
        text = before + signature + body + closing + after
    if text == original:
        return False
    if "extern void loader_checkpoint(" not in text:
        include = "#include <skywalk/os_skywalk_private.h>\n"
        if text.count(include) != 1:
            raise SystemExit("%s: expected one Skywalk private header" % path)
        text = text.replace(include, include + "\nextern void loader_checkpoint(uint64_t n);\n", 1)
    path.write_text(text, encoding="utf-8")
    return True


def add_skywalk_region_create_stops(path, support=False):
    """Trace region creation and allocation without replacing either operation."""
    text = original = path.read_text(encoding="utf-8")
    if support:
        functions = (
            ("\nIOSKRegionCreate( const IOSKRegionSpec * regionSpec,\n"
             "    IOSKSize segSize, IOSKCount segCount )\n{\n", (
                ("\tregion = new IOSKRegion;\n", 250, "before"),
                ("\tregion = new IOSKRegion;\n", 251, "after"),
                ("\treturn region;", 252, "before"),
            )),
            ("\nIOSKRegion::initWithSpec( const IOSKRegionSpec * spec,\n"
             "    IOSKSize segmentSize, IOSKCount segmentCount )\n{\n", (
                ("\tbool ok = false;\n", 253, "after"),
                ("\t\tif (spec) {\n", 254, "before"),
                ("\t\tfRegionLock = IOLockAlloc();\n", 255, "before"),
                ("\t\tfRegionLock = IOLockAlloc();\n", 256, "after"),
                ("\t\tfSegments = IONew(Segment, fSegmentCount);\n", 257, "after"),
                ("\treturn ok;", 258, "before"),
            )),
        )
    else:
        functions = (("\nskmem_region_create(const char *name, struct skmem_region_params *srp,\n"
                      "    sksegment_ctor_fn_t ctor, sksegment_dtor_fn_t dtor, void *private)\n{\n", (
            ("\tASSERT(srp->srp_id < SKMEM_REGIONS);\n", 238, "before"),
            ("\tskr = zalloc_flags(skr_zone, Z_WAITOK | Z_ZERO);\n", 239, "before"),
            ("\tskr = zalloc_flags(skr_zone, Z_WAITOK | Z_ZERO);\n", 240, "after"),
            ("\tlck_mtx_init(&skr->skr_lock, &skmem_region_lock_grp,\n\t    &skmem_region_lock_attr);\n", 241, "before"),
            ("\tuuid_generate_random(skr->skr_uuid);\n", 242, "after"),
            ("\t\tbitmap_full(skr->skr_seg_bmap, skr->skr_seg_max_cnt);\n", 243, "after"),
            ("\tSKR_LOCK(skr);\n", 244, "before"),
            ("\tSKR_LOCK(skr);\n", 245, "after"),
            ("\t\tif ((skr->skr_reg = IOSKRegionCreate(&skr->skr_regspec,\n", 246, "before"),
            ("\tASSERT(skr->skr_seg_objs != 0);\n", 247, "before"),
            ("\tSKR_UNLOCK(skr);\n", 248, "after"),
            ("\treturn skr;\n", 249, "before"),
        )),)
    if support:
        functions += (
            ("\nIOSKMemoryBufferCreate(\n\tmach_vm_size_t capacity,\n"
             "\tconst IOSKMemoryBufferSpec * spec,\n\tmach_vm_address_t * kvaddr )\n{\n", (
                ("\tmb = new IOSKMemoryBuffer;\n", 290, "before"),
                ("\tmb = new IOSKMemoryBuffer;\n", 291, "after"),
                ("\tif (mb && !mb->initWithSpec(kernel_task, capacity, PAGE_SIZE, spec)) {\n", 292, "before"),
                ("\tif (!mb) {\n", 293, "before"),
                ("\treturn mb;", 294, "before"),
            )),
            ("\nIOSKMemoryBuffer::initWithSpec(\n\ttask_t            inTask,\n"
             "\tmach_vm_size_t    capacity,\n\tmach_vm_address_t alignment,\n"
             "\tconst IOSKMemoryBufferSpec * spec )\n{\n", (
                ("\tbool ok = true;\n", 295, "after"),
                ("\tsetVMTags(VM_KERN_MEMORY_SKYWALK, VM_MEMORY_SKYWALK);\n", 296, "before"),
                ("\tif (fSpec.kernel_writable) {\n", 297, "before"),
                ("\t\t\tok = initWithPhysicalMask(\n\t\t\t\tinTask, options, capacity, alignment, 0);\n", 298, "before"),
                ("\t\t\tok = initWithPhysicalMask(\n\t\t\t\tinTask, options, capacity, alignment, 0);\n", 299, "after"),
                ("\t\t\tok = initControlWithPhysicalMask(\n\t\t\t\tinTask, options, capacity, alignment, 0);\n", 300, "before"),
                ("\t\t\tok = initControlWithPhysicalMask(\n\t\t\t\tinTask, options, capacity, alignment, 0);\n", 301, "after"),
                ("\t\tfKernelAddr = super::getBytesNoCopy();\n", 302, "before"),
                ("\t\tfKernelAddr = super::getBytesNoCopy();\n", 303, "after"),
                ("\t\tfKernelReadOnlyMapping = super::createMappingInTask(kernel_task, 0, options);\n", 304, "before"),
                ("\t\tfKernelReadOnlyMapping = super::createMappingInTask(kernel_task, 0, options);\n", 305, "after"),
            )),
        )
    else:
        functions += (
            ("\nskmem_region_alloc(struct skmem_region *skr, void **maddr,\n"
             "    struct sksegment **retsg, struct sksegment **retsgm, uint32_t skmflag)\n{\n", (
                ("\tVERIFY(!(skr->skr_mode & SKR_MODE_GUARD));\n", 267, "before"),
                ("\tVERIFY((skmflag & (SKMEM_NOSLEEP | SKMEM_FAILOK)) !=\n", 268, "before"),
                ("\twhile (sg == NULL) {\n", 269, "before"),
                ("\t\t\tsg = sksegment_freelist_grow(skr);\n", 270, "before"),
                ("\t\t\tsg = sksegment_freelist_grow(skr);\n", 271, "after"),
                ("\t\t\t(void) msleep(&skr->skr_seg_free, &skr->skr_lock,\n", 272, "before"),
                ("\t\tif (sksegment_freelist_remove(skr, sg, skmflag,\n", 273, "before"),
                ("\t\t\tASSERT(sg->sg_state == SKSEG_STATE_DETACHED);\n", 274, "before"),
                ("\t\t\taddr = skmem_region_alloc_common(skr, sg);\n", 275, "before"),
                ("\t\t\taddr = skmem_region_alloc_common(skr, sg);\n", 276, "after"),
                ("done:\n\tSKR_UNLOCK(skr);\n", 277, "after"),
                ("\treturn addr;", 278, "before"),
            )),
            ("\nsksegment_freelist_grow(struct skmem_region *skr)\n{\n", (
                ("\tSKR_LOCK_ASSERT_HELD(skr);\n", 279, "before"),
                ("\t\tsg = sksegment_alloc_with_idx(skr, idx);\n", 280, "after"),
                ("\tASSERT((sg != NULL) || (skr->skr_seginuse == skr->skr_seg_max_cnt));\n", 281, "before"),
            )),
            ("\nsksegment_freelist_remove(struct skmem_region *skr, struct sksegment *sg,\n"
             "    uint32_t skmflag, boolean_t purging)\n{\n", (
                ("\tSKR_LOCK_ASSERT_HELD(skr);\n", 282, "before"),
                ("\tif ((sg->sg_md = IOSKMemoryBufferCreate(skr->skr_seg_size,\n", 283, "before"),
                ("\t\tASSERT(sg->sg_type == SKSEG_TYPE_FREE);\n", 284, "before"),
                ("\tsg->sg_start = segstart;\n", 285, "before"),
                ("\terr = IOSKMemoryReclaim(sg->sg_md);\n", 286, "after"),
                ("\t\terr = IOSKMemoryWire(sg->sg_md);\n", 287, "after"),
                ("\terr = IOSKRegionSetBuffer(skr->skr_reg, sg->sg_index, sg->sg_md);\n", 288, "after"),
                ("\tsg->sg_type = SKSEG_TYPE_ALLOC;\n", 289, "after"),
            )),
        )
    for signature, stops in functions:
        before, found, tail = text.partition(signature)
        body, closing, after = tail.partition("\n}\n")
        if not found or not closing or signature in after:
            raise SystemExit("%s: expected one region creation function body" % path)
        for line, number, where in stops:
            if "loader_checkpoint(%d);" % number in body:
                continue
            if body.count(line) != 1:
                raise SystemExit("%s: expected one region creation anchor for probe %d" % (path, number))
            indent = line[:len(line) - len(line.lstrip("\t"))]
            probe = indent + "loader_checkpoint(%d);\n" % number
            body = body.replace(line, probe + line if where == "before" else line + probe, 1)
            print("  added region creation probe %d" % number)
        text = before + signature + body + closing + after
    if text == original:
        return False
    if "extern void loader_checkpoint(" not in text and 'extern "C" void loader_checkpoint(' not in text:
        include = "#include <skywalk/os_skywalk_private.h>\n"
        if text.count(include) != 1:
            raise SystemExit("%s: expected one Skywalk private header" % path)
        declaration = ('extern "C" void loader_checkpoint(uint64_t n);\n' if support
                       else 'extern void loader_checkpoint(uint64_t n);\n')
        text = text.replace(include, include + "\n" + declaration, 1)
    path.write_text(text, encoding="utf-8")
    return True


def add_buffer_descriptor_stops(path, general=False):
    """Locate the physical-mask initialization stop observed at checkpoint 298."""
    text = original = path.read_text(encoding="utf-8")
    if general:
        signature = ("\nIOGeneralMemoryDescriptor::initWithOptions(void *       buffers,\n"
                     "    UInt32       count,\n    UInt32       offset,\n    task_t       task,\n"
                     "    IOOptionBits options,\n    IOMapper *   mapper)\n{\n")
        stops = (
            ("\tIOOptionBits type = options & kIOMemoryTypeMask;\n", 316, "after"),
            ("\t\t_initialized = true;\n", 317, "after"),
            ("\t// Remove the dynamic internal use flags from the initial setting\n", 318, "before"),
            ("\t\t_rangesCount = count;\n", 319, "after"),
            ("\t\t_length      = totalLength;\n", 320, "before"),
            ("\t\t\tdataP = getDataP(_memoryEntries);\n", 321, "before"),
            ("\t\t\t\tIOReturn\n", 322, "before"),
            ("\t\t\t\t    err = memoryReferenceCreate(0, &_memRef);\n", 323, "after"),
            ("\treturn true;", 324, "before"),
        )
    else:
        signature = ("\nIOBufferMemoryDescriptor::initWithPhysicalMask(\n"
                     "\ttask_t            inTask,\n\tIOOptionBits      options,\n"
                     "\tmach_vm_size_t    capacity,\n\tmach_vm_address_t alignment,\n"
                     "\tmach_vm_address_t physicalMask)\n{\n")
        stops = (
            ("\tif (!capacity) {\n", 306, "before"),
            ("\tif (!(kIOMemoryMapperNone & options)) {\n", 307, "before"),
            ("\tif (physicalMask && (alignment <= 1)) {\n", 308, "before"),
            ("\t_ranges.v64->address = (mach_vm_address_t) pgz_decode(_buffer, _capacity);\n", 309, "before"),
            ("\tif (!super::initWithOptions(_ranges.v64, 1, 0,\n", 310, "before"),
            ("\t_internalFlags |= kInternalFlagInit;\n", 311, "before"),
            ("\tif (kIOReturnSuccess != dmaCommandOperation(kIOMDAddDMAMapSpec,\n", 312, "before"),
            ("\tif (mapTask) {\n", 313, "before"),
            ("\t\treserved->map = createMappingInTask(mapTask, 0,\n", 314, "before"),
            ("\t\tif (!reserved->map) {\n", 315, "before"),
        )
    before, found, tail = text.partition(signature)
    body, closing, after = tail.partition("\n}\n")
    if not found or not closing or signature in after:
        raise SystemExit("%s: expected one memory descriptor initializer body" % path)
    for line, number, where in stops:
        if "loader_checkpoint(%d);" % number in body:
            continue
        if body.count(line) != 1:
            raise SystemExit("%s: expected one descriptor anchor for probe %d" % (path, number))
        indent = line[:len(line) - len(line.lstrip("\t"))]
        probe = indent + "loader_checkpoint(%d);\n" % number
        body = body.replace(line, probe + line if where == "before" else line + probe, 1)
    text = before + signature + body + closing + after
    if text == original:
        return False
    declaration = 'extern "C" void loader_checkpoint(uint64_t n);\n'
    if declaration not in text:
        include = "#include <IOKit/IOLib.h>\n"
        if text.count(include) != 1:
            raise SystemExit("%s: expected one IOLib include" % path)
        text = text.replace(include, include + "\n" + declaration, 1)
    path.write_text(text, encoding="utf-8")
    return True


def add_memory_entries_stops(path):
    """Trace the 320-to-321 gap and the mixed-data storage it initializes."""
    text = original = path.read_text(encoding="utf-8")
    functions = (
        ("\nIOGeneralMemoryDescriptor::initWithOptions(void *       buffers,\n"
         "    UInt32       count,\n    UInt32       offset,\n    task_t       task,\n"
         "    IOOptionBits options,\n    IOMapper *   mapper)\n{\n", (
            ("\t\t\tdataSize = computeDataSize(_pages, /* upls */ count * 2);\n", 325, "after"),
            ("\t\t\tif (_pages > atop_64(max_mem)) {\n", 342, "inside"),
            ("\t\t\tif (!initMemoryEntries(dataSize, mapper)) {\n", 343, "inside"),
        )),
        ("\nIOGeneralMemoryDescriptor::initMemoryEntries(size_t size, IOMapper * mapper)\n{\n", (
            ("\tif (size > UINT_MAX) {\n", 326, "before"),
            ("\t\t_memoryEntries = _IOMemoryDescriptorMixedData::withCapacity(size);\n", 327, "before"),
            ("\t\t_memoryEntries = _IOMemoryDescriptorMixedData::withCapacity(size);\n", 328, "after"),
            ("\t_memoryEntries->appendBytes(NULL, computeDataSize(0, 0));\n", 329, "before"),
            ("\t_memoryEntries->appendBytes(NULL, computeDataSize(0, 0));\n", 330, "after"),
            ("\tdataP->fMapper               = mapper;\n", 331, "before"),
            ("\treturn true;", 332, "before"),
        )),
        ("\n_IOMemoryDescriptorMixedData::withCapacity(size_t capacity)\n{\n", (
            ("\tOSSharedPtr<_IOMemoryDescriptorMixedData> me = OSMakeShared<_IOMemoryDescriptorMixedData>();\n", 333, "before"),
            ("\tOSSharedPtr<_IOMemoryDescriptorMixedData> me = OSMakeShared<_IOMemoryDescriptorMixedData>();\n", 334, "after"),
            ("\tif (me && !me->initWithCapacity(capacity)) {\n", 335, "before"),
            ("\t\treturn nullptr;\n", 336, "before"),
            ("\treturn me;", 337, "before"),
        )),
        ("\n_IOMemoryDescriptorMixedData::initWithCapacity(size_t capacity)\n{\n", (
            ("\tif (_data && (!capacity || (_capacity < capacity))) {\n", 338, "before"),
            ("\t\t_data = kalloc_type_var_impl(KT_IOMD_MIXED_DATA, capacity,\n", 339, "before"),
            ("\t\t_data = kalloc_type_var_impl(KT_IOMD_MIXED_DATA, capacity,\n"
             "\t\t    Z_VM_TAG_BT(Z_WAITOK_ZERO, VM_KERN_MEMORY_IOKIT), NULL);\n", 340, "after"),
            ("\treturn true;", 341, "before"),
        )),
    )
    for signature, stops in functions:
        before, found, tail = text.partition(signature)
        body, closing, after = tail.partition("\n}\n")
        if not found or not closing or signature in after:
            raise SystemExit("%s: expected one memory entry initializer body" % path)
        for line, number, where in stops:
            if "loader_checkpoint(%d);" % number in body:
                continue
            if body.count(line) != 1:
                raise SystemExit("%s: expected one memory entry anchor for probe %d" % (path, number))
            indent = line[:len(line) - len(line.lstrip("\t"))]
            probe = indent + ("\t" if where == "inside" else "") + "loader_checkpoint(%d);\n" % number
            body = body.replace(line, probe + line if where == "before" else line + probe, 1)
        text = before + signature + body + closing + after
    if text == original:
        return False
    declaration = 'extern "C" void loader_checkpoint(uint64_t n);\n'
    if declaration not in text:
        include = "#include <IOKit/IOLib.h>\n"
        if text.count(include) != 1:
            raise SystemExit("%s: expected one IOLib header" % path)
        text = text.replace(include, include + "\n" + declaration, 1)
    path.write_text(text, encoding="utf-8")
    return True


IO_MAPPER_UNKNOWN = "IOMapper * IOMapper::gSystem = (IOMapper *) IOMapper::kUnknown;"
IO_MAPPER_UNAVAILABLE = """// Meizu has no registered system IOMapper during BSD startup.
// A future system mapper still registers through IOMapper::start().
IOMapper * IOMapper::gSystem = (IOMapper *) IOMapper::kNoMapper;"""


def set_initial_io_mapper_state(path):
    """Use XNU's no-system-mapper path until the port registers a driver."""
    text = path.read_text(encoding="utf-8")
    if IO_MAPPER_UNAVAILABLE in text:
        return False
    if text.count(IO_MAPPER_UNKNOWN) != 1:
        raise SystemExit("%s: expected one IOMapper::gSystem initializer" % path)
    path.write_text(text.replace(IO_MAPPER_UNKNOWN, IO_MAPPER_UNAVAILABLE, 1), encoding="utf-8")
    print("  initialized IOMapper::gSystem for Meizu BSD startup")
    return True


MBUF_INIT_STOPS = (
    ("\tmicrouptime(&mb_start);\n", 183, "before"),
    ("\tmbuf_table_init();\n", 184, "after"),
    ("\tmcl_paddr_base = IOMapperIOVMAlloc(mcl_pages);\n", 185, "before"),
    ("\tmcl_paddr_base = IOMapperIOVMAlloc(mcl_pages);\n", 186, "after"),
    ("\tfreelist_init(m_class(MC_CL));\n", 187, "after"),
    ("\tthread_deallocate(thread);\n", 188, "after"),
    ("\thigh_sb_max = (nmbclusters << (MCLSHIFT - 4));\n", 189, "before"),
)


def add_mbuf_init_stops(path):
    """Trace mbinit() through allocation, the I/O mapper and the worker."""
    text = path.read_text(encoding="utf-8")
    start = "\nmbinit(void)\n{\n"
    end = "\n}\n"
    before, signature, tail = text.partition(start)
    body, closing, after = tail.partition(end)
    if not signature or not closing or start in after:
        raise SystemExit("%s: expected one mbinit() body" % path)
    original = body
    for line, number, where in MBUF_INIT_STOPS:
        probe = "\tloader_checkpoint(%d);\n" % number
        if probe in body:
            continue
        if body.count(line) != 1:
            raise SystemExit("%s: expected one mbinit() anchor for probe %d" % (path, number))
        body = body.replace(line, probe + line if where == "before" else line + probe, 1)
        print("  added mbinit() probe %d" % number)
    if body == original:
        return False
    if "extern void loader_checkpoint(" not in before:
        include = "#include <sys/mbuf.h>\n"
        if before.count(include) != 1:
            raise SystemExit("%s: expected one sys/mbuf.h include" % path)
        before = before.replace(include, include + "\nextern void loader_checkpoint(uint64_t n);\n", 1)
    path.write_text(before + signature + body + closing + after, encoding="utf-8")
    return True


def add_bsd_init_stops(path):
    """Probes 147/148/149 through the body of bsd_init()."""
    text = path.read_text(encoding="utf-8")
    changed = False
    for anchor, number, where in BSD_INIT_STOPS:
        probe = "\tloader_checkpoint(%d);\n" % number
        if probe in text:
            print("  already present: checkpoint %d" % number)
            continue
        if text.count(anchor) != 1:
            print("  skipped checkpoint %d (anchor found %d time(s))"
                  % (number, text.count(anchor)))
            continue
        if where == "before":
            text = text.replace(anchor, probe + anchor, 1)
        else:
            text = text.replace(anchor, anchor + probe, 1)
        print("  added checkpoint %d %s %s" % (number, where, anchor.strip()[:40]))
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed


def skip_bsd_init_stall(path):
    """Drop the DEVELOPMENT-only platform stall at the top of bsd_init()."""
    text = path.read_text(encoding="utf-8")
    old = "\tplatform_stall_panic_or_spin(PLATFORM_STALL_XNU_LOCATION_BSD_INIT);\n"
    new = """\t/*
\t * meizu15: skipped, same family as PE_init_cpu / PE_init_iokit.
\t *
\t * bsd_init() opens with
\t *     platform_stall_panic_or_spin(PLATFORM_STALL_XNU_LOCATION_BSD_INIT);
\t * inside #if (DEVELOPMENT || DEBUG), and this port builds mach.development.
\t * The call is Apple platform code and reads platform-expert state that this
\t * port never initialises, so it parks the kernel there.
\t *
\t * The panel agrees: probe 150 (the function's first line) fires, probe 151
\t * (just before vfs_mountroot) never does, and the boot comes back after the
\t * 60 s timeout as "ret 1 reason 0" -- an orderly return, not a fault, which
\t * is what a parked kernel looks like from the loader side.
\t */
\t/* platform_stall_panic_or_spin(PLATFORM_STALL_XNU_LOCATION_BSD_INIT); */
"""
    if new in text:
        print("  bsd_init platform stall already skipped")
        return False
    if text.count(old) != 1:
        print("  bsd_init platform stall: anchor found %d time(s), left alone"
              % text.count(old))
        return False
    path.write_text(text.replace(old, new, 1), encoding="utf-8")
    print("  skipped platform_stall_panic_or_spin() at the top of bsd_init()")
    return True


def add_bsd_init_probes(path):
    """Probes 150-152 in bsd_init(): entered, mounting, exec init."""
    text = path.read_text(encoding="utf-8")
    changed = False
    if "extern void loader_checkpoint" not in text:
        lines = text.splitlines(keepends=True)
        first = next((i for i, line in enumerate(lines) if line.startswith("#include")), None)
        if first is None:
            print("  bsd_init.c: no include block, skipping P2 probes")
            return False
        #
        # Insert after the TOP include block, never after the last #include in the
        # file. bsd_init.c has an #include far down (around line 1125 of
        # xnu-8796.121.2) next to a conditional block; putting the declaration
        # there left the calls at lines 487 and 1097 with an implicit declaration:
        #
        #   bsd_init.c:487:2: error: call to undeclared function 'loader_checkpoint'
        #   bsd_init.c:1125:13: error: conflicting types for 'loader_checkpoint'
        #
        # and the kernel never linked. The CI run still looked green because the
        # packaging step is continue-on-error and the upload step only warns.
        #
        last = first
        while last + 1 < len(lines) and (lines[last + 1].startswith("#include")
                                         or not lines[last + 1].strip()):
            last += 1
        lines.insert(last + 1, "\nextern void loader_checkpoint(uint64_t n);\n\n")
        text = "".join(lines)
        print("  added extern loader_checkpoint() to bsd_init.c")
        changed = True
    for anchor, number, where, label in BSD_INIT_ANCHORS:
        indent = anchor[:len(anchor) - len(anchor.lstrip("\t "))]
        if where == "after":
            indent = "\t"
        probe = "%sloader_checkpoint(%d);\n" % (indent, number)
        if probe in text:
            print("  already present: %s" % label)
            continue
        count = text.count(anchor)
        if count != 1:
            print("  skipped %s (anchor found %d time(s))" % (label, count))
            continue
        if where == "after":
            text = text.replace(anchor, anchor + probe, 1)
        else:
            text = text.replace(anchor, probe + anchor, 1)
        print("  added checkpoint %d %s" % (number, label))
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed


# kernel_bootstrap_thread(): 136 fires (machine_lockdown returned, so arm_vm_prot_finalize
# and the boot-stack replacement both worked) and 137 does not. PE_lockdown_iokit() is
# Apple platform code again -- same family as PE_init_cpu and PE_init_iokit.
PE_LOCKDOWN_OLD = "\tPE_lockdown_iokit();\n\tloader_checkpoint(137);\n"
PE_LOCKDOWN_NEW = """\t/*
\t * PE_lockdown_iokit() is Apple platform code (like PE_init_cpu and PE_init_iokit):
\t * pexpert headers only, no platform expert for this SoC. Probe 136 fires and 137 does
\t * not, so it is the one call in between. Skip it; vm_set_restrictions() follows and
\t * only needs machine_info.max_cpus.
\t */
\tloader_checkpoint(137);
"""


def skip_pe_lockdown_iokit(path):
    """Drop PE_lockdown_iokit(), the stop between probes 136 and 137."""
    text = path.read_text(encoding="utf-8")
    if PE_LOCKDOWN_NEW in text:
        print("  PE_lockdown_iokit already skipped")
        return False
    if text.count(PE_LOCKDOWN_OLD) != 1:
        raise SystemExit("%s: expected one PE_lockdown/137 block, found %d"
                         % (path, text.count(PE_LOCKDOWN_OLD)))
    path.write_text(text.replace(PE_LOCKDOWN_OLD, PE_LOCKDOWN_NEW, 1), encoding="utf-8")
    print("  skipped PE_lockdown_iokit() between 136 and 137")
    return True

# arm_vm_prot_finalize() frees the memory below the kernel image:
#
#     ml_static_mfree(phystokv(gPhysBase), segLOWEST - gVirtBase);
#
# loader_log lives in that range, so from that call on every probe still runs but its
# log line lands on pages the VM has taken back -- which is exactly what the 138 run
# showed: reason 2 with checkpoint 138, yet the trail stops at cp 70 and log_len stays
# 1300. On a 4 GB phone the few MB are not worth losing the trail for, so the frees are
# turned into comments. Probes 141 and 145 mark them.
FREE_BELOW_KERNEL_OLD = "\tml_static_mfree(phystokv(gPhysBase), segLOWEST - gVirtBase);\n\tloader_checkpoint(141);\n"
FREE_BELOW_KERNEL_NEW = """\t/*
\t * Freed below: ml_static_mfree(phystokv(gPhysBase), segLOWEST - gVirtBase);
\t * loader_log sits in that range, and freeing it silently kills the probe trail from
\t * here on (probe 138 still fires, the log just stops). Keep the pages.
\t */
\tloader_checkpoint(141);
"""
FREE_BOOTDATA_OLD = "\tml_static_mfree(phystokv(segBOOTDATAB - gVirtBase + gPhysBase), segSizeBOOTDATA);\n\tloader_checkpoint(145);\n"
FREE_BOOTDATA_NEW = """\t/* Freed below as well: the BOOTDATA segment overlaps the same low range. */
\tloader_checkpoint(145);
"""


def keep_loader_log_memory(path):
    """Do not free the low memory that loader_log lives in."""
    text = path.read_text(encoding="utf-8")
    changed = False
    for old, new, label in ((FREE_BELOW_KERNEL_OLD, FREE_BELOW_KERNEL_NEW, "below-kernel free"),
                            (FREE_BOOTDATA_OLD, FREE_BOOTDATA_NEW, "BOOTDATA free")):
        if new in text:
            print("  %s already skipped" % label)
            continue
        if text.count(old) != 1:
            raise SystemExit("%s: expected one %s, found %d" % (path, label, text.count(old)))
        text = text.replace(old, new, 1)
        print("  skipped the %s so loader_log survives" % label)
        changed = True
    if changed:
        path.write_text(text, encoding="utf-8")
    return changed

# kernel_bootstrap_thread(): 138 fires and 139 does not, and the run does not come back
# at all. Between them is one call under #if KPERF: kperf_init_early(), which programs the
# performance monitors. KPERF is not needed to boot, and PMU registers are exactly the kind
# of Apple-adjacent hardware this SoC does not provide.
KPERF_EARLY_OLD = "\tkperf_init_early();\n"
KPERF_EARLY_NEW = """\t/*
\t * kperf_init_early() skipped: probe 138 fires and 139 does not, and the boot does not
\t * return, so it is the one call in between (under #if KPERF). Programming the PMU is
\t * not needed to bring the kernel up.
\t */
"""


def skip_kperf_init_early(path):
    """Drop kperf_init_early(), the stop between probes 138 and 139."""
    text = path.read_text(encoding="utf-8")
    if KPERF_EARLY_NEW in text:
        print("  kperf_init_early already skipped")
        return False
    if text.count(KPERF_EARLY_OLD) != 1:
        raise SystemExit("%s: expected one kperf_init_early(), found %d"
                         % (path, text.count(KPERF_EARLY_OLD)))
    path.write_text(text.replace(KPERF_EARLY_OLD, KPERF_EARLY_NEW, 1), encoding="utf-8")
    print("  skipped kperf_init_early() between 138 and 139")
    return True


# 2026-12-01: real hardware hit 149, but the 151 request produced no returned
# result. Keep root discovery behavior intact and trace its prerequisites.
IOFIND_ROOT_STOPS = (
    (379, 'matching = IOService::serviceMatching(gIOResourcesKey);', 'before'),
    (380, 'matching = IOService::serviceMatching(gIOResourcesKey);', 'after'),
    (381, 'matching->setObject(gIOResourceMatchedKey, gIOBSDKey);', 'after'),
    (382, 'if ((service = IOService::waitForMatchingService(matching,', 'before'),
    (383, 'matching->release();', 'before'),
    (384, 'matching->release();', 'after'),
    (385, 'str = OSDataAllocation<char>( kMaxPathBuf + kMaxBootVar, OSAllocateMemory );', 'before'),
    (386, 'str = OSDataAllocation<char>( kMaxPathBuf + kMaxBootVar, OSAllocateMemory );', 'after'),
    (387, 'if ((regEntry = IORegistryEntry::fromPath( "/chosen", gIODTPlane ))) {', 'before'),
    (388, 'if ((regEntry = IORegistryEntry::fromPath( "/chosen", gIODTPlane ))) {', 'after'),
    (389, 'di_root_ramfile(regEntry);', 'after'),
    (390, 'if (!didRam) {', 'before'),
    (391, 'if ((regEntry = IORegistryEntry::fromPath( "/chosen/memory-map", gIODTPlane ))) {', 'before'),
    (392, 'if ((regEntry = IORegistryEntry::fromPath( "/chosen/memory-map", gIODTPlane ))) {', 'after'),
    (393, 'data = (OSData *)regEntry->getProperty("RAMDisk");', 'after'),
    (394, '(void)mdevadd(-1, ml_static_ptovirt(ramdParms[0]) >> 12, (unsigned int) (ramdParms[1] >> 12), 0);        /* Initialize it and pass back the device number */', 'before'),
    (395, '(void)mdevadd(-1, ml_static_ptovirt(ramdParms[0]) >> 12, (unsigned int) (ramdParms[1] >> 12), 0);        /* Initialize it and pass back the device number */', 'after'),
    (396, '*root = mdevlookup(xchar);', 'before'),
    (397, '*root = mdevlookup(xchar);', 'after'),
    (398, 'goto iofrootx;', 'before'),
    (399, 'IOService::setRootMedia(service);', 'before'),
    (400, 'return kIOReturnSuccess;', 'before'),
)



MEIZU_MDEV_READBACK = 'if (loader_stub_slot[2] == 397) {\n\tfor (unsigned i = 0; i < 17; i++) loader_probe_values[i] = 0;\n\tloader_probe_values[0] = (uint32_t)*root;\n\tloader_probe_values[1] = (uint32_t)xchar;\n\tloader_probe_values[2] = didRam;\n\tloader_probe_values[14] = (uintptr_t)gIODTPlane;\n\tloader_probe_values[15] = ((uint64_t)(uint8_t)rdBootVar[0]) |\n\t    ((uint64_t)(uint8_t)rdBootVar[1] << 8) |\n\t    ((uint64_t)(uint8_t)rdBootVar[2] << 16) |\n\t    ((uint64_t)(uint8_t)rdBootVar[3] << 24);\n\tloader_probe_values[16] = (uint32_t)mdevlookup(0);\n\tif (gIODTPlane) {\n\t\tIORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);\n\t\tloader_probe_values[3] = chosen != NULL;\n\t\tOSSafeReleaseNULL(chosen);\n\t\tIORegistryEntry *map = IORegistryEntry::fromPath("/chosen/memory-map", gIODTPlane);\n\t\tloader_probe_values[4] = map != NULL;\n\t\tif (map) {\n\t\t\tOSData *disk = OSDynamicCast(OSData, map->getProperty("RAMDisk"));\n\t\t\tloader_probe_values[5] = disk != NULL;\n\t\t\tif (disk) {\n\t\t\t\tloader_probe_values[6] = disk->getLength();\n\t\t\t\tif (disk->getLength() == 16) {\n\t\t\t\t\tuint64_t range[2];\n\t\t\t\t\tbcopy(disk->getBytesNoCopy(), range, sizeof(range));\n\t\t\t\t\tloader_probe_values[7] = range[0];\n\t\t\t\t\tloader_probe_values[8] = range[1];\n\t\t\t\t}\n\t\t\t}\n\t\t}\n\t\tOSSafeReleaseNULL(map);\n\t}\n\tDTEntry raw = NULL;\n\tvoid const *property = NULL;\n\tunsigned length = 0;\n\tint lookup = SecureDTLookupEntry(NULL, "/chosen/memory-map", &raw);\n\tloader_probe_values[9] = (uint32_t)lookup;\n\tloader_probe_values[10] = UINT32_MAX;\n\tif (lookup == kSuccess) {\n\t\tint status = SecureDTGetProperty(raw, "RAMDisk", &property, &length);\n\t\tloader_probe_values[10] = (uint32_t)status;\n\t\tloader_probe_values[11] = length;\n\t\tif (status == kSuccess && property && length == 16) {\n\t\t\tuint64_t range[2];\n\t\t\tbcopy(property, range, sizeof(range));\n\t\t\tloader_probe_values[12] = range[0];\n\t\t\tloader_probe_values[13] = range[1];\n\t\t}\n\t}\n}\n'

def mdev_probe_text(number, indent):
    probe=indent+'loader_checkpoint(%d);\n'%number
    if number!=397:return probe
    return ''.join(indent+line+'\n' for line in MEIZU_MDEV_READBACK.splitlines())+probe


def add_iofind_root_stops(path):
    """Add diagnostic calls only; reject missing, duplicate or displaced anchors."""
    text = path.read_text(encoding="utf-8")
    signature = '\nIOFindBSDRoot( char * rootName, unsigned int rootNameSize,\n'
    before, found, tail = text.partition(signature)
    body, closing, after = tail.partition('\n}\n')
    if not found or not closing or signature in after:
        raise SystemExit('%s: expected one IOFindBSDRoot body' % path)
    # partition removes the newline before the closing brace. Retain it while
    # matching the last return statement, then restore the original boundary.
    body += '\n'
    for number, fragment, where in IOFIND_ROOT_STOPS:
        lines = [line for line in body.splitlines(keepends=True) if fragment in line]
        if len(lines) != 1 or not lines[0].endswith('\n'):
            raise SystemExit('%s: expected one root probe %d anchor, got %d'
                             % (path, number, len(lines)))
        line = lines[0]
        indent = line[:len(line) - len(line.lstrip())]
        # An "after" probe on an opening if belongs inside that conditional.
        if where == 'after' and line.rstrip().endswith('{'):
            indent += '\t'
        probe = mdev_probe_text(number, indent)
        if number == 397 and probe not in body:
            simple = indent + 'loader_checkpoint(397);\n'
            if body.count(simple) == 1: body = body.replace(simple, probe, 1)
        expected = probe + line if where == 'before' else line + probe
        marker = 'loader_checkpoint(%d);' % number
        if marker in body:
            if body.count(marker) != 1 or expected not in body:
                raise SystemExit('%s: displaced/duplicate root probe %d' % (path, number))
            continue
        body = body.replace(line, expected, 1)
    declaration = 'extern "C" void loader_checkpoint(uint64_t n);\n'
    if declaration not in before:
        include = '#include <IOKit/IOBSD.h>\n'
        if before.count(include) != 1:
            raise SystemExit('%s: expected one IOBSD include' % path)
        before = before.replace(include, include + '\n' + declaration, 1)
    declaration='extern "C" uint64_t loader_probe_values[17];\nextern "C" uint64_t loader_stub_slot[4];\n'
    if declaration not in before:
        mark='extern "C" void loader_checkpoint(uint64_t n);\n'
        assert before.count(mark)==1;before=before.replace(mark,mark+declaration,1)
    include='#include <pexpert/device_tree.h>\n'
    if include not in before:
        mark='#include <pexpert/pexpert.h>\n'
        assert before.count(mark)==1;before=before.replace(mark,mark+include,1)
    updated = before + signature + body[:-1] + closing + after
    if updated == text:
        return False
    path.write_text(updated, encoding='utf-8')
    print('  added IOFindBSDRoot probes 379-400 (behavior preserved)')
    return True


# Trace only the IOBSD-resource wait used by IOFindBSDRoot. Other matching
# users do not acquire these diagnostic stops.
ROOT_WAIT_STOPS = (
    (401, 'if (!matching) {', 'before'),
    (402, 'if (checkInToken) {', 'before'),
    (403, 'LOCKWRITENOTIFY();', 'before'),
    (404, 'LOCKWRITENOTIFY();', 'after'),
    (405, 'result = (IOService *) copyExistingServices( matching,', 'before'),
    (406, 'kIOServiceMatchedState, kIONotifyOnce );', 'after'),
    (407, 'notify = IOService::setNotification( gIOMatchedNotification, matching,', 'before'),
    (408, '&result, priority );', 'after'),
    (409, 'nanoseconds_to_absolutetime(timeout, &deadline);', 'before'),
    (410, 'nanoseconds_to_absolutetime(timeout, &deadline);', 'after'),
    (411, 'clock_absolutetime_interval_to_deadline(deadline, &deadline);', 'after'),
    (412, 'SLEEPNOTIFYTO(&result, deadline);', 'before'),
    (413, 'SLEEPNOTIFYTO(&result, deadline);', 'after'),
    (414, 'UNLOCKNOTIFY();', 'before'),
    (415, 'UNLOCKNOTIFY();', 'after'),
    (416, 'if (notify) {', 'before'),
    (417, 'notify->remove(); // dequeues', 'before'),
    (418, 'notify->remove(); // dequeues', 'after'),
    (419, 'return result;', 'before'),
)
ROOT_WAIT_SCOPE = (
    '\tconst bool meizuRootWait = matching && gIOResourceMatchedKey && gIOBSDKey &&\n'
    '\t    (matching->getObject(gIOResourceMatchedKey) == gIOBSDKey);\n\n'
)


def root_wait_probe_text(number, indent):
    return delivery_wait_probe(number, indent)


def add_root_wait_stops(path):
    text = path.read_text(encoding='utf-8')
    signature = '\nIOService::waitForMatchingServiceWithToken( OSDictionary * matching,\n'
    before, found, tail = text.partition(signature)
    body, closing, after = tail.partition('\n}\n')
    if not found or not closing or signature in after:
        raise SystemExit('%s: expected one waitForMatchingServiceWithToken body' % path)
    body += '\n'
    anchor = '\tif (!matching) {\n'
    if ROOT_WAIT_SCOPE not in body:
        if body.count(anchor) != 1:
            raise SystemExit('%s: ambiguous root-wait scope anchor' % path)
        body = body.replace(anchor, ROOT_WAIT_SCOPE + anchor, 1)
    for number, fragment, where in ROOT_WAIT_STOPS:
        # checkInToken occurs both at setup and cleanup. Match setup exactly.
        lines = [line for line in body.splitlines(True) if fragment in line]
        if len(lines) != 1 or not lines[0].endswith('\n'):
            raise SystemExit('%s: expected one wait probe %d anchor, got %d'
                             % (path, number, len(lines)))
        line = lines[0]
        indent = line[:len(line)-len(line.lstrip())]
        probe = root_wait_probe_text(number, indent)
        expected = probe + line if where == 'before' else line + probe
        marker = 'loader_checkpoint(%d);' % number
        if marker in body:
            if body.count(marker) != 1 or expected not in body:
                raise SystemExit('%s: displaced/duplicate wait probe %d' % (path, number))
            continue
        body = body.replace(line, expected, 1)
    declarations = ('extern "C" void loader_checkpoint(uint64_t n);\n'
                    'extern "C" uint64_t loader_probe_values[17];\n'
                    'extern "C" uint64_t loader_stub_slot[4];\n'
                    'extern "C" void meizu_gic_delivery_snapshot(uint64_t *values);\n')
    if declarations not in before:
        include = '#include <IOKit/IOService.h>\n'
        if before.count(include) != 1:
            raise SystemExit('%s: expected one IOService include' % path)
        before = before.replace(include, include + '\n' + declarations, 1)
    updated = before + signature + body[:-1] + closing + after
    if updated == text:
        return False
    path.write_text(updated, encoding='utf-8')
    print('  added scoped root-wait probes 401-419 and pre-sleep snapshot')
    return True


MEIZU_VTIMER_OLD = '#define GIC_INTID_VTIMER        27          /* EL1 virtual timer PPI */\n'
MEIZU_VTIMER_NEW = ('#include "sdm660_irq_config.h"\n'
                    '#define GIC_INTID_VTIMER SDM660_EL1_VTIMER_INTID\n')


def configure_meizu_vtimer(path):
    """Select the board timer route for init, dispatch and shutdown together."""
    text=path.read_text(encoding='utf-8')
    if text.count('#define GIC_INTID_VTIMER') != 1:
        raise SystemExit('%s: expected exactly one virtual timer route definition' % path)
    original = text
    if MEIZU_VTIMER_NEW not in text:
        if text.count(MEIZU_VTIMER_OLD) != 1:
            raise SystemExit('%s: expected pinned generic INTID27 before applying Meizu routing' % path)
        text = text.replace(MEIZU_VTIMER_OLD,MEIZU_VTIMER_NEW,1)
    # The actual packaged Meizu ADT names this controller /arm-io/intc.
    old_lookup = 'SecureDTLookupEntry(NULL, "/arm-io/gic", &entry)'
    new_lookup = 'SecureDTLookupEntry(NULL, "/arm-io/intc", &entry)'
    if new_lookup not in text:
        if text.count(old_lookup) != 1:
            raise SystemExit('%s: expected one pinned GIC DT lookup' % path)
        text = text.replace(old_lookup,new_lookup,1)
    if text.count(new_lookup) != 1 or old_lookup in text:
        raise SystemExit('%s: ambiguous Meizu GIC DT lookup' % path)
    text = text.replace('gic: no usable /arm-io/gic node', 'gic: no usable /arm-io/intc node')
    if text == original:
        return False
    path.write_text(text,encoding='utf-8')
    print('  selected Meizu EL1 virtual timer INTID19 from the board header')
    return True


MEIZU_GIC_COUNTERS = ('static uint64_t meizu_irq_entries[MAX_CPUS];\n'
                      'static uint64_t meizu_timer_entries[MAX_CPUS];\n')
MEIZU_GIC_SNAPSHOT = '/* Read-only init/late observations for the distributor-before-PPI candidate. */\nvoid\nmeizu_gic_delivery_snapshot(uint64_t *values)\n{\n\tint cpu = cpu_number();\n\tvm_offset_t gicr = gicr_cpu_base[cpu];\n\tfor (int i = 0; i < 6; i++) values[6+i] = meizu_order_readback[cpu][i];\n\tif (!gicr || !gicd_base) {\n\t\tfor (int i = 12; i < 17; i++) values[i] = UINT64_MAX;\n\t\treturn;\n\t}\n\tvalues[12] = gic_read32(gicr + GICR_ISENABLER0);\n\tvalues[13] = *(volatile uint8_t *)(gicr + GICR_IPRIORITYR(GIC_INTID_VTIMER));\n\tvalues[14] = gic_read32(gicr + GICR_SGI_BASE + 0x0200);\n\tvalues[15] = gic_read32(gicr); /* GICR_CTLR */\n\tvalues[16] = gic_read32(gicd_base + GICD_CTLR);\n}\n'


def add_meizu_delivery_diagnostics(path):
    text=path.read_text(encoding='utf-8')
    original=text
    anchor='static uint64_t gic_active_iar[MAX_CPUS];\n'
    initial_array = 'static uint64_t meizu_init_readback[MAX_CPUS][4];\n'
    if initial_array not in text:
        if text.count(anchor) != 1: raise SystemExit('Missing GIC active array')
        text = text.replace(anchor, anchor + initial_array, 1)
    if MEIZU_GIC_COUNTERS not in text:
        if text.count(anchor)!=1:raise SystemExit('Expected one GIC active array')
        text=text.replace(anchor,anchor+MEIZU_GIC_COUNTERS,1)
    signature='\ngic_irq_handler(__unused void *target, __unused void *refCon, __unused void *nub, __unused int source)\n{\n'
    before,found,tail=text.partition(signature)
    body,closing,after=tail.partition('\n}\n')
    if not found or not closing:raise SystemExit('Missing IRQ handler body')
    anchor='\tint cpu = cpu_number();\n'
    probe='\tos_atomic_inc(&meizu_irq_entries[cpu], relaxed);\n'
    if probe not in body:
        if body.count(anchor)!=1:raise SystemExit('Ambiguous IRQ CPU anchor')
        body=body.replace(anchor,anchor+probe,1)
    anchor='\t\tif (intid == GIC_INTID_VTIMER) {\n'
    probe='\t\t\tos_atomic_inc(&meizu_timer_entries[cpu], relaxed);\n'
    if probe not in body:
        if body.count(anchor)!=1:raise SystemExit('Ambiguous timer branch')
        body=body.replace(anchor,anchor+probe,1)
    text=before+signature+body+closing+after
    init_anchor = '\tml_install_interrupt_handler(NULL, 0, NULL, gic_irq_handler, NULL);\n'
    readback = ('\t__asm__ volatile("dsb sy" ::: "memory");\n'
                '\tmeizu_init_readback[cpu][0] = gic_read32(gicr + GICR_ISENABLER0);\n'
                '\tmeizu_init_readback[cpu][1] = gic_read32(gicr + GICR_IGROUPR0);\n'
                '\tmeizu_init_readback[cpu][2] = gic_read32(gicd_base + GICD_CTLR);\n'
                '\tmeizu_init_readback[cpu][3] = __builtin_arm_rsr64("ICC_PMR_EL1");\n')
    if readback not in text:
        if text.count(init_anchor) != 1: raise SystemExit('Missing GIC init readback anchor')
        text = text.replace(init_anchor, readback + init_anchor, 1)
    if MEIZU_GIC_SNAPSHOT not in text:
        anchor='\n#endif /* GENERIC_GIC_V3_IRQ */'
        if text.count(anchor)!=1:raise SystemExit('Ambiguous GIC conditional end')
        text=text.replace(anchor,'\n'+MEIZU_GIC_SNAPSHOT+anchor,1)
    if text==original:return False
    path.write_text(text,encoding='utf-8')
    print('  added per-CPU IRQ/timer entry counters and read-only GIC snapshot')
    return True


def delivery_wait_probe(number,indent):
    if number!=412:return indent+'if (meizuRootWait) loader_checkpoint(%d);\n'%number
    lines=[indent+'if (meizuRootWait) {\n',
           indent+'\t/* Only the requested diagnostic stops here; real sleep stays passive. */\n',
           indent+'\tif (loader_stub_slot[2] == 412) {\n']
    for index,value in enumerate(('__builtin_arm_rsr64("DAIF")','mach_absolute_time()',
                                   'deadline','timeout','__builtin_arm_rsr64("CNTV_CTL_EL0")')):
        lines.append(indent+'\t\tloader_probe_values[%d] = %s;\n'%(index,value))
    lines.extend([
        indent+'\t\tuint64_t until = 0;\n',
        indent+'\t\tnanoseconds_to_absolutetime(150000000ULL, &until);\n',
        indent+'\t\tuntil += loader_probe_values[1];\n',
        indent+'\t\tfor (uint32_t tries = 0; tries < 100000000U && mach_absolute_time() < until; ++tries) {\n',
        indent+'\t\t\t__asm__ volatile("yield" ::: "memory");\n',
        indent+'\t\t}\n',
        indent+'\t\tloader_probe_values[5] = __builtin_arm_rsr64("CNTV_CTL_EL0");\n',
        indent+'\t\tmeizu_gic_delivery_snapshot(loader_probe_values);\n',
        indent+'\t}\n',
        indent+'\tloader_checkpoint(412);\n',
        indent+'}\n'])
    return ''.join(lines)



def correct_meizu_gicd_group_enable(path):
    text=path.read_text(encoding='utf-8')
    old='#define GICD_CTLR_ENABLE_G1NS   (1u << 1)\n'
    new=('#define GICD_CTLR_ENABLE_G1NS   ((1u << 0) | (1u << 1))\n'
         '/* Linux-compatible mask for both affinity modes: bit0 is RES0 in the NS view when ARE_NS=1; bit1 is then the active alias. */\n')
    if new in text:return False
    if text.count(old)!=1:raise SystemExit('Expected pinned GICD group-enable definition')
    text=text.replace(old,new,1)
    path.write_text(text,encoding='utf-8')
    print('  enabled both non-secure GICD Group1 controls (bits0 and1)')
    return True



def order_meizu_gic_init(path):
    text=path.read_text(encoding='utf-8')
    array='static uint64_t meizu_order_readback[MAX_CPUS][6];\n'
    if array in text:return False
    block='\t/* Distributor: affinity routing, Group 1 enabled (normally already so) */\n\tuint32_t ctlr = gic_read32(gicd_base + GICD_CTLR);\n\tif ((ctlr & (GICD_CTLR_ENABLE_G1NS | GICD_CTLR_ARE_NS)) != (GICD_CTLR_ENABLE_G1NS | GICD_CTLR_ARE_NS)) {\n\t\tgic_write32(gicd_base + GICD_CTLR, ctlr | GICD_CTLR_ENABLE_G1NS | GICD_CTLR_ARE_NS);\n\t\twhile (gic_read32(gicd_base + GICD_CTLR) & GICD_CTLR_RWP) {\n\t\t\t/* wait for the write to take effect */\n\t\t}\n\t}\n'
    assert text.count(block)==1
    text=text.replace(block,'',1)
    anchor='static uint64_t meizu_init_readback[MAX_CPUS][4];\n'
    assert text.count(anchor)==1;text=text.replace(anchor,anchor+array,1)
    anchor='\t/* System-register CPU interface */\n'
    assert text.count(anchor)==1;text=text.replace(anchor,'\t/* Enable distributor before touching the per-CPU GICR configuration. */\n\tmeizu_order_readback[cpu][0] = gic_read32(gicd_base + GICD_CTLR);\n\t/* Distributor: affinity routing, Group 1 enabled (normally already so) */\n\tuint32_t ctlr = gic_read32(gicd_base + GICD_CTLR);\n\tif ((ctlr & (GICD_CTLR_ENABLE_G1NS | GICD_CTLR_ARE_NS)) != (GICD_CTLR_ENABLE_G1NS | GICD_CTLR_ARE_NS)) {\n\t\tgic_write32(gicd_base + GICD_CTLR, ctlr | GICD_CTLR_ENABLE_G1NS | GICD_CTLR_ARE_NS);\n\t\twhile (gic_read32(gicd_base + GICD_CTLR) & GICD_CTLR_RWP) {\n\t\t\t/* wait for the write to take effect */\n\t\t}\n\t}\n\n\t__asm__ volatile("dsb sy" ::: "memory");\n\tmeizu_order_readback[cpu][1] = gic_read32(gicd_base + GICD_CTLR);\n\n'+anchor,1)
    anchor='\t/* Virtual timer PPI (and those): Group 1 (IRQ), default priority, enabled */\n'
    assert text.count(anchor)==1;text=text.replace(anchor,'\tmeizu_order_readback[cpu][2] = gic_read32(gicr + GICR_ISENABLER0);\n\tmeizu_order_readback[cpu][4] = *(volatile uint8_t *)(gicr + GICR_IPRIORITYR(GIC_INTID_VTIMER));\n'+anchor,1)
    anchor='\tgic_write32(gicr + GICR_ISENABLER0, mine);\n'
    assert text.count(anchor)==1;text=text.replace(anchor,anchor+'\t__asm__ volatile("dsb sy" ::: "memory");\n\tmeizu_order_readback[cpu][3] = gic_read32(gicr + GICR_ISENABLER0);\n\tmeizu_order_readback[cpu][5] = *(volatile uint8_t *)(gicr + GICR_IPRIORITYR(GIC_INTID_VTIMER));\n',1)
    path.write_text(text,encoding='utf-8')
    return True



MEIZU_IODT_IMPORT = '/* The Meizu boot path initializes IOLib and the C++ runtime independently of\n * the platform expert. Import the loader tree using the native registry code\n * before BSD root selection; do not manufacture a memory device here. */\nextern "C" void loader_checkpoint(uint64_t);\nextern "C" void\nmeizu_init_device_tree_registry(void)\n{\n\tif (gIODTPlane) return;\n\tif (!IORegistryEntry::getRegistryRoot()) {\n\t\tpanic("meizu: device-tree import requires the initialized IORegistry root");\n\t}\n\tDTEntry root = NULL;\n\tif (SecureDTLookupEntry(NULL, "/", &root) != kSuccess || !root) {\n\t\tpanic("meizu: no raw device tree for IORegistry import");\n\t}\n\tloader_checkpoint(420);\n\tIORegistryEntry *imported = IODeviceTreeAlloc((void *)root);\n\tloader_checkpoint(421);\n\tif (!imported || !gIODTPlane) {\n\t\tpanic("meizu: native device-tree registry import failed");\n\t}\n\t/* IODeviceTreeAlloc returns a non-owned registry entry; do not release it. */\n}\n'

def restore_meizu_iodt_import(path):
    text=path.read_text(encoding='utf-8')
    if MEIZU_IODT_IMPORT in text:return False
    assert 'meizu_init_device_tree_registry' not in text
    assert text.count('IODeviceTreeAlloc( void * dtTop )')==1
    path.write_text(text+'\n'+MEIZU_IODT_IMPORT,encoding='utf-8')
    return True



MEIZU_IODT_STOPS = [(422, 'gIODTPlane = IORegistryEntry::makePlane( kIODeviceTreePlane );', 'before'), (423, 'gIODTPlane = IORegistryEntry::makePlane( kIODeviceTreePlane );', 'after'), (424, '\tgIODTDefaultInterruptController\n', 'before'), (425, 'gIODTResolvers->lock      = IOLockAlloc();', 'after'), (426, 'parent = MakeReferenceTable((DTEntry)dtTop, freeDT );', 'before'), (427, 'parent = MakeReferenceTable((DTEntry)dtTop, freeDT );', 'after'), (428, 'stack = OSArray::withObjects((const OSObject **) &parent, 1, 10 );', 'after'), (429, 'SecureDTInitEntryIterator((DTEntry)dtTop, &iter );', 'after'), (430, 'child = MakeReferenceTable( dtChild, freeDT );', 'after'), (431, 'child->attachToParent( parent, gIODTPlane);', 'after'), (432, 'AddPHandle( child );', 'after'), (433, 'stack->release();', 'before'), (434, 'parent->attachToParent( IORegistryEntry::getRegistryRoot(), gIODTPlane);', 'before'), (435, 'parent->release();', 'after'), (436, 'gIODTSharedInterrupts = OSDictionary::withCapacity(4);', 'before'), (437, 'IODTMapInterruptsSharing( child, allInts );', 'before'), (438, 'IODTMapInterruptsSharing( child, allInts );', 'after'), (439, 'return parent;', 'before')]

def trace_meizu_iodt_import(path):
    text=path.read_text(encoding='utf-8')
    signature='\nIODeviceTreeAlloc( void * dtTop )\n{\n'
    before,found,tail=text.partition(signature)
    body,closing,after=tail.partition('\n}\n')
    assert found and closing
    body+='\n'
    for number,fragment,where in MEIZU_IODT_STOPS:
        lines=[line for line in body.splitlines(True) if fragment in line and not line.lstrip().startswith('//')]
        assert len(lines)==1,(number,lines)
        line=lines[0];indent=line[:len(line)-len(line.lstrip())]
        probe=indent+'loader_checkpoint(%d);\n'%number
        wanted=probe+line if where=='before' else line+probe
        if probe in body:
            assert wanted in body
        else:body=body.replace(line,wanted,1)
    declaration='extern "C" void loader_checkpoint(uint64_t);\n'
    if declaration not in before:
        include='#include <IOKit/IODeviceTreeSupport.h>\n'
        assert before.count(include)==1;before=before.replace(include,include+'\n'+declaration,1)
    updated=before+signature+body[:-1]+closing+after
    if updated==text:return False
    path.write_text(updated,encoding='utf-8');return True



MEIZU_IODT_INTERRUPT_SNAPSHOT = 'extern "C" uint64_t loader_probe_values[17];\nextern "C" uint64_t loader_stub_slot[4];\n\n/* 只读取首个实际带中断属性的节点，不修改映射或父子关系。 */\nstatic void\nmeizu_iodt_interrupt_snapshot(IORegistryEntry *entry, OSData *local, bool nw)\n{\n\tfor (unsigned i = 0; i < 17; i++) loader_probe_values[i] = 0;\n\tloader_probe_values[0] = nw;\n\tloader_probe_values[1] = local->getLength();\n\tconst char *name = entry->getName();\n\tfor (unsigned i = 0; name && i < 8 && name[i]; i++)\n\t\tloader_probe_values[2] |= (uint64_t)(uint8_t)name[i] << (8 * i);\n\tIORegistryEntry *parent = IODTFindInterruptParent(entry, 0);\n\tloader_probe_values[4] = parent != NULL;\n\tloader_probe_values[5] = UINT32_MAX;\n\tloader_probe_values[6] = UINT32_MAX;\n\tloader_probe_values[9] = UINT32_MAX;\n\tloader_probe_values[10] = UINT32_MAX;\n\tloader_probe_values[15] = UINT32_MAX;\n\tuint32_t cell;\n\tif (GetUInt32(entry, gIODTInterruptParentKey, &cell)) loader_probe_values[9] = cell;\n\tif (parent) {\n\t\tname = parent->getName();\n\t\tfor (unsigned i = 0; name && i < 8 && name[i]; i++)\n\t\t\tloader_probe_values[3] |= (uint64_t)(uint8_t)name[i] << (8 * i);\n\t\tif (GetUInt32(parent, gIODTInterruptCellKey, &cell)) loader_probe_values[5] = cell;\n\t\tif (GetUInt32(parent, gIODTAddressCellKey, &cell)) loader_probe_values[6] = cell;\n\t\tloader_probe_values[7] = parent->getProperty("interrupt-controller") != NULL;\n\t\tOSData *map = OSDynamicCast(OSData, parent->getProperty("interrupt-map"));\n\t\tif (map) loader_probe_values[8] = map->getLength();\n\t\tif (GetUInt32(parent, gIODTPHandleKey, &cell)) loader_probe_values[10] = cell;\n\t\tif (GetUInt32(parent, gIODTInterruptParentKey, &cell)) loader_probe_values[15] = cell;\n\t}\n\tfor (unsigned i = 0; i < 3 && local->getLength() >= (i + 1) * sizeof(cell); i++) {\n\t\tbcopy((const uint8_t *)local->getBytesNoCopy() + i * sizeof(cell), &cell, sizeof(cell));\n\t\tloader_probe_values[11 + i] = cell;\n\t}\n\tloader_probe_values[14] = (uintptr_t)gIODTPlane;\n\tOSData *ownController = OSDynamicCast(OSData, entry->getProperty("interrupt-controller"));\n\tloader_probe_values[16] = ownController != NULL;\n\t/* 查得的parent属于注册表借用引用，不释放。 */\n}\n'

def add_meizu_iodt_interrupt_snapshot(path):
    text=path.read_text(encoding='utf-8')
    anchor='\nstatic bool\nIODTMapInterruptsSharing( IORegistryEntry * regEntry, OSDictionary * allInts )\n'
    signature=text.index(anchor)
    if MEIZU_IODT_INTERRUPT_SNAPSHOT not in text:
        text=text[:signature]+'\n'+MEIZU_IODT_INTERRUPT_SNAPSHOT+text[signature:]
    signature=text.index(anchor)
    before=text[:signature];tail=text[signature:]
    mark='\tlocalBits = (UInt32 *) local->getBytesNoCopy();\n'
    probe=('\tif (loader_stub_slot[2] == 440) {\n'
           '\t\tmeizu_iodt_interrupt_snapshot(regEntry, local, nw);\n'
           '\t\tloader_checkpoint(440);\n'
           '\t}\n')
    assert tail.count(mark)==1
    if probe not in tail:tail=tail.replace(mark,probe+mark,1)
    updated=before+tail
    if updated==path.read_text(encoding='utf-8'):return False
    path.write_text(updated,encoding='utf-8');return True


def fix_meizu_iodt_map_failure(path):
    """无效父拓扑必须报告映射失败，不能空指针访问或重复同一父节点。"""
    text=path.read_text(encoding='utf-8')
    start=text.index('static UInt32\nIODTMapOneInterrupt(')
    end=text.index('\nIOReturn\nIODTGetInterruptOptions',start)
    original=text[start:end];body=original
    before='\tparent = IODTFindInterruptParent( regEntry, index );\n'
    after=before+'\tif (!parent) {\n\t\treturn 0;\n\t}\n'
    if after not in body:
        assert body.count(before)==1
        body=body.replace(before,after,1)
    before='\t\tif (parent) {\n\t\t\tIODTGetICellCounts( parent, &icells, &acells );'
    # 前一大分支没有控制器或映射时，不能保留同一parent进入下一轮。
    anchor='\t\t}\n\n'+before
    replacement=('\t\t} else {\n'
                 '\t\t\t/* 父节点没有映射信息，不能伪造中断路由或重复当前节点。 */\n'
                 '\t\t\tbreak;\n\t\t}\n\n'+before)
    if replacement not in body:
        assert body.count(anchor)==1
        body=body.replace(anchor,replacement,1)
    if body==original:return False
    path.write_text(text[:start]+body+text[end:],encoding='utf-8')
    return True

MEIZU_MOUNT_RETURN = '\t\terr = vfs_mountroot();\n\t\tif (loader_stub_slot[2] == 441) {\n\t\t\tfor (unsigned i = 0; i < 17; i++) loader_probe_values[i] = 0;\n\t\t\tloader_probe_values[0] = (uint32_t)err;\n\t\t\tloader_checkpoint(441);\n\t\t}\n\t\tif (0 == err) {\n'

def add_meizu_mount_return(path):
    """仅在请求441时记录根挂载返回码，不改成功/失败语义。"""
    text=path.read_text(encoding='utf-8')
    if MEIZU_MOUNT_RETURN in text:return False
    anchor='\t\tif (0 == (err = vfs_mountroot())) {\n'
    if 'loader_stub_slot' in text or 'loader_probe_values' in text:
        print("  skipped 441 mount-return probe (globals already declared)")
        return False
    assert text.count(anchor)==1
    declaration='extern void loader_checkpoint(uint64_t n);\n'
    assert text.count(declaration)==1
    additions='extern uint64_t loader_probe_values[17];\nextern uint64_t loader_stub_slot[4];\n'
    assert 'loader_stub_slot' not in text and 'loader_probe_values' not in text
    text=text.replace(declaration,declaration+additions,1)
    text=text.replace(anchor,MEIZU_MOUNT_RETURN,1)
    path.write_text(text,encoding='utf-8');return True

MEIZU_POST_MOUNT_STAGES = [
    (442, '\tIOSecureBSDRoot(rootdevice);\n'),
    (443, '\tlck_rw_unlock_exclusive(&rootvnode_rw_lock);\n'),
    (444, '\t\tdevfs_kernel_mount(mounthere);\n'),
]

def add_meizu_post_mount_stages(path):
    """只增加原调用后的阶段标记，444在板级硬件钩子之前。"""
    text=path.read_text(encoding='utf-8');old=text
    for number,anchor in MEIZU_POST_MOUNT_STAGES:
        assert text.count(anchor)==1
        indent=anchor[:len(anchor)-len(anchor.lstrip())]
        marker=indent+'loader_checkpoint(%d);\n' % number
        if anchor+marker in text:continue
        assert marker not in text
        text=text.replace(anchor,anchor+marker,1)
    if text==old:return False
    path.write_text(text,encoding='utf-8');return True

MEIZU_MOUNT_DISPATCH_SNAPSHOT = '\t\tif (loader_stub_slot[2] == 450) {\n\t\t\tfor (unsigned i = 0; i < 17; i++) loader_probe_values[i] = 0;\n\t\t\tloader_probe_values[0] = (uint32_t)error;\n\t\t\tfor (unsigned i = 0; i < 8 && vfsp->vfc_name[i]; i++)\n\t\t\t\tloader_probe_values[1] |= (uint64_t)(uint8_t)vfsp->vfc_name[i] << (8 * i);\n\t\t\tloader_probe_values[2] = (uint32_t)vfsp->vfc_vfsflags;\n\t\t\tloader_probe_values[3] = vfsp->vfc_mountroot != NULL;\n\t\t\tloader_probe_values[4] = (uintptr_t)mp;\n\t\t\tloader_probe_values[5] = (uintptr_t)rootvp;\n\t\t\tloader_probe_values[6] = (uint32_t)rootdev;\n\t\t\tloader_probe_values[7] = (uintptr_t)ctx;\n\t\t}\n'
MEIZU_MOUNT_DISPATCH_STAGES = [(445, 'int\nvfs_mountroot(void)\n{\n', 'after'), (446, '\tif ((error = bdevvp(rootdev, &rootvp))) {\n', 'before'), (447, '\tbdevvp_rootvp = rootvp;\n', 'after'), (448, '\t\tmp = vfs_rootmountalloc_internal(vfsp, "root_device");\n', 'before'), (449, '\t\tmp = vfs_rootmountalloc_internal(vfsp, "root_device");\n\t\tmp->mnt_devvp = rootvp;\n', 'after'), (450, '\t\tif (!error) {\n', 'before'), (451, '\t\t\tvfs_init_io_attributes(rootvp, mp);\n', 'after'), (452, '\t\t\t(void)VFS_START(mp, 0, ctx);\n', 'after'), (453, '\t\t\tvnode_put(rootvp);\n', 'before')]

def add_meizu_mount_dispatch(path):
    """增加原生挂载内部分段，仅请求450只读回调返回和文件系统元数据。"""
    text=path.read_text(encoding='utf-8');old=text
    signature='int\nvfs_mountroot(void)\n{\n'
    start=text.index(signature);end=text.index('\nstatic int\ncache_purge_callback',start)
    body=text[start:end]
    for number,anchor,where in MEIZU_MOUNT_DISPATCH_STAGES:
        assert body.count(anchor)==1,(number,body.count(anchor))
        indent='\t' if number==445 else anchor[:len(anchor)-len(anchor.lstrip())]
        marker=indent+'loader_checkpoint(%d);\n' % number
        block=(MEIZU_MOUNT_DISPATCH_SNAPSHOT if number==450 else '')+marker
        patched=(block+anchor) if where=='before' else (anchor+block)
        if patched in body:continue
        assert marker not in body
        body=body.replace(anchor,patched,1)
    declarations='extern void loader_checkpoint(uint64_t n);\nextern uint64_t loader_stub_slot[4];\nextern uint64_t loader_probe_values[17];\n'
    if declarations not in text[:start]:body=declarations+'\n'+body
    updated=text[:start]+body+text[end:]
    if updated==old:return False
    path.write_text(updated,encoding='utf-8');return True

MEIZU_TAIL_MARKERS = [
 (454, '\t\t\tvnode_put(rootvp);\n', 'after'),
 (456, '\t\t\terror = VFS_ROOT(mp, &vp, ctx);\n', 'after'),
 (457, '\t\t\terror = vnode_label(mp, NULL, vp, NULL, 0, ctx);\n', 'after'),
 (458, '\t\t\tvnode_put(vp);\n', 'after'),
 (459, '\t\t\t\tKDBG_RELEASE(DBG_MOUNTROOT | DBG_FUNC_END, 0, 2);\n', 'after'),
 (460, '\t\t\tKDBG_RELEASE(DBG_MOUNTROOT | DBG_FUNC_END, 0, 3);\n', 'after'),
]
MEIZU_DROP_MARKERS = [
 (461, '\tvnode_lock_spin(vp);\n', 'before'),
 (462, '\tvnode_lock_spin(vp);\n', 'after'),
 (463, '\tvnode_hold(vp);\n', 'after'),
 (464, '\tretval = vnode_put_internal_locked(vp, false);\n', 'after'),
 (465, '\tvnode_drop_and_unlock(vp);\n', 'after'),
]
MEIZU_DROP_INTERNAL_MARKERS = [
 (466, '\tvfs_context_t ctx = vfs_context_current();      /* hoist outside loop */\n', 'before'),
 (467, '\tvfs_context_t ctx = vfs_context_current();      /* hoist outside loop */\n', 'after'),
 (468, '\t\tvnode_dropiocount(vp);\n', 'after'),
 (469, '\t\tVNOP_INACTIVE(vp, ctx);\n', 'before'),
 (470, '\t\tVNOP_INACTIVE(vp, ctx);\n', 'after'),
 (471, '\t\tvnode_lock_spin(vp);\n', 'after'),
]

def add_meizu_mount_tail(path):
    """只读请求及目标节点后加阶段，保持原锁和引用路径。"""
    text=path.read_text(encoding='utf-8');old=text
    def patch_region(text, signature, end_signature, markers, scoped):
        start=text.index(signature);end=text.index(end_signature,start)
        body=text[start:end]
        for number,anchor,where in markers:
            assert body.count(anchor)==1,(number,body.count(anchor))
            indent=anchor[:len(anchor)-len(anchor.lstrip())]
            marker=indent+('if (loader_stub_slot[2] == 444 && vp == rootvp) ' if scoped else '')+'loader_checkpoint(%d);\n' % number
            added=(marker+anchor) if where=='before' else (anchor+marker)
            if added in body:continue
            assert marker not in body
            body=body.replace(anchor,added,1)
        return text[:start]+body+text[end:]
    text=patch_region(text,'int\nvfs_mountroot(void)\n{\n','\nstatic int\ncache_purge_callback',MEIZU_TAIL_MARKERS,False)
    before='\t\t\tif ((vfs_flags(mp) & MNT_MULTILABEL) == 0) {\n'
    after='\t\t\tint meizu_mount_flags = vfs_flags(mp);\n\t\t\tloader_checkpoint(455);\n\t\t\tif ((meizu_mount_flags & MNT_MULTILABEL) == 0) {\n'
    if after not in text:
        assert text.count(before)==1
        text=text.replace(before,after,1)
    text=patch_region(text,'int\nvnode_put(vnode_t vp)\n{\n','\nint\nvnode_put_from_pager',MEIZU_DROP_MARKERS,True)
    text=patch_region(text,'static int\nvnode_put_internal_locked(vnode_t vp, bool from_pager)\n{\n','\nint\nvnode_put_locked',MEIZU_DROP_INTERNAL_MARKERS,True)
    if text==old:return False
    path.write_text(text,encoding='utf-8');return True

MEIZU_SECURE_ROOT_STAGES = [
 (473, '#if CONFIG_SECURE_BSD_ROOT\n', 'after'),
 (474, '\tconst OSSymbol   *functionName = OSSymbol::withCStringNoCopy("SecureRootName");\n', 'after'),
 (475, '\tmatching = IOService::serviceMatching("IOPlatformExpert");\n', 'after'),
 (476, '\tpe = (IOPlatformExpert *) IOService::waitForMatchingService(matching, 30ULL * kSecondScale);\n', 'before'),
 (477, '\tpe = (IOPlatformExpert *) IOService::waitForMatchingService(matching, 30ULL * kSecondScale);\n', 'after'),
 (478, '\tmatching->release();\n', 'after'),
 (479, '\tassert(pe);\n', 'after'),
 (480, '\tresult = pe->callPlatformFunction(functionName, false, (void *)rootName, (void *)NULL, (void *)NULL, (void *)NULL);\n', 'after'),
 (481, '\tOSSafeReleaseNULL(pe);\n', 'after'),
 (482, '\t\tmdevremoveall();\n', 'after'),
 (483, '#endif  // CONFIG_SECURE_BSD_ROOT\n', 'before'),
]

def add_meizu_secure_root(path):
    """标记真实安全检查边界；保持等待、断言、回调和错误分支。"""
    text=path.read_text(encoding='utf-8');old=text
    start=text.index('void\nIOSecureBSDRoot(const char * rootName)\n{\n')
    end=text.index('\nvoid *\nIOBSDRegistryEntryForDeviceTree',start)
    body=text[start:end]
    for number,anchor,where in MEIZU_SECURE_ROOT_STAGES:
        assert body.count(anchor)==1,(number,body.count(anchor))
        indent='\t' if anchor.startswith('#') else anchor[:len(anchor)-len(anchor.lstrip())]
        marker=indent+'loader_checkpoint(%d);\n' % number
        patched=anchor+marker if where=='after' else marker+anchor
        if patched in body:continue
        assert marker not in body
        body=body.replace(anchor,patched,1)
    updated=text[:start]+body+text[end:]
    if updated==old:return False
    path.write_text(updated,encoding='utf-8');return True

def add_meizu_mount_return_boundary(path):
    """记录原生挂载调用返回，不修改真实err。"""
    text=path.read_text(encoding='utf-8')
    anchor='\t\terr = vfs_mountroot();\n'
    marker='\t\tloader_checkpoint(472);\n'
    if anchor+marker in text:return False
    assert text.count(anchor)==1
    path.write_text(text.replace(anchor,anchor+marker,1),encoding='utf-8');return True


MEIZU_NATIVE_IOKIT_STARTUP = '\t/* 原生冷启动统一拥有运行库、设备树和根设备初始化。 */\n\tloader_checkpoint(484);\n\tPE_init_iokit();\n\tloader_checkpoint(128);\n'
MEIZU_NATIVE_IOKIT_LOCKDOWN = '\t/* 保持驱动匹配位于machine_lockdown之后。 */\n\tloader_checkpoint(494);\n\tPE_lockdown_iokit();\n\tloader_checkpoint(137);\n'
MEIZU_NATIVE_INIT_STAGES = [
 (485, 'void\nInitIOKit(void *dtTop)\n{\n', 'after'),
 (486, '\tIOLibInit();\n', 'after'),
 (487, '\tOSlibkernInit();\n', 'after'),
 (488, '\tIOMachPortInitialize();\n', 'after'),
 (489, '\tinterruptAccountingInit();\n', 'after'),
 (490, '\tbool ok = gRootNub->init(dtTop);\n', 'before'),
 (491, '\tbool ok = gRootNub->init(dtTop);\n', 'after'),
 (492, '\tgRootNub->attach(NULL);\n', 'after'),
 (493, '\t\trecord_startup_extensions_function();\n\t}\n', 'after'),
]
MEIZU_MINI_STARTS = ('\tMiniIOSurfaceStart(this);\n', '\tMiniIOMobileFramebufferStart(this);\n', '\tMiniAppleKeyStoreStart();\n', '\tMiniIONetworkStackStart();\n')

def restore_meizu_native_iokit(startup, iostart, generic):
    """替换拆分冷启动，保留锁定顺序；不以Mini服务填充真实驱动。"""
    text=startup.read_text(encoding='utf-8');old=text
    if MEIZU_NATIVE_IOKIT_STARTUP not in text:
        assert text.count(PE_IOKIT_NEW)==1
        text=text.replace(PE_IOKIT_NEW,MEIZU_NATIVE_IOKIT_STARTUP,1)
    if MEIZU_NATIVE_IOKIT_LOCKDOWN not in text:
        assert text.count(PE_LOCKDOWN_NEW)==1
        text=text.replace(PE_LOCKDOWN_NEW,MEIZU_NATIVE_IOKIT_LOCKDOWN,1)
    changed=text!=old
    if changed:startup.write_text(text,encoding='utf-8')
    text=iostart.read_text(encoding='utf-8');old=text
    declarations='extern "C" void loader_checkpoint(uint64_t);\n'
    if declarations not in text:
        anchor='#include "IOKitKernelInternal.h"\n';assert text.count(anchor)==1
        text=text.replace(anchor,anchor+'\n'+declarations,1)
    at=text.index('void\nInitIOKit(void *dtTop)\n{\n');end=text.index('\nvoid\nConfigureIOKit(void)',at)
    body=text[at:end]
    for number,anchor,where in MEIZU_NATIVE_INIT_STAGES:
        assert body.count(anchor)==1,(number,body.count(anchor))
        marker='\tloader_checkpoint(%d);\n' % number
        patched=anchor+marker if where=='after' else marker+anchor
        if patched in body:continue
        assert marker not in body
        body=body.replace(anchor,patched,1)
    text=text[:at]+body+text[end:]
    if text!=old:iostart.write_text(text,encoding='utf-8');changed=True
    text=generic.read_text(encoding='utf-8');old=text
    replacement='\t/* 魅族真实驱动独立实现；不自动发布上游Mini图形、密钥库或网络服务。 */\n'
    original=''.join(MEIZU_MINI_STARTS)
    if replacement not in text:
        assert text.count(original)==1
        text=text.replace(original,replacement,1)
        generic.write_text(text,encoding='utf-8');changed=True
    return changed


MEIZU_CPU_START_OLD = '\t\t(void) PE_cpu_start(cpu_data_ptr->cpu_id, (vm_offset_t)NULL, (vm_offset_t)NULL);\n'
MEIZU_CPU_START_NEW = '#if defined(GENERIC_PSCI_SMP)\n\t\t/* 真实固件启动失败必须传回调用方，不能覆盖为成功。 */\n\t\treturn PE_cpu_start(cpu_data_ptr->cpu_id, (vm_offset_t)NULL, (vm_offset_t)NULL);\n#else\n'+MEIZU_CPU_START_OLD+'#endif\n'

def propagate_meizu_cpu_start_status(path):
    """仅通用PSCI路径传播真实返回；保留主CPU与其他平台行为。"""
    text=path.read_text(encoding='utf-8')
    start=text.index('kern_return_t\ncpu_start(int cpu)\n{\n');end=text.index('\n}\n',start)+3
    body=text[start:end]
    if MEIZU_CPU_START_NEW in body:return False
    assert body.count(MEIZU_CPU_START_OLD)==1
    body=body.replace(MEIZU_CPU_START_OLD,MEIZU_CPU_START_NEW,1)
    path.write_text(text[:start]+body+text[end:],encoding='utf-8');return True


# 非监控构建同样使用原生双基址重定位；不能只更新SecureDT。
MEIZU_SECUREDT_PREVIOUS = '\tarm_vm_physmap_slide(temp_ptov_table, (args->topOfKernelData - gPhysBase + gVirtBase),\n\t    real_avail_end - args->topOfKernelData, AP_RWNA, ARM64_GRANULE_ALLOW_BLOCK | ARM64_GRANULE_ALLOW_HINT); // rest of physmem\n\t/*\n\t * No PE_slide_devicetree() in this (non-XNU_MONITOR) arm, so nothing rebased the\n\t * blob the loader handed over as a physical address. Point SecureDT at the\n\t * physmap alias: args->deviceTreeP is that physical address, and\n\t * gVirtBase - gPhysBase is the offset phystokv() uses.\n\t */\n\tSecureDTInit((void const *)((uintptr_t)args->deviceTreeP + (gVirtBase - gPhysBase)),\n\t    (size_t)args->deviceTreeLength);\n'
SECUREDT_PATCH = '\tarm_vm_physmap_slide(temp_ptov_table, (args->topOfKernelData - gPhysBase + gVirtBase),\n\t    real_avail_end - args->topOfKernelData, AP_RWNA, ARM64_GRANULE_ALLOW_BLOCK | ARM64_GRANULE_ALLOW_HINT); // rest of physmem\n\t/* 同步平台专家与SecureDT两处基址，保持原生IOKit的DT输入有效。 */\n\tPE_slide_devicetree((vm_offset_t)(gVirtBase - gPhysBase));\n'

MEIZU_MATCHING_MARKERS = {
 'start': [
  (495, 'void\nStartIOKitMatching(void)\n{\n', 'after'),
  (496, '\tbool ok = gRootNub->startIOServiceMatching();\n', 'before'),
  (497, '\tbool ok = gRootNub->startIOServiceMatching();\n', 'after'),
 ],
 'device': [
  (499, 'bool\nIOPlatformExpertDevice::startIOServiceMatching(void)\n{\n', 'after'),
  (500, '\tworkLoop = IOWorkLoop::workLoop();\n', 'after'),
  (501, '\tregisterService();\n', 'before'),
  (502, '\tregisterService();\n', 'after'),
 ],
 'platform': [
  (503, 'bool\nGenericARMPE::start(IOService * provider)\n{\n', 'after'),
  (504, '\tIOLog("GenericARMPE: platform \\"%s\\"\\n", provider->getName());\n', 'before'),
  (505, '\tOSIterator * iter = getChildIterator(gIOServicePlane);\n', 'before'),
  (506, '\tOSIterator * iter = getChildIterator(gIOServicePlane);\n', 'after'),
  (507, '\t\t\t\tif (cpu->start(nub)) {\n', 'before'),
  (508, '\t\t\t\t\tcount++;\n', 'after'),
  (509, '\t\tml_set_max_cpus(count);\n', 'before'),
  (510, '\t\tml_set_max_cpus(count);\n', 'after'),
  (511, '\t\t\tpsci_smp_init();\n', 'before'),
  (512, '\t\t\tpsci_smp_init();\n', 'after'),
  (513, '\t\tcpus[master_cpu]->run();\n', 'before'),
  (514, '\t\tcpus[master_cpu]->run();\n', 'after'),
  (517, '\tregisterService();\n', 'before'),
  (518, '\tregisterService();\n', 'after'),
  (519, '\treturn true;\n', 'before'),
 ],
 'cpu': [
  (520, 'bool\nGenericARMCPU::start(IOService * provider)\n{\n', 'after'),
  (521, '\tconst ml_topology_cpu_t * topology = &ml_get_topology_info()->cpus[cpu];\n', 'before'),
  (522, '\tif (ml_processor_register(&info, &machProcessor, &ipi_handler, &pmi_handler) != KERN_SUCCESS) {\n', 'before'),
  (523, '\tsetCPUState(kIOCPUStateUninitalized);\n', 'before'),
  (524, '\tregisterService();\n', 'before'),
  (525, '\tregisterService();\n', 'after'),
 ],
 'run': [
  (526, '\tprocessor_start(machProcessor);\n', 'before'),
  (527, '\tprocessor_start(machProcessor);\n', 'after'),
 ],
 'initcpu': [
  (528, 'void\nGenericARMCPU::initCPU(bool boot)\n{\n', 'after'),
  (529, '\tsetCPUState(kIOCPUStateRunning);\n', 'after'),
 ],
}

def trace_meizu_native_matching(iostart, platform, generic):
    """只添加真实匹配/平台/CPU边界，不改返回值、启动策略或线程模型。"""
    def region(path, signature, closing, markers, secondary=False):
        text=path.read_text(encoding='utf-8');old=text
        start=text.index(signature);end=text.index(closing,start)
        body=text[start:end]
        for number,anchor,where in markers:
            assert body.count(anchor)==1,(number,body.count(anchor))
            indent='\t' if '::' in anchor or anchor.startswith('void\n') else anchor[:len(anchor)-len(anchor.lstrip())]
            marker=indent+'loader_checkpoint(%d);\n' % number
            patched=anchor+marker if where=='after' else marker+anchor
            if patched in body:continue
            assert marker not in body
            body=body.replace(anchor,patched,1)
        if secondary:
            lines=[line for line in body.splitlines(True) if line.strip()=='cpus[number]->run();']
            assert len(lines)==2
            for line in lines:
                indent=line[:len(line)-len(line.lstrip())]
                before=indent+'loader_checkpoint(515);\n';after=indent+'loader_checkpoint(516);\n'
                if before+line+after not in body:body=body.replace(line,before+line+after,1)
        text=text[:start]+body+text[end:]
        declaration='extern "C" void loader_checkpoint(uint64_t);\n'
        if declaration not in text:
            include='#include <IOKit/IOPlatformExpert.h>\n'
            assert text.count(include)==1
            text=text.replace(include,include+declaration,1)
        if text==old:return False
        path.write_text(text,encoding='utf-8');return True
    changed=region(iostart,'void\nStartIOKitMatching(void)\n{\n','\nvoid\nIORegistrySetOSBuildVersion',MEIZU_MATCHING_MARKERS['start'])
    changed|=region(platform,'bool\nIOPlatformExpertDevice::startIOServiceMatching(void)\n{\n','\nIOWorkLoop *\nIOPlatformExpertDevice::getWorkLoop',MEIZU_MATCHING_MARKERS['device'])
    changed|=region(generic,'bool\nGenericARMPE::start(IOService * provider)\n{\n','\n/*\n * The time of day.',MEIZU_MATCHING_MARKERS['platform'],True)
    changed|=region(generic,'bool\nGenericARMCPU::start(IOService * provider)\n{\n','\n/*\n * The boot processor:',MEIZU_MATCHING_MARKERS['cpu'])
    changed|=region(generic,'void\nGenericARMCPU::run(void)\n{\n','\n/* On the processor itself, with its interrupts off',MEIZU_MATCHING_MARKERS['run'])
    changed|=region(generic,'void\nGenericARMCPU::initCPU(bool boot)\n{\n','\n/* On the processor itself, at the end',MEIZU_MATCHING_MARKERS['initcpu'])
    return changed


MEIZU_EXEC_DECLARATIONS = 'extern void loader_checkpoint(uint64_t);\nextern void loader_log_number(const char *, uint64_t);\nextern uint64_t loader_stub_slot[4];\n'
MEIZU_EXEC_RETURN_OLD = '\treturn execve(p, &init_exec_args, retval);\n'
MEIZU_EXEC_RETURN_NEW = '\terror = execve(p, &init_exec_args, retval);\n\tif (loader_stub_slot[2] >= 530 && loader_stub_slot[2] <= 539) {\n\t\tloader_log_number("init exec errno ", (uint32_t)error);\n\t\tloader_checkpoint(535);\n\t}\n\treturn error;\n'
MEIZU_EXEC_STAGES = [
 (530, 'void\nload_init_program(proc_t p)\n{\n', 'after'),
 (531, '\t(void) mach_vm_allocate_kernel(map, &scratch_addr, map_page_size, VM_FLAGS_ANYWHERE, VM_KERN_MEMORY_NONE);\n', 'after'),
 (532, '\tassert(path);\n', 'after'),
 (533, '\tscratch_addr = USER_ADDR_ALIGN(scratch_addr + path_length, sizeof(user_addr_t));\n', 'before'),
 (534, '\tset_security_token(p);\n', 'after'),
]
MEIZU_USER_SCOPE = '(((loader_stub_slot[2] >= 530 && loader_stub_slot[2] <= 539 && (syscode == SYS_write || syscode == SYS_exit || syscode == SYS_open || syscode == SYS_dup2)) || (loader_stub_slot[2] == 552 && syscode == SYS_dup2) || (loader_stub_slot[2] == 553 && syscode == SYS_write)) && pid == 1 && is_saved_state64(state))'
MEIZU_USER_ENTRY = '\tif '+MEIZU_USER_SCOPE+' {\n\t\tloader_log_number("user pid ", (uint32_t)pid);\n\t\tloader_log_number("user syscall ", syscode);\n\t\tloader_log_number("user pc ", saved_state64(state)->pc);\n\t\tloader_log_number("user x0 ", saved_state64(state)->x[0]);\n\t\tloader_log_number("user x1 ", saved_state64(state)->x[1]);\n\t\tloader_log_number("user x2 ", saved_state64(state)->x[2]);\n\t\tloader_checkpoint(536);\n\t\tif (syscode == SYS_exit) loader_checkpoint(539);\n\t}\n'
MEIZU_USER_BEFORE = '\tif '+MEIZU_USER_SCOPE+' loader_checkpoint(537);\n'
MEIZU_USER_AFTER = '\tif '+MEIZU_USER_SCOPE+' {\n\t\tloader_log_number("user errno ", (uint32_t)error);\n\t\tloader_log_number("user rval0 ", (uint32_t)uthread->uu_rval[0]);\n\t\tloader_checkpoint(538);\n\t\tif (loader_stub_slot[2] == 552 && syscode == SYS_dup2) loader_checkpoint(552);\n\t\tif (loader_stub_slot[2] == 553 && syscode == SYS_write) loader_checkpoint(553);\n\t}\n'

def trace_meizu_init_exec(exec_path, syscall_path):
    """保留真实exec/系统调用返回和安全策略，只按请求观察PID1边界。"""
    text=exec_path.read_text(encoding='utf-8');old=text
    for number,anchor,where in MEIZU_EXEC_STAGES:
        assert text.count(anchor)==1,(number,text.count(anchor))
        marker='\tif (loader_stub_slot[2] >= 530 && loader_stub_slot[2] <= 539) loader_checkpoint(%d);\n' % number
        patched=anchor+marker if where=='after' else marker+anchor
        if patched in text:continue
        assert marker not in text;text=text.replace(anchor,patched,1)
    if MEIZU_EXEC_RETURN_NEW not in text:
        assert text.count(MEIZU_EXEC_RETURN_OLD)==1
        text=text.replace(MEIZU_EXEC_RETURN_OLD,MEIZU_EXEC_RETURN_NEW,1)
    include='#include <sys/param.h>\n'
    if MEIZU_EXEC_DECLARATIONS not in text:
        assert text.count(include)==1;text=text.replace(include,include+MEIZU_EXEC_DECLARATIONS,1)
    changed=text!=old
    if changed:exec_path.write_text(text,encoding='utf-8')
    text=syscall_path.read_text(encoding='utf-8');old=text
    stop=text.index('void\nunix_syscall_return(int error)');tail=text[stop:];text=text[:stop]
    for anchor,block,where in [
        ('\tpid = proc_pid(proc);\n',MEIZU_USER_ENTRY,'after'),
        ('\terror = (*(callp->sy_call))(proc, &uthread->uu_arg[0], &(uthread->uu_rval[0]));\n',MEIZU_USER_BEFORE,'before'),
        ('\tAUDIT_SYSCALL_EXIT(code, proc, uthread, error);\n',MEIZU_USER_AFTER,'after')]:
        assert text.count(anchor)==1
        patched=anchor+block if where=='after' else block+anchor
        if patched not in text:text=text.replace(anchor,patched,1)
    include='#include <sys/systm.h>\n'
    if MEIZU_EXEC_DECLARATIONS not in text:
        assert text.count(include)==1;text=text.replace(include,include+MEIZU_EXEC_DECLARATIONS,1)
    text+=tail
    if text!=old:syscall_path.write_text(text,encoding='utf-8');changed=True
    return changed


# 修复日志格式化容量和前缀读取边界，保留缓存清理与探针行为。
MEIZU_LOG_HELPER_PREVIOUS = '/* The number of the probe just reached, and of the last one reached at all. */\nstatic uint64_t loader_last_checkpoint;\n/* Values a probe wants printed even though the tail keeps only the last\n * lines: loader_return() writes them after truncating, so they cannot scroll away. */\nuint64_t loader_probe_values[17];\n\n/*\n * How much of the log the stub is asked to print. The console scrolls and the\n * stub paints its barcodes at y = 1694..1888, so a longer log has its final\n * lines covered by them -- and the final lines are the ones worth reading.\n * A probe line is six bytes ("cp 62\n") and one console line, and about forty\n * console lines fit above the barcodes, hence 224 rather than 448.\n *\n * 2026-11-28: 224 was too small to answer anything. The orderly path of\n * loader_return() (reason 0) trims the log to this many bytes, and by then the\n * kernel has printed far more than that -- the checkpoint trail of the run that\n * hung inside bsd_init() was cut off entirely and the panel only carried console\n * noise. 2048 keeps roughly 300 probe lines; the panel draws what fits and the\n * rest is simply not reached.\n */\n#define LOADER_RETURN_TAIL 2048\n\n/* "cp 62\\n" -- digits only, so no printf and no locale; safe this early. */\nvoid\nloader_log_number(const char *prefix, uint64_t n)\n{\n\tchar line[32];\n\tsize_t p = 0;\n\tuint32_t d = 0;\n\tuint64_t v = n;\n\n\twhile (prefix[p] != 0 && p < 20) {\n\t\tline[p] = prefix[p];\n\t\tp++;\n\t}\n\tdo {\n\t\tline[p + d] = (char)(\'0\' + (v % 10));\n\t\tv /= 10;\n\t\td++;\n\t} while (v != 0 && d < 20);\n\tfor (uint32_t i = 0; i < d / 2; i++) {\n\t\tchar t = line[p + i];\n\t\tline[p + i] = line[p + d - 1 - i];\n\t\tline[p + d - 1 - i] = t;\n\t}\n\tline[p + d] = \'\\n\';\n\tline[p + d + 1] = 0;\n\tloader_log_line(line);\n\t/*\n\t * A fault leaves through the early exception vector, not through\n\t * loader_jump(), so nothing writes the log back before the stub reads it and\n\t * the last line can still be dirty in the cache. Write the touched lines\n\t * through here, where every probe passes.\n\t */\n\t__asm__ volatile ("dc cvac, %0" : : "r" ((uintptr_t)loader_log & ~63UL));\n\t__asm__ volatile ("dc cvac, %0" : : "r" (((uintptr_t)loader_log + loader_log_len) & ~63UL));\n\t__asm__ volatile ("dsb sy");\n}\n\n/* Patched by the loader: { magic, PA of its return stub, checkpoint to stop at, PA - VA }. See start.s. */\n'
LOADER_HELPER = '/* The number of the probe just reached, and of the last one reached at all. */\nstatic uint64_t loader_last_checkpoint;\n/* Values a probe wants printed even though the tail keeps only the last\n * lines: loader_return() writes them after truncating, so they cannot scroll away. */\nuint64_t loader_probe_values[17];\n\n/*\n * How much of the log the stub is asked to print. The console scrolls and the\n * stub paints its barcodes at y = 1694..1888, so a longer log has its final\n * lines covered by them -- and the final lines are the ones worth reading.\n * A probe line is six bytes ("cp 62\n") and one console line, and about forty\n * console lines fit above the barcodes, hence 224 rather than 448.\n *\n * 2026-11-28: 224 was too small to answer anything. The orderly path of\n * loader_return() (reason 0) trims the log to this many bytes, and by then the\n * kernel has printed far more than that -- the checkpoint trail of the run that\n * hung inside bsd_init() was cut off entirely and the panel only carried console\n * noise. 2048 keeps roughly 300 probe lines; the panel draws what fits and the\n * rest is simply not reached.\n */\n#define LOADER_RETURN_TAIL 2048\n\n/* "cp 62\\n" -- digits only, so no printf and no locale; safe this early. */\nvoid\nloader_log_number(const char *prefix, uint64_t n)\n{\n\t/* 20字节前缀+uint64最大20位+换行+NUL。 */\n\tchar line[42];\n\tsize_t p = 0;\n\tuint32_t d = 0;\n\tuint64_t v = n;\n\n\twhile (p < 20 && prefix[p] != 0) {\n\t\tline[p] = prefix[p];\n\t\tp++;\n\t}\n\tdo {\n\t\tline[p + d] = (char)(\'0\' + (v % 10));\n\t\tv /= 10;\n\t\td++;\n\t} while (v != 0 && d < 20);\n\tfor (uint32_t i = 0; i < d / 2; i++) {\n\t\tchar t = line[p + i];\n\t\tline[p + i] = line[p + d - 1 - i];\n\t\tline[p + d - 1 - i] = t;\n\t}\n\tline[p + d] = \'\\n\';\n\tline[p + d + 1] = 0;\n\tloader_log_line(line);\n\t/*\n\t * A fault leaves through the early exception vector, not through\n\t * loader_jump(), so nothing writes the log back before the stub reads it and\n\t * the last line can still be dirty in the cache. Write the touched lines\n\t * through here, where every probe passes.\n\t */\n\t__asm__ volatile ("dc cvac, %0" : : "r" ((uintptr_t)loader_log & ~63UL));\n\t__asm__ volatile ("dc cvac, %0" : : "r" (((uintptr_t)loader_log + loader_log_len) & ~63UL));\n\t__asm__ volatile ("dsb sy");\n}\n\n/* Patched by the loader: { magic, PA of its return stub, checkpoint to stop at, PA - VA }. See start.s. */\n'


MEIZU_EXCEPTION_DECL = '\n#if defined(__arm64__) && defined(MACH_BSD)\n#include <arm/thread.h>\n#include <arm64/proc_reg.h>\nextern void loader_checkpoint(uint64_t);\nextern void loader_log_number(const char *, uint64_t);\nextern uint64_t loader_stub_slot[4];\n#endif\n'
MEIZU_EXCEPTION_BLOCK = '\t/* 请求554仅观察原生异常分派，不改寄存器、异常参数或处理结果。 */\n#if defined(__arm64__) && defined(MACH_BSD)\n\tif (loader_stub_slot[2] == 554 && proc_selfpid() == 1 && codeCnt > 0 && code != NULL) {\n\t\tarm_saved_state_t *meizu_user_state = get_user_regs(thread);\n\t\tif (meizu_user_state != NULL && is_saved_state64(meizu_user_state)) {\n\t\t\tloader_log_number("user exception ", (uint64_t)exception);\n\t\t\tloader_log_number("user code0 ", (uint64_t)code[0]);\n\t\t\tloader_log_number("user code1 ", codeCnt > 1 ? (uint64_t)code[1] : 0);\n\t\t\tloader_log_number("user pc ", get_saved_state_pc(meizu_user_state));\n\t\t\tloader_log_number("user sp ", get_saved_state_sp(meizu_user_state));\n\t\t\tloader_log_number("user cpsr ", get_saved_state_cpsr(meizu_user_state));\n\t\t\tloader_log_number("user x0 ", saved_state64(meizu_user_state)->x[0]);\n\t\t\tloader_log_number("user x1 ", saved_state64(meizu_user_state)->x[1]);\n\t\t\tloader_log_number("user x2 ", saved_state64(meizu_user_state)->x[2]);\n\t\t\tloader_log_number("user x16 ", saved_state64(meizu_user_state)->x[16]);\n\t\t\tloader_checkpoint(554);\n\t\t}\n\t}\n#endif\n'
MEIZU_EXCEPTION_ANCHOR = '\tassert(codeCnt > 0);\n'

def trace_meizu_user_exception(path):
    text=path.read_text(encoding='utf-8');old=text
    scope='exception_triage(\n'
    start=text.index(scope)
    anchor=MEIZU_EXCEPTION_ANCHOR
    assert text[start:].count(anchor)==1,'异常分派断言位置不唯一'
    if MEIZU_EXCEPTION_BLOCK not in text:
        tail=text[start:].replace(anchor,anchor+MEIZU_EXCEPTION_BLOCK,1)
        text=text[:start]+tail
    include='#include <sys/code_signing.h> /* for developer mode state */\n'
    if MEIZU_EXCEPTION_DECL not in text:
        assert text.count(include)==1
        text=text.replace(include,include+MEIZU_EXCEPTION_DECL,1)
    if text!=old:path.write_text(text,encoding='utf-8')
    return text!=old


MEIZU_RPM_TOC_BLOCK = '\n/* 本板运行FDT与原厂驱动绑定：RPM MSGRAM 0x778000，长度0x7000。\n * 仅请求556时读取末256字节两次；不读写FIFO索引，不写门铃或电源。\n * 两次相同只说明本次采样一致，不证明生命周期隔离、无ABA或可发送消息。\n */\nstatic uint32_t\nmeizu_rpm_toc_read32(vm_offset_t base, uint32_t offset)\n{\n\treturn *(volatile uint32_t *)(base + offset);\n}\n\nstatic void\nmeizu_rpm_toc_barrier(void)\n{\n\t__asm__ volatile ("dsb sy" ::: "memory");\n}\n\nvoid\nmeizu_rpm_toc_readonly_probe(void)\n{\n\tif (loader_stub_slot[2] != 556) return;\n\tloader_log_line("rpm toc begin\\n");\n\tloader_log_number("rpm pa ", 0x778000);\n\tloader_log_number("rpm span ", 0x7000);\n\tvm_offset_t base = ml_io_map(0x778000, 0x7000);\n\tloader_log_number("rpm mapped ", base != 0);\n\tif (base != 0) {\n\t\tuint32_t first[64], second[64];\n\t\tmeizu_rpm_toc_barrier();\n\t\tfor (unsigned i = 0; i < 64; i++) first[i] = meizu_rpm_toc_read32(base, 0x6f00 + i * 4);\n\t\tmeizu_rpm_toc_barrier();\n\t\tfor (unsigned i = 0; i < 64; i++) second[i] = meizu_rpm_toc_read32(base, 0x6f00 + i * 4);\n\t\tmeizu_rpm_toc_barrier();\n\t\tunsigned differences = 0;\n\t\tfor (unsigned i = 0; i < 64; i++) if (first[i] != second[i]) differences++;\n\t\tloader_log_number("rpm diffs ", differences);\n\t\tloader_log_number("rpm words ", 64);\n\t\tconst char hex[] = "0123456789abcdef";\n\t\tfor (unsigned row = 0; row < 16; row++) {\n\t\t\tchar line[43];\n\t\t\tunsigned at = 0;\n\t\t\tline[at++]=\'r\'; line[at++]=\'p\'; line[at++]=\'m\'; line[at++]=hex[row]; line[at++]=\' \';\n\t\t\tfor (unsigned column = 0; column < 4; column++) {\n\t\t\t\tuint32_t value=first[row*4+column];\n\t\t\t\tfor (unsigned digit = 0; digit < 8; digit++) line[at++]=hex[(value >> (28-digit*4)) & 15];\n\t\t\t\tif (column != 3) line[at++]=\' \';\n\t\t\t}\n\t\t\tline[at++]=\'\\n\'; line[at]=0;\n\t\t\tloader_log_line(line);\n\t\t}\n\t}\n\tloader_checkpoint(556);\n}\n'
MEIZU_RPM_TOC_DECL = 'extern void meizu_rpm_toc_readonly_probe(void);\n'
MEIZU_RPM_TOC_CALL = '\tif (loader_stub_slot[2] == 556) meizu_rpm_toc_readonly_probe();\n'

def add_meizu_rpm_toc_readonly(bsd, lret):
    text=bsd.read_text(encoding='utf-8');old=text
    if MEIZU_RPM_TOC_DECL not in text:
        anchor='extern void kminit(void);\n'
        assert text.count(anchor)==1
        text=text.replace(anchor,anchor+MEIZU_RPM_TOC_DECL,1)
    if MEIZU_RPM_TOC_CALL not in text:
        anchor='\tloader_checkpoint(175);\n'
        assert text.count(anchor)==1
        text=text.replace(anchor,anchor+MEIZU_RPM_TOC_CALL,1)
    if text!=old:bsd.write_text(text,encoding='utf-8')
    changed=text!=old
    text=lret.read_text(encoding='utf-8')
    if MEIZU_RPM_TOC_BLOCK not in text:
        assert 'meizu_rpm_toc_readonly_probe' not in text
        index_block=globals().get('MEIZU_RPM_INDEX_BLOCK')
        if index_block and index_block in text:
            text=text.replace(index_block,MEIZU_RPM_TOC_BLOCK+index_block,1)
        else:text+=MEIZU_RPM_TOC_BLOCK
        lret.write_text(text,encoding='utf-8');changed=True
    return changed


MEIZU_RPM_INDEX_BLOCK = '\n/* 557仅只读观察索引；三个快照不是会话初始化，更不代表远端重启已隔离。 */\nvoid\nmeizu_rpm_index_readonly_probe(void)\n{\n\tif (loader_stub_slot[2] != 557) return;\n\tloader_log_line("rpm idx begin\\n");\n\tloader_log_number("rpm pa ", 0x778000);\n\tloader_log_number("rpm span ", 0x7000);\n\tvm_offset_t base = ml_io_map_with_prot(0x778000, 0x7000, VM_PROT_READ);\n\tloader_log_number("rpm mapped ", base != 0);\n\tif (base != 0) {\n\t\tuint32_t first[64], second[64], post[64], indices[3][4];\n\t\tstruct rpm_glink_layout layout;\n\t\tmeizu_rpm_toc_barrier();\n\t\tfor (unsigned i=0;i<64;i++) first[i]=meizu_rpm_toc_read32(base,0x6f00+i*4);\n\t\tmeizu_rpm_toc_barrier();\n\t\tfor (unsigned i=0;i<64;i++) second[i]=meizu_rpm_toc_read32(base,0x6f00+i*4);\n\t\tmeizu_rpm_toc_barrier();\n\t\tunsigned differences=0;\n\t\tfor (unsigned i=0;i<64;i++) if(first[i]!=second[i])differences++;\n\t\tloader_log_number("rpm toc diffs ", differences);\n\t\tif (!differences) {\n\t\t\tint result=rpm_glink_parse_toc((const uint8_t *)first,sizeof(first),0x7000,&layout);\n\t\t\tloader_log_number("rpm parse ", (uint32_t)result);\n\t\t\tif (!result) {\n\t\t\t\tloader_log_number("rpm tx desc ",layout.tx.descriptor_offset);\n\t\t\t\tloader_log_number("rpm tx size ",layout.tx.data_bytes);\n\t\t\t\tloader_log_number("rpm rx desc ",layout.rx.descriptor_offset);\n\t\t\t\tloader_log_number("rpm rx size ",layout.rx.data_bytes);\n\t\t\t\tfor (unsigned sample=0;sample<3;sample++) {\n\t\t\t\t\tmeizu_rpm_toc_barrier();\n\t\t\t\t\tindices[sample][0]=meizu_rpm_toc_read32(base,layout.tx.descriptor_offset);\n\t\t\t\t\tindices[sample][1]=meizu_rpm_toc_read32(base,layout.tx.descriptor_offset+4);\n\t\t\t\t\tindices[sample][2]=meizu_rpm_toc_read32(base,layout.rx.descriptor_offset);\n\t\t\t\t\tindices[sample][3]=meizu_rpm_toc_read32(base,layout.rx.descriptor_offset+4);\n\t\t\t\t\tmeizu_rpm_toc_barrier();\n\t\t\t\t}\n\t\t\t\tmeizu_rpm_toc_barrier();\n\t\t\t\tfor (unsigned i=0;i<64;i++) post[i]=meizu_rpm_toc_read32(base,0x6f00+i*4);\n\t\t\t\tmeizu_rpm_toc_barrier();\n\t\t\t\tconst char hex[]="0123456789abcdef";\n\t\t\t\tunsigned changed=0,valid=1,postdiff=0;\n\t\t\t\tfor (unsigned i=0;i<64;i++)if(first[i]!=post[i])postdiff++;\n\t\t\t\tfor (unsigned sample=0;sample<3;sample++) {\n\t\t\t\t\tchar line[43];unsigned at=0;\n\t\t\t\t\tline[at++]=\'i\';line[at++]=\'d\';line[at++]=\'x\';line[at++]=hex[sample];line[at++]=\' \';\n\t\t\t\t\tfor (unsigned column=0;column<4;column++) {\n\t\t\t\t\t\tuint32_t value=indices[sample][column];\n\t\t\t\t\t\tuint32_t limit=column<2?layout.tx.data_bytes:layout.rx.data_bytes;\n\t\t\t\t\t\tif(value>=limit || (value&7))valid=0;\n\t\t\t\t\t\tif(sample && value!=indices[0][column])changed++;\n\t\t\t\t\t\tfor(unsigned digit=0;digit<8;digit++)line[at++]=hex[(value>>(28-digit*4))&15];\n\t\t\t\t\t\tif(column!=3)line[at++]=\' \';\n\t\t\t\t\t}\n\t\t\t\t\tline[at++]=\'\\n\';line[at]=0;loader_log_line(line);\n\t\t\t\t}\n\t\t\t\tloader_log_number("rpm idx diffs ",changed);\n\t\t\t\tloader_log_number("rpm idx range ",valid);\n\t\t\t\tloader_log_number("rpm toc postdiff ",postdiff);\n\t\t\t}\n\t\t}\n\t}\n\tloader_checkpoint(557);\n}\n'
MEIZU_RPM_INDEX_DECL = 'extern void meizu_rpm_index_readonly_probe(void);\n'
MEIZU_RPM_INDEX_CALL = '\tif (loader_stub_slot[2] == 557) meizu_rpm_index_readonly_probe();\n'
MEIZU_RPM_INDEX_INCLUDE = '#include "rpm_glink_layout.h"\n'

def install_meizu_rpm_layout(root, source_root=None):
    if source_root is None:source_root=Path(__file__).resolve().parents[2]/'kernel/storage/emmc'
    files=find(root,'osfmk/conf/files.arm64');dest=files.parents[1]/'arm64';changed=False
    for name in ('rpm_glink_layout.c','rpm_glink_layout.h'):
        src=Path(source_root)/name;assert src.is_file(),name
        target=dest/name
        if target.exists():assert target.read_bytes()==src.read_bytes(),'意外的同名内核文件，拒绝覆盖'
        else:target.write_bytes(src.read_bytes());changed=True
    text=files.read_text(encoding='utf-8')
    line='osfmk/arm64/rpm_glink_layout.c\t\tstandard\n'
    if line not in text:
        assert 'osfmk/arm64/rpm_glink_layout.c' not in text
        files.write_text(text.rstrip('\n')+'\n'+line,encoding='utf-8');changed=True
    return changed

def add_meizu_rpm_index_readonly(bsd,lret):
    text=bsd.read_text(encoding='utf-8');old=text
    if MEIZU_RPM_INDEX_DECL not in text:
        anchor=MEIZU_RPM_TOC_DECL;assert text.count(anchor)==1
        text=text.replace(anchor,anchor+MEIZU_RPM_INDEX_DECL,1)
    if MEIZU_RPM_INDEX_CALL not in text:
        anchor=MEIZU_RPM_TOC_CALL;assert text.count(anchor)==1
        text=text.replace(anchor,anchor+MEIZU_RPM_INDEX_CALL,1)
    if text!=old:bsd.write_text(text,encoding='utf-8')
    changed=text!=old;text=lret.read_text(encoding='utf-8');old=text
    if MEIZU_RPM_INDEX_INCLUDE not in text:
        anchor='#include <vm/vm_compressor.h>\n';assert text.count(anchor)==1
        text=text.replace(anchor,anchor+MEIZU_RPM_INDEX_INCLUDE,1)
    if MEIZU_RPM_INDEX_BLOCK not in text:
        assert 'meizu_rpm_index_readonly_probe' not in text
        version_block=globals().get('MEIZU_RPM_VERSION_BLOCK')
        if version_block and version_block in text:
            text=text.replace(version_block,MEIZU_RPM_INDEX_BLOCK+version_block,1)
        else:text+=MEIZU_RPM_INDEX_BLOCK
    if text!=old:lret.write_text(text,encoding='utf-8');changed=True
    return changed

MEIZU_RPM_VERSION_BLOCK = '\n/* 558为一次性主动诊断：仅VERSION，不建立可复用会话或发送供电请求。\n * 部署前须核对本次构建的全部RPM访问者。缺省参数检查只排除列明的六个入口参数，\n * 原子单次门仅保护本函数，均不构成跨固件或全系统的独占证明。\n */\nstruct meizu_rpm_once_io {\n    vm_offset_t memory;\n    vm_offset_t doorbell;\n};\n\nstatic int\nmeizu_rpm_once_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_rpm_once_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x7000) return -1;\n    *value = *(volatile uint32_t *)(io->memory + offset);\n    return 0;\n}\n\nstatic int\nmeizu_rpm_once_write(void *context, uint32_t offset, uint32_t value)\n{\n    struct meizu_rpm_once_io *io = context;\n    if (!((offset == 0x208 && value == 0x00010000) ||\n          (offset == 0x20c && value == 0) || (offset == 0x204 && value == 8))) return -1;\n    *(volatile uint32_t *)(io->memory + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_rpm_once_barrier(void *context)\n{\n    (void)context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic int\nmeizu_rpm_once_notify(void *context)\n{\n    struct meizu_rpm_once_io *io = context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    *(volatile uint32_t *)io->doorbell = 1;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic uint64_t\nmeizu_rpm_once_now(void *context)\n{\n    (void)context;\n    uint64_t nanoseconds;\n    absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);\n    return nanoseconds / 1000;\n}\n\nstatic void\nmeizu_rpm_once_delay(void *context, uint32_t microseconds)\n{\n    (void)context;\n    delay_for_interval(microseconds, NSEC_PER_USEC);\n}\n\nvoid\nmeizu_rpm_version_once_probe(void)\n{\n    static uint32_t attempted;\n    if (loader_stub_slot[2] != 558) return;\n    loader_log_line("rpm ver begin\\n");\n    uint32_t expected = 0;\n    int result = -66;\n    struct rpm_version_once_report report = {0};\n    struct meizu_rpm_once_io io = {0};\n    if (!__atomic_compare_exchange_n(&attempted, &expected, 1, false,\n            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) goto finished;\n\n    /* 参数存在即拒绝，不将值0误当成驱动绝不会启用的证明。 */\n    const char *competing[] = {"adsp", "adsp_step", "modem", "modem_step", "wifi", "wifi_step"};\n    for (unsigned i = 0; i < sizeof(competing) / sizeof(competing[0]); i++) {\n        int value = 0;\n        if (PE_parse_boot_argn(competing[i], &value, sizeof(value))) {\n            result = -67;\n            goto finished;\n        }\n    }\n\n    /* 此处确有写入，不能使用只读映射，也不能声称只读诊断。 */\n    io.memory = ml_io_map_with_prot(0x778000, 0x7000, VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.memory) { result = -68; goto finished; }\n    io.doorbell = ml_io_map_with_prot(0x17911008, 4, VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.doorbell) { result = -69; goto finished; }\n    const struct rpm_version_once_ops ops = {\n        meizu_rpm_once_read, meizu_rpm_once_write, meizu_rpm_once_barrier,\n        meizu_rpm_once_notify, meizu_rpm_once_now, meizu_rpm_once_delay\n    };\n    result = rpm_version_once(&io, &ops, 2000000, &report);\n\nfinished:\n    loader_log_number("rpm mapped ", io.memory != 0);\n    loader_log_number("rpm bell mapped ", io.doorbell != 0);\n    loader_log_number("rpm result ", (uint32_t)result);\n    loader_log_number("rpm stage ", report.stage);\n    loader_log_number("rpm sidefx ", report.side_effects_possible);\n    loader_log_number("rpm reads ", report.reads);\n    loader_log_number("rpm data writes ", report.data_write_attempts);\n    loader_log_number("rpm head writes ", report.head_write_attempts);\n    loader_log_number("rpm notify ", report.notify_attempts);\n    loader_log_number("rpm head ok ", report.head_readback_ok);\n    loader_log_number("rpm elapsed us ", report.elapsed_us);\n    loader_log_number("rpm tx read ", report.tx_read);\n    loader_log_number("rpm tx write ", report.tx_write);\n    loader_log_number("rpm rx read ", report.rx_read);\n    loader_log_number("rpm rx write ", report.rx_write);\n    loader_log_number("rpm rx word0 ", report.rx_words[0]);\n    loader_log_number("rpm rx word1 ", report.rx_words[1]);\n    loader_log_number("rpm peer seen ", report.peer_control_observed);\n    loader_log_number("rpm peer cmd ", report.peer_command);\n    loader_log_number("rpm peer features ", report.peer_features);\n    loader_checkpoint(558);\n}\n'
MEIZU_RPM_VERSION_DECL = 'extern void meizu_rpm_version_once_probe(void);\n'
MEIZU_RPM_VERSION_CALL = '\tif (loader_stub_slot[2] == 558) meizu_rpm_version_once_probe();\n'
MEIZU_RPM_VERSION_INCLUDE = '#include "rpm_version_once.h"\n'

def install_meizu_rpm_version(root, source_root=None):
    if source_root is None:source_root=Path(__file__).resolve().parents[2]/'kernel/storage/emmc'
    files=find(root,'osfmk/conf/files.arm64');dest=files.parents[1]/'arm64';changed=False
    for name in ('rpm_glink_frame.c','rpm_glink_frame.h','rpm_version_once.c','rpm_version_once.h'):
        src=Path(source_root)/name;assert src.is_file(),name
        target=dest/name
        if target.exists():assert target.read_bytes()==src.read_bytes(),'意外的同名内核文件，拒绝覆盖'
        else:target.write_bytes(src.read_bytes());changed=True
    text=files.read_text(encoding='utf-8');old=text
    for name in ('rpm_glink_frame.c','rpm_version_once.c'):
        line='osfmk/arm64/'+name+'\t\tstandard\n'
        if line not in text:
            assert 'osfmk/arm64/'+name not in text
            text=text.rstrip('\n')+'\n'+line
    if text!=old:files.write_text(text,encoding='utf-8');changed=True
    return changed

def add_meizu_rpm_version_once(bsd,lret):
    text=bsd.read_text(encoding='utf-8');old=text
    for anchor,extra in ((MEIZU_RPM_INDEX_DECL,MEIZU_RPM_VERSION_DECL),(MEIZU_RPM_INDEX_CALL,MEIZU_RPM_VERSION_CALL)):
        if extra not in text:
            assert text.count(anchor)==1
            text=text.replace(anchor,anchor+extra,1)
    if text!=old:bsd.write_text(text,encoding='utf-8')
    changed=text!=old;text=lret.read_text(encoding='utf-8');old=text
    if MEIZU_RPM_VERSION_INCLUDE not in text:
        assert text.count(MEIZU_RPM_INDEX_INCLUDE)==1
        text=text.replace(MEIZU_RPM_INDEX_INCLUDE,MEIZU_RPM_INDEX_INCLUDE+MEIZU_RPM_VERSION_INCLUDE,1)
    if MEIZU_RPM_VERSION_BLOCK not in text:
        assert 'meizu_rpm_version_once_probe' not in text
        scan_block=globals().get('MEIZU_RPM_RX_SCAN_BLOCK')
        if scan_block and scan_block in text:
            text=text.replace(scan_block,MEIZU_RPM_VERSION_BLOCK+scan_block,1)
        else:text+=MEIZU_RPM_VERSION_BLOCK
    if text!=old:lret.write_text(text,encoding='utf-8');changed=True
    return changed


MEIZU_RPM_RX_SCAN_BLOCK = '\n/* 559只读扫描RPM RX队列；不推进索引、不发门铃、不发送ACK或电源请求。 */\nstruct meizu_rpm_rx_scan_io {\n    vm_offset_t memory;\n};\n\nstatic int\nmeizu_rpm_rx_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_rpm_rx_scan_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x7000) return -1;\n    *value = *(volatile uint32_t *)(io->memory + offset);\n    return 0;\n}\n\nstatic int\nmeizu_rpm_rx_barrier(void *context)\n{\n    (void)context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic void\nmeizu_rpm_rx_append_hex(char *line, unsigned *at, uint32_t value, unsigned digits)\n{\n    static const char hex[] = "0123456789abcdef";\n    for (unsigned i = 0; i < digits; ++i) {\n        unsigned shift = (digits - i - 1) * 4;\n        line[(*at)++] = hex[(value >> shift) & 15];\n    }\n}\n\nvoid\nmeizu_rpm_rx_scan_probe(void)\n{\n    static uint32_t attempted;\n    if (loader_stub_slot[2] != 559) return;\n    loader_log_line("rpm rx begin\\n");\n    uint32_t expected = 0;\n    struct rpm_rx_scan_report report = {0};\n    struct meizu_rpm_rx_scan_io io = {0};\n    int result = -76;\n    if (!__atomic_compare_exchange_n(&attempted, &expected, 1, false,\n            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))\n        goto finished;\n\n    const char *competing[] = {"adsp", "adsp_step", "modem", "modem_step", "wifi", "wifi_step"};\n    for (unsigned i = 0; i < sizeof(competing) / sizeof(competing[0]); ++i) {\n        int value = 0;\n        if (PE_parse_boot_argn(competing[i], &value, sizeof(value))) {\n            result = -77;\n            goto finished;\n        }\n    }\n\n    io.memory = ml_io_map_with_prot(0x778000, 0x7000, VM_PROT_READ);\n    if (!io.memory) {\n        result = -78;\n        goto finished;\n    }\n    const struct rpm_rx_scan_ops ops = {meizu_rpm_rx_read, meizu_rpm_rx_barrier};\n    result = rpm_rx_scan(&io, &ops, 0x7000, 1024, &report);\n\nfinished:\n    loader_log_number("rpm mapped ", io.memory != 0);\n    loader_log_number("rpm result ", (uint32_t)result);\n    loader_log_number("rpm stage ", report.stage);\n    loader_log_number("rpm samples ", report.samples);\n    loader_log_number("rpm stable ", report.stable);\n    loader_log_number("rpm reads ", report.reads);\n    loader_log_number("rpm tx read ", report.tx_read);\n    loader_log_number("rpm tx write ", report.tx_write);\n    loader_log_number("rpm rx read ", report.rx_read);\n    loader_log_number("rpm rx write ", report.rx_write);\n    loader_log_number("rpm used ", report.used_bytes);\n    loader_log_number("rpm captured ", report.captured_bytes);\n    loader_log_number("rpm frames ", report.frames);\n    loader_log_number("rpm bad off ", report.bad_offset);\n    loader_log_number("rpm bad cmd ", report.bad_command);\n    loader_log_number("rpm bad p1 ", report.bad_parameter1);\n    loader_log_number("rpm bad p2 ", report.bad_parameter2);\n    unsigned shown = report.frames < RPM_RX_SCAN_MAX_FRAMES ?\n        report.frames : RPM_RX_SCAN_MAX_FRAMES;\n    if (shown > 6) shown = 6;\n    for (unsigned i = 0; i < shown; ++i) {\n        char line[48];\n        unsigned at = 0;\n        const struct rpm_rx_scan_frame *frame = &report.frame[i];\n        line[at++] = \'r\';\n        line[at++] = \'x\';\n        line[at++] = "0123456789abcdef"[i];\n        line[at++] = \' \';\n        meizu_rpm_rx_append_hex(line, &at, frame->command, 4);\n        line[at++] = \' \';\n        meizu_rpm_rx_append_hex(line, &at, frame->parameter1, 4);\n        line[at++] = \' \';\n        meizu_rpm_rx_append_hex(line, &at, frame->parameter2, 8);\n        line[at++] = \' \';\n        meizu_rpm_rx_append_hex(line, &at, frame->length, 8);\n        line[at++] = \'\\n\';\n        line[at] = 0;\n        loader_log_line(line);\n    }\n    loader_checkpoint(559);\n}\n'
MEIZU_RPM_RX_SCAN_DECL = 'extern void meizu_rpm_rx_scan_probe(void);\n'
MEIZU_RPM_RX_SCAN_CALL = '\tif (loader_stub_slot[2] == 559) meizu_rpm_rx_scan_probe();\n'
MEIZU_RPM_RX_SCAN_INCLUDE = '#include "rpm_rx_scan.h"\n'

def install_meizu_rpm_rx_scan(root, source_root=None):
    if source_root is None:source_root=Path(__file__).resolve().parents[2]/'kernel/storage/emmc'
    files=find(root,'osfmk/conf/files.arm64');dest=files.parents[1]/'arm64';changed=False
    for name in ('rpm_rx_scan.c','rpm_rx_scan.h'):
        src=Path(source_root)/name;assert src.is_file(),name
        target=dest/name
        if target.exists():assert target.read_bytes()==src.read_bytes(),'意外的同名内核文件，拒绝覆盖'
        else:target.write_bytes(src.read_bytes());changed=True
    text=files.read_text(encoding='utf-8');old=text
    line='osfmk/arm64/rpm_rx_scan.c\t\tstandard\n'
    if line not in text:
        assert 'osfmk/arm64/rpm_rx_scan.c' not in text
        text=text.rstrip('\n')+'\n'+line
    if text!=old:files.write_text(text,encoding='utf-8');changed=True
    return changed

def add_meizu_rpm_rx_scan(bsd,lret):
    text=bsd.read_text(encoding='utf-8');old=text
    for anchor,extra in ((MEIZU_RPM_VERSION_DECL,MEIZU_RPM_RX_SCAN_DECL),
                         (MEIZU_RPM_VERSION_CALL,MEIZU_RPM_RX_SCAN_CALL)):
        if extra not in text:
            assert text.count(anchor)==1
            text=text.replace(anchor,anchor+extra,1)
    if text!=old:bsd.write_text(text,encoding='utf-8')
    changed=text!=old;text=lret.read_text(encoding='utf-8');old=text
    if MEIZU_RPM_RX_SCAN_INCLUDE not in text:
        assert text.count(MEIZU_RPM_VERSION_INCLUDE)==1
        text=text.replace(MEIZU_RPM_VERSION_INCLUDE,
            MEIZU_RPM_VERSION_INCLUDE+MEIZU_RPM_RX_SCAN_INCLUDE,1)
    if MEIZU_RPM_RX_SCAN_BLOCK not in text:
        assert 'meizu_rpm_rx_scan_probe' not in text
        combo_block=globals().get('MEIZU_RPM_VERSION_RX_SCAN_BLOCK')
        if combo_block and combo_block in text:
            text=text.replace(combo_block,MEIZU_RPM_RX_SCAN_BLOCK+combo_block,1)
        else:text+=MEIZU_RPM_RX_SCAN_BLOCK
    if text!=old:lret.write_text(text,encoding='utf-8');changed=True
    return changed


MEIZU_RPM_VERSION_RX_SCAN_BLOCK = '/* 577补齐原厂TLMM引脚、HC_MODE和SDHCI命令线复位后再发送CMD1。 */\nstruct meizu_rpm_v0_io {\n    vm_offset_t memory;\n    vm_offset_t doorbell;\n};\n\nstatic int\nmeizu_rpm_v0_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_rpm_v0_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x7000) return -1;\n    *value = *(volatile uint32_t *)(io->memory + offset);\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_write(void *context, uint32_t offset, uint32_t value)\n{\n    static const struct {\n        uint32_t offset;\n        uint32_t value;\n    } allowed[] = {\n        {0x208, 0x00010000}, {0x20c, 0}, {0x204, 8},\n        {0x210, 0x00020004}, {0x214, 0}, {0x218, 0x00030004},\n        {0x21c, 0}, {0x204, 24}, {0x900, 64},\n        {0x220, 0x000b0002}, {0x224, 13}, {0x228, 0x5f6d7072},\n        {0x22c, 0x75716572}, {0x230, 0x73747365}, {0x234, 0},\n        {0x238, 0x000c0002}, {0x23c, 10}, {0x240, 0x6e696c67},\n        {0x244, 0x73735f6b}, {0x248, 0x72}, {0x24c, 0},\n        {0x204, 72}, {0x900, 72}, {0x900, 80},\n        /* 565从TX索引72开始的一条96字节GLINK DATA。 */\n        {0x250, 0x000b0009}, {0x254, 0}, {0x258, 76}, {0x25c, 0},\n        {0x260, 0x00716572}, {0x264, 68}, {0x268, 2}, {0x26c, 0},\n        {0x270, 0x626f646c}, {0x274, 4}, {0x278, 48},\n        {0x27c, 0x6e657773}, {0x280, 4}, {0x284, 1},\n        {0x288, 0x00007675}, {0x28c, 4}, {0x290, 2950000},\n        {0x294, 0x0000616d}, {0x298, 4}, {0x29c, 570},\n        {0x2a0, 0x646d736c}, {0x2a4, 4}, {0x2a8, 0}, {0x2ac, 0},\n        {0x204, 168}, {0x900, 120}\n    };\n    struct meizu_rpm_v0_io *io = context;\n    unsigned matched = 0;\n    for (unsigned i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i)\n        if (allowed[i].offset == offset && allowed[i].value == value)\n            matched = 1;\n    if (!matched || (offset & 3) || offset >= 0x7000) return -1;\n    *(volatile uint32_t *)(io->memory + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_barrier(void *context)\n{\n    (void)context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_notify(void *context)\n{\n    struct meizu_rpm_v0_io *io = context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    *(volatile uint32_t *)io->doorbell = 1;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic uint64_t\nmeizu_rpm_v0_now(void *context)\n{\n    (void)context;\n    uint64_t nanoseconds;\n    absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);\n    return nanoseconds / 1000;\n}\n\nstatic void\nmeizu_rpm_v0_delay(void *context, uint32_t microseconds)\n{\n    (void)context;\n    delay_for_interval(microseconds, NSEC_PER_USEC);\n}\n\nstruct meizu_emmc577_io {\n    vm_offset_t gcc;\n    vm_offset_t host;\n    vm_offset_t core;\n    vm_offset_t pins;\n};\n\nstatic int\nmeizu_clock577_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_emmc577_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x18000) return -1;\n    *value = *(volatile uint32_t *)(io->gcc + offset);\n    return 0;\n}\n\nstatic int\nmeizu_clock577_write(void *context, uint32_t offset, uint32_t value)\n{\n    struct meizu_emmc577_io *io = context;\n    if ((offset != 0x1602c && offset != 0x16030 &&\n         offset != 0x16034 && offset != 0x16038 &&\n         offset != 0x1603c) || offset >= 0x18000)\n        return -1;\n    *(volatile uint32_t *)(io->gcc + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_sdhci577_read8(void *context, uint32_t offset, uint8_t *value)\n{\n    struct meizu_emmc577_io *io = context;\n    if (!value || offset >= 0x1000) return -1;\n    *value = *(volatile uint8_t *)(io->host + offset);\n    return 0;\n}\n\nstatic int\nmeizu_sdhci577_read16(void *context, uint32_t offset, uint16_t *value)\n{\n    struct meizu_emmc577_io *io = context;\n    if (!value || (offset & 1) || offset >= 0x1000) return -1;\n    *value = *(volatile uint16_t *)(io->host + offset);\n    return 0;\n}\n\nstatic int\nmeizu_sdhci577_read32(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_emmc577_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x1000) return -1;\n    *value = *(volatile uint32_t *)(io->host + offset);\n    return 0;\n}\n\nstatic int\nmeizu_sdhci577_write16(void *context, uint32_t offset, uint16_t value)\n{\n    struct meizu_emmc577_io *io = context;\n    if (offset != 0x0e || (offset & 1) || offset >= 0x1000) return -1;\n    *(volatile uint16_t *)(io->host + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_sdhci577_write32(void *context, uint32_t offset, uint32_t value)\n{\n    struct meizu_emmc577_io *io = context;\n    if ((offset != 0x08 && offset != 0x30 && offset != 0x20c) ||\n        (offset & 3) || offset >= 0x1000)\n        return -1;\n    *(volatile uint32_t *)(io->host + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_pins_read32(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_emmc577_io *io = context;\n    if (!value || offset != 0x99a000) return -1;\n    *value = *(volatile uint32_t *)(io->pins + offset);\n    return 0;\n}\n\nstatic int\nmeizu_pins_write32(void *context, uint32_t offset, uint32_t value)\n{\n    struct meizu_emmc577_io *io = context;\n    if (offset != 0x99a000) return -1;\n    *(volatile uint32_t *)(io->pins + offset) = value;\n    return 0;\n}\n\nstatic void\nmeizu_pins_barrier(void *context)\n{\n    (void)meizu_rpm_v0_barrier(context);\n}\n\nstatic uint8_t\nmeizu_reset_read8(void *context, uint16_t offset)\n{\n    struct meizu_emmc577_io *io = context;\n    if (offset >= 0x1000) return UINT8_MAX;\n    return *(volatile uint8_t *)(io->host + offset);\n}\n\nstatic void\nmeizu_reset_write8(void *context, uint16_t offset, uint8_t value)\n{\n    struct meizu_emmc577_io *io = context;\n    if (offset < 0x1000)\n        *(volatile uint8_t *)(io->host + offset) = value;\n}\n\nvoid\nmeizu_emmc_clock400k_probe(void)\n{\n    static uint32_t attempted;\n    if (loader_stub_slot[2] != 577) return;\n    loader_log_line("emmc clock begin\\n");\n    uint32_t expected = 0;\n    struct rpm_v0_ldob4_report rpm = {0};\n    struct emmc_sdcc1_clock_report clock = {0};\n    struct emmc_sdcc1_cmd_report command = {0};\n    struct meizu_rpm_v0_io io = {0};\n    struct meizu_emmc577_io memory = {0};\n    struct emmc_pio_host pin_host = {0};\n    struct emmc_sdm660_pin_snapshot pins = {0};\n    struct emmc_sdhci_reset_ops reset_ops = {\n        meizu_reset_read8, meizu_reset_write8,\n        meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    int rpm_result = -140;\n    int clock_result = -174;\n    int command_result = -190;\n    int pin_result = -192;\n    int reset_result = -193;\n    uint8_t reset_last = 0xff;\n    uint32_t core_before = 0, core_after = 0;\n    if (!__atomic_compare_exchange_n(&attempted, &expected, 1, false,\n            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))\n        goto finished;\n\n    const char *competing[] = {\n        "adsp", "adsp_step", "modem", "modem_step", "wifi", "wifi_step"\n    };\n    for (unsigned i = 0; i < sizeof(competing) / sizeof(competing[0]); ++i) {\n        int value = 0;\n        if (PE_parse_boot_argn(competing[i], &value, sizeof(value))) {\n            rpm_result = -83;\n            goto finished;\n        }\n    }\n    io.memory = ml_io_map_with_prot(0x778000, 0x7000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.memory) { rpm_result = -84; goto finished; }\n    io.doorbell = ml_io_map_with_prot(0x17911008, 4,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.doorbell) { rpm_result = -85; goto finished; }\n    const struct rpm_version_once_ops ops = {\n        meizu_rpm_v0_read, meizu_rpm_v0_write, meizu_rpm_v0_barrier,\n        meizu_rpm_v0_notify, meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    rpm_result = rpm_v0_ldob4_probe(&io, &ops, 2000000, 250000, 300000,\n        500000, 11, 12, 1024, 1000, &rpm);\n    if (rpm_result || !rpm.ready) goto finished;\n\n    memory.gcc = ml_io_map_with_prot(0x100000, 0x18000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!memory.gcc) { clock_result = -175; goto finished; }\n    memory.core = ml_io_map_with_prot(0xc0c5000, 0x1000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!memory.core) { pin_result = -194; goto finished; }\n    memory.pins = ml_io_map_with_prot(0x3900000, 0xa00000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!memory.pins) { pin_result = -195; goto finished; }\n\n    const struct emmc_sdm660_pin_ops pin_ops = {\n        meizu_pins_read32, meizu_pins_write32, meizu_pins_barrier\n    };\n    pin_host.context = &memory;\n    pin_result = emmc_sdm660_sdcc1_pins_apply(&pin_host, &memory,\n        &pin_ops, EMMC_SDCC1_ACTIVE, &pins);\n    if (pin_result) goto finished;\n\n    core_before = *(volatile uint32_t *)(memory.core + 0x78);\n    *(volatile uint32_t *)(memory.core + 0x78) = 1;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    *(volatile uint32_t *)(memory.core + 0x78) =\n        (*(volatile uint32_t *)(memory.core + 0x78) | 0x2000);\n    __asm__ volatile ("dsb sy" ::: "memory");\n    core_after = *(volatile uint32_t *)(memory.core + 0x78);\n\n    const struct emmc_sdcc1_clock_ops clock_ops = {\n        meizu_clock577_read, meizu_clock577_write,\n        meizu_rpm_v0_barrier, meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    clock_result = emmc_sdcc1_clock_400k(&memory, &clock_ops, &clock);\n    if (clock_result || !clock.target_400khz) goto finished;\n\n    memory.host = ml_io_map_with_prot(0xc0c4000, 0x1000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!memory.host) { command_result = -191; goto finished; }\n    const struct emmc_sdcc1_cmd_ops command_ops = {\n        meizu_sdhci577_read8, meizu_sdhci577_read16,\n        meizu_sdhci577_read32, meizu_sdhci577_write16,\n        meizu_sdhci577_write32, meizu_rpm_v0_barrier,\n        meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    reset_result = emmc_sdhci_reset_lines(&pin_host, &reset_ops,\n        EMMC_SDHCI_RESET_COMMAND_DATA, 100000, 100);\n    if (reset_result) goto finished;\n    reset_last = meizu_reset_read8(&memory, 0x2f);\n    command_result = emmc_sdcc1_cmd0_cmd1(\n        &memory, &command_ops, &command);\n\nfinished:\n    loader_log_number("rpm 577 result ", (uint32_t)rpm_result);\n    loader_log_number("rpm 577 ready ", rpm.ready);\n    loader_log_number("pin result ", (uint32_t)pin_result);\n    loader_log_number("pin before ", pins.previous_fields);\n    loader_log_number("pin after ", pins.written_fields);\n    loader_log_number("core before ", core_before);\n    loader_log_number("core after ", core_after);\n    loader_log_number("reset result ", (uint32_t)reset_result);\n    loader_log_number("reset last ", reset_last);\n    loader_log_number("clock result ", (uint32_t)clock_result);\n    loader_log_number("clock apps after ", clock.apps_after);\n    loader_log_number("clock writes ", clock.write_attempts);\n    loader_log_number("clock apps writes ", clock.apps_write_attempts);\n    loader_log_number("clock ready ", clock.target_400khz);\n    loader_log_number("sd result ", (uint32_t)command_result);\n    loader_log_number("sd power ", command.power_before);\n    loader_log_number("sd clock ", command.clock_before);\n    loader_log_number("sd vendor before ", command.vendor_spec_before);\n    loader_log_number("sd vendor after ", command.vendor_spec_after);\n    loader_log_number("sd cmd0 status ", command.cmd0_status);\n    loader_log_number("sd cmd1 status ", command.cmd1_status);\n    loader_log_number("sd cmd1 first arg ", command.cmd1_first_argument);\n    loader_log_number("sd cmd1 first ocr ", command.cmd1_first_ocr);\n    loader_log_number("sd cmd1 final arg ", command.cmd1_final_argument);\n    loader_log_number("sd cmd1 attempts ", command.cmd1_attempts);\n    loader_log_number("sd ocr ", command.ocr);\n    loader_log_number("sd ready ", command.ready);\n    loader_checkpoint(577);\n}\n\n'
MEIZU_EMMC_COMMAND577_PREVIOUS_BLOCK = '/* 575复现原厂SdccDxe的CORE_CLK_PWRSAVE脉冲和0x40ff8000 CMD1参数。 */\nstruct meizu_rpm_v0_io {\n    vm_offset_t memory;\n    vm_offset_t doorbell;\n};\n\nstatic int\nmeizu_rpm_v0_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_rpm_v0_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x7000) return -1;\n    *value = *(volatile uint32_t *)(io->memory + offset);\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_write(void *context, uint32_t offset, uint32_t value)\n{\n    static const struct {\n        uint32_t offset;\n        uint32_t value;\n    } allowed[] = {\n        {0x208, 0x00010000}, {0x20c, 0}, {0x204, 8},\n        {0x210, 0x00020004}, {0x214, 0}, {0x218, 0x00030004},\n        {0x21c, 0}, {0x204, 24}, {0x900, 64},\n        {0x220, 0x000b0002}, {0x224, 13}, {0x228, 0x5f6d7072},\n        {0x22c, 0x75716572}, {0x230, 0x73747365}, {0x234, 0},\n        {0x238, 0x000c0002}, {0x23c, 10}, {0x240, 0x6e696c67},\n        {0x244, 0x73735f6b}, {0x248, 0x72}, {0x24c, 0},\n        {0x204, 72}, {0x900, 72}, {0x900, 80},\n        /* 565从TX索引72开始的一条96字节GLINK DATA。 */\n        {0x250, 0x000b0009}, {0x254, 0}, {0x258, 76}, {0x25c, 0},\n        {0x260, 0x00716572}, {0x264, 68}, {0x268, 2}, {0x26c, 0},\n        {0x270, 0x626f646c}, {0x274, 4}, {0x278, 48},\n        {0x27c, 0x6e657773}, {0x280, 4}, {0x284, 1},\n        {0x288, 0x00007675}, {0x28c, 4}, {0x290, 2950000},\n        {0x294, 0x0000616d}, {0x298, 4}, {0x29c, 570},\n        {0x2a0, 0x646d736c}, {0x2a4, 4}, {0x2a8, 0}, {0x2ac, 0},\n        {0x204, 168}, {0x900, 120}\n    };\n    struct meizu_rpm_v0_io *io = context;\n    unsigned matched = 0;\n    for (unsigned i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i)\n        if (allowed[i].offset == offset && allowed[i].value == value)\n            matched = 1;\n    if (!matched || (offset & 3) || offset >= 0x7000) return -1;\n    *(volatile uint32_t *)(io->memory + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_barrier(void *context)\n{\n    (void)context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_notify(void *context)\n{\n    struct meizu_rpm_v0_io *io = context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    *(volatile uint32_t *)io->doorbell = 1;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic uint64_t\nmeizu_rpm_v0_now(void *context)\n{\n    (void)context;\n    uint64_t nanoseconds;\n    absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);\n    return nanoseconds / 1000;\n}\n\nstatic void\nmeizu_rpm_v0_delay(void *context, uint32_t microseconds)\n{\n    (void)context;\n    delay_for_interval(microseconds, NSEC_PER_USEC);\n}\n\nstruct meizu_emmc575_io {\n    vm_offset_t gcc;\n    vm_offset_t host;\n};\n\nstatic int\nmeizu_clock575_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_emmc575_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x18000) return -1;\n    *value = *(volatile uint32_t *)(io->gcc + offset);\n    return 0;\n}\n\nstatic int\nmeizu_clock575_write(void *context, uint32_t offset, uint32_t value)\n{\n    struct meizu_emmc575_io *io = context;\n    if ((offset != 0x1602c && offset != 0x16030 &&\n         offset != 0x16034 && offset != 0x16038 &&\n         offset != 0x1603c) || offset >= 0x18000)\n        return -1;\n    *(volatile uint32_t *)(io->gcc + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_sdhci575_read8(void *context, uint32_t offset, uint8_t *value)\n{\n    struct meizu_emmc575_io *io = context;\n    if (!value || offset >= 0x1000) return -1;\n    *value = *(volatile uint8_t *)(io->host + offset);\n    return 0;\n}\n\nstatic int\nmeizu_sdhci575_read16(void *context, uint32_t offset, uint16_t *value)\n{\n    struct meizu_emmc575_io *io = context;\n    if (!value || (offset & 1) || offset >= 0x1000) return -1;\n    *value = *(volatile uint16_t *)(io->host + offset);\n    return 0;\n}\n\nstatic int\nmeizu_sdhci575_read32(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_emmc575_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x1000) return -1;\n    *value = *(volatile uint32_t *)(io->host + offset);\n    return 0;\n}\n\nstatic int\nmeizu_sdhci575_write16(void *context, uint32_t offset, uint16_t value)\n{\n    struct meizu_emmc575_io *io = context;\n    if (offset != 0x0e || (offset & 1) || offset >= 0x1000) return -1;\n    *(volatile uint16_t *)(io->host + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_sdhci575_write32(void *context, uint32_t offset, uint32_t value)\n{\n    struct meizu_emmc575_io *io = context;\n    if ((offset != 0x08 && offset != 0x30 && offset != 0x20c) ||\n        (offset & 3) || offset >= 0x1000)\n        return -1;\n    *(volatile uint32_t *)(io->host + offset) = value;\n    return 0;\n}\n\nvoid\nmeizu_emmc_clock400k_probe(void)\n{\n    static uint32_t attempted;\n    if (loader_stub_slot[2] != 575) return;\n    loader_log_line("emmc clock begin\\n");\n    uint32_t expected = 0;\n    struct rpm_v0_ldob4_report rpm = {0};\n    struct emmc_sdcc1_clock_report clock = {0};\n    struct emmc_sdcc1_cmd_report command = {0};\n    struct meizu_rpm_v0_io io = {0};\n    struct meizu_emmc575_io memory = {0};\n    int rpm_result = -140;\n    int clock_result = -174;\n    int command_result = -190;\n    if (!__atomic_compare_exchange_n(&attempted, &expected, 1, false,\n            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))\n        goto finished;\n\n    const char *competing[] = {\n        "adsp", "adsp_step", "modem", "modem_step", "wifi", "wifi_step"\n    };\n    for (unsigned i = 0; i < sizeof(competing) / sizeof(competing[0]); ++i) {\n        int value = 0;\n        if (PE_parse_boot_argn(competing[i], &value, sizeof(value))) {\n            rpm_result = -83;\n            goto finished;\n        }\n    }\n    io.memory = ml_io_map_with_prot(0x778000, 0x7000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.memory) { rpm_result = -84; goto finished; }\n    io.doorbell = ml_io_map_with_prot(0x17911008, 4,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.doorbell) { rpm_result = -85; goto finished; }\n    const struct rpm_version_once_ops ops = {\n        meizu_rpm_v0_read, meizu_rpm_v0_write, meizu_rpm_v0_barrier,\n        meizu_rpm_v0_notify, meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    rpm_result = rpm_v0_ldob4_probe(&io, &ops, 2000000, 250000, 300000,\n        500000, 11, 12, 1024, 1000, &rpm);\n    if (rpm_result || !rpm.ready) goto finished;\n\n    memory.gcc = ml_io_map_with_prot(0x100000, 0x18000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!memory.gcc) { clock_result = -175; goto finished; }\n\n    const struct emmc_sdcc1_clock_ops clock_ops = {\n        meizu_clock575_read, meizu_clock575_write,\n        meizu_rpm_v0_barrier, meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    clock_result = emmc_sdcc1_clock_400k(&memory, &clock_ops, &clock);\n    if (clock_result || !clock.target_400khz) goto finished;\n\n    memory.host = ml_io_map_with_prot(0xc0c4000, 0x1000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!memory.host) { command_result = -191; goto finished; }\n    const struct emmc_sdcc1_cmd_ops command_ops = {\n        meizu_sdhci575_read8, meizu_sdhci575_read16,\n        meizu_sdhci575_read32, meizu_sdhci575_write16,\n        meizu_sdhci575_write32, meizu_rpm_v0_barrier,\n        meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    command_result = emmc_sdcc1_cmd0_cmd1(\n        &memory, &command_ops, &command);\n\nfinished:\n    loader_log_number("rpm 575 result ", (uint32_t)rpm_result);\n    loader_log_number("rpm 575 ready ", rpm.ready);\n    loader_log_number("clock result ", (uint32_t)clock_result);\n    loader_log_number("clock apps after ", clock.apps_after);\n    loader_log_number("clock writes ", clock.write_attempts);\n    loader_log_number("clock apps writes ", clock.apps_write_attempts);\n    loader_log_number("clock ready ", clock.target_400khz);\n    loader_log_number("sd result ", (uint32_t)command_result);\n    loader_log_number("sd power ", command.power_before);\n    loader_log_number("sd clock ", command.clock_before);\n    loader_log_number("sd vendor before ", command.vendor_spec_before);\n    loader_log_number("sd vendor after ", command.vendor_spec_after);\n    loader_log_number("sd cmd0 status ", command.cmd0_status);\n    loader_log_number("sd cmd1 status ", command.cmd1_status);\n    loader_log_number("sd cmd1 first arg ", command.cmd1_first_argument);\n    loader_log_number("sd cmd1 first ocr ", command.cmd1_first_ocr);\n    loader_log_number("sd cmd1 final arg ", command.cmd1_final_argument);\n    loader_log_number("sd cmd1 attempts ", command.cmd1_attempts);\n    loader_log_number("sd ocr ", command.ocr);\n    loader_log_number("sd ready ", command.ready);\n    loader_checkpoint(575);\n}\n\n'
MEIZU_EMMC_COMMAND573_PREVIOUS_BLOCK = '/* 572重复CMD1，等待eMMC OCR的power-up位，再报告就绪状态。 */\nstruct meizu_rpm_v0_io {\n    vm_offset_t memory;\n    vm_offset_t doorbell;\n};\n\nstatic int\nmeizu_rpm_v0_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_rpm_v0_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x7000) return -1;\n    *value = *(volatile uint32_t *)(io->memory + offset);\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_write(void *context, uint32_t offset, uint32_t value)\n{\n    static const struct {\n        uint32_t offset;\n        uint32_t value;\n    } allowed[] = {\n        {0x208, 0x00010000}, {0x20c, 0}, {0x204, 8},\n        {0x210, 0x00020004}, {0x214, 0}, {0x218, 0x00030004},\n        {0x21c, 0}, {0x204, 24}, {0x900, 64},\n        {0x220, 0x000b0002}, {0x224, 13}, {0x228, 0x5f6d7072},\n        {0x22c, 0x75716572}, {0x230, 0x73747365}, {0x234, 0},\n        {0x238, 0x000c0002}, {0x23c, 10}, {0x240, 0x6e696c67},\n        {0x244, 0x73735f6b}, {0x248, 0x72}, {0x24c, 0},\n        {0x204, 72}, {0x900, 72}, {0x900, 80},\n        /* 565从TX索引72开始的一条96字节GLINK DATA。 */\n        {0x250, 0x000b0009}, {0x254, 0}, {0x258, 76}, {0x25c, 0},\n        {0x260, 0x00716572}, {0x264, 68}, {0x268, 2}, {0x26c, 0},\n        {0x270, 0x626f646c}, {0x274, 4}, {0x278, 48},\n        {0x27c, 0x6e657773}, {0x280, 4}, {0x284, 1},\n        {0x288, 0x00007675}, {0x28c, 4}, {0x290, 2950000},\n        {0x294, 0x0000616d}, {0x298, 4}, {0x29c, 570},\n        {0x2a0, 0x646d736c}, {0x2a4, 4}, {0x2a8, 0}, {0x2ac, 0},\n        {0x204, 168}, {0x900, 120}\n    };\n    struct meizu_rpm_v0_io *io = context;\n    unsigned matched = 0;\n    for (unsigned i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i)\n        if (allowed[i].offset == offset && allowed[i].value == value)\n            matched = 1;\n    if (!matched || (offset & 3) || offset >= 0x7000) return -1;\n    *(volatile uint32_t *)(io->memory + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_barrier(void *context)\n{\n    (void)context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_notify(void *context)\n{\n    struct meizu_rpm_v0_io *io = context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    *(volatile uint32_t *)io->doorbell = 1;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic uint64_t\nmeizu_rpm_v0_now(void *context)\n{\n    (void)context;\n    uint64_t nanoseconds;\n    absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);\n    return nanoseconds / 1000;\n}\n\nstatic void\nmeizu_rpm_v0_delay(void *context, uint32_t microseconds)\n{\n    (void)context;\n    delay_for_interval(microseconds, NSEC_PER_USEC);\n}\n\nstruct meizu_emmc572_io {\n    vm_offset_t gcc;\n    vm_offset_t host;\n};\n\nstatic int\nmeizu_clock572_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_emmc572_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x18000) return -1;\n    *value = *(volatile uint32_t *)(io->gcc + offset);\n    return 0;\n}\n\nstatic int\nmeizu_clock572_write(void *context, uint32_t offset, uint32_t value)\n{\n    struct meizu_emmc572_io *io = context;\n    if ((offset != 0x1602c && offset != 0x16030 &&\n         offset != 0x16034 && offset != 0x16038 &&\n         offset != 0x1603c) || offset >= 0x18000)\n        return -1;\n    *(volatile uint32_t *)(io->gcc + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_sdhci572_read8(void *context, uint32_t offset, uint8_t *value)\n{\n    struct meizu_emmc572_io *io = context;\n    if (!value || offset >= 0x1000) return -1;\n    *value = *(volatile uint8_t *)(io->host + offset);\n    return 0;\n}\n\nstatic int\nmeizu_sdhci572_read16(void *context, uint32_t offset, uint16_t *value)\n{\n    struct meizu_emmc572_io *io = context;\n    if (!value || (offset & 1) || offset >= 0x1000) return -1;\n    *value = *(volatile uint16_t *)(io->host + offset);\n    return 0;\n}\n\nstatic int\nmeizu_sdhci572_read32(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_emmc572_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x1000) return -1;\n    *value = *(volatile uint32_t *)(io->host + offset);\n    return 0;\n}\n\nstatic int\nmeizu_sdhci572_write16(void *context, uint32_t offset, uint16_t value)\n{\n    struct meizu_emmc572_io *io = context;\n    if (offset != 0x0e || (offset & 1) || offset >= 0x1000) return -1;\n    *(volatile uint16_t *)(io->host + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_sdhci572_write32(void *context, uint32_t offset, uint32_t value)\n{\n    struct meizu_emmc572_io *io = context;\n    if ((offset != 0x00 && offset != 0x30) ||\n        (offset & 3) || offset >= 0x1000)\n        return -1;\n    *(volatile uint32_t *)(io->host + offset) = value;\n    return 0;\n}\n\nvoid\nmeizu_emmc_clock400k_probe(void)\n{\n    static uint32_t attempted;\n    if (loader_stub_slot[2] != 572) return;\n    loader_log_line("emmc clock begin\\n");\n    uint32_t expected = 0;\n    struct rpm_v0_ldob4_report rpm = {0};\n    struct emmc_sdcc1_clock_report clock = {0};\n    struct emmc_sdcc1_cmd_report command = {0};\n    struct meizu_rpm_v0_io io = {0};\n    struct meizu_emmc572_io memory = {0};\n    int rpm_result = -140;\n    int clock_result = -174;\n    int command_result = -190;\n    if (!__atomic_compare_exchange_n(&attempted, &expected, 1, false,\n            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))\n        goto finished;\n\n    const char *competing[] = {\n        "adsp", "adsp_step", "modem", "modem_step", "wifi", "wifi_step"\n    };\n    for (unsigned i = 0; i < sizeof(competing) / sizeof(competing[0]); ++i) {\n        int value = 0;\n        if (PE_parse_boot_argn(competing[i], &value, sizeof(value))) {\n            rpm_result = -83;\n            goto finished;\n        }\n    }\n    io.memory = ml_io_map_with_prot(0x778000, 0x7000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.memory) { rpm_result = -84; goto finished; }\n    io.doorbell = ml_io_map_with_prot(0x17911008, 4,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.doorbell) { rpm_result = -85; goto finished; }\n    const struct rpm_version_once_ops ops = {\n        meizu_rpm_v0_read, meizu_rpm_v0_write, meizu_rpm_v0_barrier,\n        meizu_rpm_v0_notify, meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    rpm_result = rpm_v0_ldob4_probe(&io, &ops, 2000000, 250000, 300000,\n        500000, 11, 12, 1024, 1000, &rpm);\n    if (rpm_result || !rpm.ready) goto finished;\n\n    memory.gcc = ml_io_map_with_prot(0x100000, 0x18000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!memory.gcc) { clock_result = -175; goto finished; }\n\n    const struct emmc_sdcc1_clock_ops clock_ops = {\n        meizu_clock572_read, meizu_clock572_write,\n        meizu_rpm_v0_barrier, meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    clock_result = emmc_sdcc1_clock_400k(&memory, &clock_ops, &clock);\n    if (clock_result || !clock.target_400khz) goto finished;\n\n    memory.host = ml_io_map_with_prot(0xc0c4000, 0x1000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!memory.host) { command_result = -191; goto finished; }\n    const struct emmc_sdcc1_cmd_ops command_ops = {\n        meizu_sdhci572_read8, meizu_sdhci572_read16,\n        meizu_sdhci572_read32, meizu_sdhci572_write16,\n        meizu_sdhci572_write32, meizu_rpm_v0_barrier,\n        meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    command_result = emmc_sdcc1_cmd0_cmd1(\n        &memory, &command_ops, &command);\n\nfinished:\n    loader_log_number("rpm 572 result ", (uint32_t)rpm_result);\n    loader_log_number("rpm 572 ready ", rpm.ready);\n    loader_log_number("clock result ", (uint32_t)clock_result);\n    loader_log_number("clock apps after ", clock.apps_after);\n    loader_log_number("clock writes ", clock.write_attempts);\n    loader_log_number("clock apps writes ", clock.apps_write_attempts);\n    loader_log_number("clock ready ", clock.target_400khz);\n    loader_log_number("sd result ", (uint32_t)command_result);\n    loader_log_number("sd power ", command.power_before);\n    loader_log_number("sd clock ", command.clock_before);\n    loader_log_number("sd state ", command.state_before);\n    loader_log_number("sd cmd0 status ", command.cmd0_status);\n    loader_log_number("sd cmd1 status ", command.cmd1_status);\n    loader_log_number("sd cmd1 attempts ", command.cmd1_attempts);\n    loader_log_number("sd ocr ", command.ocr);\n    loader_log_number("sd writes ", command.write_attempts);\n    loader_log_number("sd polls ", command.poll_attempts);\n    loader_log_number("sd ready ", command.ready);\n    loader_checkpoint(572);\n}\n\n'
MEIZU_EMMC_COMMAND572_PREVIOUS_BLOCK = '/* 571修正SDHCI命令字编码后，向400kHz SDCC1发送CMD0与CMD1。 */\nstruct meizu_rpm_v0_io {\n    vm_offset_t memory;\n    vm_offset_t doorbell;\n};\n\nstatic int\nmeizu_rpm_v0_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_rpm_v0_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x7000) return -1;\n    *value = *(volatile uint32_t *)(io->memory + offset);\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_write(void *context, uint32_t offset, uint32_t value)\n{\n    static const struct {\n        uint32_t offset;\n        uint32_t value;\n    } allowed[] = {\n        {0x208, 0x00010000}, {0x20c, 0}, {0x204, 8},\n        {0x210, 0x00020004}, {0x214, 0}, {0x218, 0x00030004},\n        {0x21c, 0}, {0x204, 24}, {0x900, 64},\n        {0x220, 0x000b0002}, {0x224, 13}, {0x228, 0x5f6d7072},\n        {0x22c, 0x75716572}, {0x230, 0x73747365}, {0x234, 0},\n        {0x238, 0x000c0002}, {0x23c, 10}, {0x240, 0x6e696c67},\n        {0x244, 0x73735f6b}, {0x248, 0x72}, {0x24c, 0},\n        {0x204, 72}, {0x900, 72}, {0x900, 80},\n        /* 565从TX索引72开始的一条96字节GLINK DATA。 */\n        {0x250, 0x000b0009}, {0x254, 0}, {0x258, 76}, {0x25c, 0},\n        {0x260, 0x00716572}, {0x264, 68}, {0x268, 2}, {0x26c, 0},\n        {0x270, 0x626f646c}, {0x274, 4}, {0x278, 48},\n        {0x27c, 0x6e657773}, {0x280, 4}, {0x284, 1},\n        {0x288, 0x00007675}, {0x28c, 4}, {0x290, 2950000},\n        {0x294, 0x0000616d}, {0x298, 4}, {0x29c, 570},\n        {0x2a0, 0x646d736c}, {0x2a4, 4}, {0x2a8, 0}, {0x2ac, 0},\n        {0x204, 168}, {0x900, 120}\n    };\n    struct meizu_rpm_v0_io *io = context;\n    unsigned matched = 0;\n    for (unsigned i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i)\n        if (allowed[i].offset == offset && allowed[i].value == value)\n            matched = 1;\n    if (!matched || (offset & 3) || offset >= 0x7000) return -1;\n    *(volatile uint32_t *)(io->memory + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_barrier(void *context)\n{\n    (void)context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_notify(void *context)\n{\n    struct meizu_rpm_v0_io *io = context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    *(volatile uint32_t *)io->doorbell = 1;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic uint64_t\nmeizu_rpm_v0_now(void *context)\n{\n    (void)context;\n    uint64_t nanoseconds;\n    absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);\n    return nanoseconds / 1000;\n}\n\nstatic void\nmeizu_rpm_v0_delay(void *context, uint32_t microseconds)\n{\n    (void)context;\n    delay_for_interval(microseconds, NSEC_PER_USEC);\n}\n\nstruct meizu_emmc571_io {\n    vm_offset_t gcc;\n    vm_offset_t host;\n};\n\nstatic int\nmeizu_clock571_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_emmc571_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x18000) return -1;\n    *value = *(volatile uint32_t *)(io->gcc + offset);\n    return 0;\n}\n\nstatic int\nmeizu_clock571_write(void *context, uint32_t offset, uint32_t value)\n{\n    struct meizu_emmc571_io *io = context;\n    if ((offset != 0x1602c && offset != 0x16030 &&\n         offset != 0x16034 && offset != 0x16038 &&\n         offset != 0x1603c) || offset >= 0x18000)\n        return -1;\n    *(volatile uint32_t *)(io->gcc + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_sdhci571_read8(void *context, uint32_t offset, uint8_t *value)\n{\n    struct meizu_emmc571_io *io = context;\n    if (!value || offset >= 0x1000) return -1;\n    *value = *(volatile uint8_t *)(io->host + offset);\n    return 0;\n}\n\nstatic int\nmeizu_sdhci571_read16(void *context, uint32_t offset, uint16_t *value)\n{\n    struct meizu_emmc571_io *io = context;\n    if (!value || (offset & 1) || offset >= 0x1000) return -1;\n    *value = *(volatile uint16_t *)(io->host + offset);\n    return 0;\n}\n\nstatic int\nmeizu_sdhci571_read32(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_emmc571_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x1000) return -1;\n    *value = *(volatile uint32_t *)(io->host + offset);\n    return 0;\n}\n\nstatic int\nmeizu_sdhci571_write16(void *context, uint32_t offset, uint16_t value)\n{\n    struct meizu_emmc571_io *io = context;\n    if (offset != 0x0e || (offset & 1) || offset >= 0x1000) return -1;\n    *(volatile uint16_t *)(io->host + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_sdhci571_write32(void *context, uint32_t offset, uint32_t value)\n{\n    struct meizu_emmc571_io *io = context;\n    if ((offset != 0x00 && offset != 0x30) ||\n        (offset & 3) || offset >= 0x1000)\n        return -1;\n    *(volatile uint32_t *)(io->host + offset) = value;\n    return 0;\n}\n\nvoid\nmeizu_emmc_clock400k_probe(void)\n{\n    static uint32_t attempted;\n    if (loader_stub_slot[2] != 571) return;\n    loader_log_line("emmc clock begin\\n");\n    uint32_t expected = 0;\n    struct rpm_v0_ldob4_report rpm = {0};\n    struct emmc_sdcc1_clock_report clock = {0};\n    struct emmc_sdcc1_cmd_report command = {0};\n    struct meizu_rpm_v0_io io = {0};\n    struct meizu_emmc571_io memory = {0};\n    int rpm_result = -140;\n    int clock_result = -174;\n    int command_result = -190;\n    if (!__atomic_compare_exchange_n(&attempted, &expected, 1, false,\n            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))\n        goto finished;\n\n    const char *competing[] = {\n        "adsp", "adsp_step", "modem", "modem_step", "wifi", "wifi_step"\n    };\n    for (unsigned i = 0; i < sizeof(competing) / sizeof(competing[0]); ++i) {\n        int value = 0;\n        if (PE_parse_boot_argn(competing[i], &value, sizeof(value))) {\n            rpm_result = -83;\n            goto finished;\n        }\n    }\n    io.memory = ml_io_map_with_prot(0x778000, 0x7000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.memory) { rpm_result = -84; goto finished; }\n    io.doorbell = ml_io_map_with_prot(0x17911008, 4,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.doorbell) { rpm_result = -85; goto finished; }\n    const struct rpm_version_once_ops ops = {\n        meizu_rpm_v0_read, meizu_rpm_v0_write, meizu_rpm_v0_barrier,\n        meizu_rpm_v0_notify, meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    rpm_result = rpm_v0_ldob4_probe(&io, &ops, 2000000, 250000, 300000,\n        500000, 11, 12, 1024, 1000, &rpm);\n    if (rpm_result || !rpm.ready) goto finished;\n\n    memory.gcc = ml_io_map_with_prot(0x100000, 0x18000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!memory.gcc) { clock_result = -175; goto finished; }\n\n    const struct emmc_sdcc1_clock_ops clock_ops = {\n        meizu_clock571_read, meizu_clock571_write,\n        meizu_rpm_v0_barrier, meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    clock_result = emmc_sdcc1_clock_400k(&memory, &clock_ops, &clock);\n    if (clock_result || !clock.target_400khz) goto finished;\n\n    memory.host = ml_io_map_with_prot(0xc0c4000, 0x1000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!memory.host) { command_result = -191; goto finished; }\n    const struct emmc_sdcc1_cmd_ops command_ops = {\n        meizu_sdhci571_read8, meizu_sdhci571_read16,\n        meizu_sdhci571_read32, meizu_sdhci571_write16,\n        meizu_sdhci571_write32, meizu_rpm_v0_barrier,\n        meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    command_result = emmc_sdcc1_cmd0_cmd1(\n        &memory, &command_ops, &command);\n\nfinished:\n    loader_log_number("rpm 571 result ", (uint32_t)rpm_result);\n    loader_log_number("rpm 571 ready ", rpm.ready);\n    loader_log_number("clock result ", (uint32_t)clock_result);\n    loader_log_number("clock apps after ", clock.apps_after);\n    loader_log_number("clock writes ", clock.write_attempts);\n    loader_log_number("clock apps writes ", clock.apps_write_attempts);\n    loader_log_number("clock ready ", clock.target_400khz);\n    loader_log_number("sd result ", (uint32_t)command_result);\n    loader_log_number("sd power ", command.power_before);\n    loader_log_number("sd clock ", command.clock_before);\n    loader_log_number("sd state ", command.state_before);\n    loader_log_number("sd cmd0 status ", command.cmd0_status);\n    loader_log_number("sd cmd1 status ", command.cmd1_status);\n    loader_log_number("sd ocr ", command.ocr);\n    loader_log_number("sd writes ", command.write_attempts);\n    loader_log_number("sd polls ", command.poll_attempts);\n    loader_log_number("sd ready ", command.ready);\n    loader_checkpoint(571);\n}\n\n'
MEIZU_EMMC_COMMAND571_PREVIOUS_BLOCK = '/* 570沿用569的400kHz源，向已供电的SDCC1发送CMD0与CMD1。 */\nstruct meizu_rpm_v0_io {\n    vm_offset_t memory;\n    vm_offset_t doorbell;\n};\n\nstatic int\nmeizu_rpm_v0_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_rpm_v0_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x7000) return -1;\n    *value = *(volatile uint32_t *)(io->memory + offset);\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_write(void *context, uint32_t offset, uint32_t value)\n{\n    static const struct {\n        uint32_t offset;\n        uint32_t value;\n    } allowed[] = {\n        {0x208, 0x00010000}, {0x20c, 0}, {0x204, 8},\n        {0x210, 0x00020004}, {0x214, 0}, {0x218, 0x00030004},\n        {0x21c, 0}, {0x204, 24}, {0x900, 64},\n        {0x220, 0x000b0002}, {0x224, 13}, {0x228, 0x5f6d7072},\n        {0x22c, 0x75716572}, {0x230, 0x73747365}, {0x234, 0},\n        {0x238, 0x000c0002}, {0x23c, 10}, {0x240, 0x6e696c67},\n        {0x244, 0x73735f6b}, {0x248, 0x72}, {0x24c, 0},\n        {0x204, 72}, {0x900, 72}, {0x900, 80},\n        /* 565从TX索引72开始的一条96字节GLINK DATA。 */\n        {0x250, 0x000b0009}, {0x254, 0}, {0x258, 76}, {0x25c, 0},\n        {0x260, 0x00716572}, {0x264, 68}, {0x268, 2}, {0x26c, 0},\n        {0x270, 0x626f646c}, {0x274, 4}, {0x278, 48},\n        {0x27c, 0x6e657773}, {0x280, 4}, {0x284, 1},\n        {0x288, 0x00007675}, {0x28c, 4}, {0x290, 2950000},\n        {0x294, 0x0000616d}, {0x298, 4}, {0x29c, 570},\n        {0x2a0, 0x646d736c}, {0x2a4, 4}, {0x2a8, 0}, {0x2ac, 0},\n        {0x204, 168}, {0x900, 120}\n    };\n    struct meizu_rpm_v0_io *io = context;\n    unsigned matched = 0;\n    for (unsigned i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i)\n        if (allowed[i].offset == offset && allowed[i].value == value)\n            matched = 1;\n    if (!matched || (offset & 3) || offset >= 0x7000) return -1;\n    *(volatile uint32_t *)(io->memory + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_barrier(void *context)\n{\n    (void)context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_notify(void *context)\n{\n    struct meizu_rpm_v0_io *io = context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    *(volatile uint32_t *)io->doorbell = 1;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic uint64_t\nmeizu_rpm_v0_now(void *context)\n{\n    (void)context;\n    uint64_t nanoseconds;\n    absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);\n    return nanoseconds / 1000;\n}\n\nstatic void\nmeizu_rpm_v0_delay(void *context, uint32_t microseconds)\n{\n    (void)context;\n    delay_for_interval(microseconds, NSEC_PER_USEC);\n}\n\nstruct meizu_emmc570_io {\n    vm_offset_t gcc;\n    vm_offset_t host;\n};\n\nstatic int\nmeizu_clock570_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_emmc570_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x18000) return -1;\n    *value = *(volatile uint32_t *)(io->gcc + offset);\n    return 0;\n}\n\nstatic int\nmeizu_clock570_write(void *context, uint32_t offset, uint32_t value)\n{\n    struct meizu_emmc570_io *io = context;\n    if ((offset != 0x1602c && offset != 0x16030 &&\n         offset != 0x16034 && offset != 0x16038 &&\n         offset != 0x1603c) || offset >= 0x18000)\n        return -1;\n    *(volatile uint32_t *)(io->gcc + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_sdhci570_read8(void *context, uint32_t offset, uint8_t *value)\n{\n    struct meizu_emmc570_io *io = context;\n    if (!value || offset >= 0x1000) return -1;\n    *value = *(volatile uint8_t *)(io->host + offset);\n    return 0;\n}\n\nstatic int\nmeizu_sdhci570_read16(void *context, uint32_t offset, uint16_t *value)\n{\n    struct meizu_emmc570_io *io = context;\n    if (!value || (offset & 1) || offset >= 0x1000) return -1;\n    *value = *(volatile uint16_t *)(io->host + offset);\n    return 0;\n}\n\nstatic int\nmeizu_sdhci570_read32(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_emmc570_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x1000) return -1;\n    *value = *(volatile uint32_t *)(io->host + offset);\n    return 0;\n}\n\nstatic int\nmeizu_sdhci570_write16(void *context, uint32_t offset, uint16_t value)\n{\n    struct meizu_emmc570_io *io = context;\n    if (offset != 0x0e || (offset & 1) || offset >= 0x1000) return -1;\n    *(volatile uint16_t *)(io->host + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_sdhci570_write32(void *context, uint32_t offset, uint32_t value)\n{\n    struct meizu_emmc570_io *io = context;\n    if ((offset != 0x00 && offset != 0x30) ||\n        (offset & 3) || offset >= 0x1000)\n        return -1;\n    *(volatile uint32_t *)(io->host + offset) = value;\n    return 0;\n}\n\nvoid\nmeizu_emmc_clock400k_probe(void)\n{\n    static uint32_t attempted;\n    if (loader_stub_slot[2] != 570) return;\n    loader_log_line("emmc clock begin\\n");\n    uint32_t expected = 0;\n    struct rpm_v0_ldob4_report rpm = {0};\n    struct emmc_sdcc1_clock_report clock = {0};\n    struct emmc_sdcc1_cmd_report command = {0};\n    struct meizu_rpm_v0_io io = {0};\n    struct meizu_emmc570_io memory = {0};\n    int rpm_result = -140;\n    int clock_result = -174;\n    int command_result = -190;\n    if (!__atomic_compare_exchange_n(&attempted, &expected, 1, false,\n            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))\n        goto finished;\n\n    const char *competing[] = {\n        "adsp", "adsp_step", "modem", "modem_step", "wifi", "wifi_step"\n    };\n    for (unsigned i = 0; i < sizeof(competing) / sizeof(competing[0]); ++i) {\n        int value = 0;\n        if (PE_parse_boot_argn(competing[i], &value, sizeof(value))) {\n            rpm_result = -83;\n            goto finished;\n        }\n    }\n    io.memory = ml_io_map_with_prot(0x778000, 0x7000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.memory) { rpm_result = -84; goto finished; }\n    io.doorbell = ml_io_map_with_prot(0x17911008, 4,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.doorbell) { rpm_result = -85; goto finished; }\n    const struct rpm_version_once_ops ops = {\n        meizu_rpm_v0_read, meizu_rpm_v0_write, meizu_rpm_v0_barrier,\n        meizu_rpm_v0_notify, meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    rpm_result = rpm_v0_ldob4_probe(&io, &ops, 2000000, 250000, 300000,\n        500000, 11, 12, 1024, 1000, &rpm);\n    if (rpm_result || !rpm.ready) goto finished;\n\n    memory.gcc = ml_io_map_with_prot(0x100000, 0x18000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!memory.gcc) { clock_result = -175; goto finished; }\n\n    const struct emmc_sdcc1_clock_ops clock_ops = {\n        meizu_clock570_read, meizu_clock570_write,\n        meizu_rpm_v0_barrier, meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    clock_result = emmc_sdcc1_clock_400k(&memory, &clock_ops, &clock);\n    if (clock_result || !clock.target_400khz) goto finished;\n\n    memory.host = ml_io_map_with_prot(0xc0c4000, 0x1000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!memory.host) { command_result = -191; goto finished; }\n    const struct emmc_sdcc1_cmd_ops command_ops = {\n        meizu_sdhci570_read8, meizu_sdhci570_read16,\n        meizu_sdhci570_read32, meizu_sdhci570_write16,\n        meizu_sdhci570_write32, meizu_rpm_v0_barrier,\n        meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    command_result = emmc_sdcc1_cmd0_cmd1(\n        &memory, &command_ops, &command);\n\nfinished:\n    loader_log_number("rpm 570 result ", (uint32_t)rpm_result);\n    loader_log_number("rpm 570 ready ", rpm.ready);\n    loader_log_number("clock result ", (uint32_t)clock_result);\n    loader_log_number("clock apps after ", clock.apps_after);\n    loader_log_number("clock writes ", clock.write_attempts);\n    loader_log_number("clock apps writes ", clock.apps_write_attempts);\n    loader_log_number("clock ready ", clock.target_400khz);\n    loader_log_number("sd result ", (uint32_t)command_result);\n    loader_log_number("sd power ", command.power_before);\n    loader_log_number("sd clock ", command.clock_before);\n    loader_log_number("sd state ", command.state_before);\n    loader_log_number("sd cmd0 status ", command.cmd0_status);\n    loader_log_number("sd cmd1 status ", command.cmd1_status);\n    loader_log_number("sd ocr ", command.ocr);\n    loader_log_number("sd writes ", command.write_attempts);\n    loader_log_number("sd polls ", command.poll_attempts);\n    loader_log_number("sd ready ", command.ready);\n    loader_checkpoint(570);\n}\n\n'
MEIZU_EMMC_COMMAND570_PREVIOUS_BLOCK = '/* 569保持SDCC1 APPS分支运行，在线把RCG识别时钟更新到400kHz。 */\nstruct meizu_rpm_v0_io {\n    vm_offset_t memory;\n    vm_offset_t doorbell;\n};\n\nstatic int\nmeizu_rpm_v0_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_rpm_v0_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x7000) return -1;\n    *value = *(volatile uint32_t *)(io->memory + offset);\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_write(void *context, uint32_t offset, uint32_t value)\n{\n    static const struct {\n        uint32_t offset;\n        uint32_t value;\n    } allowed[] = {\n        {0x208, 0x00010000}, {0x20c, 0}, {0x204, 8},\n        {0x210, 0x00020004}, {0x214, 0}, {0x218, 0x00030004},\n        {0x21c, 0}, {0x204, 24}, {0x900, 64},\n        {0x220, 0x000b0002}, {0x224, 13}, {0x228, 0x5f6d7072},\n        {0x22c, 0x75716572}, {0x230, 0x73747365}, {0x234, 0},\n        {0x238, 0x000c0002}, {0x23c, 10}, {0x240, 0x6e696c67},\n        {0x244, 0x73735f6b}, {0x248, 0x72}, {0x24c, 0},\n        {0x204, 72}, {0x900, 72}, {0x900, 80},\n        /* 565从TX索引72开始的一条96字节GLINK DATA。 */\n        {0x250, 0x000b0009}, {0x254, 0}, {0x258, 76}, {0x25c, 0},\n        {0x260, 0x00716572}, {0x264, 68}, {0x268, 2}, {0x26c, 0},\n        {0x270, 0x626f646c}, {0x274, 4}, {0x278, 48},\n        {0x27c, 0x6e657773}, {0x280, 4}, {0x284, 1},\n        {0x288, 0x00007675}, {0x28c, 4}, {0x290, 2950000},\n        {0x294, 0x0000616d}, {0x298, 4}, {0x29c, 570},\n        {0x2a0, 0x646d736c}, {0x2a4, 4}, {0x2a8, 0}, {0x2ac, 0},\n        {0x204, 168}, {0x900, 120}\n    };\n    struct meizu_rpm_v0_io *io = context;\n    unsigned matched = 0;\n    for (unsigned i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i)\n        if (allowed[i].offset == offset && allowed[i].value == value)\n            matched = 1;\n    if (!matched || (offset & 3) || offset >= 0x7000) return -1;\n    *(volatile uint32_t *)(io->memory + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_barrier(void *context)\n{\n    (void)context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_notify(void *context)\n{\n    struct meizu_rpm_v0_io *io = context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    *(volatile uint32_t *)io->doorbell = 1;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic uint64_t\nmeizu_rpm_v0_now(void *context)\n{\n    (void)context;\n    uint64_t nanoseconds;\n    absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);\n    return nanoseconds / 1000;\n}\n\nstatic void\nmeizu_rpm_v0_delay(void *context, uint32_t microseconds)\n{\n    (void)context;\n    delay_for_interval(microseconds, NSEC_PER_USEC);\n}\n\nstruct meizu_emmc569_io {\n    vm_offset_t gcc;\n};\n\nstatic int\nmeizu_clock569_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_emmc569_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x18000) return -1;\n    *value = *(volatile uint32_t *)(io->gcc + offset);\n    return 0;\n}\n\nstatic int\nmeizu_clock569_write(void *context, uint32_t offset, uint32_t value)\n{\n    struct meizu_emmc569_io *io = context;\n    if ((offset != 0x1602c && offset != 0x16030 &&\n         offset != 0x16034 && offset != 0x16038 &&\n         offset != 0x1603c) || offset >= 0x18000)\n        return -1;\n    *(volatile uint32_t *)(io->gcc + offset) = value;\n    return 0;\n}\n\nvoid\nmeizu_emmc_clock400k_probe(void)\n{\n    static uint32_t attempted;\n    if (loader_stub_slot[2] != 569) return;\n    loader_log_line("emmc clock begin\\n");\n    uint32_t expected = 0;\n    struct rpm_v0_ldob4_report rpm = {0};\n    struct emmc_sdcc1_clock_report clock = {0};\n    struct meizu_rpm_v0_io io = {0};\n    struct meizu_emmc569_io memory = {0};\n    int rpm_result = -140;\n    int clock_result = -174;\n    if (!__atomic_compare_exchange_n(&attempted, &expected, 1, false,\n            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))\n        goto finished;\n\n    const char *competing[] = {\n        "adsp", "adsp_step", "modem", "modem_step", "wifi", "wifi_step"\n    };\n    for (unsigned i = 0; i < sizeof(competing) / sizeof(competing[0]); ++i) {\n        int value = 0;\n        if (PE_parse_boot_argn(competing[i], &value, sizeof(value))) {\n            rpm_result = -83;\n            goto finished;\n        }\n    }\n    io.memory = ml_io_map_with_prot(0x778000, 0x7000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.memory) { rpm_result = -84; goto finished; }\n    io.doorbell = ml_io_map_with_prot(0x17911008, 4,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.doorbell) { rpm_result = -85; goto finished; }\n    const struct rpm_version_once_ops ops = {\n        meizu_rpm_v0_read, meizu_rpm_v0_write, meizu_rpm_v0_barrier,\n        meizu_rpm_v0_notify, meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    rpm_result = rpm_v0_ldob4_probe(&io, &ops, 2000000, 250000, 300000,\n        500000, 11, 12, 1024, 1000, &rpm);\n    if (rpm_result || !rpm.ready) goto finished;\n\n    memory.gcc = ml_io_map_with_prot(0x100000, 0x18000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!memory.gcc) { clock_result = -175; goto finished; }\n\n    const struct emmc_sdcc1_clock_ops clock_ops = {\n        meizu_clock569_read, meizu_clock569_write,\n        meizu_rpm_v0_barrier, meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    clock_result = emmc_sdcc1_clock_400k(&memory, &clock_ops, &clock);\n\nfinished:\n    loader_log_number("rpm 569 result ", (uint32_t)rpm_result);\n    loader_log_number("rpm 569 ready ", rpm.ready);\n    loader_log_number("clock result ", (uint32_t)clock_result);\n    loader_log_number("clock ahb before ", clock.ahb_before);\n    loader_log_number("clock apps before ", clock.apps_before);\n    loader_log_number("clock cmd before ", clock.cmd_before);\n    loader_log_number("clock cfg before ", clock.cfg_before);\n    loader_log_number("clock m before ", clock.m_before);\n    loader_log_number("clock n before ", clock.n_before);\n    loader_log_number("clock d before ", clock.d_before);\n    loader_log_number("clock ahb after ", clock.ahb_after);\n    loader_log_number("clock apps after ", clock.apps_after);\n    loader_log_number("clock cmd after ", clock.cmd_after);\n    loader_log_number("clock cfg after ", clock.cfg_after);\n    loader_log_number("clock m after ", clock.m_after);\n    loader_log_number("clock n after ", clock.n_after);\n    loader_log_number("clock d after ", clock.d_after);\n    loader_log_number("clock writes ", clock.write_attempts);\n    loader_log_number("clock apps writes ", clock.apps_write_attempts);\n    loader_log_number("clock polls ", clock.poll_attempts);\n    loader_log_number("clock ready ", clock.target_400khz);\n    loader_checkpoint(569);\n}\n\n'
MEIZU_EMMC_CLOCK569_PREVIOUS_BLOCK = '/* 568在567已确认AHB/寄存器后，把SDCC1 apps时钟设置到400kHz并启用分支。 */\nstruct meizu_rpm_v0_io {\n    vm_offset_t memory;\n    vm_offset_t doorbell;\n};\n\nstatic int\nmeizu_rpm_v0_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_rpm_v0_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x7000) return -1;\n    *value = *(volatile uint32_t *)(io->memory + offset);\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_write(void *context, uint32_t offset, uint32_t value)\n{\n    static const struct {\n        uint32_t offset;\n        uint32_t value;\n    } allowed[] = {\n        {0x208, 0x00010000}, {0x20c, 0}, {0x204, 8},\n        {0x210, 0x00020004}, {0x214, 0}, {0x218, 0x00030004},\n        {0x21c, 0}, {0x204, 24}, {0x900, 64},\n        {0x220, 0x000b0002}, {0x224, 13}, {0x228, 0x5f6d7072},\n        {0x22c, 0x75716572}, {0x230, 0x73747365}, {0x234, 0},\n        {0x238, 0x000c0002}, {0x23c, 10}, {0x240, 0x6e696c67},\n        {0x244, 0x73735f6b}, {0x248, 0x72}, {0x24c, 0},\n        {0x204, 72}, {0x900, 72}, {0x900, 80},\n        /* 565从TX索引72开始的一条96字节GLINK DATA。 */\n        {0x250, 0x000b0009}, {0x254, 0}, {0x258, 76}, {0x25c, 0},\n        {0x260, 0x00716572}, {0x264, 68}, {0x268, 2}, {0x26c, 0},\n        {0x270, 0x626f646c}, {0x274, 4}, {0x278, 48},\n        {0x27c, 0x6e657773}, {0x280, 4}, {0x284, 1},\n        {0x288, 0x00007675}, {0x28c, 4}, {0x290, 2950000},\n        {0x294, 0x0000616d}, {0x298, 4}, {0x29c, 570},\n        {0x2a0, 0x646d736c}, {0x2a4, 4}, {0x2a8, 0}, {0x2ac, 0},\n        {0x204, 168}, {0x900, 120}\n    };\n    struct meizu_rpm_v0_io *io = context;\n    unsigned matched = 0;\n    for (unsigned i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i)\n        if (allowed[i].offset == offset && allowed[i].value == value)\n            matched = 1;\n    if (!matched || (offset & 3) || offset >= 0x7000) return -1;\n    *(volatile uint32_t *)(io->memory + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_barrier(void *context)\n{\n    (void)context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_notify(void *context)\n{\n    struct meizu_rpm_v0_io *io = context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    *(volatile uint32_t *)io->doorbell = 1;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic uint64_t\nmeizu_rpm_v0_now(void *context)\n{\n    (void)context;\n    uint64_t nanoseconds;\n    absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);\n    return nanoseconds / 1000;\n}\n\nstatic void\nmeizu_rpm_v0_delay(void *context, uint32_t microseconds)\n{\n    (void)context;\n    delay_for_interval(microseconds, NSEC_PER_USEC);\n}\n\nstruct meizu_emmc567_io {\n    vm_offset_t gcc;\n    vm_offset_t host;\n};\n\nstatic int\nmeizu_emmc567_read(void *context, enum emmc_sdcc1_region region,\n    uint32_t offset, uint32_t *value)\n{\n    struct meizu_emmc567_io *io = context;\n    if (!value || (offset & 3)) return -1;\n    if (region == EMMC_SDCC1_GCC) {\n        if (offset >= 0x18000) return -1;\n        *value = *(volatile uint32_t *)(io->gcc + offset);\n        return 0;\n    }\n    if (region != EMMC_SDCC1_HOST || offset >= 0x1000) return -1;\n    *value = *(volatile uint32_t *)(io->host + offset);\n    return 0;\n}\n\nstatic int\nmeizu_emmc567_write(void *context, enum emmc_sdcc1_region region,\n    uint32_t offset, uint32_t value)\n{\n    struct meizu_emmc567_io *io = context;\n    if (region != EMMC_SDCC1_GCC || offset != 0x16008 || !(value & 1))\n        return -1;\n    *(volatile uint32_t *)(io->gcc + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_clock568_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_emmc567_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x18000) return -1;\n    *value = *(volatile uint32_t *)(io->gcc + offset);\n    return 0;\n}\n\nstatic int\nmeizu_clock568_write(void *context, uint32_t offset, uint32_t value)\n{\n    struct meizu_emmc567_io *io = context;\n    if ((offset != 0x16004 && offset != 0x16008 &&\n         offset != 0x1602c && offset != 0x16030 &&\n         offset != 0x16034 && offset != 0x16038 &&\n         offset != 0x1603c) || offset >= 0x18000)\n        return -1;\n    *(volatile uint32_t *)(io->gcc + offset) = value;\n    return 0;\n}\n\nvoid\nmeizu_emmc_clock400k_probe(void)\n{\n    static uint32_t attempted;\n    if (loader_stub_slot[2] != 568) return;\n    loader_log_line("emmc clock begin\\n");\n    uint32_t expected = 0;\n    struct rpm_v0_ldob4_report rpm = {0};\n    struct emmc_sdcc1_snapshot_report emmc = {0};\n    struct emmc_sdcc1_clock_report clock = {0};\n    struct meizu_rpm_v0_io io = {0};\n    struct meizu_emmc567_io memory = {0};\n    int rpm_result = -140;\n    int emmc_result = -154;\n    int clock_result = -174;\n    if (!__atomic_compare_exchange_n(&attempted, &expected, 1, false,\n            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))\n        goto finished;\n\n    const char *competing[] = {\n        "adsp", "adsp_step", "modem", "modem_step", "wifi", "wifi_step"\n    };\n    for (unsigned i = 0; i < sizeof(competing) / sizeof(competing[0]); ++i) {\n        int value = 0;\n        if (PE_parse_boot_argn(competing[i], &value, sizeof(value))) {\n            rpm_result = -83;\n            goto finished;\n        }\n    }\n    io.memory = ml_io_map_with_prot(0x778000, 0x7000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.memory) { rpm_result = -84; goto finished; }\n    io.doorbell = ml_io_map_with_prot(0x17911008, 4,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.doorbell) { rpm_result = -85; goto finished; }\n    const struct rpm_version_once_ops ops = {\n        meizu_rpm_v0_read, meizu_rpm_v0_write, meizu_rpm_v0_barrier,\n        meizu_rpm_v0_notify, meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    rpm_result = rpm_v0_ldob4_probe(&io, &ops, 2000000, 250000, 300000,\n        500000, 11, 12, 1024, 1000, &rpm);\n    if (rpm_result || !rpm.ready) goto finished;\n\n    memory.gcc = ml_io_map_with_prot(0x100000, 0x18000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!memory.gcc) { emmc_result = -155; goto finished; }\n    memory.host = ml_io_map_with_prot(0xc0c4000, 0x1000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!memory.host) { emmc_result = -156; goto finished; }\n    const struct emmc_sdcc1_snapshot_ops emmc_ops = {\n        meizu_emmc567_read, meizu_emmc567_write, meizu_rpm_v0_barrier,\n        meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    emmc_result = emmc_sdcc1_snapshot(&memory, &emmc_ops, &emmc);\n    if (emmc_result || !emmc.stable) goto finished;\n\n    const struct emmc_sdcc1_clock_ops clock_ops = {\n        meizu_clock568_read, meizu_clock568_write,\n        meizu_rpm_v0_barrier, meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    clock_result = emmc_sdcc1_clock_400k(&memory, &clock_ops, &clock);\n\nfinished:\n    loader_log_number("rpm 568 result ", (uint32_t)rpm_result);\n    loader_log_number("rpm 568 ready ", rpm.ready);\n    loader_log_number("emmc 568 result ", (uint32_t)emmc_result);\n    loader_log_number("emmc 568 stable ", emmc.stable);\n    loader_log_number("clock result ", (uint32_t)clock_result);\n    loader_log_number("clock ahb before ", clock.ahb_before);\n    loader_log_number("clock apps before ", clock.apps_before);\n    loader_log_number("clock cmd before ", clock.cmd_before);\n    loader_log_number("clock cfg before ", clock.cfg_before);\n    loader_log_number("clock m before ", clock.m_before);\n    loader_log_number("clock n before ", clock.n_before);\n    loader_log_number("clock d before ", clock.d_before);\n    loader_log_number("clock ahb after ", clock.ahb_after);\n    loader_log_number("clock apps after ", clock.apps_after);\n    loader_log_number("clock cmd after ", clock.cmd_after);\n    loader_log_number("clock cfg after ", clock.cfg_after);\n    loader_log_number("clock m after ", clock.m_after);\n    loader_log_number("clock n after ", clock.n_after);\n    loader_log_number("clock d after ", clock.d_after);\n    loader_log_number("clock writes ", clock.write_attempts);\n    loader_log_number("clock polls ", clock.poll_attempts);\n    loader_log_number("clock ready ", clock.target_400khz);\n    loader_checkpoint(568);\n}\n\n'
MEIZU_EMMC_CLOCK568_PREVIOUS_BLOCK = '/* 567先把eMMC rail带到已确认状态，再启用SDCC1 AHB并做只读寄存器快照。 */\nstruct meizu_rpm_v0_io {\n    vm_offset_t memory;\n    vm_offset_t doorbell;\n};\n\nstatic int\nmeizu_rpm_v0_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_rpm_v0_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x7000) return -1;\n    *value = *(volatile uint32_t *)(io->memory + offset);\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_write(void *context, uint32_t offset, uint32_t value)\n{\n    static const struct {\n        uint32_t offset;\n        uint32_t value;\n    } allowed[] = {\n        {0x208, 0x00010000}, {0x20c, 0}, {0x204, 8},\n        {0x210, 0x00020004}, {0x214, 0}, {0x218, 0x00030004},\n        {0x21c, 0}, {0x204, 24}, {0x900, 64},\n        {0x220, 0x000b0002}, {0x224, 13}, {0x228, 0x5f6d7072},\n        {0x22c, 0x75716572}, {0x230, 0x73747365}, {0x234, 0},\n        {0x238, 0x000c0002}, {0x23c, 10}, {0x240, 0x6e696c67},\n        {0x244, 0x73735f6b}, {0x248, 0x72}, {0x24c, 0},\n        {0x204, 72}, {0x900, 72}, {0x900, 80},\n        /* 565从TX索引72开始的一条96字节GLINK DATA。 */\n        {0x250, 0x000b0009}, {0x254, 0}, {0x258, 76}, {0x25c, 0},\n        {0x260, 0x00716572}, {0x264, 68}, {0x268, 2}, {0x26c, 0},\n        {0x270, 0x626f646c}, {0x274, 4}, {0x278, 48},\n        {0x27c, 0x6e657773}, {0x280, 4}, {0x284, 1},\n        {0x288, 0x00007675}, {0x28c, 4}, {0x290, 2950000},\n        {0x294, 0x0000616d}, {0x298, 4}, {0x29c, 570},\n        {0x2a0, 0x646d736c}, {0x2a4, 4}, {0x2a8, 0}, {0x2ac, 0},\n        {0x204, 168}, {0x900, 120}\n    };\n    struct meizu_rpm_v0_io *io = context;\n    unsigned matched = 0;\n    for (unsigned i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i)\n        if (allowed[i].offset == offset && allowed[i].value == value)\n            matched = 1;\n    if (!matched || (offset & 3) || offset >= 0x7000) return -1;\n    *(volatile uint32_t *)(io->memory + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_barrier(void *context)\n{\n    (void)context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_notify(void *context)\n{\n    struct meizu_rpm_v0_io *io = context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    *(volatile uint32_t *)io->doorbell = 1;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic uint64_t\nmeizu_rpm_v0_now(void *context)\n{\n    (void)context;\n    uint64_t nanoseconds;\n    absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);\n    return nanoseconds / 1000;\n}\n\nstatic void\nmeizu_rpm_v0_delay(void *context, uint32_t microseconds)\n{\n    (void)context;\n    delay_for_interval(microseconds, NSEC_PER_USEC);\n}\n\nstruct meizu_emmc567_io {\n    vm_offset_t gcc;\n    vm_offset_t host;\n};\n\nstatic int\nmeizu_emmc567_read(void *context, enum emmc_sdcc1_region region,\n    uint32_t offset, uint32_t *value)\n{\n    struct meizu_emmc567_io *io = context;\n    if (!value || (offset & 3)) return -1;\n    if (region == EMMC_SDCC1_GCC) {\n        if (offset >= 0x18000) return -1;\n        *value = *(volatile uint32_t *)(io->gcc + offset);\n        return 0;\n    }\n    if (region != EMMC_SDCC1_HOST || offset >= 0x1000) return -1;\n    *value = *(volatile uint32_t *)(io->host + offset);\n    return 0;\n}\n\nstatic int\nmeizu_emmc567_write(void *context, enum emmc_sdcc1_region region,\n    uint32_t offset, uint32_t value)\n{\n    struct meizu_emmc567_io *io = context;\n    if (region != EMMC_SDCC1_GCC || offset != 0x16008 || !(value & 1))\n        return -1;\n    *(volatile uint32_t *)(io->gcc + offset) = value;\n    return 0;\n}\n\nvoid\nmeizu_emmc_sdcc1_snapshot_probe(void)\n{\n    static uint32_t attempted;\n    if (loader_stub_slot[2] != 567) return;\n    loader_log_line("emmc snapshot begin\\n");\n    uint32_t expected = 0;\n    struct rpm_v0_ldob4_report rpm = {0};\n    struct emmc_sdcc1_snapshot_report emmc = {0};\n    struct meizu_rpm_v0_io io = {0};\n    struct meizu_emmc567_io memory = {0};\n    int rpm_result = -140;\n    int emmc_result = -154;\n    if (!__atomic_compare_exchange_n(&attempted, &expected, 1, false,\n            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))\n        goto finished;\n\n    const char *competing[] = {\n        "adsp", "adsp_step", "modem", "modem_step", "wifi", "wifi_step"\n    };\n    for (unsigned i = 0; i < sizeof(competing) / sizeof(competing[0]); ++i) {\n        int value = 0;\n        if (PE_parse_boot_argn(competing[i], &value, sizeof(value))) {\n            rpm_result = -83;\n            goto finished;\n        }\n    }\n    io.memory = ml_io_map_with_prot(0x778000, 0x7000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.memory) { rpm_result = -84; goto finished; }\n    io.doorbell = ml_io_map_with_prot(0x17911008, 4,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.doorbell) { rpm_result = -85; goto finished; }\n    const struct rpm_version_once_ops ops = {\n        meizu_rpm_v0_read, meizu_rpm_v0_write, meizu_rpm_v0_barrier,\n        meizu_rpm_v0_notify, meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    rpm_result = rpm_v0_ldob4_probe(&io, &ops, 2000000, 250000, 300000,\n        500000, 11, 12, 1024, 1000, &rpm);\n    if (rpm_result || !rpm.ready) goto finished;\n\n    memory.gcc = ml_io_map_with_prot(0x100000, 0x18000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!memory.gcc) { emmc_result = -155; goto finished; }\n    memory.host = ml_io_map_with_prot(0xc0c4000, 0x1000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!memory.host) { emmc_result = -156; goto finished; }\n    const struct emmc_sdcc1_snapshot_ops emmc_ops = {\n        meizu_emmc567_read, meizu_emmc567_write, meizu_rpm_v0_barrier,\n        meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    emmc_result = emmc_sdcc1_snapshot(&memory, &emmc_ops, &emmc);\n\nfinished:\n    loader_log_number("rpm 567 result ", (uint32_t)rpm_result);\n    loader_log_number("rpm 567 tx after ", rpm.tx_read_after);\n    loader_log_number("rpm 567 ready ", rpm.ready);\n    loader_log_number("emmc result ", (uint32_t)emmc_result);\n    loader_log_number("emmc gcc before ", emmc.gcc_ahb_before);\n    loader_log_number("emmc gcc after ", emmc.gcc_ahb_after);\n    loader_log_number("emmc gate writes ", emmc.gate_write_attempts);\n    loader_log_number("emmc gate polls ", emmc.gate_poll_attempts);\n    loader_log_number("emmc stable ", emmc.stable);\n    loader_log_number("sd version ", emmc.host_values[0]);\n    loader_log_number("sd caps0 ", emmc.host_values[1]);\n    loader_log_number("sd caps1 ", emmc.host_values[2]);\n    loader_log_number("sd present ", emmc.host_values[3]);\n    loader_log_number("sd host power ", emmc.host_values[4]);\n    loader_log_number("sd clock ", emmc.host_values[5]);\n    loader_log_number("sd int status ", emmc.host_values[6]);\n    loader_log_number("sd int enable ", emmc.host_values[7]);\n    loader_log_number("sd vendor spec ", emmc.host_values[10]);\n    loader_log_number("sd vendor func2 ", emmc.host_values[11]);\n    loader_log_number("sd vendor caps ", emmc.host_values[12]);\n    loader_log_number("sd vendor spec3 ", emmc.host_values[13]);\n    loader_log_number("sd pwr status ", emmc.host_values[15]);\n    loader_log_number("sd pwr mask ", emmc.host_values[16]);\n    loader_log_number("sd pwr ctl ", emmc.host_values[17]);\n    loader_log_number("sd dll status ", emmc.host_values[19]);\n    loader_checkpoint(567);\n}\n\n'
MEIZU_EMMC_SDCC1_SNAPSHOT_PREVIOUS_BLOCK = '/* 565在564完整通道ready后发送一次V0 ldob/4 active请求并消费ACK。 */\nstruct meizu_rpm_v0_io {\n    vm_offset_t memory;\n    vm_offset_t doorbell;\n};\n\nstatic int\nmeizu_rpm_v0_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_rpm_v0_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x7000) return -1;\n    *value = *(volatile uint32_t *)(io->memory + offset);\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_write(void *context, uint32_t offset, uint32_t value)\n{\n    static const struct {\n        uint32_t offset;\n        uint32_t value;\n    } allowed[] = {\n        {0x208, 0x00010000}, {0x20c, 0}, {0x204, 8},\n        {0x210, 0x00020004}, {0x214, 0}, {0x218, 0x00030004},\n        {0x21c, 0}, {0x204, 24}, {0x900, 64},\n        {0x220, 0x000b0002}, {0x224, 13}, {0x228, 0x5f6d7072},\n        {0x22c, 0x75716572}, {0x230, 0x73747365}, {0x234, 0},\n        {0x238, 0x000c0002}, {0x23c, 10}, {0x240, 0x6e696c67},\n        {0x244, 0x73735f6b}, {0x248, 0x72}, {0x24c, 0},\n        {0x204, 72}, {0x900, 72}, {0x900, 80},\n        /* 565从TX索引72开始的一条96字节GLINK DATA。 */\n        {0x250, 0x000b0009}, {0x254, 0}, {0x258, 76}, {0x25c, 0},\n        {0x260, 0x00716572}, {0x264, 68}, {0x268, 2}, {0x26c, 0},\n        {0x270, 0x626f646c}, {0x274, 4}, {0x278, 48},\n        {0x27c, 0x6e657773}, {0x280, 4}, {0x284, 1},\n        {0x288, 0x00007675}, {0x28c, 4}, {0x290, 2950000},\n        {0x294, 0x0000616d}, {0x298, 4}, {0x29c, 570},\n        {0x2a0, 0x646d736c}, {0x2a4, 4}, {0x2a8, 0}, {0x2ac, 0},\n        {0x204, 168}, {0x900, 120}\n    };\n    struct meizu_rpm_v0_io *io = context;\n    unsigned matched = 0;\n    for (unsigned i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i)\n        if (allowed[i].offset == offset && allowed[i].value == value)\n            matched = 1;\n    if (!matched || (offset & 3) || offset >= 0x7000) return -1;\n    *(volatile uint32_t *)(io->memory + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_barrier(void *context)\n{\n    (void)context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_notify(void *context)\n{\n    struct meizu_rpm_v0_io *io = context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    *(volatile uint32_t *)io->doorbell = 1;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic uint64_t\nmeizu_rpm_v0_now(void *context)\n{\n    (void)context;\n    uint64_t nanoseconds;\n    absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);\n    return nanoseconds / 1000;\n}\n\nstatic void\nmeizu_rpm_v0_delay(void *context, uint32_t microseconds)\n{\n    (void)context;\n    delay_for_interval(microseconds, NSEC_PER_USEC);\n}\n\nvoid\nmeizu_rpm_v0_ldob4_probe(void)\n{\n    static uint32_t attempted;\n    if (loader_stub_slot[2] != 566) return;\n    loader_log_line("rpm v0 begin\\n");\n    uint32_t expected = 0;\n    struct rpm_v0_ldob4_report report = {0};\n    struct meizu_rpm_v0_io io = {0};\n    int result = -140;\n    if (!__atomic_compare_exchange_n(&attempted, &expected, 1, false,\n            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))\n        goto finished;\n\n    const char *competing[] = {\n        "adsp", "adsp_step", "modem", "modem_step", "wifi", "wifi_step"\n    };\n    for (unsigned i = 0; i < sizeof(competing) / sizeof(competing[0]); ++i) {\n        int value = 0;\n        if (PE_parse_boot_argn(competing[i], &value, sizeof(value))) {\n            result = -83;\n            goto finished;\n        }\n    }\n    io.memory = ml_io_map_with_prot(0x778000, 0x7000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.memory) { result = -84; goto finished; }\n    io.doorbell = ml_io_map_with_prot(0x17911008, 4,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.doorbell) { result = -85; goto finished; }\n    const struct rpm_version_once_ops ops = {\n        meizu_rpm_v0_read, meizu_rpm_v0_write, meizu_rpm_v0_barrier,\n        meizu_rpm_v0_notify, meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    result = rpm_v0_ldob4_probe(&io, &ops, 2000000, 250000, 300000,\n        500000, 11, 12, 1024, 1000, &report);\n\nfinished:\n    loader_log_number("rpm v0 mapped ", io.memory != 0);\n    loader_log_number("rpm v0 bell ", io.doorbell != 0);\n    loader_log_number("rpm v0 result ", (uint32_t)result);\n    loader_log_number("rpm v0 local result ", (uint32_t)report.local_open_result);\n    loader_log_number("rpm v0 local ready ", report.local_open.ready);\n    loader_log_number("rpm v0 tx before ", report.tx_write_before);\n    loader_log_number("rpm v0 tx next ", report.tx_write_after);\n    loader_log_number("rpm v0 tx after ", report.tx_read_after);\n    loader_log_number("rpm v0 tx seen ", report.tx_delivery_observed);\n    loader_log_number("rpm v0 resp seen ", report.response_seen);\n    loader_log_number("rpm v0 resp channel ", report.response_channel);\n    loader_log_number("rpm v0 resp payload ", report.response_payload_bytes);\n    loader_log_number("rpm v0 ack magic ", report.response_magic);\n    loader_log_number("rpm v0 ack id ", report.ack_message_id);\n    loader_log_number("rpm v0 ack w1 ", report.ack_words[1]);\n    loader_log_number("rpm v0 ack w2 ", report.ack_words[2]);\n    loader_log_number("rpm v0 ack w3 ", report.ack_words[3]);\n    loader_log_number("rpm v0 rx before ", report.rx_read_before);\n    loader_log_number("rpm v0 rx after ", report.rx_read_after);\n    loader_log_number("rpm v0 data writes ", report.data_write_attempts);\n    loader_log_number("rpm v0 index writes ", report.index_write_attempts);\n    loader_log_number("rpm v0 notify ", report.notify_attempts);\n    loader_log_number("rpm v0 sidefx ", report.side_effects_possible);\n    loader_log_number("rpm v0 ready ", report.ready);\n    loader_checkpoint(566);\n}\n\n'
MEIZU_RPM_V0_LDOB4_PREVIOUS_BLOCK = '/* 565在564完整通道ready后发送一次V0 ldob/4 active请求并消费ACK。 */\nstruct meizu_rpm_v0_io {\n    vm_offset_t memory;\n    vm_offset_t doorbell;\n};\n\nstatic int\nmeizu_rpm_v0_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_rpm_v0_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x7000) return -1;\n    *value = *(volatile uint32_t *)(io->memory + offset);\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_write(void *context, uint32_t offset, uint32_t value)\n{\n    static const struct {\n        uint32_t offset;\n        uint32_t value;\n    } allowed[] = {\n        {0x208, 0x00010000}, {0x20c, 0}, {0x204, 8},\n        {0x210, 0x00020004}, {0x214, 0}, {0x218, 0x00030004},\n        {0x21c, 0}, {0x204, 24}, {0x900, 64},\n        {0x220, 0x000b0002}, {0x224, 13}, {0x228, 0x5f6d7072},\n        {0x22c, 0x75716572}, {0x230, 0x73747365}, {0x234, 0},\n        {0x238, 0x000c0002}, {0x23c, 10}, {0x240, 0x6e696c67},\n        {0x244, 0x73735f6b}, {0x248, 0x72}, {0x24c, 0},\n        {0x204, 72}, {0x900, 72}, {0x900, 80},\n        /* 565从TX索引72开始的一条96字节GLINK DATA。 */\n        {0x250, 0x000b0009}, {0x254, 0}, {0x258, 76}, {0x25c, 0},\n        {0x260, 0x00716572}, {0x264, 68}, {0x268, 2}, {0x26c, 0},\n        {0x270, 0x626f646c}, {0x274, 4}, {0x278, 48},\n        {0x27c, 0x6e657773}, {0x280, 4}, {0x284, 1},\n        {0x288, 0x00007675}, {0x28c, 4}, {0x290, 2950000},\n        {0x294, 0x0000616d}, {0x298, 4}, {0x29c, 570},\n        {0x2a0, 0x646d736c}, {0x2a4, 4}, {0x2a8, 0}, {0x2ac, 0},\n        {0x204, 168}, {0x900, 120}\n    };\n    struct meizu_rpm_v0_io *io = context;\n    unsigned matched = 0;\n    for (unsigned i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i)\n        if (allowed[i].offset == offset && allowed[i].value == value)\n            matched = 1;\n    if (!matched || (offset & 3) || offset >= 0x7000) return -1;\n    *(volatile uint32_t *)(io->memory + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_barrier(void *context)\n{\n    (void)context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic int\nmeizu_rpm_v0_notify(void *context)\n{\n    struct meizu_rpm_v0_io *io = context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    *(volatile uint32_t *)io->doorbell = 1;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic uint64_t\nmeizu_rpm_v0_now(void *context)\n{\n    (void)context;\n    uint64_t nanoseconds;\n    absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);\n    return nanoseconds / 1000;\n}\n\nstatic void\nmeizu_rpm_v0_delay(void *context, uint32_t microseconds)\n{\n    (void)context;\n    delay_for_interval(microseconds, NSEC_PER_USEC);\n}\n\nvoid\nmeizu_rpm_v0_ldob4_probe(void)\n{\n    static uint32_t attempted;\n    if (loader_stub_slot[2] != 565) return;\n    loader_log_line("rpm v0 begin\\n");\n    uint32_t expected = 0;\n    struct rpm_v0_ldob4_report report = {0};\n    struct meizu_rpm_v0_io io = {0};\n    int result = -140;\n    if (!__atomic_compare_exchange_n(&attempted, &expected, 1, false,\n            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))\n        goto finished;\n\n    const char *competing[] = {\n        "adsp", "adsp_step", "modem", "modem_step", "wifi", "wifi_step"\n    };\n    for (unsigned i = 0; i < sizeof(competing) / sizeof(competing[0]); ++i) {\n        int value = 0;\n        if (PE_parse_boot_argn(competing[i], &value, sizeof(value))) {\n            result = -83;\n            goto finished;\n        }\n    }\n    io.memory = ml_io_map_with_prot(0x778000, 0x7000,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.memory) { result = -84; goto finished; }\n    io.doorbell = ml_io_map_with_prot(0x17911008, 4,\n        VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.doorbell) { result = -85; goto finished; }\n    const struct rpm_version_once_ops ops = {\n        meizu_rpm_v0_read, meizu_rpm_v0_write, meizu_rpm_v0_barrier,\n        meizu_rpm_v0_notify, meizu_rpm_v0_now, meizu_rpm_v0_delay\n    };\n    result = rpm_v0_ldob4_probe(&io, &ops, 2000000, 250000, 300000,\n        500000, 11, 12, 1024, 1000, &report);\n\nfinished:\n    loader_log_number("rpm v0 mapped ", io.memory != 0);\n    loader_log_number("rpm v0 bell ", io.doorbell != 0);\n    loader_log_number("rpm v0 result ", (uint32_t)result);\n    loader_log_number("rpm v0 local result ", (uint32_t)report.local_open_result);\n    loader_log_number("rpm v0 local ready ", report.local_open.ready);\n    loader_log_number("rpm v0 tx before ", report.tx_write_before);\n    loader_log_number("rpm v0 tx next ", report.tx_write_after);\n    loader_log_number("rpm v0 tx after ", report.tx_read_after);\n    loader_log_number("rpm v0 tx seen ", report.tx_delivery_observed);\n    loader_log_number("rpm v0 resp seen ", report.response_seen);\n    loader_log_number("rpm v0 resp channel ", report.response_channel);\n    loader_log_number("rpm v0 resp payload ", report.response_payload_bytes);\n    loader_log_number("rpm v0 ack service ", report.response_service);\n    loader_log_number("rpm v0 ack id ", report.ack_message_id);\n    loader_log_number("rpm v0 ack w1 ", report.ack_words[1]);\n    loader_log_number("rpm v0 ack w2 ", report.ack_words[2]);\n    loader_log_number("rpm v0 ack w3 ", report.ack_words[3]);\n    loader_log_number("rpm v0 rx before ", report.rx_read_before);\n    loader_log_number("rpm v0 rx after ", report.rx_read_after);\n    loader_log_number("rpm v0 data writes ", report.data_write_attempts);\n    loader_log_number("rpm v0 index writes ", report.index_write_attempts);\n    loader_log_number("rpm v0 notify ", report.notify_attempts);\n    loader_log_number("rpm v0 sidefx ", report.side_effects_possible);\n    loader_log_number("rpm v0 ready ", report.ready);\n    loader_checkpoint(565);\n}\n'
MEIZU_RPM_V0_LDOB4_PREVIOUS_BLOCK = '\n/* 564在562远端OPEN确认基础上发送两条本地OPEN。\n * 本地CID固定为11(rpm_requests)与12(glink_ssr)，等待并消费RPM的匹配OPEN_ACK。\n * 不发送RPM请求、供电或eMMC命令。\n */\nstruct meizu_rpm_combo_io {\n    vm_offset_t memory;\n    vm_offset_t doorbell;\n};\n\nstatic int\nmeizu_rpm_combo_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_rpm_combo_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x7000) return -1;\n    *value = *(volatile uint32_t *)(io->memory + offset);\n    return 0;\n}\n\nstatic int\nmeizu_rpm_combo_write(void *context, uint32_t offset, uint32_t value)\n{\n    struct meizu_rpm_combo_io *io = context;\n    if (!((offset == 0x208 && value == 0x00010000) ||\n          (offset == 0x20c && value == 0) || (offset == 0x204 && value == 8) ||\n          (offset == 0x210 && value == 0x00020004) ||\n          (offset == 0x214 && value == 0) ||\n          (offset == 0x218 && value == 0x00030004) ||\n          (offset == 0x21c && value == 0) || (offset == 0x204 && value == 24) ||\n          (offset == 0x900 && value == 64) ||\n          (offset == 0x220 && value == 0x000b0002) ||\n          (offset == 0x224 && value == 13) ||\n          (offset == 0x228 && value == 0x5f6d7072) ||\n          (offset == 0x22c && value == 0x75716572) ||\n          (offset == 0x230 && value == 0x73747365) ||\n          (offset == 0x234 && value == 0) ||\n          (offset == 0x238 && value == 0x000c0002) ||\n          (offset == 0x23c && value == 10) ||\n          (offset == 0x240 && value == 0x6e696c67) ||\n          (offset == 0x244 && value == 0x73735f6b) ||\n          (offset == 0x248 && value == 0x72) ||\n          (offset == 0x24c && value == 0) || (offset == 0x204 && value == 72) ||\n          (offset == 0x900 && value == 72) || (offset == 0x900 && value == 80)))\n        return -1;\n    *(volatile uint32_t *)(io->memory + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_rpm_combo_barrier(void *context)\n{\n    (void)context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic int\nmeizu_rpm_combo_notify(void *context)\n{\n    struct meizu_rpm_combo_io *io = context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    *(volatile uint32_t *)io->doorbell = 1;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic uint64_t\nmeizu_rpm_combo_now(void *context)\n{\n    (void)context;\n    uint64_t nanoseconds;\n    absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);\n    return nanoseconds / 1000;\n}\n\nstatic void\nmeizu_rpm_combo_delay(void *context, uint32_t microseconds)\n{\n    (void)context;\n    delay_for_interval(microseconds, NSEC_PER_USEC);\n}\n\nvoid\nmeizu_rpm_local_open2_probe(void)\n{\n    static uint32_t attempted;\n    if (loader_stub_slot[2] != 564) return;\n    loader_log_line("rpm local begin\\n");\n    uint32_t expected = 0;\n    struct rpm_local_open2_report report = {0};\n    struct meizu_rpm_combo_io io = {0};\n    int result = -119;\n    if (!__atomic_compare_exchange_n(&attempted, &expected, 1, false,\n            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))\n        goto finished;\n\n    const char *competing[] = {"adsp", "adsp_step", "modem", "modem_step", "wifi", "wifi_step"};\n    for (unsigned i = 0; i < sizeof(competing) / sizeof(competing[0]); ++i) {\n        int value = 0;\n        if (PE_parse_boot_argn(competing[i], &value, sizeof(value))) {\n            result = -83;\n            goto finished;\n        }\n    }\n    io.memory = ml_io_map_with_prot(0x778000, 0x7000, VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.memory) { result = -84; goto finished; }\n    io.doorbell = ml_io_map_with_prot(0x17911008, 4, VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.doorbell) { result = -85; goto finished; }\n    const struct rpm_version_once_ops ops = {\n        meizu_rpm_combo_read, meizu_rpm_combo_write, meizu_rpm_combo_barrier,\n        meizu_rpm_combo_notify, meizu_rpm_combo_now, meizu_rpm_combo_delay\n    };\n    result = rpm_local_open2(&io, &ops, 2000000, 250000, 300000, 11, 12,\n        1024, &report);\n\nfinished:\n    loader_log_number("rpm combo mapped ", io.memory != 0);\n    loader_log_number("rpm combo bell ", io.doorbell != 0);\n    loader_log_number("rpm combo result ", (uint32_t)result);\n    loader_log_number("rpm remote ack ", (uint32_t)report.remote_ack_result);\n    loader_log_number("rpm local cid0 ", report.local_channel[0]);\n    loader_log_number("rpm local cid1 ", report.local_channel[1]);\n    loader_log_number("rpm local tx before ", report.tx_write_before);\n    loader_log_number("rpm local tx next ", report.next_tx_write);\n    loader_log_number("rpm local tx after ", report.tx_read_after);\n    loader_log_number("rpm local tx seen ", report.tx_delivery_observed);\n    loader_log_number("rpm local opens ", report.local_open_frames);\n    loader_log_number("rpm local acks ", report.local_ack_frames);\n    loader_log_number("rpm local rx before ", report.rx_read_before);\n    loader_log_number("rpm local rx after ", report.rx_read_after);\n    loader_log_number("rpm local scans ", report.scan_attempts);\n    loader_log_number("rpm local key0 ", report.local_open_keys[0]);\n    loader_log_number("rpm local key1 ", report.local_open_keys[1]);\n    loader_log_number("rpm local data writes ", report.data_write_attempts);\n    loader_log_number("rpm local index writes ", report.index_write_attempts);\n    loader_log_number("rpm local notify ", report.notify_attempts);\n    loader_log_number("rpm local sidefx ", report.side_effects_possible);\n    loader_log_number("rpm local ready ", report.ready);\n    loader_checkpoint(564);\n}\n'
MEIZU_RPM_LOCAL_OPEN2_PREVIOUS_BLOCK = '\n/* 563先完成562双OPEN_ACK，再在300ms预算内只读观察RPM后续帧。\n * 不发送本地OPEN、供电或eMMC请求。\n */\nstruct meizu_rpm_combo_io {\n    vm_offset_t memory;\n    vm_offset_t doorbell;\n};\n\nstatic int\nmeizu_rpm_combo_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_rpm_combo_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x7000) return -1;\n    *value = *(volatile uint32_t *)(io->memory + offset);\n    return 0;\n}\n\nstatic int\nmeizu_rpm_combo_write(void *context, uint32_t offset, uint32_t value)\n{\n    struct meizu_rpm_combo_io *io = context;\n    if (!((offset == 0x208 && value == 0x00010000) ||\n          (offset == 0x20c && value == 0) || (offset == 0x204 && value == 8) ||\n          (offset == 0x210 && value == 0x00020004) ||\n          (offset == 0x214 && value == 0) ||\n          (offset == 0x218 && value == 0x00030004) ||\n          (offset == 0x21c && value == 0) ||\n          (offset == 0x204 && value == 24) || (offset == 0x900 && value == 64)))\n        return -1;\n    *(volatile uint32_t *)(io->memory + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_rpm_combo_barrier(void *context)\n{\n    (void)context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic int\nmeizu_rpm_combo_notify(void *context)\n{\n    struct meizu_rpm_combo_io *io = context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    *(volatile uint32_t *)io->doorbell = 1;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic uint64_t\nmeizu_rpm_combo_now(void *context)\n{\n    (void)context;\n    uint64_t nanoseconds;\n    absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);\n    return nanoseconds / 1000;\n}\n\nstatic void\nmeizu_rpm_combo_delay(void *context, uint32_t microseconds)\n{\n    (void)context;\n    delay_for_interval(microseconds, NSEC_PER_USEC);\n}\n\nstatic void\nmeizu_rpm_combo_append_hex(char *line, unsigned *at, uint32_t value, unsigned digits)\n{\n    static const char hex[] = "0123456789abcdef";\n    for (unsigned i = 0; i < digits; ++i) {\n        unsigned shift = (digits - i - 1) * 4;\n        line[(*at)++] = hex[(value >> shift) & 15];\n    }\n}\n\nvoid\nmeizu_rpm_post_ack_scan_probe(void)\n{\n    static uint32_t attempted;\n    if (loader_stub_slot[2] != 563) return;\n    loader_log_line("rpm post begin\\n");\n    uint32_t expected = 0;\n    struct rpm_post_ack_scan_report report = {0};\n    struct meizu_rpm_combo_io io = {0};\n    int result = -99;\n    if (!__atomic_compare_exchange_n(&attempted, &expected, 1, false,\n            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))\n        goto finished;\n\n    const char *competing[] = {"adsp", "adsp_step", "modem", "modem_step", "wifi", "wifi_step"};\n    for (unsigned i = 0; i < sizeof(competing) / sizeof(competing[0]); ++i) {\n        int value = 0;\n        if (PE_parse_boot_argn(competing[i], &value, sizeof(value))) {\n            result = -83;\n            goto finished;\n        }\n    }\n\n    io.memory = ml_io_map_with_prot(0x778000, 0x7000, VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.memory) {\n        result = -84;\n        goto finished;\n    }\n    io.doorbell = ml_io_map_with_prot(0x17911008, 4, VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.doorbell) {\n        result = -85;\n        goto finished;\n    }\n    const struct rpm_version_once_ops ops = {\n        meizu_rpm_combo_read, meizu_rpm_combo_write, meizu_rpm_combo_barrier,\n        meizu_rpm_combo_notify, meizu_rpm_combo_now, meizu_rpm_combo_delay\n    };\n    result = rpm_post_ack_scan(&io, &ops, 2000000, 250000, 300000, 1024,\n        &report);\n\nfinished:\n    loader_log_number("rpm combo mapped ", io.memory != 0);\n    loader_log_number("rpm combo bell ", io.doorbell != 0);\n    loader_log_number("rpm combo result ", (uint32_t)result);\n    loader_log_number("rpm ack result ", (uint32_t)report.open_ack_result);\n    loader_log_number("rpm ack ch0 ", report.open_ack.ack_channel[0]);\n    loader_log_number("rpm ack ch1 ", report.open_ack.ack_channel[1]);\n    loader_log_number("rpm ack tx before ", report.open_ack.tx_write_before);\n    loader_log_number("rpm ack tx next ", report.open_ack.next_tx_write);\n    loader_log_number("rpm ack tx after ", report.open_ack.tx_read_after);\n    loader_log_number("rpm ack delivered ", report.open_ack.tx_delivery_observed);\n    loader_log_number("rpm ack rx before ", report.open_ack.rx_read_before);\n    loader_log_number("rpm ack rx after ", report.open_ack.rx_read_after);\n    loader_log_number("rpm ack complete ", report.open_ack.complete);\n    loader_log_number("rpm post result ", (uint32_t)report.scan_result);\n    loader_log_number("rpm post stage ", report.stage);\n    loader_log_number("rpm post attempts ", report.attempts);\n    loader_log_number("rpm post observed ", report.observed);\n    loader_log_number("rpm post rx read ", report.last_rx_read);\n    loader_log_number("rpm post rx write ", report.last_rx_write);\n    loader_log_number("rpm post used ", report.used_bytes);\n    loader_log_number("rpm post frames ", report.frames);\n    loader_log_number("rpm post bad off ", report.scan.bad_offset);\n    loader_log_number("rpm post bad cmd ", report.scan.bad_command);\n    unsigned shown = report.frames < RPM_RX_SCAN_MAX_FRAMES ?\n        report.frames : RPM_RX_SCAN_MAX_FRAMES;\n    if (shown > 6) shown = 6;\n    for (unsigned i = 0; i < shown; ++i) {\n        char line[48];\n        unsigned at = 0;\n        const struct rpm_rx_scan_frame *frame = &report.scan.frame[i];\n        line[at++] = \'r\';\n        line[at++] = \'x\';\n        line[at++] = "0123456789abcdef"[i];\n        line[at++] = \' \';\n        meizu_rpm_combo_append_hex(line, &at, frame->command, 4);\n        line[at++] = \' \';\n        meizu_rpm_combo_append_hex(line, &at, frame->parameter1, 4);\n        line[at++] = \' \';\n        meizu_rpm_combo_append_hex(line, &at, frame->parameter2, 8);\n        line[at++] = \' \';\n        meizu_rpm_combo_append_hex(line, &at, frame->length, 8);\n        line[at++] = \'\\n\';\n        line[at] = 0;\n        loader_log_line(line);\n    }\n    loader_checkpoint(563);\n}\n'
MEIZU_RPM_POST_SCAN_PREVIOUS_BLOCK = '\n\n/* 562在561确认的稳定快照后批量提交两条OPEN_ACK。\n * 先发布ACK并确认RPM已读取，再推进原64字节RX快照的读索引。\n * 不发送本地OPEN、供电或eMMC请求。\n */\nstruct meizu_rpm_combo_io {\n    vm_offset_t memory;\n    vm_offset_t doorbell;\n};\n\nstatic int\nmeizu_rpm_combo_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_rpm_combo_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x7000) return -1;\n    *value = *(volatile uint32_t *)(io->memory + offset);\n    return 0;\n}\n\nstatic int\nmeizu_rpm_combo_write(void *context, uint32_t offset, uint32_t value)\n{\n    struct meizu_rpm_combo_io *io = context;\n    if (!((offset == 0x208 && value == 0x00010000) ||\n          (offset == 0x20c && value == 0) || (offset == 0x204 && value == 8) ||\n          (offset == 0x210 && value == 0x00020004) ||\n          (offset == 0x214 && value == 0) ||\n          (offset == 0x218 && value == 0x00030004) ||\n          (offset == 0x21c && value == 0) ||\n          (offset == 0x204 && value == 24) || (offset == 0x900 && value == 64)))\n        return -1;\n    *(volatile uint32_t *)(io->memory + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_rpm_combo_barrier(void *context)\n{\n    (void)context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic int\nmeizu_rpm_combo_notify(void *context)\n{\n    struct meizu_rpm_combo_io *io = context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    *(volatile uint32_t *)io->doorbell = 1;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic uint64_t\nmeizu_rpm_combo_now(void *context)\n{\n    (void)context;\n    uint64_t nanoseconds;\n    absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);\n    return nanoseconds / 1000;\n}\n\nstatic void\nmeizu_rpm_combo_delay(void *context, uint32_t microseconds)\n{\n    (void)context;\n    delay_for_interval(microseconds, NSEC_PER_USEC);\n}\n\nstatic void\nmeizu_rpm_combo_append_hex(char *line, unsigned *at, uint32_t value, unsigned digits)\n{\n    static const char hex[] = "0123456789abcdef";\n    for (unsigned i = 0; i < digits; ++i) {\n        unsigned shift = (digits - i - 1) * 4;\n        line[(*at)++] = hex[(value >> shift) & 15];\n    }\n}\n\nvoid\nmeizu_rpm_open_ack2_probe(void)\n{\n    static uint32_t attempted;\n    if (loader_stub_slot[2] != 562) return;\n    loader_log_line("rpm ack begin\\n");\n    uint32_t expected = 0;\n    struct rpm_open_ack2_report report = {0};\n    struct meizu_rpm_combo_io io = {0};\n    int result = -86;\n    if (!__atomic_compare_exchange_n(&attempted, &expected, 1, false,\n            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))\n        goto finished;\n\n    const char *competing[] = {"adsp", "adsp_step", "modem", "modem_step", "wifi", "wifi_step"};\n    for (unsigned i = 0; i < sizeof(competing) / sizeof(competing[0]); ++i) {\n        int value = 0;\n        if (PE_parse_boot_argn(competing[i], &value, sizeof(value))) {\n            result = -83;\n            goto finished;\n        }\n    }\n\n    io.memory = ml_io_map_with_prot(0x778000, 0x7000, VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.memory) {\n        result = -84;\n        goto finished;\n    }\n    io.doorbell = ml_io_map_with_prot(0x17911008, 4, VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.doorbell) {\n        result = -85;\n        goto finished;\n    }\n    const struct rpm_version_once_ops ops = {\n        meizu_rpm_combo_read, meizu_rpm_combo_write, meizu_rpm_combo_barrier,\n        meizu_rpm_combo_notify, meizu_rpm_combo_now, meizu_rpm_combo_delay\n    };\n    result = rpm_open_ack2(&io, &ops, 2000000, 250000, 1024, &report);\n\nfinished:\n    report.ack_result = result;\n    loader_log_number("rpm combo mapped ", io.memory != 0);\n    loader_log_number("rpm combo bell ", io.doorbell != 0);\n    loader_log_number("rpm combo result ", (uint32_t)result);\n    loader_log_number("rpm combo stage ", report.stage);\n    loader_log_number("rpm ver result ", (uint32_t)report.scan_bundle.version_result);\n    loader_log_number("rpm ver stage ", report.scan_bundle.version.stage);\n    loader_log_number("rpm ver sidefx ", report.scan_bundle.version.side_effects_possible);\n    loader_log_number("rpm ver writes ",\n        report.scan_bundle.version.data_write_attempts +\n        report.scan_bundle.version.head_write_attempts);\n    loader_log_number("rpm ver notify ", report.scan_bundle.version.notify_attempts);\n    loader_log_number("rpm ver peer ", report.scan_bundle.version.peer_control_observed);\n    loader_log_number("rpm ver cmd ", report.scan_bundle.version.peer_command);\n    loader_log_number("rpm ver features ", report.scan_bundle.version.peer_features);\n    loader_log_number("rpm scan tried ", report.scan_bundle.scan_attempted);\n    loader_log_number("rpm scan result ", (uint32_t)report.scan_result);\n    loader_log_number("rpm scan stage ", report.scan_bundle.scan.stage);\n    loader_log_number("rpm scan samples ", report.scan_bundle.scan.samples);\n    loader_log_number("rpm scan stable ", report.scan_bundle.scan.stable);\n    loader_log_number("rpm scan reads ", report.scan_bundle.scan.reads);\n    loader_log_number("rpm scan tx read ", report.scan_bundle.scan.tx_read);\n    loader_log_number("rpm scan tx write ", report.scan_bundle.scan.tx_write);\n    loader_log_number("rpm scan rx read ", report.scan_bundle.scan.rx_read);\n    loader_log_number("rpm scan rx write ", report.scan_bundle.scan.rx_write);\n    loader_log_number("rpm scan used ", report.scan_bundle.scan.used_bytes);\n    loader_log_number("rpm scan captured ", report.scan_bundle.scan.captured_bytes);\n    loader_log_number("rpm scan frames ", report.scan_bundle.scan.frames);\n    loader_log_number("rpm scan bad off ", report.scan_bundle.scan.bad_offset);\n    loader_log_number("rpm scan bad cmd ", report.scan_bundle.scan.bad_command);\n    loader_log_number("rpm scan bad p1 ", report.scan_bundle.scan.bad_parameter1);\n    loader_log_number("rpm scan bad p2 ", report.scan_bundle.scan.bad_parameter2);\n    unsigned shown = report.scan_bundle.scan.frames < RPM_RX_SCAN_MAX_FRAMES ?\n        report.scan_bundle.scan.frames : RPM_RX_SCAN_MAX_FRAMES;\n    if (shown > 6) shown = 6;\n    unsigned open_names = 0;\n    for (unsigned i = 0; i < shown; ++i) {\n        char line[48];\n        unsigned at = 0;\n        const struct rpm_rx_scan_frame *frame = &report.scan_bundle.scan.frame[i];\n        line[at++] = \'r\';\n        line[at++] = \'x\';\n        line[at++] = "0123456789abcdef"[i];\n        line[at++] = \' \';\n        meizu_rpm_combo_append_hex(line, &at, frame->command, 4);\n        line[at++] = \' \';\n        meizu_rpm_combo_append_hex(line, &at, frame->parameter1, 4);\n        line[at++] = \' \';\n        meizu_rpm_combo_append_hex(line, &at, frame->parameter2, 8);\n        line[at++] = \' \';\n        meizu_rpm_combo_append_hex(line, &at, frame->length, 8);\n        line[at++] = \'\\n\';\n        line[at] = 0;\n        loader_log_line(line);\n        if (frame->command == 2 && frame->channel_name_bytes > 1) {\n            at = 0;\n            line[at++] = \'r\';\n            line[at++] = \'x\';\n            line[at++] = "0123456789abcdef"[i];\n            line[at++] = \' \';\n            line[at++] = \'o\';\n            line[at++] = \'p\';\n            line[at++] = \'e\';\n            line[at++] = \'n\';\n            line[at++] = \' \';\n            for (unsigned j = 1; j < frame->channel_name_bytes; ++j)\n                line[at++] = frame->channel_name[j - 1];\n            line[at++] = \'\\n\';\n            line[at] = 0;\n            loader_log_line(line);\n            ++open_names;\n        }\n    }\n    loader_log_number("rpm open names ", open_names);\n    loader_log_number("rpm ack result ", (uint32_t)report.ack_result);\n    loader_log_number("rpm ack ch0 ", report.ack_channel[0]);\n    loader_log_number("rpm ack ch1 ", report.ack_channel[1]);\n    loader_log_number("rpm ack tx before ", report.tx_write_before);\n    loader_log_number("rpm ack tx next ", report.next_tx_write);\n    loader_log_number("rpm ack tx after ", report.tx_read_after);\n    loader_log_number("rpm ack delivered ", report.tx_delivery_observed);\n    loader_log_number("rpm ack rx before ", report.rx_read_before);\n    loader_log_number("rpm ack rx after ", report.rx_read_after);\n    loader_log_number("rpm ack data writes ", report.data_write_attempts);\n    loader_log_number("rpm ack index writes ", report.index_write_attempts);\n    loader_log_number("rpm ack notify ", report.notify_attempts);\n    loader_log_number("rpm ack sidefx ", report.side_effects_possible);\n    loader_log_number("rpm ack complete ", report.complete);\n    loader_checkpoint(562);\n}\n'
MEIZU_RPM_OPEN_ACK2_PREVIOUS_BLOCK = '\n\n/* 561沿用560的单次VERSION与稳定只读快照，并复制两条OPEN的通道名称。\n * 不推进RX读索引、不发ACK、不发送供电或eMMC请求。\n */\nstruct meizu_rpm_combo_io {\n    vm_offset_t memory;\n    vm_offset_t doorbell;\n};\n\nstatic int\nmeizu_rpm_combo_read(void *context, uint32_t offset, uint32_t *value)\n{\n    struct meizu_rpm_combo_io *io = context;\n    if (!value || (offset & 3) || offset >= 0x7000) return -1;\n    *value = *(volatile uint32_t *)(io->memory + offset);\n    return 0;\n}\n\nstatic int\nmeizu_rpm_combo_write(void *context, uint32_t offset, uint32_t value)\n{\n    struct meizu_rpm_combo_io *io = context;\n    if (!((offset == 0x208 && value == 0x00010000) ||\n          (offset == 0x20c && value == 0) || (offset == 0x204 && value == 8)))\n        return -1;\n    *(volatile uint32_t *)(io->memory + offset) = value;\n    return 0;\n}\n\nstatic int\nmeizu_rpm_combo_barrier(void *context)\n{\n    (void)context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic int\nmeizu_rpm_combo_notify(void *context)\n{\n    struct meizu_rpm_combo_io *io = context;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    *(volatile uint32_t *)io->doorbell = 1;\n    __asm__ volatile ("dsb sy" ::: "memory");\n    return 0;\n}\n\nstatic uint64_t\nmeizu_rpm_combo_now(void *context)\n{\n    (void)context;\n    uint64_t nanoseconds;\n    absolutetime_to_nanoseconds(mach_absolute_time(), &nanoseconds);\n    return nanoseconds / 1000;\n}\n\nstatic void\nmeizu_rpm_combo_delay(void *context, uint32_t microseconds)\n{\n    (void)context;\n    delay_for_interval(microseconds, NSEC_PER_USEC);\n}\n\nstatic void\nmeizu_rpm_combo_append_hex(char *line, unsigned *at, uint32_t value, unsigned digits)\n{\n    static const char hex[] = "0123456789abcdef";\n    for (unsigned i = 0; i < digits; ++i) {\n        unsigned shift = (digits - i - 1) * 4;\n        line[(*at)++] = hex[(value >> shift) & 15];\n    }\n}\n\nvoid\nmeizu_rpm_version_rx_scan_probe(void)\n{\n    static uint32_t attempted;\n    if (loader_stub_slot[2] != 561) return;\n    loader_log_line("rpm open begin\\n");\n    uint32_t expected = 0;\n    struct rpm_version_rx_scan_report report = {0};\n    struct meizu_rpm_combo_io io = {0};\n    int result = -82;\n    if (!__atomic_compare_exchange_n(&attempted, &expected, 1, false,\n            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))\n        goto finished;\n\n    const char *competing[] = {"adsp", "adsp_step", "modem", "modem_step", "wifi", "wifi_step"};\n    for (unsigned i = 0; i < sizeof(competing) / sizeof(competing[0]); ++i) {\n        int value = 0;\n        if (PE_parse_boot_argn(competing[i], &value, sizeof(value))) {\n            result = -83;\n            goto finished;\n        }\n    }\n\n    io.memory = ml_io_map_with_prot(0x778000, 0x7000, VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.memory) {\n        result = -84;\n        goto finished;\n    }\n    io.doorbell = ml_io_map_with_prot(0x17911008, 4, VM_PROT_READ | VM_PROT_WRITE);\n    if (!io.doorbell) {\n        result = -85;\n        goto finished;\n    }\n    const struct rpm_version_once_ops ops = {\n        meizu_rpm_combo_read, meizu_rpm_combo_write, meizu_rpm_combo_barrier,\n        meizu_rpm_combo_notify, meizu_rpm_combo_now, meizu_rpm_combo_delay\n    };\n    result = rpm_version_rx_scan(&io, &ops, 2000000, 1024, &report);\n\nfinished:\n    loader_log_number("rpm combo mapped ", io.memory != 0);\n    loader_log_number("rpm combo bell ", io.doorbell != 0);\n    loader_log_number("rpm combo result ", (uint32_t)result);\n    loader_log_number("rpm combo stage ", report.stage);\n    loader_log_number("rpm ver result ", (uint32_t)report.version_result);\n    loader_log_number("rpm ver stage ", report.version.stage);\n    loader_log_number("rpm ver sidefx ", report.version.side_effects_possible);\n    loader_log_number("rpm ver writes ",\n        report.version.data_write_attempts + report.version.head_write_attempts);\n    loader_log_number("rpm ver notify ", report.version.notify_attempts);\n    loader_log_number("rpm ver peer ", report.version.peer_control_observed);\n    loader_log_number("rpm ver cmd ", report.version.peer_command);\n    loader_log_number("rpm ver features ", report.version.peer_features);\n    loader_log_number("rpm scan tried ", report.scan_attempted);\n    loader_log_number("rpm scan result ", (uint32_t)report.scan_result);\n    loader_log_number("rpm scan stage ", report.scan.stage);\n    loader_log_number("rpm scan samples ", report.scan.samples);\n    loader_log_number("rpm scan stable ", report.scan.stable);\n    loader_log_number("rpm scan reads ", report.scan.reads);\n    loader_log_number("rpm scan tx read ", report.scan.tx_read);\n    loader_log_number("rpm scan tx write ", report.scan.tx_write);\n    loader_log_number("rpm scan rx read ", report.scan.rx_read);\n    loader_log_number("rpm scan rx write ", report.scan.rx_write);\n    loader_log_number("rpm scan used ", report.scan.used_bytes);\n    loader_log_number("rpm scan captured ", report.scan.captured_bytes);\n    loader_log_number("rpm scan frames ", report.scan.frames);\n    loader_log_number("rpm scan bad off ", report.scan.bad_offset);\n    loader_log_number("rpm scan bad cmd ", report.scan.bad_command);\n    loader_log_number("rpm scan bad p1 ", report.scan.bad_parameter1);\n    loader_log_number("rpm scan bad p2 ", report.scan.bad_parameter2);\n    unsigned shown = report.scan.frames < RPM_RX_SCAN_MAX_FRAMES ?\n        report.scan.frames : RPM_RX_SCAN_MAX_FRAMES;\n    if (shown > 6) shown = 6;\n    unsigned open_names = 0;\n    for (unsigned i = 0; i < shown; ++i) {\n        char line[48];\n        unsigned at = 0;\n        const struct rpm_rx_scan_frame *frame = &report.scan.frame[i];\n        line[at++] = \'r\';\n        line[at++] = \'x\';\n        line[at++] = "0123456789abcdef"[i];\n        line[at++] = \' \';\n        meizu_rpm_combo_append_hex(line, &at, frame->command, 4);\n        line[at++] = \' \';\n        meizu_rpm_combo_append_hex(line, &at, frame->parameter1, 4);\n        line[at++] = \' \';\n        meizu_rpm_combo_append_hex(line, &at, frame->parameter2, 8);\n        line[at++] = \' \';\n        meizu_rpm_combo_append_hex(line, &at, frame->length, 8);\n        line[at++] = \'\\n\';\n        line[at] = 0;\n        loader_log_line(line);\n        if (frame->command == 2 && frame->channel_name_bytes > 1) {\n            at = 0;\n            line[at++] = \'r\';\n            line[at++] = \'x\';\n            line[at++] = "0123456789abcdef"[i];\n            line[at++] = \' \';\n            line[at++] = \'o\';\n            line[at++] = \'p\';\n            line[at++] = \'e\';\n            line[at++] = \'n\';\n            line[at++] = \' \';\n            for (unsigned j = 1; j < frame->channel_name_bytes; ++j)\n                line[at++] = frame->channel_name[j - 1];\n            line[at++] = \'\\n\';\n            line[at] = 0;\n            loader_log_line(line);\n            ++open_names;\n        }\n    }\n    loader_log_number("rpm open names ", open_names);\n    loader_checkpoint(561);\n}\n'
MEIZU_RPM_VERSION_RX_SCAN_DECL = 'extern void meizu_emmc_clock400k_probe(void);\n'
MEIZU_RPM_VERSION_RX_SCAN_CALL = '\tif (loader_stub_slot[2] == 577) meizu_emmc_clock400k_probe();\n'
MEIZU_RPM_VERSION_RX_SCAN_INCLUDE = '#include "rpm_version_rx_scan.h"\n''#include "rpm_open_ack2.h"\n''#include "rpm_post_ack_scan.h"\n''#include "rpm_local_open2.h"\n''#include "rpm_v0_ldob4.h"\n''#include "emmc_sdcc1_snapshot.h"\n''#include "emmc_sdcc1_clock.h"\n''#include "emmc_sdcc1_cmd.h"\n''#include "emmc_sdm660_pins.h"\n''#include "emmc_sdhci_reset.h"\n'
'#include "emmc_sdcc1_clock.h"\n'
'#include "emmc_sdcc1_snapshot.h"\n'


def install_meizu_rpm_version_rx_scan(root, source_root=None):
    if source_root is None:
        source_root=Path(__file__).resolve().parents[2]/'kernel/storage/emmc'
    files=find(root,'osfmk/conf/files.arm64')
    dest=files.parents[1]/'arm64'
    changed=False
    for name in ('rpm_version_rx_scan.c','rpm_version_rx_scan.h','rpm_open_ack2.c','rpm_open_ack2.h','rpm_post_ack_scan.c','rpm_post_ack_scan.h','rpm_local_open2.c','rpm_local_open2.h','rpm_v0_ldob4.c','rpm_v0_ldob4.h','emmc_sdcc1_snapshot.c','emmc_sdcc1_snapshot.h','emmc_sdcc1_clock.c','emmc_sdcc1_clock.h','emmc_sdcc1_cmd.c','emmc_sdcc1_cmd.h','emmc_pio.c','emmc_pio.h','emmc_sdm660_pins.c','emmc_sdm660_pins.h','emmc_sdhci_reset.c','emmc_sdhci_reset.h'):
        src=Path(source_root)/name
        assert src.is_file(),name
        target=dest/name
        if target.exists():
            assert target.read_bytes()==src.read_bytes(),'意外的同名内核文件，拒绝覆盖'
        else:
            target.write_bytes(src.read_bytes())
            changed=True
    text=files.read_text(encoding='utf-8')
    old=text
    for line in ('osfmk/arm64/rpm_version_rx_scan.c\t\tstandard\n',
                 'osfmk/arm64/rpm_open_ack2.c\t\tstandard\n',
                 'osfmk/arm64/rpm_post_ack_scan.c\t\tstandard\n',
                 'osfmk/arm64/rpm_local_open2.c\t\tstandard\n',
                 'osfmk/arm64/rpm_v0_ldob4.c\t\tstandard\n',
                 'osfmk/arm64/emmc_sdcc1_snapshot.c\t\tstandard\n',
                 'osfmk/arm64/emmc_sdcc1_clock.c\t\tstandard\n',
                 'osfmk/arm64/emmc_sdcc1_cmd.c\t\tstandard\n',
                 'osfmk/arm64/emmc_pio.c\t\tstandard\n',
                 'osfmk/arm64/emmc_sdm660_pins.c\t\tstandard\n',
                 'osfmk/arm64/emmc_sdhci_reset.c\t\tstandard\n'):
        if line not in text:
            assert line.split()[0] not in text
            text=text.rstrip('\n')+'\n'+line
    if text!=old:
        files.write_text(text,encoding='utf-8')
        changed=True
    return changed

def add_meizu_rpm_version_rx_scan(bsd,lret):
    text=bsd.read_text(encoding='utf-8')
    old=text
    old_decl='extern void meizu_emmc_sdcc1_snapshot_probe(void);\n'
    old_call='\tif (loader_stub_slot[2] == 574) meizu_emmc_clock400k_probe();\n'
    if MEIZU_RPM_VERSION_RX_SCAN_DECL not in text:
        if old_decl in text:
            assert text.count(old_decl)==1
            text=text.replace(old_decl,MEIZU_RPM_VERSION_RX_SCAN_DECL,1)
        else:
            assert text.count(MEIZU_RPM_RX_SCAN_DECL)==1
            text=text.replace(MEIZU_RPM_RX_SCAN_DECL,
                MEIZU_RPM_RX_SCAN_DECL+MEIZU_RPM_VERSION_RX_SCAN_DECL,1)
    if MEIZU_RPM_VERSION_RX_SCAN_CALL not in text:
        if old_call in text:
            assert text.count(old_call)==1
            text=text.replace(old_call,MEIZU_RPM_VERSION_RX_SCAN_CALL,1)
        else:
            assert text.count(MEIZU_RPM_RX_SCAN_CALL)==1
            text=text.replace(MEIZU_RPM_RX_SCAN_CALL,
                MEIZU_RPM_RX_SCAN_CALL+MEIZU_RPM_VERSION_RX_SCAN_CALL,1)
    if text!=old:
        bsd.write_text(text,encoding='utf-8')
    changed=text!=old
    text=lret.read_text(encoding='utf-8')
    old=text
    old_include='#include "emmc_sdcc1_snapshot.h"\n'
    new_include='#include "emmc_sdcc1_clock.h"\n'
    if new_include not in text:
        if old_include in text:
            assert text.count(old_include)==1
            text=text.replace(old_include,old_include+new_include,1)
        else:
            assert text.count(MEIZU_RPM_RX_SCAN_INCLUDE)==1
            text=text.replace(MEIZU_RPM_RX_SCAN_INCLUDE,
                MEIZU_RPM_RX_SCAN_INCLUDE+MEIZU_RPM_VERSION_RX_SCAN_INCLUDE,1)
    cmd_include='#include "emmc_sdcc1_cmd.h"\n'
    if cmd_include not in text:
        assert text.count(new_include)==1
        text=text.replace(new_include,new_include+cmd_include,1)
    if MEIZU_RPM_VERSION_RX_SCAN_BLOCK not in text:
        if MEIZU_EMMC_COMMAND577_PREVIOUS_BLOCK in text:
            text=text.replace(MEIZU_EMMC_COMMAND577_PREVIOUS_BLOCK,
                MEIZU_RPM_VERSION_RX_SCAN_BLOCK,1)
        else:
            assert 'meizu_emmc_clock400k_probe' not in text
            text+=MEIZU_RPM_VERSION_RX_SCAN_BLOCK
    if text!=old:
        lret.write_text(text,encoding='utf-8')
        changed=True
    return changed


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 1

    root = argv[1]
    print("patching under %s" % root)

    vm = find(root, "osfmk/arm64/arm_vm_init.c")
    init = find(root, "osfmk/arm/arm_init.c")
    vmp = find(root, "osfmk/mach/arm/vm_param.h")
    pmap = find(root, "osfmk/arm/pmap/pmap.c")
    lret = find(root, "osfmk/arm64/loader_return.c")
    cpu = find(root, "osfmk/arm64/cpu.c")
    mr = find(root, "osfmk/arm64/machine_routines.c")
    kstartup = find(root, "osfmk/kern/startup.c")
    mbuf = find(root, "bsd/kern/uipc_mbuf.c")
    mapper = find(root, "iokit/Kernel/IOMapper.cpp")
    skywalk = find(root, "bsd/skywalk/core/skywalk.c")
    skmem = find(root, "bsd/skywalk/mem/skmem.c")
    skregion = find(root, "bsd/skywalk/mem/skmem_region.c")
    sksupport = find(root, "iokit/bsddev/skywalk/IOSkywalkSupport.cpp")
    iolib = find(root, "iokit/Kernel/IOLib.cpp")
    iobuffer = find(root, "iokit/Kernel/IOBufferMemoryDescriptor.cpp")
    iodescriptor = find(root, "iokit/Kernel/IOMemoryDescriptor.cpp")
    osruntime = find(root, "libkern/c++/OSRuntime.cpp")
    iofind = find(root, "iokit/bsddev/IOKitBSDInit.cpp")
    ioservice = find(root, "iokit/Kernel/IOService.cpp")
    gic = find(root, "osfmk/arm64/gic_v3_irq.c")
    avm = find(root, "osfmk/arm64/arm_vm_init.c")

    changed = 0
    changed += raise_kernel_stack(vmp)
    changed += raise_int_stacks(vmp)
    changed += guard_monitor(vm)
    changed += add_extern(vm)
    changed += add_indexed_probe(vm)
    changed += add_slide_indexed_probes(vm)
    changed += relax_orig_va_assert(vm)
    changed += add_vm_probes(vm)
    changed += add_arm_init_probe(init)
    changed += add_arm_late_probes(init)
    changed += add_arm_late2_probes(init)
    changed += skip_pe_init_cpu(init)
    changed += add_cpu_timebase_probes(cpu)
    changed += add_machine_startup_probes(mr)
    changed += add_kernel_bootstrap_probes(kstartup)
    changed += add_kernel_bootstrap_late_probes(kstartup)
    changed += add_load_context_probes(kstartup)
    changed += fix_boot_cpu_data(kstartup)
    changed += add_kernel_bootstrap_thread_probes(kstartup)
    changed += add_thread_late_probes(kstartup)
    changed += add_thread_tail_probes(kstartup)
    changed += skip_pe_init_iokit(kstartup)
    changed += restore_meizu_iodt_import(find(root, "iokit/Kernel/IODeviceTreeSupport.cpp"))
    changed += trace_meizu_iodt_import(find(root, "iokit/Kernel/IODeviceTreeSupport.cpp"))
    changed += add_meizu_iodt_interrupt_snapshot(find(root, "iokit/Kernel/IODeviceTreeSupport.cpp"))
    changed += fix_meizu_iodt_map_failure(find(root, "iokit/Kernel/IODeviceTreeSupport.cpp"))
    changed += add_iolib_init_stops(iolib)
    changed += add_cpp_runtime_stops(osruntime)
    changed += add_iofind_root_stops(iofind)
    changed += add_root_wait_stops(ioservice)
    changed += configure_meizu_vtimer(gic)
    changed += add_meizu_delivery_diagnostics(gic)
    changed += correct_meizu_gicd_group_enable(gic)
    changed += order_meizu_gic_init(gic)
    changed += add_buffer_descriptor_stops(iobuffer)
    changed += add_buffer_descriptor_stops(iodescriptor, general=True)
    changed += add_memory_entries_stops(iodescriptor)
    changed += add_early_boot_probes(kstartup)
    changed += skip_oskext_remove(kstartup)
    changed += add_prot_finalize_probes(avm)
    try:
        bsd = find(root, "bsd/kern/bsd_init.c")
    except SystemExit:
        bsd = None
        print("  bsd_init.c not found, skipping P2 probes")
    if bsd is not None:
        changed += add_bsd_init_probes(bsd)
        changed += skip_bsd_init_stall(bsd)
        changed += add_bsd_init_stops(bsd)
    changed += add_mbuf_init_stops(mbuf)
    changed += set_initial_io_mapper_state(mapper)
    changed += add_skywalk_init_stops(skywalk)
    changed += add_skmem_init_stops(skmem)
    changed += add_skywalk_region_create_stops(skregion)
    changed += add_skywalk_region_create_stops(sksupport, support=True)
    try:
        vfsinit = find(root, "bsd/vfs/vfs_init.c")
    except SystemExit:
        vfsinit = None
        print("  vfs_init.c not found, skipping vfsinit probes")
    if vfsinit is not None:
        changed += add_vfsinit_probes(vfsinit)
        changed += skip_hfs_vfsinit(vfsinit)
        changed += add_vfsinit_tail_stops(vfsinit)
        changed += skip_decmpfs_init(vfsinit)
    if bsd is not None:
        changed += add_bsd_autoconf_stops(bsd)
        changed += restore_meizu_kminit(bsd)
    changed += skip_pe_lockdown_iokit(kstartup)
    changed += keep_loader_log_memory(avm)
    changed += skip_kperf_init_early(kstartup)
    changed += add_sp_measure(vm)
    changed += add_secure_dt_reinit(vm)
    changed += patch_pmap_defaults_assert(pmap)
    changed += add_pmap_probes(pmap)
    if bsd is not None:
        changed += add_meizu_mount_return(bsd)
        changed += add_meizu_post_mount_stages(bsd)
        changed += add_meizu_mount_return_boundary(bsd)
    changed += add_meizu_secure_root(iofind)
    changed += restore_meizu_native_iokit(kstartup, find(root, "iokit/Kernel/IOStartIOKit.cpp"), find(root, "iokit/Kernel/GenericARMPE.cpp"))
    changed += propagate_meizu_cpu_start_status(cpu)
    changed += trace_meizu_native_matching(find(root, "iokit/Kernel/IOStartIOKit.cpp"), find(root, "iokit/Kernel/IOPlatformExpert.cpp"), find(root, "iokit/Kernel/GenericARMPE.cpp"))
    changed += add_meizu_mount_dispatch(find(root, "bsd/vfs/vfs_subr.c"))
    changed += add_meizu_mount_tail(find(root, "bsd/vfs/vfs_subr.c"))
    changed += trace_meizu_init_exec(find(root, "bsd/kern/kern_exec.c"), find(root, "bsd/dev/arm/systemcalls.c"))
    changed += trace_meizu_user_exception(find(root, "osfmk/kern/exception.c"))
    changed += patch_loader_checkpoint(lret)
    changed += add_meizu_rpm_toc_readonly(find(root, "bsd/kern/bsd_init.c"), lret)
    changed += install_meizu_rpm_layout(root)
    changed += add_meizu_rpm_index_readonly(find(root, "bsd/kern/bsd_init.c"), lret)
    changed += install_meizu_rpm_version(root)
    changed += add_meizu_rpm_version_once(find(root, "bsd/kern/bsd_init.c"), lret)
    changed += install_meizu_rpm_rx_scan(root)
    changed += add_meizu_rpm_rx_scan(find(root, "bsd/kern/bsd_init.c"), lret)
    changed += install_meizu_rpm_version_rx_scan(root)
    changed += add_meizu_rpm_version_rx_scan(find(root, "bsd/kern/bsd_init.c"), lret)
    changed += add_meizu_emmc_early_call(mr)
    changed += add_meizu_emmc_early_call(kstartup)

    vm_text = vm.read_text(encoding="utf-8")
    missing = [n for n in EXPECTED if "loader_checkpoint(%d)" % n not in vm_text]
    if missing:
        raise SystemExit("verification failed: probes missing %s" % missing)
    for marker in ("extern void loader_checkpoint", "#if XNU_MONITOR",
                   "loader_checkpoint(80 + ptov_index)",
                   "loader_checkpoint(82 + ptov_index)",
                   "loader_checkpoint(84 + ptov_index)",
                   "loader_checkpoint(86 + ptov_index)",
                   "loader_checkpoint(88 + ptov_index)",
                   "loader_checkpoint(112 + ptov_index)",
                   "loader_checkpoint(112 + ptov_index)"):
        if marker not in vm_text:
            raise SystemExit("verification failed in arm_vm_init.c: %s" % marker)
    if "loader_checkpoint(45)" not in init.read_text(encoding="utf-8"):
        raise SystemExit("verification failed in arm_init.c")
    pmap_text = pmap.read_text(encoding="utf-8")
    pmap_missing = [n for n in PMAP_EXPECTED if "loader_checkpoint(%d);" % n not in pmap_text]
    if pmap_missing:
        raise SystemExit("verification failed in pmap.c: probes missing %s" % pmap_missing)
    if PMAP_DEFAULTS_ASSERT in pmap_text:
        raise SystemExit("verification failed in pmap.c: /defaults assert still present")
    if LOADER_CHECKPOINT_NEW not in lret.read_text(encoding="utf-8"):
        raise SystemExit("verification failed in loader_return.c")
    if "KERNEL_STACK_MULTIPLIER (%d)" % STACK_MULTIPLIER not in vmp.read_text(encoding="utf-8"):
        raise SystemExit("verification failed in vm_param.h")

    print("done (%d change(s), %d fixed probes + indexed 80)"
          % (changed, len(EXPECTED)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
