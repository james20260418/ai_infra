#!/usr/bin/env bash
# =============================================================================
# build_setup_jpov.sh — 构建 setup_jpov.exe（一键把 JPOV 身份装进本机信任库）
#
# 身份是构建输入参数：--identity <identities.json 里的名字>，
# 默认取仓库内 tools/jpov/signing/default_identity（目前为 jpov）。
#   ./tools/jpov/signing/build_setup_jpov.sh --identity jpov
#
# 流程：把该身份的 DER 证书嵌入 setup_jpov.c（xxd -i 生成头文件）→ MinGW
# 交叉编译 → 用该身份签名 → 产物落 output/jpov_setup/setup_jpov.exe。
# 只支持 kind=local_cert 的身份；公共 CA（windows_store）身份本来就被
# Windows 信任，不需要 setup exe。
# =============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
JPOV_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
PROJECT_DIR="$(cd "$JPOV_DIR/../.." && pwd)"
OUTPUT_DIR="$PROJECT_DIR/output/jpov_setup"
IDENTITY="$(tr -d '[:space:]' < "$SCRIPT_DIR/default_identity")"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --identity) IDENTITY="$2"; shift 2 ;;
        -h|--help) sed -n '2,16p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "未知参数: $1" >&2; exit 2 ;;
    esac
done

CERT_REL=$(python3 - "$SCRIPT_DIR/identities.json" "$IDENTITY" <<'PY'
import json
import sys

entry = json.load(open(sys.argv[1], encoding="utf-8")).get(sys.argv[2])
if entry is None:
    sys.exit(f"未知身份: {sys.argv[2]}")
if entry.get("kind") != "local_cert":
    sys.exit("setup exe 只能为 local_cert 身份构建（公共 CA 身份无需本机安装信任）")
print(entry["cert_der"])
PY
) || exit 1
CERT_DER="$SCRIPT_DIR/$CERT_REL"
if [[ ! -f "$CERT_DER" ]]; then
    echo "错误: 找不到证书文件 $CERT_DER" >&2
    exit 1
fi

TOOL_PREFIX="${MINGW_PREFIX:-x86_64-w64-mingw32-}"
if ! command -v "${TOOL_PREFIX}gcc" >/dev/null 2>&1; then
    echo "错误: 找不到 ${TOOL_PREFIX}gcc（MinGW 交叉编译器）" >&2
    exit 1
fi

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT
xxd -i -n kSetupCert "$CERT_DER" > "$TMP_DIR/setup_cert.h"

mkdir -p "$OUTPUT_DIR"
echo "==> 编译 setup_jpov.exe（身份: $IDENTITY）"
"${TOOL_PREFIX}gcc" -Os -s -mwindows -static -Wall -Wextra \
    -o "$OUTPUT_DIR/setup_jpov.exe" "$SCRIPT_DIR/setup_jpov.c" -I"$TMP_DIR" \
    -lcrypt32 -ladvapi32 -luser32 -lshell32

echo "==> 签名 setup_jpov.exe"
"$SCRIPT_DIR/sign_jpov.py" --identity "$IDENTITY" "$OUTPUT_DIR/setup_jpov.exe"

echo ""
echo "产物: $OUTPUT_DIR/setup_jpov.exe"
echo "用法: 拷到 Windows，双击运行（首次 UAC 显示未知发布者属正常），之后本机即信任该身份的 exe。"
