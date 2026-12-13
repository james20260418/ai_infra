// JPOV WaterRefractionWarp —— 把「背景 HDR 的采样 uv」换成水皮写出的折射 uv。
//
// 定位（Danis 2026-12-08 实验）：不新设合成器，也不改原合成器的 L/T/介质/层；
// 在原合成器之前插一趟全屏 warp：
//   · 水皮 pass 的 att4 给出「这一像素的背景采样要偏移多少**屏幕像素**」
//     （xy = 偏移、z = 有效位；全 0 = 不偏移）；
//   · 这个偏移由 water_skin_v2_shader.h 的 RefractionOffsetPx() 按**法线扰动导数**
//     算出来（物理推导见 water_refraction_derivative.h）；
//   · mask（water_refraction_warp_mask.h）给出「哪些像素有资格扭曲」：
//     水皮覆盖 且 水皮z < 实心背景z（保守）；命中像素同样必须满足（否则采到的
//     不是水下实心 —— 天空/水上物体会被拉进水里）；
//   · 命中点的判定是**严格 texel DDA**（2026-12-11 Danis 定）：把「源像素 →
//     位移目标」当成屏幕空间的一条射线，与 mask 纹素的 box 边界逐格求交；射线
//     第一次 touch 到非 mask 纹素即止，取「不越界的最大长度」对应的 uv 采样。
//     取色只用 mask 纹素（非 mask 的双线性 tap 连颜色都不取、权重剔除后归一化），
//     因此扭曲后的采样本体永远不会引用 mask 外的像素；
//   · 本趟把背景色与背景深度都按这个 uv 采样，写成新的背景（其余像素原样复制）；
//   · 原合成器随后照旧就地 over（L + dst·T）。
// 因此 before/after 的差异**只来自背景采样位置**（以及跟着走的深度）。
//
// Pre-condition：调用方先把背景色/深度拷到两张纹理，绑定目标 FBO（color0 = 颜色、
// color1 = 折射后的场景深度 R32F），两个 draw buffer 都要开。Draw 自己保存/恢复
// blend/depth/cull 与 0..3 号纹理单元。

#ifndef JPOV_SRC_WATER_WATER_REFRACTION_WARP_H_
#define JPOV_SRC_WATER_WATER_REFRACTION_WARP_H_

#include "tools/jpov/src/shader_manager.h"

namespace jpov {

class WaterRefractionWarp {
public:
    WaterRefractionWarp() = default;
    ~WaterRefractionWarp();
    WaterRefractionWarp(const WaterRefractionWarp&) = delete;
    WaterRefractionWarp& operator=(const WaterRefractionWarp&) = delete;

    // Pre-condition: GL context 已激活。
    void Init(ShaderManager* shader_mgr);
    void Finalize();

    // 全屏 warp。refr.z = 0 = 无有效查找（原样使用本像素 uv）。
    // warp_mask_tex 是「参与扭曲」的 mask（R16F，与视口同尺寸；shader 用
    // texelFetch 读，纹理滤波参数对它无效）：源像素在 mask 外 ⇒ 不扭曲；
    // 命中点沿射线第一次越出 mask ⇒ 截断到该边界前的最大长度。
    // smooth_mode：保连续（位移场平滑）0 = 关；1 = 高斯；2 = 硬限幅。
    // gauss_sigma_px：高斯 σ（像素）。max_gap_px：硬限幅的相邻位移差上限（像素）。
    // Pre-condition: Init 已调用；四个纹理非 0；w/h 与目标视口一致。
    // seam_fade：1 = 跨轮廓淡出（防「分身」）。判据是同一段位移上 1/z_view 步长的
    // 离群值（与视角/距离/场景尺度无关），命中后把位移截断在轮廓之前 ⇒ 只压缩、不复制。
    // near/far/focal_px：相机深度映射参数；focal_px = 0.5*h / tan(fovY/2)。
    void Draw(unsigned int bg_color_tex, unsigned int bg_depth_tex,
              unsigned int refr_tex, unsigned int warp_mask_tex, int w, int h,
              int smooth_mode, float gauss_sigma_px, float max_gap_px,
              int seam_fade, float near_plane, float far_plane, float focal_px);

private:
    ShaderManager* shader_mgr_ = nullptr;
    unsigned int prog_ = 0;
};

}  // namespace jpov

#endif  // JPOV_SRC_WATER_WATER_REFRACTION_WARP_H_
