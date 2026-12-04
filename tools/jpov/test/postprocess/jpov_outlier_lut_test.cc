// JPOV postprocess — 离群点（坏点）LUT 的行为锚点 test（headless 渲染）
//
// 目标：验证 GPU 那一趟与 CPU 决策表**逐像素一致**，且只动该动的像素。
//
// 为什么要「CPU 参考实现 + 逐像素比对」而不是只断言"有变化"：
//   shader 里最容易错的地方是 **判据与表的口径不一致**（luma 权重、MAD 的 9 元口径、
//   tol 的 floor、邻域位序），这类错误"画面看起来还行"但修错了像素。所以测试里按
//   头文件的定义**重新实现一遍**判据，在 off 图上算出「哪些像素应该被修」，再要求：
//     · CPU 说不动（α=0）的像素 ⇒ GPU 输出**逐字节**等于 off；
//     · CPU 说修（α=255）的像素 ⇒ GPU 输出**必须变**（≥90%，留 1 LSB 混合的余量）。
//
// 场景：深色背景 + 一堆随机位置的小亮三角（种子固定）。三角尺寸刻意做到亚像素级
// ⇒ 渲染出来是**孤立单像素亮点**，正好是本 pass 要处理的对象。

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include <glog/logging.h>

#include "third_party/stb/stb_image.h"

#include "tools/common/utils.h"
#include "tools/jpov/include/jpov/jpov.h"

namespace {

constexpr int kWidth = 640;
constexpr int kHeight = 360;

// 与 shader 的 kLumaWeights 一致（Rec.709 亮度）。
constexpr float kLumaR = 0.2126f;
constexpr float kLumaG = 0.7152f;
constexpr float kLumaB = 0.0722f;

// 本 test 显式用这一组参数渲染（同时写进 cfg 与 CPU 参考，两处必须同步改）。
constexpr float kMadK = 3.0f;
constexpr float kLumaFloor = 0.04f;

float Median9(std::array<float, 9> v) {
    std::sort(v.begin(), v.end());
    return v[4];
}

// CPU 参考：给定 8 位 RGB 图与像素坐标，返回该像素的修复强度 α（0 或 255）。
// 采样越界时按 CLAMP_TO_EDGE 处理（与 GPU 纹理 wrap 设置一致）。
unsigned char ReferenceAlpha(const std::vector<unsigned char>& rgb, int w, int h, int x, int y) {
    // 邻域顺序（顺时针自北）与 shader 的 taps[0..7] 一致；本表只依赖 popcount，
    // 顺序不影响结果，但保持同构便于以后加"形态"规则时直接对比。
    const int dx[8] = {0, 1, 1, 1, 0, -1, -1, -1};
    const int dy[8] = {1, 1, 0, -1, -1, -1, 0, 1};

    std::array<float, 9> luma{};
    auto sample_luma = [&](int sx, int sy) -> float {
        const int cx = std::min(std::max(sx, 0), w - 1);
        const int cy = std::min(std::max(sy, 0), h - 1);
        const size_t base = static_cast<size_t>(cy) * w + cx;
        const float r = static_cast<float>(rgb[base * 3 + 0]) / 255.0f;
        const float g = static_cast<float>(rgb[base * 3 + 1]) / 255.0f;
        const float b = static_cast<float>(rgb[base * 3 + 2]) / 255.0f;
        return kLumaR * r + kLumaG * g + kLumaB * b;
    };

    for (int i = 0; i < 8; ++i) {
        luma[i] = sample_luma(x + dx[i], y + dy[i]);
    }
    luma[8] = sample_luma(x, y);

    const float med = Median9(luma);
    std::array<float, 9> dev{};
    for (int i = 0; i < 9; ++i) {
        dev[i] = std::fabs(luma[i] - med);
    }
    const float mad = Median9(dev);
    const float tol = std::max(kMadK * 1.4826f * mad, kLumaFloor);

    int outliers = 0;
    for (int i = 0; i < 8; ++i) {
        if (dev[i] > tol) {
            ++outliers;
        }
    }
    const bool center_is_outlier = dev[8] > tol;

    // 与 outlier_lut_table.h 的策略一致：中心离群 + 至多 1 个邻居离群 ⇒ 全强度。
    if (center_is_outlier && outliers <= 1) {
        return 255;
    }
    return 0;
}

class OutlierLutApp : public JPOV {
public:
    using JPOV::JPOV;

    void SetOutlierLut(bool on) { outlier_lut_on_ = on; }

