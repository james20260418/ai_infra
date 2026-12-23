// CSM V2（Part 2 逐级联剔除）gold test
//
// 保护「剔除是 no-op」：多尺度 shot 表（见 jpov_csm_v2_gold_common.h）逐张渲染，与
// gold_<shot>.png 比对。判据严格：每张图逐像素显著差占比 ≤ 0.0001%（阈值 2/255），
// 且 8×8 ROI 均值最大通道差 ≤ 2。剔除误删 caster 会立刻让某张图的影子消失 → 红。

#include <cstdio>
#include <string>

#include <glog/logging.h>

#include "third_party/stb/stb_image.h"

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/common/utils.h"
#include "tools/jpov/test/csm_v2/jpov_csm_v2_gold_common.h"
#include "tools/jpov/test/compare_light.h"
#include "tools/jpov/test/test_utils.h"

namespace {

constexpr int    kPixelDiffThreshold = 2;
constexpr double kMaxChangedRatio    = 1e-6;   // 0.0001%
constexpr double kMeanDiffThreshold  = 2.0;

}  // namespace

int main() {
    const std::string outdir = jpov::GetOutputDir() + "csm_v2_gold_test/";
    std::system(("mkdir -p " + outdir).c_str());
    const std::string gold_dir = jpov::GetTestDataDir() + "/csm_v2";

    JPOV::Config cfg;
    cfg.title = "JPOV CSM V2 Gold Test";
    cfg.headless = true;
    jpov_csm_v2_gold::CsmV2GoldApp app(cfg);
    app.Init();
    app.AssembleScene();

    jpov::WindowInfo winfo;
    winfo.width = 1280.0f;
    winfo.height = 720.0f;
    jpov::InputSnapshot input{};

    int rc = 0;
    for (int i = 0; i < jpov_csm_v2_gold::kShotCount; ++i) {
        const jpov_csm_v2_gold::Shot& shot = jpov_csm_v2_gold::kShots[i];
        const std::string gold_path = gold_dir + "/gold_" + shot.name + ".png";
        {
            FILE* f = std::fopen(gold_path.c_str(), "rb");
            CHECK(f != nullptr) << "gold 缺失，请先跑 jpov_csm_v2_gold_generator: "
                                << gold_path;
            std::fclose(f);
        }
        app.ApplyShot(shot);
        const std::string outpath = outdir + "rendered_" + shot.name + ".png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, outpath.c_str());

        {
            int w = 0, h = 0, c = 0;
            unsigned char* px = stbi_load(outpath.c_str(), &w, &h, &c, 4);
            CHECK(px != nullptr) << "Failed to load rendered PNG: " << outpath;
            int nz = 0;
            for (int k = 0; k < w * h; ++k) {
                if (px[k * 4 + 3] > 0) {
                    ++nz;
                }
            }
            stbi_image_free(px);
            CHECK_GT(nz, 0) << "空画面: " << shot.name;
        }

        const double mean_diff =
            jpov::CompareLightMeanRoiPng(gold_path, outpath, 8, 8);
        const jpov::PixelChangeReport pr =
            jpov::ComparePixelChangePng(gold_path, outpath, kPixelDiffThreshold);
        LOG(INFO) << "shot " << shot.name << ": mean_diff=" << mean_diff
                  << " changed_ratio=" << pr.changed_ratio
                  << " (" << (pr.changed_ratio * 100.0) << "%)"
                  << " max_diff=" << pr.max_diff;
        if (mean_diff < 0.0 || mean_diff > kMeanDiffThreshold) {
            LOG(ERROR) << "FAILED shot " << shot.name << ": mean_diff=" << mean_diff;
            rc = 1;
        }
        if (pr.opaque == 0 || pr.changed_ratio > kMaxChangedRatio) {
            LOG(ERROR) << "FAILED shot " << shot.name
                       << ": changed_ratio=" << pr.changed_ratio;
            rc = 1;
        }
    }
    app.Finalize();
    if (rc == 0) {
        LOG(INFO) << "CSM V2 GOLD TEST PASSED (" << jpov_csm_v2_gold::kShotCount
                  << " shots)";
    }
    return rc;
}
