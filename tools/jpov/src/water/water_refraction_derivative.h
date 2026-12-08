// JPOV 水下折射的「水面法线扰动导数」模型（GL-free CPU 参考）
//
// 模型（Danis 2026-12-08 定）：以**平整水面**为基准 —— 法线朝上（N = +Y）时
// 不做任何采样偏移；N 有扰动 ε = N − (0,1,0) 时，背景采样 uv 的偏移是
//     Δuv = (∂uv/∂N) · ε
// 这个导数必须来自「水平面 + 完美物理」，不是拍一个系数。
//
// ── 推导（一阶；单位向量；相机基满足 right × up = −fwd）────────────────────
// 记 rd = 相机→水面的单位视线，N0 = (0,1,0) 平整法线，n = 水的折射率，η = 1/n。
//   c_i = −rd·N0                        入射角余弦（相对 N0）
//   c_t = √(1 − (1 − c_i²)/n²)          折射角余弦（Snell：sin_i = n·sin_t）
//   T0  = η·rd + (η·c_i − c_t)·N0       平整水面的折射方向（refract() 的展开式）
//
// ① 折射方向对法线的导数。记 a = η·c_i − c_t，N = N0 + ε（ε ⊥ N0，一阶已单位）：
//       dT/dε = a · [ ε + (ε·rd)/(n·c_t) · N0 ]
//    第二项来自入射角随 N 变化（dc_i = −ε·rd；dc_t = (η²·c_i/c_t)·dc_i）。
//    可以验证 dT ⊥ T0 ⇒ 一阶不破坏单位性。
//
// ② 背景点位移。s0 = 从水面点 P 到背景点 B 的**折射路径长度**。设背景面法向 Ng
//    （朝水面一侧，单位；水平池底就是 N0），B 在该面上 ⇒ 沿 T0 走多远才到：
//       s0 = L_view · (rd·Ng) / (T0·Ng)
//    L_view = 视轴水下段长度 = (solid_z − water_z) / (rd·fwd)（视轴深度差 ÷ 夹角余弦）。
//    （Ng = N0 时退化成熟悉的 L_view·c_i/c_t。）
//    法线扰动后 B' = P + s'·T(N)，两点都在该背景面上 ⇒ 一阶：
//       dQ = s0 · [ dT − (dT·Ng)/(T0·Ng) · T0 ]
//    括号里的第二项是「沿背景面滑移」：光程变长/变短会把点沿 T0 推出去。
//    ⚠️ 它**依赖 Ng**：水平池底只占 y 向误差的 15~20%，但 30° 斜壁 / 竖壁用 N0 顶替
//       Ng 时误差分别是 18% / 38%（test/water:water_refraction_derivative_test 钉住）。
//       背景是天空（无实心）时本模型不适用 ⇒ 调用方直接判无效。
//
// ③ 投影。雅可比必须取在**背景点 B**处，不是当前像素处：透视缩短项与 B 偏离画面
//    中心的程度成正比，用像素自己的 ndc 会让 y 项差一个数量级（实测 7.4 px → 0.16 px）。
//       X_B  = t_water·rd + s0·T0          相机 → B 的向量（t_water = 水面的射线参数）
//       z_q  = X_B·fwd
//       ndc_B = ( X_B·right/(z_q·tan_h·aspect), X_B·up/(z_q·tan_h) )
//       Δpx   = f_px · [ (dQ·axis) − ndc_B·(tan_h·[aspect,1])·(dQ·fwd) ] / z_q
//       其中 f_px = 0.5·viewport_h/tan_h（1 单位的世界长度在 z=1 处的像素数）
//
// ── 验证 ─────────────────────────────────────────────────────────────────
// test/water:water_refraction_derivative_test 与「用 N 做完整 refract + 与水平池底
// 求交 + 投影」的暴力解对拍：tilt ≤ 0.5° 相对误差 < 0.5%，1° < 1.5%（差值 O(ε²)）。
//
// ⚠️ 模型假设：① 水面平整是基准；② 水下背景按水平面处理；③ 只保留一阶项。
//    GLSL 同源实现：water_skin_v2_shader.h 的 RefractionOffsetPx()（改一处必须改另一处）。

#ifndef JPOV_SRC_WATER_WATER_REFRACTION_DERIVATIVE_H_
#define JPOV_SRC_WATER_WATER_REFRACTION_DERIVATIVE_H_

#include <cmath>

#include "tools/jpov/interface/geom.h"

