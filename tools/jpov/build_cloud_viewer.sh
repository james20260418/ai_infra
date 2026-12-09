#!/usr/bin/env bash
# =============================================================================
# build_cloud_viewer.sh — 编译 jpov_cloud_viewer（云层调试查看器）
#
# 用法： ./tools/jpov/build_cloud_viewer.sh [--windows]
# 产物： output/jpov_cloud_viewer/jpov_cloud_viewer
#      加 --windows 时额外产出同名 .exe（MinGW 交叉编译，落同一目录）
#
# 交互（需 DISPLAY/WSLg）： output/jpov_cloud_viewer/jpov_cloud_viewer
# headless 拍摄：           ...jpov_cloud_viewer --capture <out.png> [--time 30]
# =============================================================================
set -euo pipefail

BUILD_WINDOWS=0
for arg in "$@"; do
    case "$arg" in
        --windows)
            BUILD_WINDOWS=1
            ;;
        -h|--help)
            echo "用法：$0 [--windows]"
            echo "  --windows  额外编译 Windows 版 .exe（MinGW 交叉编译，产物放同一目录）"
            exit 0
            ;;
        *)
            echo "未知参数：$arg（只支持 --windows / --help）" >&2
            exit 2
            ;;
    esac
done

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/../.." && pwd)"
BAZEL_BIN="$PROJECT_DIR/bazel-bin/tools/jpov"
OUTPUT_DIR="$PROJECT_DIR/output/jpov_cloud_viewer"

echo "==> 0. 输出目录"
rm -rf "$OUTPUT_DIR"
mkdir -p "$OUTPUT_DIR"

echo "==> 1. 编译 jpov_cloud_viewer"
cd "$PROJECT_DIR"
bazel build //tools/jpov:jpov_cloud_viewer
cp -v "$BAZEL_BIN/jpov_cloud_viewer" "$OUTPUT_DIR/jpov_cloud_viewer"

if [ "$BUILD_WINDOWS" -eq 1 ]; then
    echo ""
    echo "==> 1b. 编译 Windows 版 jpov_cloud_viewer.exe（MinGW 交叉编译）"
    bazel build //tools/jpov:jpov_cloud_viewer.exe --config=windows
    cp -v "$BAZEL_BIN/jpov_cloud_viewer.exe" "$OUTPUT_DIR/jpov_cloud_viewer.exe"
fi

echo "==> 2. 字体（UI 中文 + 拉丁）"
mkdir -p "$OUTPUT_DIR/fonts"
cp -v "$PROJECT_DIR/tools/jpov/fonts/DejaVuSans.ttf" "$OUTPUT_DIR/fonts/"
cp -v "$PROJECT_DIR/tools/jpov/fonts/NotoSansCJK-Regular.ttc" "$OUTPUT_DIR/fonts/"

echo ""
echo "============================================"
echo "  完成！"
echo "  交互： $OUTPUT_DIR/jpov_cloud_viewer"
echo "  拍摄： $OUTPUT_DIR/jpov_cloud_viewer --capture out.png --time 30"
echo "============================================"
