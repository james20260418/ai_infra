// JPOV 掩码逃逸场 L1 的耗时基线（只记录，不设阈值）。
//
// 1280×720、固定结构化掩码、100 帧，每帧 12 趟全屏。计时口径：
//   · 每帧前后各一次 glFinish，把 GPU 上的 12 趟算进该帧；
//   · 前 5 帧热身（首帧含资源建立与 shader 编译），不计入均值；
//   · 报告 mean / median / p95 / min / max，输出走 std::cout（bazel test 默认显示）。
//
// 为什么不在这个 target 里断言耗时：llvmpipe 的绝对毫秒依赖宿主 CPU 与核数，
// 任何阈值都会变成 CI 噪音。数值写进 PR 报告，只作趋势参考。

#define GL_GLEXT_PROTOTYPES

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <random>
#include <vector>

#include <GL/gl.h>
#include <GL/glext.h>

#include <gtest/gtest.h>

#include "tools/jpov/test/escape_field/escape_field_test_masks.h"
#include "tools/jpov/test/escape_field/mask_escape_field_l1_gpu_harness.h"

namespace {

using jpov::escape_field_test::Fixture;
using jpov::escape_field_test::MakeStructuredMask;

double NowMs() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration<double, std::milli>(now).count();
}

TEST(MaskEscapeFieldL1GpuBench, 720pFrameCost) {
    const int w = 1280;
    const int h = 720;
    const int kFrames = 100;
    const int kWarmupFrames = 5;
    const int cap = 63;

    Fixture f;
    f.Setup();
    std::mt19937 rng(20261214u);
    const std::vector<uint8_t> mask = MakeStructuredMask(w, h, /*variant=*/1, &rng);
    const unsigned int mask_tex = f.TrackMask(mask, w, h);
    while (glGetError() != GL_NO_ERROR) {
    }

    for (int i = 0; i < kWarmupFrames; ++i) {
        f.field.Draw(mask_tex, w, h, /*cap=*/cap);
    }
    glFinish();
    ASSERT_EQ(glGetError(), GL_NO_ERROR);

    std::vector<double> frame_ms;
    frame_ms.reserve(kFrames);
    for (int i = 0; i < kFrames; ++i) {
        glFinish();
        const double t0 = NowMs();
        f.field.Draw(mask_tex, w, h, /*cap=*/cap);
        glFinish();
        frame_ms.push_back(NowMs() - t0);
    }
    ASSERT_EQ(glGetError(), GL_NO_ERROR);

    double sum = 0.0;
    for (double ms : frame_ms) {
        sum += ms;
    }
    const double mean = sum / static_cast<double>(frame_ms.size());
    std::vector<double> sorted = frame_ms;
    std::sort(sorted.begin(), sorted.end());
    const double median = sorted[sorted.size() / 2];
    const double p95 = sorted[(sorted.size() * 95) / 100];
    const double min_ms = sorted.front();
    const double max_ms = sorted.back();

    std::cout << std::fixed << std::setprecision(2)
              << "[bench] escape_field_l1 " << w << "x" << h << " cap=" << cap
              << " frames=" << kFrames << " passes=" << jpov::MaskEscapeFieldL1::kTotalPasses
              << "\n[bench] mean=" << mean << " ms  median=" << median << " ms  p95=" << p95
              << " ms  min=" << min_ms << " ms  max=" << max_ms << " ms" << std::endl;

    // 计时循环不碰场的内容，所以这里单独确认「量的是真实结果，不是一片 0」：
    // 这张掩码既有开口（局部 0），水区内部又必定远离任何空洞（0.5% 散点空洞把上限
    // 压到 ~34 px，仍远大于 8）。只做冒烟，数值正确性归 CPU 对拍 target。
    const std::vector<float> field = f.ReadField(w, h);
    const auto minmax = std::minmax_element(field.begin(), field.end());
    EXPECT_FLOAT_EQ(*minmax.first, 0.0f);
    EXPECT_GE(*minmax.second, 8.0f);
}

}  // namespace
