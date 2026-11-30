#!/usr/bin/env bash
# =============================================================================
# build_jpov_skylight_viewer.sh — 编译 jpov_skylight_viewer（JPOV 天光查看器）
#
# 用法：
#   ./tools/jpov/build_jpov_skylight_viewer.sh
#   （本脚本本来就同时产出 Linux + Windows 产物，无需 --windows）
#
# 效果：
#   1. bazel build //tools/jpov:jpov_skylight_viewer（Linux ELF）
#   2. bazel build //tools/jpov:jpov_skylight_viewer.exe --config=windows（Windows PE）
#   3. 两个产物拷贝到工程 output/jpov_skylight_viewer/ 下
#   4. 拷贝分发态字体 + 模型到 exe 旁 fonts/ / models/
#   5. 打印用法提示
#
# 运行（交互窗口，需 DISPLAY/WSLg）：
#   output/jpov_skylight_viewer/jpov_skylight_viewer
# Windows（真卡）：把整个 output/jpov_skylight_viewer/ 目录拷过去，双击 jpov_skylight_viewer.exe
# =============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/../.." && pwd)"
BAZEL_BIN="$PROJECT_DIR/bazel-bin/tools/jpov"
OUTPUT_DIR="$PROJECT_DIR/output/jpov_skylight_viewer"

echo "==> 0. 确保输出目录存在"
rm -rf "$OUTPUT_DIR"
mkdir -p "$OUTPUT_DIR"

echo ""
echo "==> 1. 编译 Linux 版 jpov_skylight_viewer"
cd "$PROJECT_DIR"
bazel build //tools/jpov:jpov_skylight_viewer 2>&1
echo ""
echo "OK: Linux 编译完成"

echo ""
echo "==> 1b. 编译 Windows 版 jpov_skylight_viewer.exe（MinGW 交叉编译）"
bazel build //tools/jpov:jpov_skylight_viewer.exe --config=windows 2>&1
echo ""
echo "OK: Windows 编译完成"

echo ""
echo "==> 2. 拷贝产物到 output/jpov_skylight_viewer/"
cp -v "$BAZEL_BIN/jpov_skylight_viewer"     "$OUTPUT_DIR/jpov_skylight_viewer"
cp -v "$BAZEL_BIN/jpov_skylight_viewer.exe" "$OUTPUT_DIR/jpov_skylight_viewer.exe"
ls -lh "$OUTPUT_DIR/"

# 拷贝分发态字体到 exe 旁 fonts/（与 demo cfg.fonts 声明的相对路径一致，
# ResolveFontPath 按 exe 相对路径命中；PR #68 强调 exe 旁 fonts/ 优先）。
# UI 滑条用 CJK 显中文，DejaVu 做拉丁，两者都拷。
# 本地代码签名（消除 SmartScreen「未查到此应用的发布信息」；证书缺失时脚本自己生成，
# 需要把 output/signing/jpov_codesign.crt 装进本机「受信任的根/发布者」）。
# 没有 osslsigncode 时静默跳过，不阻塞构建。
echo ""
echo "==> 2b. 给 Windows 版签名（可选）"
"$SCRIPT_DIR/sign_windows_exe.sh" "$OUTPUT_DIR/jpov_skylight_viewer.exe" || true

echo ""
echo "==> 3. 拷贝字体资源到 output/jpov_skylight_viewer/fonts/"
mkdir -p "$OUTPUT_DIR/fonts"
cp -v "$PROJECT_DIR/tools/jpov/fonts/DejaVuSans.ttf"          "$OUTPUT_DIR/fonts/"
cp -v "$PROJECT_DIR/tools/jpov/fonts/NotoSansCJK-Regular.ttc" "$OUTPUT_DIR/fonts/"

