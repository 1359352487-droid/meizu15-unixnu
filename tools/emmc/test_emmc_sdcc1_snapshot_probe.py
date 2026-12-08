"""核对567模块、UEFI尾窗和真实入口接线；ARM64入口由成品仿真继续核验。"""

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
spec = importlib.util.spec_from_file_location("sdcc1_snapshot_patch", guard)
patch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(patch)
fixture = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "fixture"
loader_path = patch.find(fixture, "osfmk/arm64/loader_return.c")
bsd_path = patch.find(fixture, "bsd/kern/bsd_init.c")
files_path = patch.find(fixture, "osfmk/conf/files.arm64")
installed = patch.find(fixture, "osfmk/arm64/emmc_sdcc1_snapshot.c").parent
loader = loader_path.read_text(encoding="utf-8")
bsd = bsd_path.read_text(encoding="utf-8")
assert loader.count(patch.MEIZU_RPM_VERSION_RX_SCAN_BLOCK) == 1
assert '#include "emmc_sdcc1_snapshot.h"\n' in loader
assert "0x100000, 0x18000" in loader
assert "0xc0c4000, 0x1000" in loader
assert "emmc_sdcc1_snapshot(" in loader
assert "loader_checkpoint(567)" in loader
assert bsd.count(patch.MEIZU_RPM_VERSION_RX_SCAN_DECL) == 1
assert bsd.count(patch.MEIZU_RPM_VERSION_RX_SCAN_CALL) == 1
files = files_path.read_text(encoding="utf-8")
assert files.count("osfmk/arm64/emmc_sdcc1_snapshot.c\t\tstandard\n") == 1

compiler = json.loads(os.environ.get("MEIZU_DIAGNOSTIC_COMPILER", '["cc"]'))
flags = [
    "-std=c11", "-Wall", "-Wextra", "-Werror", "-g",
    "-fsanitize=address,undefined",
]
with tempfile.TemporaryDirectory(prefix="emmc-sdcc1-567-") as folder:
    folder = Path(folder)
    executable = folder / ("module.exe" if os.name == "nt" else "module")
    candidates = (
        project / "tests/emmc/test_emmc_sdcc1_snapshot.c",
        root / "repo/tests/emmc/test_emmc_sdcc1_snapshot.c",
    )
    test_source = next(path for path in candidates if path.exists())
    subprocess.run(
        compiler + flags
        + [
            "-I" + str(installed),
            str(test_source),
            str(installed / "emmc_sdcc1_snapshot.c"),
            "-o",
            str(executable),
        ],
        check=True,
        timeout=120,
    )
    subprocess.run([str(executable)], check=True, timeout=20)

    viewport_source = root / "pair567/test_user_log_start.c"
    if viewport_source.exists():
        viewport = folder / ("viewport.exe" if os.name == "nt" else "viewport")
        subprocess.run(
            compiler + flags + [str(viewport_source), "-o", str(viewport)],
            check=True,
            timeout=120,
        )
        subprocess.run([str(viewport)], check=True, timeout=20)

print("PASS 567入口：AHB门控、两轮SDHCI快照和UEFI输出边界已通过，无卡命令。")
