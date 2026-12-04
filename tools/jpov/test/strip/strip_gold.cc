// JPOV 半透明条带 Gold Test —— 覆盖集（M1）+ 加法集（M2）+ 软深度（M3）
//
// 固定场景（天光 + 地面 + 三块参考方块 + 一批三条带）、固定相机、1280×720，
// 与 git 管理的 PNG 做**逐像素**比较（允许单通道 ±1 的浮点舍入，见 CheckGoldPixels）。
//
// 用法：
//   bazel run //tools/jpov/test/strip:strip_gold_generator   # 重出 gold
//   bazel test //tools/jpov/test/strip:strip_gold_test       # 回归
//
// 除 gold 之外的三组**非恒真**断言（防止「参数退化 + 重出 gold」一起绿）：
//   ① 纹理路径真的生效：带纹理 vs 纯色的差异像素数 ∈ [20000, 120000]；
//   ② 纹理的色带真的投影到画面上：在①的差异区域内，
//      红/青/黄三种「主色像素」各自数量落在区间内（纹理没绑上/UV 退化都会掉到 0）；
//      ⚠️ UV 方向约定（u 沿长度、v 横跨宽度）由 strip_geometry_test 精确断言，
//      这里只保证「三条色带都真的出现在画面上」；
//   ③ 宽度剖面真的进片元：柔边 vs 硬边的差异像素数 ∈ [5000, 80000]；
//   ④ 加法集只变亮不变暗（变暗 = 附件/混合用错），且差异落在区间内；
//   ⑤ 软深度在条带穿过的方块处产生过渡（差异像素落在区间内）。
//
// 「一个 draw call」不在本测试断言（像素不可测）：证据是 StripRenderer 每次 Draw
// 打一条 `strips=N draw_calls=M` 日志（本测试跑起来时 N=3, M=1）。

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <glog/logging.h>

#include "tools/common/utils.h"
#include "tools/jpov/demo/strip_viewer_app.h"
#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/test/test_utils.h"
#include "third_party/stb/stb_image.h"

namespace {

constexpr int kWidth = 1280;
constexpr int kHeight = 720;

// 条纹素材（tools/jpov/assets/strip/ribbon_test.png）。
std::string StripAssetPath() {
    const char* srcdir = std::getenv("TEST_SRCDIR");
    const std::string root =
        srcdir != nullptr ? (std::string(srcdir) + "/__main__/") : jpov::GetProjectRoot();
    return root + "tools/jpov/assets/strip/ribbon_test.png";
}

std::string GoldPath() {
    return jpov::GetTestDataDir() + "/strip/strip_demo_1280x720.png";
}

// 第二张 gold：弧形走加法集 + 软深度（M2/M3 的合并态）。
std::string GoldAdditiveSoftPath() {
    return jpov::GetTestDataDir() + "/strip/strip_additive_soft_1280x720.png";
}

// 拍摄配置（A/B 用）。
struct ShotConfig {
    bool use_texture = true;
    bool soft_edges = true;
    bool arc_additive = false;   // 弧形走加法集（发光）
    bool soft_depth = false;     // 条带与几何相交处软过渡

    // viewer 的默认场景已经带上了玻璃圆环 + 菲涅耳（那是新功能的主场景），但**本 gold
    // 锁定的是 M1~M3 的条带路径**（纹理 / 剖面 / 加法集 / 软深度）：
    //   * 圆环：把一张新图锁进来只会把「实验期的 fresnel 参数」焊死在 gold 里，
    //     改一次预设就要重出一张图；它的几何由 strip_geometry_test 的 StripRing
    //     用例锁定，画面由 viewer --capture 的 100~170 对照图验收。
    //   * fresnel：同理，参数还在实验期（见 docs §19）。
    // 所以这里显式关掉，保证两张 gold 与本功能加入前的画面一致（±1/255）。
    bool ring = false;
    bool fresnel = false;
    // 射流（加法集 + HDR 增益 + 逐点颜色）同样不进 gold：它是新加的演示物，
    // 会盖住三条带、也会改加法集 A/B 的像素统计。验收走 --capture 的 200~220。
    bool jet = false;
    bool bloom = false;
};

void RenderTo(const std::string& out_path, const ShotConfig& shot) {
    JPOV::Config cfg;
    cfg.title = "JPOV strip gold test";
    cfg.width = kWidth;
    cfg.height = kHeight;
    cfg.headless = true;
    cfg.resizable = false;

    jpov_strip::StripViewerApp app(cfg);
    app.SetShowPanel(false);
    app.Init();
    app.Setup(StripAssetPath());
    jpov_strip::ApplyDefaultView(&app);
    app.use_texture_ = shot.use_texture;
    app.soft_edges_ = shot.soft_edges;
    app.arc_additive_ = shot.arc_additive;
    app.soft_depth_ = shot.soft_depth;
    app.ring_visible_ = shot.ring;
    app.fresnel_enabled_ = shot.fresnel;
    app.jet_visible_ = shot.jet;
    app.bloom_ = shot.bloom;
    // 明写折线 pass：viewer 的默认已改成平滑（kSmooth），而 gold 锁的是 M1~M3 的
    // 折线路径（平滑 pass 的对照在 --capture 的 70/75/80/160/170/200/205）。
    app.smooth_strips_ = false;

    jpov::WindowInfo winfo;
    winfo.width = static_cast<float>(kWidth);
    winfo.height = static_cast<float>(kHeight);
    jpov::InputSnapshot input{};
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, out_path.c_str());
    app.Finalize();
}

