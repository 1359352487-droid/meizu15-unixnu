"""核对577引脚、HC_MODE、SDHCI复位、CMD1与UEFI输出边界。"""

from pathlib import Path
import importlib.util
import json
import os
import subprocess
import tempfile
import sys


root = Path(__file__).resolve().parent
project = root.parents[1]
guard = project / "scripts/ci/apply_nonapple_guards.py"
if not guard.exists():
    guard = root / "apply_nonapple_guards.py"
spec = importlib.util.spec_from_file_location("emmc_command577_patch", guard)
patch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(patch)
fixture = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "fixture"
loader = patch.find(fixture, "osfmk/arm64/loader_return.c").read_text(
    encoding="utf-8"
)
bsd = patch.find(fixture, "bsd/kern/bsd_init.c").read_text(encoding="utf-8")
files = patch.find(fixture, "osfmk/conf/files.arm64").read_text(
    encoding="utf-8"
)
assert loader.count(patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK) == 1
assert "meizu_emmc_clock400k_probe" in loader
assert '#include "emmc_sdcc1_clock.h"\n' in loader
assert '#include "emmc_sdcc1_cmd.h"\n' in loader
assert "emmc_sdcc1_clock_400k(" in loader
assert "emmc_sdcc1_cmd0_cmd1(" in loader
assert "loader_checkpoint(577)" in loader
assert "emmc_sdcc1_snapshot(" not in patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
assert "ml_io_map_with_prot(0xc0c4000" in patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
assert "0x16004" not in patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
assert "0x16008" not in patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
assert "clock apps writes" in patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
assert "sd cmd0 status" in patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
assert "sd cmd1 status" in patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
assert "sd cmd1 first arg" in patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
assert "sd cmd1 first ocr" in patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
assert "sd cmd1 final arg" in patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
assert "sd vendor before" in patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
assert "sd vendor after" in patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
assert "pin result" in patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
assert "core after" in patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
assert "reset result" in patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
assert "ml_io_map_with_prot(0x3900000, 0xa00000" in (
    patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
)
assert "pin_host.context = &memory" in patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
command_source = patch.find(
    fixture, "osfmk/arm64/emmc_sdcc1_cmd.c"
).read_text(encoding="utf-8")
assert "0x40ff8000" in command_source
assert "CORE_CLK_PWRSAVE" in command_source
assert "POWERSAVE_PULSE_US" in command_source
assert "INITIAL_CLOCK_DELAY_US" in command_source
assert "OCR_HOST_ARGUMENT" in command_source
assert "OCR_SECTOR_MODE" not in command_source
assert "emmc_sdm660_sdcc1_pins_apply(" in (
    patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
)
assert "emmc_sdhci_reset_lines(" in patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK
assert bsd.count(patch.MEIZU_RPM_VERSION_RX_SCAN_DECL) == 1
assert bsd.count(patch.MEIZU_RPM_VERSION_RX_SCAN_CALL) == 1
assert files.count("osfmk/arm64/emmc_sdcc1_clock.c\t\tstandard\n") == 1
assert files.count("osfmk/arm64/emmc_sdcc1_cmd.c\t\tstandard\n") == 1

compiler = json.loads(os.environ.get("MEIZU_DIAGNOSTIC_COMPILER", '["cc"]'))
flags = [
    "-std=c11", "-Wall", "-Wextra", "-Werror", "-g",
    "-fsanitize=address,undefined",
]
installed = patch.find(fixture, "osfmk/arm64/emmc_sdcc1_clock.c").parent
module_tests = (
    ("test_emmc_sdcc1_clock.c", "emmc_sdcc1_clock.c"),
    ("test_emmc_sdcc1_cmd.c", "emmc_sdcc1_cmd.c"),
)
with tempfile.TemporaryDirectory(prefix="emmc-command577-") as folder:
    folder = Path(folder)
    for test_name, module_name in module_tests:
        test_path = next(
            path
            for path in (
                project / "tests/emmc" / test_name,
                root / "repo/tests/emmc" / test_name,
            )
            if path.exists()
        )
        executable = folder / test_name
        subprocess.run(
            compiler + flags
            + [
                "-I" + str(installed),
                str(test_path),
                str(installed / module_name),
                "-o",
                str(executable),
            ],
            check=True,
            timeout=120,
        )
        subprocess.run([str(executable)], check=True, timeout=20)

    extended_tests = (
        ("test_emmc_pins.c", ("emmc_sdm660_pins.c",)),
        ("test_emmc_reset.c", ("emmc_sdhci_reset.c", "emmc_pio.c")),
    )
    for test_name, module_names in extended_tests:
        test_path = next(
            path
            for path in (
                project / "tests/emmc" / test_name,
                root / "repo/tests/emmc" / test_name,
            )
            if path.exists()
        )
        executable = folder / test_name
        subprocess.run(
            compiler + flags
            + [
                "-I" + str(installed),
                str(test_path),
                *[str(installed / name) for name in module_names],
                "-o",
                str(executable),
            ],
            check=True,
            timeout=120,
        )
        subprocess.run([str(executable)], check=True, timeout=20)

    viewport_source = root / "pair577/test_user_log_start.c"
    if viewport_source.exists():
        viewport = folder / "viewport"
        subprocess.run(
            compiler + flags + [str(viewport_source), "-o", str(viewport)],
            check=True,
            timeout=120,
        )
        subprocess.run([str(viewport)], check=True, timeout=20)

print("PASS 577入口：SDCC1引脚、HC_MODE、命令线复位、CMD1与零SDHCI电源时钟写入。")
