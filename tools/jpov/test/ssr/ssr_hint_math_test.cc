// SSR hint 细化（"喷雾"）纯数学单测（GL-free）。
//
// 钉住四件事：P 核索引与硬件双线性**同一组选点**、圆盘∩射线的闭式、区间并集、spread→alpha。
// 每条都带负向对照 —— 去掉那个 +1 px 容差 / 把半径设 0，测试必须变红。

#include "tools/jpov/src/ssr/ssr_hint_math.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include <gtest/gtest.h>

namespace jpov {
namespace {

// ── ① 磁盘半径 ───────────────────────────────────────────────────────────

TEST(SsrHintMath, DiskRadiusScalesWithDownsample) {
    EXPECT_FLOAT_EQ(HintDiskRadiusPx(2.0f, 1), 2.0f);
    EXPECT_FLOAT_EQ(HintDiskRadiusPx(2.0f, 2), 4.0f);
    EXPECT_FLOAT_EQ(HintDiskRadiusPx(2.0f, 4), 8.0f);
    EXPECT_FLOAT_EQ(HintDiskRadiusPx(0.5f, 4), 2.0f);
}

// ── ② P 核索引 ───────────────────────────────────────────────────────────

// 覆盖不变量：返回的四个核（clamp 后）必须**包含**该像素所在的那个 SSR texel。
TEST(SsrHintMath, KernelIndicesAlwaysContainOwningTexel) {
    for (int scale = 1; scale <= 4; ++scale) {
        const int ssr_w = 40;
        // 全分辨率宽度 = ssr_w × scale；越界的后半段被 clamp 到最后一个 SSR texel。
        for (int px = 0; px < ssr_w * scale; ++px) {
            const float p = static_cast<float>(px) + 0.5f;  // gl_FragCoord 是像素中心
            const HintKernelIndex k = HintKernelIndices(p, 0.5f, scale);
            const int owner = std::min(px / scale, ssr_w - 1);  // 这个像素属于哪个 SSR texel
            bool covered = false;
            for (int i = 0; i < 2; ++i) {
                if (HintKernelCoord(k.i0, i, ssr_w) == owner) {
                    covered = true;
                }
            }
            EXPECT_TRUE(covered) << "scale=" << scale << " px=" << px << " owner=" << owner
                                 << " i0=" << k.i0;
        }
    }
}

// N = 1：4 个核退化成同一个 texel（q − 0.5 的小数部分为 0 ⇒ floor 正好是该格）。
TEST(SsrHintMath, KernelIndicesDegenerateAtScaleOne) {
    const HintKernelIndex k = HintKernelIndices(7.5f, 3.5f, 1);
    EXPECT_EQ(HintKernelCoord(k.i0, 0, 64), 7);
    EXPECT_EQ(HintKernelCoord(k.i0, 1, 64), 8);
    EXPECT_EQ(HintKernelCoord(k.j0, 0, 64), 3);
    EXPECT_EQ(HintKernelCoord(k.j0, 1, 64), 4);
}

// 边界：第一个像素的 i0 会是 −1，clamp 之后必须落在 [0, n−1]。
TEST(SsrHintMath, KernelIndicesClampAtEdges) {
    // 第一个像素：f = 0.5/2 − 0.5 = −0.25 ⇒ q0 = −1；两个 tap（−1 与 0）都夹到 0。
    // 这与硬件双线性的取点一致（边缘两个 tap 是同一个 texel，权重 (0.75, 0.25)）。
    const HintKernelIndex k = HintKernelIndices(0.5f, 0.5f, 2);
    EXPECT_EQ(HintKernelCoord(k.i0, 0, 8), 0);
    EXPECT_EQ(HintKernelCoord(k.i0, 1, 8), 0);
    const HintKernelIndex k_last = HintKernelIndices(15.5f, 15.5f, 2);
    EXPECT_EQ(HintKernelCoord(k_last.i0, 0, 8), 7);
    EXPECT_EQ(HintKernelCoord(k_last.i0, 1, 8), 7);
    EXPECT_EQ(HintKernelCoord(k_last.j0, 1, 8), 7);
}

// ── ③ 圆盘 ∩ 射线 ────────────────────────────────────────────────────────

TEST(SsrHintMath, DiskSpanBasic) {
    HintSpan s;
    // 圆心在正前方 5 px、半径 1 ⇒ [4, 6]。
    ASSERT_TRUE(HintDiskSpan(0.0f, 0.0f, 1.0f, 0.0f, 20.0f, 5.0f, 0.0f, 1.0f, &s));
    EXPECT_FLOAT_EQ(s.lo, 4.0f);
    EXPECT_FLOAT_EQ(s.hi, 6.0f);
}

TEST(SsrHintMath, DiskSpanClipsToRay) {
    HintSpan s;
    // 射线只有 3 px，圆盘在 5 px 处 ⇒ 无交集。
    EXPECT_FALSE(HintDiskSpan(0.0f, 0.0f, 1.0f, 0.0f, 3.0f, 5.0f, 0.0f, 1.0f, &s));
    // 半径 100 覆盖整条射线 ⇒ 夹到 [0, span]。
    ASSERT_TRUE(HintDiskSpan(0.0f, 0.0f, 1.0f, 0.0f, 10.0f, 5.0f, 0.0f, 100.0f, &s));
    EXPECT_FLOAT_EQ(s.lo, 0.0f);
    EXPECT_FLOAT_EQ(s.hi, 10.0f);
}

// 相切（h2 == r2）必须算"不相交"：取反写是为了让 NaN 一起走 false。
TEST(SsrHintMath, DiskSpanTangentIsMiss) {
    HintSpan s;
    EXPECT_FALSE(HintDiskSpan(0.0f, 0.0f, 1.0f, 0.0f, 20.0f, 5.0f, 1.0f, 1.0f, &s));
}

// 斜着穿：圆心 (3,4)、半径 1 ⇒ t=3、h2=16-9=7 > 1 ⇒ 不相交。
TEST(SsrHintMath, DiskSpanOffAxisMiss) {
    HintSpan s;
    EXPECT_FALSE(HintDiskSpan(0.0f, 0.0f, 1.0f, 0.0f, 20.0f, 3.0f, 4.0f, 1.0f, &s));
}

// 负向对照：半径 0 ⇒ 永远不相交（这条保证测试真的在用 radius）。
TEST(SsrHintMath, DiskSpanZeroRadiusNeverHits) {
    HintSpan s;
    EXPECT_FALSE(HintDiskSpan(0.0f, 0.0f, 1.0f, 0.0f, 20.0f, 5.0f, 0.0f, 0.0f, &s));
    EXPECT_FALSE(HintDiskSpan(0.0f, 0.0f, 1.0f, 0.0f, 20.0f, 0.0f, 0.0f, 0.0f, &s));
}

// ── ④ 区间排序 + 合并 ────────────────────────────────────────────────────

TEST(SsrHintMath, MergeEmptyAndSingle) {
    HintSpan out[kHintMaxKernels];
    EXPECT_EQ(HintMergeSpans(nullptr, 0, 1.0f, out), 0);
    const HintSpan one{3.0f, 7.0f};
    ASSERT_EQ(HintMergeSpans(&one, 1, 1.0f, out), 1);
    EXPECT_FLOAT_EQ(out[0].lo, 3.0f);
    EXPECT_FLOAT_EQ(out[0].hi, 7.0f);
}

TEST(SsrHintMath, MergeSortsAndJoins) {
    // 乱序 + 有重叠：[10,12] [0,2] [11,15] [3,4]；gap = 0.5 ⇒ 只有 10/11 那对合并。
    const HintSpan in[4] = {{10.0f, 12.0f}, {0.0f, 2.0f}, {11.0f, 15.0f}, {3.0f, 4.0f}};
    HintSpan out[kHintMaxKernels];
    const int n = HintMergeSpans(in, 4, 0.5f, out);
    ASSERT_EQ(n, 3);
    EXPECT_FLOAT_EQ(out[0].lo, 0.0f);
    EXPECT_FLOAT_EQ(out[0].hi, 2.0f);
    EXPECT_FLOAT_EQ(out[1].lo, 3.0f);
    EXPECT_FLOAT_EQ(out[1].hi, 4.0f);
    EXPECT_FLOAT_EQ(out[2].lo, 10.0f);
    EXPECT_FLOAT_EQ(out[2].hi, 15.0f);
}

// 间隙 0.5 在 gap = 1 时必须合并，在 gap = 0 时必须分开 ——
// 后者就是"把 +1 px 容差删掉"的负向对照。
TEST(SsrHintMath, MergeGapIsLoadBearing) {
    const HintSpan in[2] = {{0.0f, 2.0f}, {2.5f, 4.0f}};
    HintSpan out[kHintMaxKernels];
    EXPECT_EQ(HintMergeSpans(in, 2, 1.0f, out), 1);
    EXPECT_FLOAT_EQ(out[0].hi, 4.0f);
    EXPECT_EQ(HintMergeSpans(in, 2, 0.0f, out), 2);
}

TEST(SsrHintMath, MergeNested) {
    const HintSpan in[2] = {{0.0f, 10.0f}, {2.0f, 3.0f}};
    HintSpan out[kHintMaxKernels];
    ASSERT_EQ(HintMergeSpans(in, 2, 1.0f, out), 1);
    EXPECT_FLOAT_EQ(out[0].hi, 10.0f);
}

// ── ⑤ spread → alpha ─────────────────────────────────────────────────────

TEST(SsrHintMath, SpreadAlphaCurve) {
    const float rho = 4.0f;
    EXPECT_FLOAT_EQ(HintSpreadAlpha(0.0f, rho, 3.0f), 1.0f);
    EXPECT_FLOAT_EQ(HintSpreadAlpha(rho, rho, 3.0f), 1.0f);
    EXPECT_NEAR(HintSpreadAlpha(2.0f * rho, rho, 3.0f), 0.5f, 1.0e-6f);
    EXPECT_FLOAT_EQ(HintSpreadAlpha(3.0f * rho, rho, 3.0f), 0.0f);
    EXPECT_FLOAT_EQ(HintSpreadAlpha(100.0f, rho, 3.0f), 0.0f);
}

// 0 = 关闭（硬覆盖）⇒ 恒 1；退化半径也恒 1（不做除零）。
TEST(SsrHintMath, SpreadAlphaDisabled) {
    EXPECT_FLOAT_EQ(HintSpreadAlpha(1000.0f, 4.0f, 0.0f), 1.0f);
    EXPECT_FLOAT_EQ(HintSpreadAlpha(1000.0f, 0.0f, 3.0f), 1.0f);
}

// 单调不增：这条能挡住"把 smoothstep 的上下界写反"。
TEST(SsrHintMath, SpreadAlphaMonotone) {
    float prev = 1.0f;
    for (int i = 0; i <= 40; ++i) {
        const float spread = static_cast<float>(i) * 0.5f;
        const float a = HintSpreadAlpha(spread, 4.0f, 3.0f);
        EXPECT_LE(a, prev + 1.0e-6f) << "spread=" << spread;
        prev = a;
    }
}

}  // namespace
}  // namespace jpov