struct Rgb {
    int r = 0;
    int g = 0;
    int b = 0;
};

Rgb At(const unsigned char* img, int width, int x, int y) {
    const int i = (y * width + x) * 3;
    return Rgb{img[i], img[i + 1], img[i + 2]};
}

// 读两张图，统计「RGB 任一分量差 > 1」的像素数；返回 -1 表示解码/尺寸失败。
long CountDifferingPixels(const std::string& a_path, const std::string& b_path) {
    int aw = 0;
    int ah = 0;
    int ac = 0;
    int bw = 0;
    int bh = 0;
    int bc = 0;
    unsigned char* a = stbi_load(a_path.c_str(), &aw, &ah, &ac, 3);
    unsigned char* b = stbi_load(b_path.c_str(), &bw, &bh, &bc, 3);
    if (a == nullptr || b == nullptr || aw != bw || ah != bh) {
        stbi_image_free(a);
        stbi_image_free(b);
        return -1;
    }
    long count = 0;
    for (int i = 0; i < aw * ah; ++i) {
        const int d = std::max(std::abs(int(a[i * 3 + 0]) - int(b[i * 3 + 0])),
                               std::max(std::abs(int(a[i * 3 + 1]) - int(b[i * 3 + 1])),
                                        std::abs(int(a[i * 3 + 2]) - int(b[i * 3 + 2]))));
        if (d > 1) {
            ++count;
        }
    }
    stbi_image_free(a);
    stbi_image_free(b);
    return count;
}

// 统计 a−b 中「变暗」的像素数（加法集只允许把画面变亮）。
long CountDarkenedPixels(const std::string& a_path, const std::string& b_path) {
    int aw = 0;
    int ah = 0;
    int ac = 0;
    int bw = 0;
    int bh = 0;
    int bc = 0;
    unsigned char* a = stbi_load(a_path.c_str(), &aw, &ah, &ac, 3);
    unsigned char* b = stbi_load(b_path.c_str(), &bw, &bh, &bc, 3);
    if (a == nullptr || b == nullptr || aw != bw || ah != bh) {
        stbi_image_free(a);
        stbi_image_free(b);
        return -1;
    }
    long count = 0;
    for (int i = 0; i < aw * ah; ++i) {
        const int d = std::max(std::abs(int(a[i * 3 + 0]) - int(b[i * 3 + 0])),
                               std::max(std::abs(int(a[i * 3 + 1]) - int(b[i * 3 + 1])),
                                        std::abs(int(a[i * 3 + 2]) - int(b[i * 3 + 2]))));
        if (d > 2 && a[i * 3 + 0] + a[i * 3 + 1] + a[i * 3 + 2] <
                         b[i * 3 + 0] + b[i * 3 + 1] + b[i * 3 + 2]) {
            ++count;
        }
    }
    stbi_image_free(a);
    stbi_image_free(b);
    return count;
}

