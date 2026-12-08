// JPOV 折射 uv 场的「抗折叠」限幅（GL-free CPU 参考）
//
// 背景（Danis 2026-12-08）：扭曲是「每个屏幕像素 → 背景采样点」的映射。若这个映射
// 局部折叠（Jacobian 行列式 ≤ 0），背景的同一块会被叠两次 ⇒ 镜像/重叠型重影。
// 这里给的是**逐像素缩放**：把位移 d 整体乘 s ∈ [0,1]，让局部 Jacobian 的行列式
// 不低于 kMinDet（不反转、不彻底压扁）。
//
// 映射：t(p) = p + d(p)（p、d 都是像素单位；t 是背景采样点）。
//   J = I + G，G = ∇d（2×2，逐像素由 dFdx/dFdy 得到）
//   det(J) = 1 + tr(G)·s + det(G)·s²      ← 对 s 是二次式（先把 d 乘 s 再求导）
// 求使 det ≥ kMinDet 的最大 s（二分不需要，闭式解）：
//   det(G)·s² + tr(G)·s + (1 − kMinDet) = 0
//   取**最小正根**；无正根 ⇒ s = 1（整个二次式都够大）。
// 退化（det(G)≈0）时退化成一次方程 s = −(1−kMinDet)/tr(G)（tr(G) < 0 才有解）。
//
// ⚠️ 这是**局部**限幅：它保证每个像素处不反转，但不构成全局单射的证明
//    （要做到全局单射得做一遍全屏归约求统一的 s，代价是全局削弱）。
//    实用上局部限幅能消掉绝大多数可见折叠，且不会把远处的效果一起削弱。
//
// 同源实现：water_refraction_warp.cc 的 kFsWarp（改一处必须改另一处），
// 由 test/water:water_refraction_derivative_test 的 NoFoldScale* 用例兜底。

#ifndef JPOV_SRC_WATER_WATER_REFRACTION_NOFOLD_H_
#define JPOV_SRC_WATER_WATER_REFRACTION_NOFOLD_H_

#include <cmath>

namespace jpov {
namespace water {

// Jacobian 行列式的下限：0.05 ≈ 面积压到 5% 就认为开始折叠。
// （0 = 允许压扁到一条线，负 = 允许镜像翻转 —— 两者都会出重影，所以取正的小值。）
inline constexpr float kNoFoldMinDet = 0.05f;

// 给定位移的梯度 G = [[gx_x, gx_y], [gy_x, gy_y]]（逐像素变化量），
// 返回应当乘到位移上的缩放 s ∈ [0, 1]。
inline float NoFoldScale(float gx_x, float gx_y, float gy_x, float gy_y) {
    const float tr = gx_x + gy_y;
    const float det = gx_x * gy_y - gx_y * gy_x;
    const float c = 1.0f - kNoFoldMinDet;   // > 0
    if (std::fabs(det) < 1.0e-6f) {
        // 退化：1 + tr·s = kMinDet ⇒ s = −c/tr（tr ≥ 0 时恒满足，s = 1）。
        if (tr < 0.0f) {
            return std::fmin(1.0f, std::fmax(0.0f, -c / tr));
        }
        return 1.0f;
    }
    const float disc = tr * tr - 4.0f * det * c;
    if (!(disc >= 0.0f)) {
        return 1.0f;   // 无实根 ⇒ 整条二次式都在 kMinDet 之上
    }
    const float sq = std::sqrt(disc);
    // 两根（按大小排好），取最小正根。
    const float r1 = (-tr - sq) / (2.0f * det);
    const float r2 = (-tr + sq) / (2.0f * det);
    const float lo = std::fmin(r1, r2);
    const float hi = std::fmax(r1, r2);
    float s = 1.0f;
    if (lo > 0.0f) {
        s = lo;
    } else if (hi > 0.0f) {
        s = hi;
    }
    return std::fmin(1.0f, std::fmax(0.0f, s));
}

}  // namespace water
}  // namespace jpov

#endif  // JPOV_SRC_WATER_WATER_REFRACTION_NOFOLD_H_
