#!/usr/bin/env bash
# =============================================================================
# build_jpov_csm_viewer.sh — 编译 jpov_csm_viewer（CSM 阴影场景查看器）
#
# 用法：
#   ./tools/jpov/build_jpov_csm_viewer.sh
#
# 效果：
#   1. bazel build //tools/jpov:jpov_csm_viewer（Linux ELF）
#   2. bazel build //tools/jpov:jpov_csm_viewer.exe --config=windows（Windows PE）
#   3. 两个产物 + 字体 / 模型拷贝到工程 output/jpov_csm_viewer/
#
# 运行（交互窗口，需 DISPLAY/WSLg）：
#   output/jpov_csm_viewer/jpov_csm_viewer
# Windows（真卡）：把整个 output/jpov_csm_viewer/ 目录拷过去，双击 exe。
#
# 交互：右键拖拽旋转 / 滚轮缩放 / 方向键 5° 步进 / 中键上下 pan。
# 面板：预设（§1.6 海面条纹 / §1.2 蓝人肩部 / 柱阵掠射）、太阳仰角、方位角、
#       浊度、立柱薄厚、纯水皮开关。
#
# headless 拍摄：
#   output/jpov_csm_viewer/jpov_csm_viewer --capture <out_dir>
#   → 01_ocean_stripe / 02_blue_man_shoulder / 03_pillar_grazing / 04_willow
#   `--shadow-default` 同时可用：退回 ShadowConfig::Default()（0~440 m）做对照。
# =============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/../.." && pwd)"
BAZEL_BIN="$PROJECT_DIR/bazel-bin/tools/jpov"
OUTPUT_DIR="$PROJECT_DIR/output/jpov_csm_viewer"

echo "==> 0. 确保输出目录存在"
rm -rf "$OUTPUT_DIR"
mkdir -p "$OUTPUT_DIR"

echo ""
echo "==> 1. 编译 Linux 版 jpov_csm_viewer"
cd "$PROJECT_DIR"
bazel build //tools/jpov:jpov_csm_viewer 2>&1
echo ""
echo "OK: Linux 编译完成"

echo ""
echo "==> 1b. 编译 Windows 版 jpov_csm_viewer.exe（MinGW 交叉编译）"
bazel build //tools/jpov:jpov_csm_viewer.exe --config=windows 2>&1
echo ""
echo "OK: Windows 编译完成"

echo ""
echo "==> 2. 拷贝产物到 output/jpov_csm_viewer/"
cp -v "$BAZEL_BIN/jpov_csm_viewer"     "$OUTPUT_DIR/jpov_csm_viewer"
cp -v "$BAZEL_BIN/jpov_csm_viewer.exe" "$OUTPUT_DIR/jpov_csm_viewer.exe"
ls -lh "$OUTPUT_DIR/"

echo ""
echo "==> 3. 拷贝字体资源到 output/jpov_csm_viewer/fonts/"
mkdir -p "$OUTPUT_DIR/fonts"
cp -v "$PROJECT_DIR/tools/jpov/fonts/DejaVuSans.ttf"          "$OUTPUT_DIR/fonts/"
cp -v "$PROJECT_DIR/tools/jpov/fonts/NotoSansCJK-Regular.ttc" "$OUTPUT_DIR/fonts/"

echo ""
echo "==> 4. 拷贝模型资源到 output/jpov_csm_viewer/models/"
mkdir -p "$OUTPUT_DIR/models"
cp -v "$PROJECT_DIR/tools/jpov/assets/models/characters/mixamo_male.glb" \
      "$OUTPUT_DIR/models/"
# 叶卡柳树：vegetation_tool_v2 烘好的 willow_baked.glb（内嵌树皮+叶卡贴图）。
cp -v "$PROJECT_DIR/tools/jpov/tools/vegetation_tool_v2/samples/willow_baked.glb" \
      "$OUTPUT_DIR/models/willow.glb"
ls -lh "$OUTPUT_DIR/" "$OUTPUT_DIR/fonts/" "$OUTPUT_DIR/models/"

echo ""
echo "============================================"
echo "  编译完成！"
echo "============================================"
echo ""
echo "📂 产物位置："
echo "   $OUTPUT_DIR/jpov_csm_viewer       (Linux ELF)"
echo "   $OUTPUT_DIR/jpov_csm_viewer.exe   (Windows PE，静态链接，无 .dll 依赖)"
echo ""
echo "🧪 用法："
echo "   交互窗口（需 DISPLAY/WSLg）："
echo "       $OUTPUT_DIR/jpov_csm_viewer"
echo "   headless 拍摄："
echo "       $OUTPUT_DIR/jpov_csm_viewer --capture <out_dir>"

# ---- JPOV 签名（身份参数：JPOV_SIGNING_IDENTITY / --identity，默认 jpov）----
"$PROJECT_DIR/tools/jpov/signing/sign_jpov.py" --identity "${JPOV_SIGNING_IDENTITY:-jpov}" "$OUTPUT_DIR"
