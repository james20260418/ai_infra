// JPOV WaterRefractionWarp —— 折射实验的最小一趟：只把「背景 HDR 的采样 uv」换掉。
//
// 定位（2026-12-07 Danis 实验）：不新设合成器 V2，也不改原合成器的 L/T/介质/层；
// 在原 V1 合成器之前插一趟全屏 warp：
//   · 水皮 pass 的 att4 给出「这一像素透过水面看到背景的哪个 uv」(-1 = 无效)；
//   · warp mask（water_refraction_warp_mask.h）给出「哪些像素有资格扭曲」：
//     水皮覆盖 且 水皮z < 实心背景z（保守）；命中像素同样必须满足它（否则不是水下实心）；
//   · 本趟把背景 HDR 在 refr_uv 处采样，写成新的背景（其余像素原样复制）；
//   · 原合成器随后照旧就地 over（L + dst·T）。
// 因此 before/after 的差异**只来自背景采样位置**。
//
// Pre-condition：调用方先把背景色拷到一张纹理（bg_tex），绑定目标 FBO（color0），
// 再调 Draw。Draw 自己保存/恢复 blend/depth/cull 与 0/1 号纹理单元。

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

    // 全屏 warp：背景色/背景深度都在 refr_tex 给出的 uv 上采样；refr_tex 的 x<0 =
    // 无有效查找（原样使用本像素 uv）。warp_mask_tex 是「参与扭曲」的 mask（R16F）：
    // 源像素 / 命中像素任一个为 0 ⇒ 本像素不扭曲。目标 FBO 由调用方绑定，
    // color0=颜色、color1=折射后的场景深度（R32F），两个 draw buffer 都要开。
    // Pre-condition: Init 已调用；四个纹理非 0；w/h 与目标视口一致。
    void Draw(unsigned int bg_color_tex, unsigned int bg_depth_tex,
              unsigned int refr_tex, unsigned int warp_mask_tex, int w, int h,
              float jitter_px = 0.0f);

private:
    ShaderManager* shader_mgr_ = nullptr;
    unsigned int prog_ = 0;
};

}  // namespace jpov

#endif  // JPOV_SRC_WATER_WATER_REFRACTION_WARP_H_
