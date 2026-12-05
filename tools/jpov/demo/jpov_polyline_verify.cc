// JPOV Polyline Verify — 多帧截图验证
//
// 用 RunOnce 对 frame_count = 50, 150, 300 分别截图。
// 时间统一走宿主授时：调用方显式构造 FrameTime（帧号 + 0.02 s/帧），
// 画面与帧号的对应关系完全确定（不依赖墙钟、不依赖调用顺序）。

#include <cmath>
#include <cstdint>
#include <cstdio>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/common/utils.h"
#include <glog/logging.h>

class PolylineDemo : public JPOV {
public:
    using JPOV::JPOV;

    void OneIteration(int64_t frame_count,
                      const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        (void)input;
        (void)winfo;

        cmds->camera.fbo_3d_width_  = 640.0f;
        cmds->camera.fbo_3d_height_ = 360.0f;

        // 演示：时间从宿主取，而不是自己用 frame_count 算。
        double t = GetJPOVTime().elapsed_seconds;
        double a = 5.0 + 1.0 * std::sin(t * 0.3);
        double b = 4.0 + 1.0 * std::cos(t * 0.2);
        double delta = t * 0.5;

        double scale = 150.0;
        double cx = 320.0, cy = 180.0;

        const int kNumPoints = 1000;
        std::vector<jpov::Vec2f> vertices;
        vertices.reserve(kNumPoints);

        for (int i = 0; i < kNumPoints; ++i) {
            double theta = 2.0 * M_PI * i / (kNumPoints - 1);
            double x = cx + scale * std::cos(a * theta + delta) * std::cos(theta);
            double y = cy + scale * std::sin(b * theta) * std::sin(theta);
            vertices.emplace_back(static_cast<float>(x), static_cast<float>(y));
        }

        float line_width = 9.0f + 36.0f * (0.5f + 0.5f * std::sin(t * 0.5f));
        jpov::Color color;
        color.r = 0.5f + 0.5f * std::sin(t * 0.7f);
        color.g = 0.5f + 0.5f * std::sin(t * 0.5f + 2.1f);
        color.b = 0.5f + 0.5f * std::sin(t * 0.3f + 4.2f);
        color.a = 1.0f;

        cmds->DrawPolyline(vertices, color, line_width);
    }
};

int main() {
    JPOV::Config cfg;
    cfg.title    = "JPOV Polyline Verify";
    cfg.headless = true;

    jpov::WindowInfo winfo;
    winfo.width  = 640.0f;
    winfo.height = 360.0f;

    jpov::InputSnapshot input{};

    int64_t frames[] = {50, 150, 300};
    for (int64_t f : frames) {
        PolylineDemo app(cfg);
        app.Init();

        char label[32];
        std::snprintf(label, sizeof(label), "f%03lld", static_cast<long long>(f));
        std::string outpath = jpov::GetOutputDir() + "jpov_polyline_verify/frame_" + label + ".png";
        // 显式授时：帧号 + 固定 0.02 s/帧（不再需要劫持 frame_count 的子类）。
        jpov::FrameTime time = JPOV::DefaultZeroFrameTime();
        time.frame_index = f;
        time.dt_seconds = 0.02;
        time.elapsed_seconds = static_cast<double>(f) * 0.02;
        app.RunOnce(time, input, winfo, outpath.c_str());
        app.Finalize();
        LOG(INFO) << "Captured frame " << f << " → " << outpath;
    }

    LOG(INFO) << "All captures done.";
    return 0;
}