# 拷贝模型资源到 exe 旁 models/（与 demo 里硬编码的相对路径 "models/xxx.glb" 对应）。
# 来源：桌子取自 assets/models/scene/scene_assets/，高模橡树取自 assets/models/samples/oak_negative/，
#       蓝人（T-pose 人形，带骨架/蒙皮）取自 assets/models/characters/。
echo ""
echo "==> 4. 拷贝模型资源到 output/jpov_skylight_viewer/models/"
mkdir -p "$OUTPUT_DIR/models"
cp -v "$PROJECT_DIR/tools/jpov/assets/models/scene/scene_assets/table.glb"              "$OUTPUT_DIR/models/"
# 远景荷兰帆船（Tripo 生成，20k 三角；场景 4「海面选型场」的反射源，2026-11-27）
cp -v "$PROJECT_DIR/tools/jpov/assets/models/scene/scene_assets/dutch_ship.glb"         "$OUTPUT_DIR/models/"
cp -v "$PROJECT_DIR/tools/jpov/assets/models/samples/oak_negative/tripo_oak_4k.glb" "$OUTPUT_DIR/models/"
cp -v "$PROJECT_DIR/tools/jpov/assets/models/characters/mixamo_male.glb"         "$OUTPUT_DIR/models/"

# 测试用图（不是生产资产）：场景 6「贴图坏点」把这张照片贴到正对相机的 quad 上。
# 来源/许可见 tools/jpov/assets/test_images/README.md（NASA 公有领域）。
echo ""
echo "==> 5. 拷贝测试用图到 output/jpov_skylight_viewer/test_images/"
mkdir -p "$OUTPUT_DIR/test_images"
cp -v "$PROJECT_DIR/tools/jpov/assets/test_images/outlier_photo.png" "$OUTPUT_DIR/test_images/"
ls -lh "$OUTPUT_DIR/" "$OUTPUT_DIR/fonts/" "$OUTPUT_DIR/models/" "$OUTPUT_DIR/test_images/"

echo ""
echo "============================================"
echo "  编译完成！"
echo "============================================"
echo ""
echo "📂 产物位置："
echo "   $OUTPUT_DIR/jpov_skylight_viewer       (Linux ELF)"
echo "   $OUTPUT_DIR/jpov_skylight_viewer.exe   (Windows PE，静态链接，无 .dll 依赖)"
echo ""
echo "🪟 Windows 跑法：把整个 output/jpov_skylight_viewer/ 目录拷到 Windows，双击 exe。"
echo "   字体/模型是相对 exe 的 fonts/ models/，必须连着目录一起拷。"
echo "   启动日志第一行会打：GL: hardware|cpu-raster | renderer=… | preference=prefer-gpu"
echo ""
echo "🧪 用法："
echo "   交互窗口（需 DISPLAY/WSLg）："
echo "       $OUTPUT_DIR/jpov_skylight_viewer"
echo ""
echo "   验收：1280×720 不可 resize 窗口，场景为三个不同材质的方块（低反 / 高光 /"
echo "   金属）+ 灰色地面 + 每块顶面一个 T-pose 蓝人（instanced，一次 draw）；视角变换"
echo "   与 model viewer 相同（右键 drag 转视角、滚轮 zoom）。"
echo "   窗口底部居中半屏宽面板："
echo "     ① 浊度 turb [0,8]（默认 2）"
echo "     ② 季节色温 [−1,+1]（左=蓝偏 / 右=红偏 / 中=中性）"
echo "     ③ 天体方向：仰角 [−90,+90] + 方位角 [0,360)"
echo "     ④ 月色变红 [0,1] / ⑤ 夜空偏蓝 [0,1]"
echo "     ⑥ 开关：三色环境光（天/天际线/地 垂直梯度，对比单色 ambient）"
echo "     ⑦ 开关 + 滑条：环境镜面（IBL specular）与天光消费量 [0,1]"
echo "        验收工件 = 右侧第三方块（金属，metallic=1）：关=暗灰，开=能看见天光倒影"
echo ""
echo "   天光由 CreateDefaultSkyCommand 构造，**主平行光 + ambient 由它推导**。"
echo "   月亮恒在反日点（moon_dir = −sun_dir）：仰角正=太阳在主光（白天），负=月亮"
echo "   在主光（夜间），两者在地平线 0° 交接——一条仰角轴即可验收日/月主光的强度与颜色。"
echo "   夜色两色见 demo/skylight_scene.h；锚点推导见 interface/LIGHT_INTENSITY.md 第十节。"
echo ""
echo "   headless 拍摄（出图验收/自动化）："
echo "       $OUTPUT_DIR/jpov_skylight_viewer --capture <out_dir>"
echo ""
echo "   环境镜面 A/B（只切天光消费量 0 / 0.5 / 1）："
echo "       $OUTPUT_DIR/jpov_skylight_viewer --capture-env <out_dir>"
echo "       → <out_dir>/env_off.png  env_half.png  env_on.png"
