// JPOV 水皮 gold 生成器（场景 4 + 帆船，4 个机位）
//
// 产物：tools/jpov/test/water/water_gold_<case>_1280x720.png
// 供 jpov_water_gold_test 做端到端保护（机位与参数见 jpov_water_gold_common.h）。
//
// 用法：bazel run //tools/jpov/test/water:jpov_water_gold_generator
//   WATER_GOLD_OUT=<dir>  覆盖输出目录（默认 tools/jpov/test/water/）
//   WATER_GOLD_ONLY=<str> 只重出名字包含 <str> 的组合

#include <cstdlib>
#include <string>

#include <glog/logging.h>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/test/test_utils.h"
#include "tools/jpov/test/water/jpov_water_gold_common.h"

int main() {
    JPOV::Config cfg;
    cfg.title = "JPOV Water Gold Generator";
    cfg.headless = true;

    jpov_skylight::SkylightApp app(cfg);
    app.Init();
    jpov_water_gold::AssembleOcean(app);

    jpov::WindowInfo winfo;
    winfo.width = 1280.0f;
    winfo.height = 720.0f;
    jpov::InputSnapshot input{};

    const char* out_env = std::getenv("WATER_GOLD_OUT");
    std::string dir = (out_env != nullptr) ? std::string(out_env)
                                            : jpov::GetTestDataDir() + "/water/";
    if (dir.empty() || dir.back() != '/') {
        dir.push_back('/');
    }
    const char* only_env = std::getenv("WATER_GOLD_ONLY");
    const std::string only = (only_env != nullptr) ? only_env : "";
    std::system(("mkdir -p " + dir).c_str());

    for (const jpov_water_gold::WaterGoldCase& c : jpov_water_gold::kCases) {
        if (!only.empty() && std::string(c.name).find(only) == std::string::npos) {
            continue;
        }
        jpov_water_gold::ApplyCase(app, c);
        const std::string path = dir + jpov_water_gold::GoldFileName(c);
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
        LOG(INFO) << "water gold generated: " << path;
    }
    app.Finalize();
    return 0;
}
