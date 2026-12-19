#!/usr/bin/env bash
# =============================================================================
# build_jpov_dark_side_viewer.sh — 编译 jpov_dark_side_viewer（dark_side viewer）
#
# 用法：
#   ./tools/jpov/build_jpov_dark_side_viewer.sh
#
# 效果：
#   1. bazel build //tools/jpov:jpov_dark_side_viewer（Linux ELF）
#   2. bazel build //tools/jpov:jpov_dark_side_viewer.exe --config=windows（Windows PE）
#   3. 两个产物 + 字体 / 模型拷贝到工程 output/jpov_dark_side_viewer/
#
# 运行（交互窗口，需 DISPLAY/WSLg）：
#   output/jpov_dark_side_viewer/jpov_dark_side_viewer
# Windows（真卡）：把整个 output/jpov_dark_side_viewer/ 目录拷过去，双击 exe。
#
# headless 拍摄（AO 三档对照）：
#   output/jpov_dark_side_viewer/jpov_dark_side_viewer --capture-ao <out_dir>
#   → ao_off.png / ao_gtao_halfres.png / ao_gtao_halfres_noblur.png /
#     ao_gtao_fullres.png
# =============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/../.." && pwd)"
BAZEL_BIN="$PROJECT_DIR/bazel-bin/tools/jpov"
OUTPUT_DIR="$PROJECT_DIR/output/jpov_dark_side_viewer"

echo "==> 0. 确保输出目录存在"
rm -rf "$OUTPUT_DIR"
mkdir -p "$OUTPUT_DIR"

echo ""
echo "==> 1. 编译 Linux 版 jpov_dark_side_viewer"
cd "$PROJECT_DIR"
bazel build //tools/jpov:jpov_dark_side_viewer 2>&1
echo ""
echo "OK: Linux 编译完成"

echo ""
echo "==> 1b. 编译 Windows 版 jpov_dark_side_viewer.exe（MinGW 交叉编译）"
bazel build //tools/jpov:jpov_dark_side_viewer.exe --config=windows 2>&1
echo ""
echo "OK: Windows 编译完成"

echo ""
echo "==> 2. 拷贝产物到 output/jpov_dark_side_viewer/"
cp -v "$BAZEL_BIN/jpov_dark_side_viewer"     "$OUTPUT_DIR/jpov_dark_side_viewer"
cp -v "$BAZEL_BIN/jpov_dark_side_viewer.exe" "$OUTPUT_DIR/jpov_dark_side_viewer.exe"
ls -lh "$OUTPUT_DIR/"

echo ""
echo "==> 3. 拷贝字体资源到 output/jpov_dark_side_viewer/fonts/"
mkdir -p "$OUTPUT_DIR/fonts"
cp -v "$PROJECT_DIR/tools/jpov/fonts/DejaVuSans.ttf"          "$OUTPUT_DIR/fonts/"
cp -v "$PROJECT_DIR/tools/jpov/fonts/NotoSansCJK-Regular.ttc" "$OUTPUT_DIR/fonts/"

echo ""
echo "==> 4. 拷贝模型资源到 output/jpov_dark_side_viewer/models/"
mkdir -p "$OUTPUT_DIR/models"
cp -v "$PROJECT_DIR/tools/jpov/assets/models/scene/scene_assets/table.glb" \
      "$OUTPUT_DIR/models/"
cp -v "$PROJECT_DIR/tools/jpov/assets/models/samples/oak_negative/tripo_oak_4k.glb" \
      "$OUTPUT_DIR/models/"
cp -v "$PROJECT_DIR/tools/jpov/assets/models/characters/mixamo_male.glb" \
      "$OUTPUT_DIR/models/"
ls -lh "$OUTPUT_DIR/" "$OUTPUT_DIR/fonts/" "$OUTPUT_DIR/models/"

echo ""
echo "============================================"
echo "  编译完成！"
echo "============================================"
echo ""
echo "📂 产物位置："
echo "   $OUTPUT_DIR/jpov_dark_side_viewer       (Linux ELF)"
echo "   $OUTPUT_DIR/jpov_dark_side_viewer.exe   (Windows PE，静态链接，无 .dll 依赖)"
echo ""
echo "🧪 用法："
echo "   交互窗口（需 DISPLAY/WSLg）："
echo "       $OUTPUT_DIR/jpov_dark_side_viewer"
echo "   headless 拍摄（AO 对照 / 成本对标）："
echo "       $OUTPUT_DIR/jpov_dark_side_viewer --capture-ao <out_dir>"
echo "       $OUTPUT_DIR/jpov_dark_side_viewer --bench-ao <out_dir>"
echo ""
echo "   面板：AO 开/关 + 同面双边降噪开关 + 半分辨率开关。"
echo "   视角：右键 drag 转动、滚轮 zoom、方向键 5° 步进。"

# ---- JPOV 签名（身份参数：JPOV_SIGNING_IDENTITY / --identity，默认 jpov）----
"$PROJECT_DIR/tools/jpov/signing/sign_jpov.py" --identity "${JPOV_SIGNING_IDENTITY:-jpov}" "$OUTPUT_DIR"