namespace jpov {
namespace water {

struct WaterRefractionDerivInput {
    Vec3f ray;                                  // 单位：相机 → 水面
    Vec3f normal;                               // 扰动后的水面法线（单位）
    Vec3f cam_right, cam_up, cam_fwd;           // 相机基（单位、已正交化）
    float tan_half_fov_y = 1.0f;                // tan(fov_y/2)
    float aspect = 1.0f;                        // 宽/高
    float viewport_h = 1.0f;                    // 3D 目标高度（像素）
    float ior = 1.333f;                         // 水折射率 n ≥ 1
    float water_t = 0.0f;                       // 相机到水面点的射线参数（米）
    float water_z = 0.0f;                       // 水面点的视轴深度（米）
    float solid_z = 0.0f;                       // 该像素水下实心背景的视轴深度（米）
    Vec3f solid_normal;                         // 实心背景的法向（单位，朝水面一侧）
    bool has_solid = false;                     // false = 背景是天空（无可采样的水下实心）
};

struct WaterRefractionDerivResult {
    float x_px = 0.0f;   // 像素偏移（x 向 + = 屏幕右）
    float y_px = 0.0f;   // 像素偏移（y 向 + = 屏幕上）
    bool valid = false;  // false ⇒ 本像素不偏移（退化为未折射采样）
};

// 计算一个像素的背景采样偏移。所有量都在同一套世界/视空间坐标里，单位米。
// Pre-condition: 各输入已按字段注释填好（ray/normal 单位化）。
inline WaterRefractionDerivResult ComputeWaterRefractionOffsetPx(
    const WaterRefractionDerivInput& in) {
    WaterRefractionDerivResult out;
    const Vec3f up = Vec3f(0.0f, 1.0f, 0.0f);
    const float n = in.ior;
    if (!(n > 1.0f) || !(in.tan_half_fov_y > 0.0f) || !(in.viewport_h > 0.0f)) {
        return out;
    }
    // ① 入射/折射角。rd 朝下才有水下背景。
    const float c_i = -in.ray.Dot(up);
    if (!(c_i > 1.0e-4f)) {
        return out;
    }
    const float k = 1.0f - (1.0f - c_i * c_i) / (n * n);
    if (!(k > 1.0e-6f)) {
        return out;
    }
    const float c_t = std::sqrt(k);
    const float a = c_i / n - c_t;
    const Vec3f t0 = in.ray * (1.0f / n) + up * a;

    // ② 折射方向对法线的一阶导数（ε = N − N0，切向）。
    const Vec3f eps = in.normal - up;
    Vec3f dt = (eps + up * (eps.Dot(in.ray) / (n * c_t))) * a;

    const float fwd_dot = in.ray.Dot(in.cam_fwd);
    if (!(fwd_dot > 1.0e-4f)) {
        return out;
    }
    if (!in.has_solid || !(in.solid_z > in.water_z)) {
        return out;   // 背景是天空 / 水面在背景之后：没有「透过水看到的水下实心」
    }
    // ③ 水下折射光程 + 沿背景面的滑移。
    //    法向的「朝哪一侧」没有物理意义（和 refract 一样统一翻到入射侧）。
    Vec3f ng = in.solid_normal;
    if (!(ng.Sqr() > 0.5f)) {
        return out;   // 法向没填/退化：宁可不动，也不要算一个错的位移
    }
    ng.Normalize();
    if (ng.Dot(in.ray) > 0.0f) {
        ng = ng * -1.0f;
    }
    const float t0_ng = t0.Dot(ng);
    if (!(std::fabs(t0_ng) > 0.15f)) {
        return out;   // 背景面几乎与折射射线平行：交点对法向极敏感，本模型不适用
    }
    const float l_view = (in.solid_z - in.water_z) / fwd_dot;
    const float s0 = l_view * (in.ray.Dot(ng)) / t0_ng;
    const Vec3f dq = (dt - t0 * (dt.Dot(ng) / t0_ng)) * s0;
    if (!(s0 > 0.0f)) {
        return out;
    }

    // ④ 在背景点 B 处求投影雅可比。
    const Vec3f xb = in.ray * in.water_t + t0 * s0;
    const float z_q = xb.Dot(in.cam_fwd);
    if (!(z_q > 1.0e-3f)) {
        return out;
    }
    const float tan_h = in.tan_half_fov_y;
    const float ndc_x = xb.Dot(in.cam_right) / (z_q * tan_h * in.aspect);
    const float ndc_y = xb.Dot(in.cam_up) / (z_q * tan_h);
    const float f_px = 0.5f * in.viewport_h / tan_h;
    const float dq_fwd = dq.Dot(in.cam_fwd);
    out.x_px = f_px * (dq.Dot(in.cam_right) - ndc_x * tan_h * in.aspect * dq_fwd) / z_q;
    out.y_px = f_px * (dq.Dot(in.cam_up) - ndc_y * tan_h * dq_fwd) / z_q;
    out.valid = true;
    return out;
}

}  // namespace water
}  // namespace jpov

#endif  // JPOV_SRC_WATER_WATER_REFRACTION_DERIVATIVE_H_