    void OneIteration(int64_t,
                      const jpov::InputSnapshot&,
                      const jpov::WindowInfo&,
                      jpov::RenderCommandList* cmds) override {
        cmds->camera.fbo_3d_width_  = static_cast<float>(kWidth);
        cmds->camera.fbo_3d_height_ = static_cast<float>(kHeight);
        cmds->camera.position = {0.0f, 0.0f, 3.0f};
        cmds->camera.target   = {0.0f, 0.0f, 0.0f};
        cmds->tone_mapping = true;
        cmds->srgb_encode = true;

        if (outlier_lut_on_) {
            jpov::OutlierLutConfig cfg;
            cfg.enabled = true;
            cfg.mad_k = kMadK;
            cfg.luma_floor = kLumaFloor;
            cfg.strength = 1.0f;
            cmds->outlier_lut = cfg;
        }

        // 背景：深灰大三角（盖满视口，z 略靠后）。
        const jpov::Color bg = {0.05f, 0.05f, 0.06f, 1.0f};
        cmds->DrawTriangle3D({-3.0f, -3.0f, -0.5f}, {3.0f, -3.0f, -0.5f}, {0.0f, 3.0f, -0.5f}, bg);

        // 亚像素亮三角：固定种子的线性同余，位置/尺寸都确定 ⇒ 每次渲染同一张图。
        const jpov::Color dot = {0.9f, 0.9f, 0.9f, 1.0f};
        unsigned int seed = 12345u;
        auto next = [&seed]() -> float {
            seed = seed * 1664525u + 1013904223u;
            return static_cast<float>((seed >> 8) & 0xFFFF) / 65535.0f;
        };
        for (int i = 0; i < 80; ++i) {
            const float cx = next() * 1.8f - 0.9f;
            const float cy = next() * 1.0f - 0.5f;
            const float s = 0.008f;
            cmds->DrawTriangle3D({cx - s, cy - s, 0.0f},
                                 {cx + s, cy - s, 0.0f},
                                 {cx, cy + s, 0.0f}, dot);
        }
    }

private:
    bool outlier_lut_on_ = false;
};

bool RenderOne(OutlierLutApp* app, const std::string& outpath, bool on,
               int* w, int* h, std::vector<unsigned char>* px /*output*/) {
    app->SetOutlierLut(on);
    jpov::WindowInfo winfo;
    winfo.width  = static_cast<float>(kWidth);
    winfo.height = static_cast<float>(kHeight);
    jpov::InputSnapshot input{};
    app->RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, outpath.c_str());

    int req = 3;
    unsigned char* p = stbi_load(outpath.c_str(), w, h, &req, 3);
    if (!p) {
        LOG(ERROR) << "Failed to load rendered " << outpath;
        return false;
    }
    px->assign(p, p + static_cast<size_t>(*w) * (*h) * 3);
    stbi_image_free(p);
    return true;
}

}  // namespace

int main() {
    const std::string outdir = jpov::GetOutputDir() + "jpov_outlier_lut_test/";
    std::system(("mkdir -p " + outdir).c_str());

    JPOV::Config cfg;
    cfg.title = "OutlierLut Test";
    cfg.headless = true;
    OutlierLutApp app(cfg);
    app.Init();

    int w = 0, h = 0, w2 = 0, h2 = 0;
    std::vector<unsigned char> off_px, on_px, on_px2;
    CHECK(RenderOne(&app, outdir + "off.png", false, &w, &h, &off_px));
    CHECK(RenderOne(&app, outdir + "on.png",  true,  &w, &h, &on_px));
    CHECK(RenderOne(&app, outdir + "on2.png", true,  &w2, &h2, &on_px2));
    app.Finalize();

    CHECK_EQ(w, w2);
    CHECK_EQ(h, h2);
    CHECK_EQ(w, kWidth);
    CHECK_EQ(h, kHeight);
    const int npix = w * h;

    // ---- 确定性 ----
    CHECK(on_px == on_px2) << "OutlierLut 输出不确定（两次 on 渲染不同）";
    LOG(INFO) << "PASS: 输出确定性（两次 on 逐字节一致）";

    // ---- CPU 参考：算出「应该被修」的像素集合 ----
    std::vector<unsigned char> expect_repair(npix, 0);
    int predicted = 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (ReferenceAlpha(off_px, w, h, x, y) != 0) {
                expect_repair[y * w + x] = 1;
                ++predicted;
            }
        }
    }
    CHECK_GT(predicted, 10)
        << "场景里只有 " << predicted << " 个孤立坏点，测试样本太少（检查三角尺寸）";
    CHECK_LT(predicted, npix / 100)
        << "预测应修的像素 " << predicted << " 超过 1%，sample 已不是\"孤立坏点\"场景";
    LOG(INFO) << "CPU 参考预测应修像素: " << predicted;

    // ---- 逐像素比对 ----
    int repaired = 0;        // 预测修 + 实际变了
    int repaired_miss = 0;   // 预测修 + 实际没变
    int untouched_changed = 0;  // 预测不动 + 实际变了（**最严重**）
    int untouched_total = 0;
    for (int i = 0; i < npix; ++i) {
        const bool changed = (off_px[i * 3 + 0] != on_px[i * 3 + 0]) ||
                             (off_px[i * 3 + 1] != on_px[i * 3 + 1]) ||
                             (off_px[i * 3 + 2] != on_px[i * 3 + 2]);
        if (expect_repair[i] != 0) {
            if (changed) {
                ++repaired;
            } else {
                ++repaired_miss;
            }
        } else {
            ++untouched_total;
            if (changed) {
                ++untouched_changed;
            }
        }
    }

    // 防"空测"：不应动的像素必须占绝大多数，否则 untouched_changed==0 是废话。
    CHECK_GT(untouched_total, npix / 2)
        << "不应动的像素只有 " << untouched_total << "/" << npix << "，判据异常";
    CHECK_EQ(untouched_changed, 0)
        << untouched_changed << " 个「CPU 判定不该动」的像素被修改"
           "（判据与表口径不一致，或修复越界）";
    LOG(INFO) << "PASS: " << untouched_total << " 个不应动的像素逐字节不变";

    const double hit_rate = static_cast<double>(repaired) / static_cast<double>(predicted);
    CHECK_GE(hit_rate, 0.90)
        << "预测应修的像素只有 " << repaired << "/" << predicted
        << " 真的变了（" << hit_rate * 100.0 << "%），低于 90%";
    LOG(INFO) << "PASS: 预测应修像素命中 " << repaired << "/" << predicted
              << "（" << hit_rate * 100.0 << "%），未命中 " << repaired_miss
              << "（允许 1 LSB 混合残差）";

    LOG(INFO) << "TEST PASSED: OutlierLut 生效、只动离群中心、GPU 与 CPU 判据一致";
    return 0;
}
