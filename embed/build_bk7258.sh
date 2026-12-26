#!/usr/bin/env bash
# Build both cores and publish versioned UART and OTA images. Never flashes hardware.
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"

if (($#)); then
    echo "用法：$0  （可用 SDK_DIR 和 COMPILER_TOOLCHAIN_PATH 覆盖默认路径）" >&2
    [[ $# == 1 && ( $1 == -h || $1 == --help ) ]] && exit 0
    exit 2
fi

toolchain=${COMPILER_TOOLCHAIN_PATH:-"$PWD/.tools/gcc-arm-none-eabi-10.3-2021.10/bin"}
if [[ ! -x .venv/bin/python3 || ! -x "$toolchain/arm-none-eabi-gcc" ]]; then
    echo '未找到虚拟环境或 ARM 工具链，请先运行 embed/armino_env_setup_venv.sh。' >&2
    exit 1
fi
export PATH="$PWD/.venv/bin:$toolchain:$PATH"
mkdir -p build

# On the local CMake 4 SDK the linker prints these reports instead of saving
# app_memory.txt. Capture each complete table before the SDK packages the images.
make bk7258 COMPILER_TOOLCHAIN_PATH="$toolchain" 2>&1 | tee build/bk7258.log | python3 -u -c '
from pathlib import Path
import sys

report = []
for line in sys.stdin:
    sys.stdout.write(line)
    if line.startswith("Memory region"):
        report = [line]
    elif report and line.rstrip().endswith("%"):
        report.append(line)
        ap = any(row.lstrip().startswith("SPINLOCK:") for row in report)
        if line.lstrip().startswith("PSRAM_SECTION:" if ap else "PSRAM_HEAP:"):
            core = "bk7258_ap" if ap else "bk7258"
            dest = Path("build/bk7258/embed") / core / "app_memory.txt"
            dest.write_text("".join(report))
            report = []
    else:
        report = []
'
