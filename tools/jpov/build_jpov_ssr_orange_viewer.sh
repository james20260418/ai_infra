#!/usr/bin/env bash
# =============================================================================
# build_jpov_ssr_orange_viewer.sh — 编译 jpov_ssr_orange_viewer（SSR 橙色像素测试工具）
#
# 用法：
#   ./tools/jpov/build_jpov_ssr_orange_viewer.sh
#
# 效果：
#   1. bazel build //tools/jpov:jpov_ssr_orange_viewer（Linux ELF）
#   2. bazel build //tools/jpov:jpov_ssr_orange_viewer.exe --config=windows（Windows PE）
#   3. 两个产物拷贝到工程 output/jpov_ssr_orange_viewer/
#
# 运行（headless；无 UI、无字体/模型资产依赖）：
#   output/jpov_ssr_orange_viewer/jpov_ssr_orange_viewer --out output/ssr_orange_suite
#   （可选）--set max_ray_pixels=90 --set resolution_scale=0.25 扫参数
# =============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/../.." && pwd)"
BAZEL_BIN="$PROJECT_DIR/bazel-bin/tools/jpov"
OUTPUT_DIR="$PROJECT_DIR/output/jpov_ssr_orange_viewer"

echo "==> 0. 确保输出目录存在"
rm -rf "$OUTPUT_DIR"
mkdir -p "$OUTPUT_DIR"

echo ""
echo "==> 1. 编译 Linux 版 jpov_ssr_orange_viewer"
cd "$PROJECT_DIR"
bazel build //tools/jpov:jpov_ssr_orange_viewer 2>&1
echo ""
echo "OK: Linux 编译完成"

echo ""
echo "==> 1b. 编译 Windows 版 jpov_ssr_orange_viewer.exe（MinGW 交叉编译）"
bazel build //tools/jpov:jpov_ssr_orange_viewer.exe --config=windows 2>&1
echo ""
echo "OK: Windows 编译完成"

echo ""
echo "==> 2. 拷贝产物到 output/jpov_ssr_orange_viewer/"
cp -v "$BAZEL_BIN/jpov_ssr_orange_viewer"     "$OUTPUT_DIR/jpov_ssr_orange_viewer"
cp -v "$BAZEL_BIN/jpov_ssr_orange_viewer.exe" "$OUTPUT_DIR/jpov_ssr_orange_viewer.exe"
ls -lh "$OUTPUT_DIR/"

echo ""
echo "==> 3. 拷贝 SSR Mirror demo 视角用例所需资产到 output/jpov_ssr_orange_viewer/assets/"
mkdir -p "$OUTPUT_DIR/assets"
cp -v "$PROJECT_DIR/tools/jpov/assets/models/characters/mixamo_male.glb" \
      "$OUTPUT_DIR/assets/mixamo_male.glb"
cp -v "$PROJECT_DIR/tools/jpov/legacy/vegetation/samples/willow_small_tex.glb" \
      "$OUTPUT_DIR/assets/willow_small.glb"
ls -lh "$OUTPUT_DIR/assets/"

echo ""
echo "============================================"
echo "  编译完成！"
echo "============================================"
echo ""
echo "📂 产物位置："
echo "   $OUTPUT_DIR/jpov_ssr_orange_viewer       (Linux ELF)"
echo "   $OUTPUT_DIR/jpov_ssr_orange_viewer.exe   (Windows PE)"
echo ""
echo "🧪 用法："
echo "   $OUTPUT_DIR/jpov_ssr_orange_viewer --out <out_dir>"
echo "   $OUTPUT_DIR/jpov_ssr_orange_viewer --out <out_dir> --set key=value"
