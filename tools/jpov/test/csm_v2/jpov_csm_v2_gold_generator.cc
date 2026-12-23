// CSM V2（Part 2 逐级联剔除）gold image generator
//
// 对共用 shot 表（jpov_csm_v2_gold_common.h）逐张出图到
// tools/jpov/test/csm_v2/gold_<shot>.png；供 jpov_csm_v2_gold_test 保护
// 「剔除是 no-op」这一不变式（剔除前后逐像素一致）。

#include <cstdio>
#include <string>

#include <glog/logging.h>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/test/csm_v2/jpov_csm_v2_gold_common.h"
#include "tools/jpov/test/test_utils.h"

int main() {
    const std::string dir = jpov::GetTestDataDir() + "/csm_v2";

    JPOV::Config cfg;
    cfg.title = "JPOV CSM V2 Gold Generator";
    cfg.headless = true;
    jpov_csm_v2_gold::CsmV2GoldApp app(cfg);
    app.Init();
    app.AssembleScene();

    jpov::WindowInfo winfo;
    winfo.width = 1280.0f;
    winfo.height = 720.0f;
    jpov::InputSnapshot input{};

    for (int i = 0; i < jpov_csm_v2_gold::kShotCount; ++i) {
        const jpov_csm_v2_gold::Shot& shot = jpov_csm_v2_gold::kShots[i];
        app.ApplyShot(shot);
        const std::string outpath = dir + "/gold_" + shot.name + ".png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, outpath.c_str());
        LOG(INFO) << "csm_v2 gold generated: " << outpath;
    }
    app.Finalize();
    return 0;
}
