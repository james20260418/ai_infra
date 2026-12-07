#!/usr/bin/env bash
# =============================================================================
# build_and_run.sh — JPOV 静态集成验收（不使用 Bazel）
#
# 用发布包（dist）里的公共头 + libjpov.a 编译一个简版天光查看器：
#   1. Linux:   g++ 编出 ELF →（可选）xvfb-run 跑一帧截图并校验 PNG
#   2. Windows: x86_64-w64-mingw32-g++ 交叉编出 .exe（静态，无 .dll 依赖）
#
# 用法：
#   tools/jpov/test/jpov_integration_test/build_and_run.sh
#   ... --platform linux|windows|all       （默认 all）
#   ... --dist <某平台 dist 目录>          （默认自动找最新导出包）
#   ... --run                              （Linux 跑截图；默认只编）
#   ... --keep                             （保留中间目录）
#
# 退出码：任一步失败 ≠ 0。
# =============================================================================

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
JPOV_DIR="$(cd "$HERE/../.." && pwd)"
REPO_DIR="$(cd "$JPOV_DIR/../.." && pwd)"

PLATFORM="all"
DIST_DIR=""
DO_RUN=0
OUT_DIR="$REPO_DIR/output/jpov_integration_test"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --platform) PLATFORM="$2"; shift 2 ;;
        --dist) DIST_DIR="$2"; shift 2 ;;
        --out-dir) OUT_DIR="$2"; shift 2 ;;
        --run) DO_RUN=1; shift ;;
        -h|--help) sed -n '2,25p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "未知参数: $1" >&2; exit 2 ;;
    esac
done

if [[ -n "$DIST_DIR" && "$DIST_DIR" != /* ]]; then
    DIST_DIR="$(cd "$DIST_DIR" && pwd)" || { echo "dist 目录不存在: $DIST_DIR" >&2; exit 2; }
fi
OUT_DIR="$(mkdir -p "$OUT_DIR" && cd "$OUT_DIR" && pwd)"

log()  { printf '\n==> %s\n' "$*"; }
fail() { printf '错误: %s\n' "$*" >&2; exit 1; }

find_dist() {
    local platform="$1"
    if [[ -n "$DIST_DIR" ]]; then
        if [[ "$PLATFORM" == "all" ]]; then
            fail "--dist 只对应一个平台目录；跨平台请分开跑，或去掉 --dist 用自动查找"
        fi
        echo "$DIST_DIR"
        return
    fi
    local candidate
    candidate="$(ls -dt "$REPO_DIR"/output/jpov_dist/jpov-*-"$platform"-* 2>/dev/null \
        | grep -v '\.tar\.gz$\|\.zip$' | sed -n '1p' || true)"
    [[ -n "$candidate" ]] || fail "找不到 $platform dist 包；先跑 tools/jpov/package/export_dist.sh"
    echo "$candidate"
}

copy_runtime_assets() {
    local out="$1"
    mkdir -p "$out/fonts"
    cp -f "$JPOV_DIR/fonts/DejaVuSans.ttf" "$out/fonts/" 2>/dev/null || true
    cp -f "$JPOV_DIR/fonts/NotoSansCJK-Regular.ttc" "$out/fonts/" 2>/dev/null || true
}

verify_png() {
    python3 - "$1" <<'PY'
import struct, sys
path = sys.argv[1]
data = open(path, 'rb').read()
if data[:8] != b'\x89PNG\r\n\x1a\n':
    raise SystemExit(f'不是 PNG: {path}')
w, h = struct.unpack('>II', data[16:24])
if w <= 0 or h <= 0:
    raise SystemExit(f'PNG 尺寸非法: {w}x{h}')
if len(data) < 5000:
    raise SystemExit(f'PNG 太小（可疑空白）: {len(data)} bytes')
print(f'PNG OK: {path} ({w}x{h}, {len(data)} bytes)')
PY
}

build_linux() {
    local dist out
    dist="$(find_dist linux)"
    [[ -f "$dist/lib/libjpov.a" ]] || fail "dist 缺少 lib/libjpov.a: $dist"
    out="$OUT_DIR/linux"
    mkdir -p "$out"
    log "Linux: 纯 g++ 编译（dist=$dist）"
    g++ -std=c++20 -O2 -Wall -Wextra \
        -I"$dist/include" \
        "$HERE/minimal_skylight_viewer.cc" \
        -L"$dist/lib" -ljpov \
        -lGL -lX11 -lXrandr -lXinerama -lXcursor -lXi -lXrender -ldl -lpthread -lm \
        -o "$out/minimal_skylight_viewer"
    # 静态集成：运行时不依赖 libjpov.so
    if ldd "$out/minimal_skylight_viewer" | grep -q 'libjpov'; then
        fail "产物仍依赖 libjpov.so，静态集成失败"
    fi
    copy_runtime_assets "$out"
    ls -lh "$out/minimal_skylight_viewer"

    if [[ "$DO_RUN" == 1 ]]; then
        log "Linux: 跑一帧截图"
        if ! command -v xvfb-run >/dev/null; then
            fail "需要 xvfb-run（apt install xvfb）"
        fi
        xvfb-run -a -s "-screen 0 1280x720x24" \
            "$out/minimal_skylight_viewer" --capture "$out/capture.png"
        verify_png "$out/capture.png"
    fi
}

build_windows() {
    local dist out
    dist="$(find_dist windows)"
    [[ -f "$dist/lib/libjpov.a" ]] || fail "dist 缺少 lib/libjpov.a: $dist"
    out="$OUT_DIR/windows"
    mkdir -p "$out"
    command -v x86_64-w64-mingw32-g++ >/dev/null || \
        fail "找不到 x86_64-w64-mingw32-g++（apt install g++-mingw-w64-x86-64）"
    log "Windows: MinGW 交叉编译（dist=$dist）"
    # MinGW + -std=c++20 打开 __STRICT_ANSI__：M_PI 只有在 <cmath> 之前定义
    # _USE_MATH_DEFINES 才可见（与 .bazelrc 的 build:windows 同一约定）。
    x86_64-w64-mingw32-g++ -std=c++20 -O2 -Wall -Wextra -D_USE_MATH_DEFINES= \
        -mwindows \
        -I"$dist/include" \
        "$HERE/minimal_skylight_viewer.cc" \
        -L"$dist/lib" -ljpov \
        -static -lopengl32 -lwinmm -lgdi32 -luser32 -lkernel32 -lws2_32 -lpthread -lm \
        -o "$out/minimal_skylight_viewer.exe"
    # 可选本地签名：Windows 对「未签名 + 有网络来源标记」的 exe 会先 SmartScreen
    # 扫描/拦截，表现成双击没反应或闪退，而且不会留下任何应用日志。
    if [[ -x "$JPOV_DIR/sign_windows_exe.sh" ]]; then
        "$JPOV_DIR/sign_windows_exe.sh" "$out/minimal_skylight_viewer.exe" || true
    fi
    copy_runtime_assets "$out"
    file "$out/minimal_skylight_viewer.exe"
    # 确认没有动态依赖（-static + 静态库）
    if x86_64-w64-mingw32-objdump -p "$out/minimal_skylight_viewer.exe" 2>/dev/null \
        | grep -q 'DLL Name: libjpov'; then
        fail "Windows 产物仍依赖 libjpov.dll"
    fi
    ls -lh "$out/minimal_skylight_viewer.exe"
}

case "$PLATFORM" in
    linux) build_linux ;;
    windows) build_windows ;;
    all) build_linux; build_windows ;;
    *) fail "未知平台: $PLATFORM" ;;
esac

log "完成。产物在 $OUT_DIR/"
