#!/usr/bin/env bash
# Adapted from bk_idk/tools/env_tools/setup/armino_env_setup.sh (release/v2.0.1).
# Installs Python packages and the BK7258 toolchain locally, not into system Python.
set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
VENV_DIR="$SCRIPT_DIR/.venv"
TOOLS_DIR="$SCRIPT_DIR/.tools"
TOOLCHAIN_NAME=gcc-arm-none-eabi-10.3-2021.10
TOOLCHAIN_DIR="$TOOLS_DIR/$TOOLCHAIN_NAME"
TOOLCHAIN_URL='https://developer.arm.com/-/media/Files/downloads/gnu-rm/10.3-2021.10/gcc-arm-none-eabi-10.3-2021.10-x86_64-linux.tar.bz2'
TOOLCHAIN_SHA256=97dbb4f019ad1650b732faffcc881689cedc14e2b7ee863d390e0a41ef16c9a3
CONFIG_FILE="$SCRIPT_DIR/config/common/config"
INSTALL_SYSTEM=0

usage() {
    printf '%s\n' \
        '用法: ./armino_env_setup_venv.sh [--install-system] [--help]' \
        '默认不需要 sudo，要求系统已安装构建工具和 python3-venv。' \
        '--install-system: 使用 sudo apt 安装基础软件（仅 Ubuntu）。'
}

for arg in "$@"; do
    case "$arg" in
        --install-system) INSTALL_SYSTEM=1 ;;
        -h|--help) usage; exit 0 ;;
        *) usage >&2; exit 2 ;;
    esac
done

if [[ ${EUID} -eq 0 ]]; then
    echo '请不要用 sudo 运行脚本；需要安装系统依赖时使用 --install-system。' >&2
    exit 1
fi
if [[ $(uname -m) != x86_64 ]]; then
    echo 'SDK 提供的工具链是 x86_64 Linux 版本，当前架构不支持此脚本。' >&2
    exit 1
fi
if [[ $INSTALL_SYSTEM -eq 1 ]]; then
    # The original SDK setup uses apt; keep the system-wide step explicit.
    if [[ ! -r /etc/os-release ]] || ! grep -qx 'ID=ubuntu' /etc/os-release; then
        echo '--install-system 目前仅支持 Ubuntu，请手动安装系统依赖。' >&2
        exit 1
    fi
    sudo apt update
    sudo apt install -y make wget git cmake python3 python3-venv python3-pip ninja-build doxygen bzip2
fi

for cmd in python3 make wget git cmake tar bzip2; do
    if ! command -v "$cmd" >/dev/null 2>&1; then
        echo "缺少 $cmd；请安装系统依赖或使用 --install-system。" >&2
        exit 1
    fi
done

if ! python3 -m venv "$VENV_DIR"; then
    echo '创建虚拟环境失败；请确认已安装与 python3 匹配的 python3-venv。' >&2
    exit 1
fi
# Same Python packages as the SDK installer, isolated inside the venv.
"$VENV_DIR/bin/python" -m pip install \
    'setuptools<81' pycryptodome click future click_option_group 'cryptography>=40' jinja2 PyYAML cbor2 intelhex \
    Sphinx sphinx-rtd-theme breathe blockdiag sphinxcontrib-blockdiag \
    sphinxcontrib-seqdiag sphinxcontrib-actdiag sphinxcontrib-nwdiag Pillow

mkdir -p "$TOOLS_DIR"
if [[ ! -x "$TOOLCHAIN_DIR/bin/arm-none-eabi-gcc" ]]; then
    archive=$(mktemp "${TMPDIR:-/tmp}/armino-toolchain.XXXXXXXX.tar.bz2")
    trap 'rm -f "$archive"' EXIT
    echo '从 Arm 下载 SDK 指定的 GCC 10.3 工具链并校验 SHA-256。'
    wget -O "$archive" "$TOOLCHAIN_URL"
    echo "$TOOLCHAIN_SHA256  $archive" | sha256sum -c -
    tar -xjf "$archive" -C "$TOOLS_DIR"
    [[ -x "$TOOLCHAIN_DIR/bin/arm-none-eabi-gcc" ]] || { echo '工具链解压后未找到编译器。' >&2; exit 1; }
    rm -f "$archive"
    trap - EXIT
fi
"$TOOLCHAIN_DIR/bin/arm-none-eabi-gcc" --version | head -n 1

# Project defaults are read after SoC defaults for all three cores.
mkdir -p "$(dirname "$CONFIG_FILE")"
if [[ ! -e "$CONFIG_FILE" ]]; then
    printf 'CONFIG_TOOLCHAIN_PATH="%s/bin"\n' "$TOOLCHAIN_DIR" > "$CONFIG_FILE"
    echo "已创建本机工具链配置：$CONFIG_FILE"
else
    echo "未覆盖已有配置：$CONFIG_FILE"
    echo "请检查其中的 CONFIG_TOOLCHAIN_PATH 指向 $TOOLCHAIN_DIR/bin。"
fi

printf '\n%s\n' '安装完成。每次编译前执行：' \
    "  source \"$VENV_DIR/bin/activate\"" \
    "  make -C \"$SCRIPT_DIR\" bk7258" \
    '首次构建仍需验证 SDK 与当前系统/Python 版本是否兼容。'
