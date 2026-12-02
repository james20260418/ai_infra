// JPOV 水皮 gold 测试（场景 4 + 帆船，4 个机位）—— 端到端
//
// 保护的是「水皮 V2 + 水皮 SSR + 未解析主波横向拉丝」这条链路的**成图**：
//   · query 法线口径（SSR 谱截断 T = 1/1）改了 ⇒ 倒影带整体变；
//   · 横向拉丝的符号/量级/像素换算错了 ⇒ 带内倒影被拉错方向；
//   · 着色趟的 S 个样本合成、SSR 融合 mix(env, L, A) 走样 ⇒ 倒影消失/错位/发光。
//
// 闸门与仓库其它光照 gold 一致（双闸门）：
//   1) 粗粒度：8×8 ROI 均值最大通道差 <= 25（容忍 llvmpipe 整块明暗漂移）
//   2) 细粒度：逐像素显著变化（单通道差 > 24）占比 <= 0.05%
//
// 另带一条**自检**（防 gold 变成空测）：第二个机位再渲一遍 `water_ssr_streak_ = false`，
// 与开着的帧比 —— 必须有可观数量的像素不同，否则说明横向拉丝根本没生效。
//
// 生成/重定：bazel run //tools/jpov/test/water:jpov_water_gold_generator
// （有意改观感后重跑，并 review 新图；不要盲目重定）。

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include <glog/logging.h>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/test/compare_light.h"
#include "tools/jpov/test/test_utils.h"
#include "tools/jpov/test/water/jpov_water_gold_common.h"

namespace {

constexpr double kRoiMeanThreshold = 25.0;
constexpr int    kPixelDiffThreshold = 24;
constexpr double kMaxChangedRatio = 0.0005;   // 0.05%
constexpr int    kStreakDiffThreshold = 4;    // 自检用低阈值（拉丝是柔和位移）
// 实测（T=1/1、S=4、10°/18 m 机位）差异像素 ≈ 85。阈值取 40 只为判"整条链路是否活着"：
// 主波只在远场薄带被截断，所以这条补偿本来就只有几十~几百像素的量级（不是 bug）。
constexpr long long kMinStreakChangedPixels = 40;

std::string GoldPath(const jpov_water_gold::WaterGoldCase& c) {
    const char* test_srcdir = std::getenv("TEST_SRCDIR");
    if (test_srcdir != nullptr) {
        std::string p(test_srcdir);
        if (!p.empty() && p.back() != '/') {
            p.push_back('/');
        }
        return p + "__main__/tools/jpov/test/water/" + jpov_water_gold::GoldFileName(c);
    }
    return jpov::GetTestDataDir() + "/water/" + jpov_water_gold::GoldFileName(c);
}

}  // namespace

int main() {
    const std::string outdir = jpov::GetOutputDir() + "jpov_water_gold_test/";
    std::system(("mkdir -p " + outdir).c_str());

    for (const jpov_water_gold::WaterGoldCase& c : jpov_water_gold::kCases) {
        const std::string gold = GoldPath(c);
        FILE* f = std::fopen(gold.c_str(), "rb");
        CHECK(f != nullptr) << "gold image 缺失，请先跑 jpov_water_gold_generator: " << gold;
        std::fclose(f);
    }

    JPOV::Config cfg;
    cfg.title = "JPOV Water Gold Test";
    cfg.headless = true;

    jpov_skylight::SkylightApp app(cfg);
    app.Init();
    jpov_water_gold::AssembleOcean(app);

    jpov::WindowInfo winfo;
    winfo.width = 1280.0f;
    winfo.height = 720.0f;
    jpov::InputSnapshot input{};

    int failures = 0;
    for (const jpov_water_gold::WaterGoldCase& c : jpov_water_gold::kCases) {
        const std::string gold = GoldPath(c);
        const std::string rendered = outdir + "rendered_" + c.name + ".png";
        jpov_water_gold::ApplyCase(app, c);
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, rendered.c_str());

        const double roi_diff = jpov::CompareLightMeanRoiPng(gold, rendered, /*nrow=*/8,
                                                             /*ncol=*/8);
        const jpov::PixelChangeReport px =
            jpov::ComparePixelChangePng(gold, rendered, kPixelDiffThreshold);
        LOG(INFO) << "[" << c.name << "] roi_mean=" << roi_diff
                  << " changed_ratio=" << px.changed_ratio << " max_diff=" << px.max_diff;
        if (roi_diff < 0.0 || roi_diff > kRoiMeanThreshold ||
            px.changed_ratio > kMaxChangedRatio) {
            LOG(ERROR) << "[" << c.name << "] gold 不匹配： roi_mean=" << roi_diff << " (> "
                       << kRoiMeanThreshold << ") changed_ratio=" << px.changed_ratio << " (> "
                       << kMaxChangedRatio << ")。若确认是**有意的**观感改动，请重跑 "
                          "jpov_water_gold_generator 并 review 新图。";
            ++failures;
        }
    }

    // 自检：横向拉丝必须真的在起作用（否则 gold 是空测）。
    {
        // 用**掠射**那个机位：主波只在远场薄带里被 query 截断，掠射才有带（近场
        // footprint ≪ 主波波长 ⇒ 残差恒 0 ⇒ 拉丝本来就不该有变化）。
        const jpov_water_gold::WaterGoldCase& c = jpov_water_gold::kCases[0];
        jpov_water_gold::ApplyCase(app, c);
        app.water_ssr_streak_ = true;
        const std::string on = outdir + "streak_on.png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, on.c_str());
        app.water_ssr_streak_ = false;
        const std::string off = outdir + "streak_off.png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, off.c_str());
        const jpov::PixelChangeReport rep =
            jpov::ComparePixelChangePng(on, off, kStreakDiffThreshold);
        LOG(INFO) << "[streak self-check] on/off 差异像素 = " << rep.changed;
        if (rep.changed < kMinStreakChangedPixels) {
            LOG(ERROR) << "[streak self-check] 横向拉丝几乎没生效（差异像素 " << rep.changed
                       << " < " << kMinStreakChangedPixels
                       << "）—— 检查 water_ssr_streak_ 与 SSR query 的谱截断是否被关掉了";
            ++failures;
        }
    }

    app.Finalize();
    if (failures != 0) {
        LOG(ERROR) << failures << " 个 water gold case 失败";
        return 1;
    }
    LOG(INFO) << "all water gold cases passed";
    return 0;
}