// gold 比较：**逐像素**，允许单个通道 ±1 的浮点舍入差（不再是逐字节）。
//
// 为什么要放宽这 1 LSB（2026-10-22 重构）：纵向 alpha 从顶点属性并进了逐点颜色
// （由 FS 从 per-instance 纹理采样），alpha 的插值路径从「顶点重心插值」变成
// 「纹理双线性」—— 数学上同一个线性函数，浮点舍入不同。实测两张 gold 各差 5/6 个
// 像素、最大 1/255。任何**可见**的变化都会超过 1，所以这条容差不掩盖真实回归。
//
// 返回 false 表示解码失败/尺寸不一致（调用方 FATAL）；超过容差直接 CHECK 崩。
bool CheckGoldPixels(const std::string& actual_path, const std::string& gold_path) {
    int aw = 0;
    int ah = 0;
    int ac = 0;
    int bw = 0;
    int bh = 0;
    int bc = 0;
    unsigned char* a = stbi_load(actual_path.c_str(), &aw, &ah, &ac, 3);
    unsigned char* b = stbi_load(gold_path.c_str(), &bw, &bh, &bc, 3);
    if (a == nullptr || b == nullptr || aw != bw || ah != bh) {
        stbi_image_free(a);
        stbi_image_free(b);
        return false;
    }
    int max_diff = 0;
    long over_one = 0;
    for (int i = 0; i < aw * ah; ++i) {
        const int d = std::max(std::abs(int(a[i * 3 + 0]) - int(b[i * 3 + 0])),
                               std::max(std::abs(int(a[i * 3 + 1]) - int(b[i * 3 + 1])),
                                        std::abs(int(a[i * 3 + 2]) - int(b[i * 3 + 2]))));
        max_diff = std::max(max_diff, d);
        if (d > 1) {
            ++over_one;
        }
    }
    stbi_image_free(a);
    stbi_image_free(b);
    CHECK_LE(max_diff, 1) << "gold 差异超过 1/255: " << actual_path << " vs " << gold_path
                          << "（max=" << max_diff << "，差>1 的像素=" << over_one << "）";
    LOG(INFO) << "[gold] ok: " << actual_path << "（max diff = " << max_diff << "）";
    return true;
}

// 统计「纹理 vs 纯色」差异区域内满足颜色判据的像素数。
// 判据（都在 0..255 域）：
//   kRed    : r > g+25 且 r > b+25
//   kCyan   : b > r+40 且 g > r+25
//   kYellow : r > b+50 且 g > b+50
enum class Hue { kRed, kCyan, kYellow };

long CountHueInsideTextureRegion(const std::string& textured_path,
                                 const std::string& solid_path, Hue hue) {
    int aw = 0;
    int ah = 0;
    int ac = 0;
    int bw = 0;
    int bh = 0;
    int bc = 0;
    unsigned char* a = stbi_load(textured_path.c_str(), &aw, &ah, &ac, 3);
    unsigned char* b = stbi_load(solid_path.c_str(), &bw, &bh, &bc, 3);
    if (a == nullptr || b == nullptr || aw != bw || ah != bh) {
        stbi_image_free(a);
        stbi_image_free(b);
        return -1;
    }
    long count = 0;
    for (int y = 0; y < ah; ++y) {
        for (int x = 0; x < aw; ++x) {
            const Rgb pa = At(a, aw, x, y);
            const Rgb pb = At(b, aw, x, y);
            const int diff = std::max(std::abs(pa.r - pb.r),
                                      std::max(std::abs(pa.g - pb.g),
                                               std::abs(pa.b - pb.b)));
            if (diff <= 2) {
                continue;   // 不在「纹理改变了这个像素」的区域内
            }
            bool hit = false;
            if (hue == Hue::kRed) {
                hit = pa.r > pa.g + 25 && pa.r > pa.b + 25;
            } else if (hue == Hue::kCyan) {
                hit = pa.b > pa.r + 40 && pa.g > pa.r + 25;
            } else {
                hit = pa.r > pa.b + 50 && pa.g > pa.b + 50;
            }
            if (hit) {
                ++count;
            }
        }
    }
    stbi_image_free(a);
    stbi_image_free(b);
    return count;
}

}  // namespace

