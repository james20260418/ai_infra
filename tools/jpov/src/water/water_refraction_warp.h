// JPOV WaterRefractionWarp —— 把「背景」按水皮写出的像素偏移重采样一趟。
//
// 定位：不改合成器（L/T/介质/层都不动），在它之前插一趟全屏 warp：
//   · 水皮 pass 的 att4 给出「这一像素的背景采样要偏移多少**屏幕像素**」
//     （xy = 偏移、z = 有效位；全 0 = 不偏移）。偏移由 water_skin_v2_shader.h 的
//     RefractionOffsetPx() 按水面法线扰动的一阶导数算出来；
//   · mask（water_refraction_warp_mask.h）给出「哪些像素有资格扭曲」：
//     水皮覆盖 且 水皮z < 实心背景z（保守）。源像素与命中像素都必须满足，
//     否则采到的不是水下实心 —— 天空/水上物体会被拉进水里；
//   · 命中位置由**严格 texel DDA** 给出：把「源像素 → 位移目标」当成屏幕空间的
//     一条射线，与 mask 纹素的 box 边界逐格求交，第一次 touch 到非 mask 纹素即止，
//     取「不越界的最大长度」对应的位置采样；取色只用 mask 纹素，因此扭曲后的
//     采样永远不会引用 mask 外的像素；
//   · 本趟把背景色与背景深度都按这个位置采样，写成新的背景（其余像素原样复制）；
//   · 原合成器随后照旧就地 over（L + dst·T）。
// 因此 before/after 的差异**只来自背景采样位置**（以及跟着走的深度）。
//
// Pre-condition：调用方先把背景色/深度拷到两张纹理，绑定目标 FBO
// （color0 = 颜色、color1 = 折射后的场景深度 R32F），两个 draw buffer 都要开。
// Draw 自己保存/恢复 blend/depth/cull 与 0..3 号纹理单元。

#ifndef JPOV_SRC_WATER_WATER_REFRACTION_WARP_H_
#define JPOV_SRC_WATER_WATER_REFRACTION_WARP_H_

#include "tools/jpov/src/shader_manager.h"

namespace jpov {

class WaterRefractionWarp {
public:
    // 位移场的三个「保观感」开关：都不影响采样正确性，只影响重影/撕裂。
    // 三项可以单独开，用来定位是哪一种成因在起作用。
    struct WarpOptions {
        // 位移场高斯平滑 σ（像素）。0 = 关。相邻像素的偏移差过大时采样点会折叠。
        float gauss_sigma_px = 0.0f;
        // 相邻像素位移差的上限（像素）。0 = 关。单趟局部 Lipschitz 限制。
        float max_gap_px = 0.0f;
        // 跨轮廓淡出：位移遇到深度断裂（另一张表面）时截断在断裂之前。false = 关。
        bool seam_fade = false;
        // seam_fade 用的深度映射。focal_px = 0.5·视口高 / tan(fovY/2)。
        float near_plane = 0.0f;
        float far_plane = 0.0f;
        float focal_px = 0.0f;
    };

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
    // Pre-condition: Init 已调用；四个纹理非 0；w/h 与目标视口一致；
    //               opt.seam_fade 时 near/far/focal_px 必须是有效值。
    void Draw(unsigned int bg_color_tex, unsigned int bg_depth_tex,
              unsigned int refr_tex, unsigned int warp_mask_tex, int w, int h,
              const WarpOptions& opt);

private:
    ShaderManager* shader_mgr_ = nullptr;
    unsigned int prog_ = 0;
};

}  // namespace jpov

#endif  // JPOV_SRC_WATER_WATER_REFRACTION_WARP_H_
