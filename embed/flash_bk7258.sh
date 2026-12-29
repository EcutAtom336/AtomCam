#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PORT="${PORT:-}"
BUILD="$SCRIPT_DIR/build/bk7258/embed"
if [[ -z ${IMAGE:-} ]]; then
    IMAGE="$BUILD/package/all-app.bin"
    # Use the named copy only if it belongs to this exact SDK build.
    header="$BUILD/bk7258_ap/armino/ap/atomcam_build_id.h"
    if [[ -r $header ]]; then
        id=$(awk -F'"' '/^#define ATOMCAM_BUILD_ID / {print $2}' "$header")
        named="$BUILD/package/all-app_${id}.bin"
        if [[ -f $named ]] && cmp -s -- "$IMAGE" "$named"; then IMAGE=$named; fi
    fi
fi
BK_LOADER="${BK_LOADER:-$SCRIPT_DIR/.venv/bin/bk_loader}"
DRY_RUN=0

usage() {
    cat <<'EOF'
用法：flash_bk7258.sh [--port PATH] [--image PATH] [--loader PATH] [--dry-run]

也可通过 PORT、IMAGE、BK_LOADER 环境变量指定参数。默认 loader 为 embed/.venv/bin/bk_loader。
必须通过 --port 或 PORT 指定串口，--port 优先。用 ls -l /dev/serial/by-id/ 确认目标 WCH-Link UART。
默认将当前构建的完整镜像写入 Flash 0x0；--dry-run 仅预览，不烧录。
EOF
}

while (($#)); do
    case "$1" in
        --port)   (($# >= 2)) || { usage >&2; exit 2; }; PORT="$2"; shift 2 ;;
        --image)  (($# >= 2)) || { usage >&2; exit 2; }; IMAGE="$2"; shift 2 ;;
        --loader) (($# >= 2)) || { usage >&2; exit 2; }; BK_LOADER="$2"; shift 2 ;;
        --dry-run) DRY_RUN=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) printf '未知参数：%s\n' "$1" >&2; usage >&2; exit 2 ;;
    esac
done

if [[ -z "$PORT" || "$PORT" == -* ]]; then
    printf '请用 ls -l /dev/serial/by-id/ 确认目标 WCH-Link UART，再通过 --port PATH 或 PORT 指定串口。\n' >&2
    exit 2
fi
if [[ ! -e "$PORT" ]]; then
    printf '串口不存在：%s\n检查 WCH-Link 连接，或用 --port 指定正确的 by-id/tty 设备。\n' "$PORT" >&2
    exit 1
fi
if [[ ! -r "$IMAGE" || ! -f "$IMAGE" ]]; then
    printf '固件镜像不可读：%s\n先按 embed/README.md 完成构建。\n' "$IMAGE" >&2
    exit 1
fi
if [[ ! -x "$BK_LOADER" ]]; then
    printf 'bk_loader 不存在或不可执行：%s\n可用 --loader 指定，安装步骤见 embed/README.md。\n' "$BK_LOADER" >&2
    exit 1
fi

printf '烧录目标串口：%s -> %s\n' "$PORT" "$(readlink -f -- "$PORT" 2>/dev/null || printf '%s' "$PORT")"
printf '镜像：%s\n' "$IMAGE"
sha256sum -- "$IMAGE"
printf '\n即将通过 UART 写入 Flash 0x0。工具仅擦写镜像覆盖范围；不会整片擦除，不会写 OTP/eFuse。\n'

args=(download -p "$PORT" -b 500000 --reset_type 0 --link_type 0 \
      -g 100 --retrycnt 1 -r -i "$IMAGE" -s 0x0)
if ((DRY_RUN)); then
    printf 'dry-run：'
    printf '%q ' "$BK_LOADER" "${args[@]}"
    printf '\n'
    exit 0
fi

"$BK_LOADER" "${args[@]}"