int main(int argc, char** argv) {
    const bool generate = (argc > 1 && std::strcmp(argv[1], "--generate") == 0);
    if (generate) {
        std::filesystem::create_directories(
            std::filesystem::path(GoldPath()).parent_path());
        RenderTo(GoldPath(), ShotConfig{});
        LOG(INFO) << "gold written: " << GoldPath();
        ShotConfig add_soft;
        add_soft.arc_additive = true;
        add_soft.soft_depth = true;
        RenderTo(GoldAdditiveSoftPath(), add_soft);
        LOG(INFO) << "gold (additive + soft depth) written: " << GoldAdditiveSoftPath();
        return 0;
    }

    // 主 gold（带纹理 + 柔边）与加法+软深度 gold：都先确认存在，再逐像素比较。
    std::vector<uint8_t> expected;
    if (!jpov::ReadFileBytes(GoldPath(), &expected)) {
        LOG(FATAL) << "missing gold: " << GoldPath();
    }
    std::vector<uint8_t> expected_add;
    if (!jpov::ReadFileBytes(GoldAdditiveSoftPath(), &expected_add)) {
        LOG(FATAL) << "missing gold: " << GoldAdditiveSoftPath();
    }

    const std::string tmp_dir = "/tmp/jpov_strip_gold";
    std::filesystem::create_directories(tmp_dir);
    const std::string actual = tmp_dir + "/strip_demo.png";
    const std::string solid = tmp_dir + "/strip_solid.png";
    const std::string hard = tmp_dir + "/strip_hard.png";
    const std::string additive = tmp_dir + "/strip_additive.png";
    const std::string soft = tmp_dir + "/strip_soft.png";
    const std::string add_soft = tmp_dir + "/strip_add_soft.png";

    ShotConfig solid_cfg;
    solid_cfg.use_texture = false;
    ShotConfig hard_cfg;
    hard_cfg.soft_edges = false;
    ShotConfig add_cfg;
    add_cfg.arc_additive = true;
    ShotConfig soft_cfg;
    soft_cfg.soft_depth = true;
    ShotConfig add_soft_cfg;
    add_soft_cfg.arc_additive = true;
    add_soft_cfg.soft_depth = true;

    RenderTo(actual, ShotConfig{});
    RenderTo(solid, solid_cfg);
    RenderTo(hard, hard_cfg);
    RenderTo(additive, add_cfg);
    RenderTo(soft, soft_cfg);
    RenderTo(add_soft, add_soft_cfg);

    CHECK(CheckGoldPixels(actual, GoldPath())) << "gold 缺失/尺寸不一致: " << GoldPath();

    // ① 纹理路径生效。
    const long textured_diff = CountDifferingPixels(actual, solid);
    CHECK_GE(textured_diff, 20000) << "带纹理与纯色几乎一致 → 纹理可能没绑上";
    CHECK_LE(textured_diff, 120000) << "带纹理与纯色差异过大 → 画面可能整体被改";
    LOG(INFO) << "[assert] textured-vs-solid diff px = " << textured_diff;

    // ② 三条色带都真的投影到画面上（红 / 青 / 黄各占一片）。
    const long red = CountHueInsideTextureRegion(actual, solid, Hue::kRed);
    const long cyan = CountHueInsideTextureRegion(actual, solid, Hue::kCyan);
    const long yellow = CountHueInsideTextureRegion(actual, solid, Hue::kYellow);
    // 实测（UV 修正后）：红 5,225 / 青 5,902 / 黄 4,701。下限取 ~1.5k 仍能区分
    // 「完全没纹理」与「纹理在但构图变了」，同时不会因为微调位置就误报。
    CHECK_GE(red, 1500) << "差异区域内几乎没有红色主色像素 → 红色带缺失";
    CHECK_LE(red, 40000);
    CHECK_GE(cyan, 1500) << "差异区域内几乎没有青色主色像素 → 青色带缺失";
    CHECK_LE(cyan, 40000);
    CHECK_GE(yellow, 800) << "差异区域内几乎没有黄色主色像素 → 黄色带缺失";
    CHECK_LE(yellow, 30000);
    LOG(INFO) << "[assert] hue px red=" << red << " cyan=" << cyan << " yellow=" << yellow;

    // ③ 宽度剖面真的进片元（柔边 vs 硬边必须显著不同）。
    const long profile_diff = CountDifferingPixels(actual, hard);
    CHECK_GE(profile_diff, 5000) << "柔边/硬边几乎一样 → width_profile 可能没生效";
    CHECK_LE(profile_diff, 80000) << "柔边/硬边差异过大 → 剖面可能溢出";
    LOG(INFO) << "[assert] soft-vs-hard diff px = " << profile_diff;

    // ④ 加法集：弧形改走加法后必须**只变亮**（不允许出现变暗像素 —— 那说明
    //    实现退化成覆盖集/写错了附件），且变化量落在区间内。
    const long add_diff = CountDifferingPixels(actual, additive);
    CHECK_GE(add_diff, 2000) << "加法集几乎没改变画面 → 可能仍走了覆盖集";
    CHECK_LE(add_diff, 30000);
    const long add_darkened = CountDarkenedPixels(additive, actual);
    CHECK_EQ(add_darkened, 0) << "加法集出现变暗像素 → 混合/附件用错了";
    LOG(INFO) << "[assert] additive diff px = " << add_diff
              << " (darkened = " << add_darkened << ")";

    // ⑤ 软深度：硬判据 vs 软判据必须在相交处产生变化（本场景把波带穿过一块方块）。
    const long soft_diff = CountDifferingPixels(actual, soft);
    CHECK_GE(soft_diff, 100) << "软深度没改变画面 → 可能没接线或场景没有相交";
    CHECK_LE(soft_diff, 5000) << "软深度差异过大 → 过渡距离可能异常";
    LOG(INFO) << "[assert] soft-depth diff px = " << soft_diff;

    // ⑥ 第二张 gold：加法 + 软深度合并态。
    CHECK(CheckGoldPixels(add_soft, GoldAdditiveSoftPath()))
        << "gold(加法+软深度) 缺失/尺寸不一致: " << GoldAdditiveSoftPath();

    LOG(INFO) << "strip gold test passed";
    return 0;
}
