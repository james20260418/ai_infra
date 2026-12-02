// JPOV SSR hint 细化（"喷雾"）—— 纯数学部分（GL-free，可单测）。
//
// 设计：docs/jpov_ssr_hint_design.md（术语、算法、已知边界都在那）。
// GLSL 侧：src/ssr/ssr_hint_glsl.h —— 与本文件**逐字同式**，改一处必须改两处。
//
// 这里只有四件与 GL 无关的事：
//   ① P 核索引（4 个 SSR texel 的下标，与硬件双线性**同一组选点**）
//   ② 圆盘 ∩ 射线 ⇒ s 区间（闭式）
//   ③ ≤4 条 s 区间的排序 + 合并
//   ④ spread → alpha 的置信度曲线
// 这四件恰好是"最容易算错、又最容易单测"的部分；DDA 与取色留在着色器里。

#ifndef JPOV_SRC_SSR_SSR_HINT_MATH_H_
#define JPOV_SRC_SSR_SSR_HINT_MATH_H_

#include <algorithm>
#include <cmath>

namespace jpov {

// 最多几个 P 核 / 几条 s 区间（2×2）。
inline constexpr int kHintMaxKernels = 4;

// Q 盘半径（**全分辨率像素**）= r（单位 SSR texel）× N。
// Pre-condition: radius_texels > 0、scale ≥ 1（调用方校验）。
inline float HintDiskRadiusPx(float radius_texels, int scale) {
    return radius_texels * static_cast<float>(std::max(1, scale));
}

// ── ① P 核索引 ───────────────────────────────────────────────────────────
//
// 全分辨率像素中心 p（= gl_FragCoord，含 +0.5）在 SSR texel 单位里的坐标 q = p / N；
// texel 中心在 k + 0.5 ⇒ 周围 4 个 texel = floor(q − 0.5) + {0,1}²。
// 这与硬件双线性的选点**完全一致**（所以"升采样看的 4 个样本"就是"喷雾用的 4 个代表"）。
struct HintKernelIndex {
    int i0 = 0;
    int j0 = 0;
};

inline HintKernelIndex HintKernelIndices(float p_x, float p_y, int scale) {
    const float inv = 1.0f / static_cast<float>(std::max(1, scale));
    HintKernelIndex k;
    k.i0 = static_cast<int>(std::floor(p_x * inv - 0.5f));
    k.j0 = static_cast<int>(std::floor(p_y * inv - 0.5f));
    return k;
}

// 单个核的下标（clamp 到 [0, n−1]）：i,j ∈ {0,1}。
inline int HintKernelCoord(int i0, int offset, int n) {
    return std::min(std::max(i0 + offset, 0), std::max(n - 1, 0));
}

// ── ② 圆盘 ∩ 射线 ────────────────────────────────────────────────────────
//
// 射线：s0 + dir·s，s ∈ [0, span]，dir 是**单位**方向；圆盘：圆心 c、半径 r。
// 返回 false = 相离 / 相切 / 与 [0, span] 无交集。
struct HintSpan {
    float lo = 0.0f;
    float hi = 0.0f;
};

inline bool HintDiskSpan(float s0_x, float s0_y, float dir_x, float dir_y, float span,
                         float c_x, float c_y, float radius, HintSpan* out /*output*/) {
    const float dx = c_x - s0_x;
    const float dy = c_y - s0_y;
    const float t = dx * dir_x + dy * dir_y;
    const float h2 = dx * dx + dy * dy - t * t;
    const float r2 = radius * radius;
    // 取反写：NaN 也走 false。
    if (!(h2 < r2)) {
        return false;
    }
    const float h = std::sqrt(r2 - h2);
    const float lo = std::max(t - h, 0.0f);
    const float hi = std::min(t + h, span);
    if (!(hi > lo)) {
        return false;
    }
    out->lo = lo;
    out->hi = hi;
    return true;
}

// ── ③ 排序 + 合并 ────────────────────────────────────────────────────────
//
// 重叠或"间隙 ≤ gap"的相邻区间合并成一条（同一面在两块盘之间被切两段时不必重新进 DDA）。
// 返回合并后的条数（≤ n）。
inline int HintMergeSpans(const HintSpan* in, int n, float gap, HintSpan* out /*output*/) {
    if (n <= 0) {
        return 0;
    }
    HintSpan sorted[kHintMaxKernels];
    const int cnt = std::min(n, kHintMaxKernels);
    for (int i = 0; i < cnt; ++i) {
        sorted[i] = in[i];
    }
    // n ≤ 4：插入排序，无动态分配（着色器里也是同一份写法）。
    for (int i = 1; i < cnt; ++i) {
        const HintSpan key = sorted[i];
        int j = i - 1;
        while (j >= 0 && sorted[j].lo > key.lo) {
            sorted[j + 1] = sorted[j];
            --j;
        }
        sorted[j + 1] = key;
    }
    int m = 0;
    for (int i = 0; i < cnt; ++i) {
        if (m > 0 && sorted[i].lo <= out[m - 1].hi + gap) {
            out[m - 1].hi = std::max(out[m - 1].hi, sorted[i].hi);
        } else {
            out[m] = sorted[i];
            ++m;
        }
    }
    return m;
}

// ── ④ spread → alpha ─────────────────────────────────────────────────────
//
// spread = 4 个 Q 的最大两两距离（**全分辨率像素**），它是局部 dQ/dp 的实测值：
// 越陡 ⇒ 任何固定半径越不可信 ⇒ 淡出（软掩码，压住相机运动时的整块跳变）。
// fade_ratio ≤ 0 ⇒ 关闭（alpha 恒 1）。radius 是 Q 盘半径 ρ。
inline float HintSpreadAlpha(float spread_px, float radius_px, float fade_ratio) {
    if (!(fade_ratio > 0.0f) || !(radius_px > 0.0f)) {
        return 1.0f;
    }
    const float lo = radius_px;
    const float hi = fade_ratio * radius_px;
    if (spread_px <= lo) {
        return 1.0f;
    }
    if (spread_px >= hi) {
        return 0.0f;
    }
    // smoothstep(lo, hi, x)
    const float t = (spread_px - lo) / (hi - lo);
    return 1.0f - t * t * (3.0f - 2.0f * t);
}

}  // namespace jpov

#endif  // JPOV_SRC_SSR_SSR_HINT_MATH_H_
