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
// ② 背景点位移。s0 = 从水面点 P 到背景点 B 的**折射路径长度**。本版把背景当
//    **水平面**（池底）：
//       s0 = L_view · c_i / c_t，L_view = (solid_z − water_z)/(rd·fwd)（视轴水下段）
//    B = P + s0·T0；法线扰动后 B' = P + s'·T(N)，两点都在水平池底上 ⇒ 一阶：
//       dQ = s0 · [ dT + (dT·N0)/c_t · T0 ]
//    括号里的第二项是「沿池底滑移」：光程变长/变短会把点沿 T0 推出去。
//    这一项在屏幕 y 上能占 15%~20%，不能丢。
//
//    ⚠️ 历史记录（2026-12-08，Danis 拍板撤回）：试过把背景面法向 Ng 也纳入
//       s0 = L_view·(rd·Ng)/(T0·Ng)、dQ = s0·[dT − (dT·Ng)/(T0·Ng)·T0]。
//       数学上对（暴力解对拍：30° 斜壁 18% → 0.1%，竖壁 38% → 0.7%），但屏幕空间
//       从深度缓冲重建的 Ng 在物体轮廓处不可信，实测画面更脏 ⇒ 保留单一水平面假设。
//       将来若有了可信的 Ng 来源（法线 prepass / 段推进），这两行就是正确的推广式。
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
// ⚠️ **2026-12-10 起渲染重新消费本模型**（之前两周试过「拿法线直接做视差偏移」的
//    替代实现，实测更脏，已回退）：
//    water_skin_v2_shader.h 的 RefractionOffsetPx() 就是这里的 GLSL 版（含 10 m 光程
//    上限与 32 px 位移上限两个夹断，两个夹断都是 **0 = 不限制**）。
//    **改一处必须改另一处**，并由 test/water:water_refraction_derivative_test 与暴力解对拍兜底。

#ifndef JPOV_SRC_WATER_WATER_REFRACTION_DERIVATIVE_H_
#define JPOV_SRC_WATER_WATER_REFRACTION_DERIVATIVE_H_

#include <algorithm>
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
    bool has_solid = false;                     // false = 背景是天空（GLSL 侧按 uFar 计）
    float sky_solid_z = 0.0f;                   // !has_solid 时当作实心的深度（GLSL: uFar；<=0 = 不参与）
    // 两个夹断，与 GLSL 的 uRefrMaxPathM / uRefrMaxOffsetPx 同义（>0 才生效）。
    float max_path_m = 0.0f;                    // 光程上限（米）
    float max_offset_px = 0.0f;                 // 位移像素上限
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
    // 背景是天空（far）时按 sky_solid_z 计（GLSL 侧是 uFar）——与「far 一视同仁」一致。
    const float solid_z = in.has_solid ? in.solid_z : in.sky_solid_z;
    if (!(solid_z > in.water_z)) {
        return out;   // 无实心（sky_solid_z 未给）/ 水面在背景之后
    }
    // ③ 水下折射光程 + 沿水平池底的滑移。
    //    光程上限与 GLSL 同义：far 背景不会把位移放大到几十上百像素。
    float l_view = (solid_z - in.water_z) / fwd_dot;
    if (in.max_path_m > 0.0f) {
        l_view = std::min(l_view, in.max_path_m);
    }
    const float s0 = l_view * (c_i / c_t);
    const Vec3f dq = (dt + t0 * (dt.Dot(up) / c_t)) * s0;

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
    // 位移像素上限（方向不变），与 GLSL uRefrMaxOffsetPx 同义。
    if (in.max_offset_px > 0.0f) {
        const float m = std::sqrt(out.x_px * out.x_px + out.y_px * out.y_px);
        if (m > in.max_offset_px) {
            const float s = in.max_offset_px / m;
            out.x_px *= s;
            out.y_px *= s;
        }
    }
    out.valid = true;
    return out;
}

}  // namespace water
}  // namespace jpov

#endif  // JPOV_SRC_WATER_WATER_REFRACTION_DERIVATIVE_H_
