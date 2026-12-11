// JPOV WaterRefractionMaskOverlay —— mask 调试：黄色高亮「参与扭曲」的水面像素。
//
// 输入是 water_refraction_warp_mask 的 R16F mask（不是偏移图的 b 通道）：
// mask = 水皮覆盖 且 水皮z < 实心背景z（保守）。只画 mask>0 的像素，颜色黄色、半透明。
// 调用方绑定 HDR 目标（color0），本类保存/恢复 blend/depth/cull 与纹理单元。

#ifndef JPOV_SRC_WATER_WATER_REFRACTION_MASK_OVERLAY_H_
#define JPOV_SRC_WATER_WATER_REFRACTION_MASK_OVERLAY_H_

#include "tools/jpov/src/shader_manager.h"

namespace jpov {

class WaterRefractionMaskOverlay {
public:
    WaterRefractionMaskOverlay() = default;
    ~WaterRefractionMaskOverlay();
    WaterRefractionMaskOverlay(const WaterRefractionMaskOverlay&) = delete;
    WaterRefractionMaskOverlay& operator=(const WaterRefractionMaskOverlay&) = delete;

    void Init(ShaderManager* shader_mgr);
    void Finalize();

    // 全屏：把背景 mask（R16F）以黄色叠加到当前 FBO。
    void Draw(unsigned int mask_tex, int w, int h);

    // 调试（Danis 2026-12-10）：用「warp 之前的原始背景色」替换整帧，
    // 按 mask 决定哪些像素保留背景。不混合、不叠加，直接覆盖。
    //   mode 1 = 只保留 mask 内（水面下的实心背景），其余涂黑；
    //   mode 2 = 扣掉 mask 内（水面像素），其余保留（字面意义的「扣掉水上像素」）；
    //   mode 3 = 原样输出整张背景（对照组）。
    // bg_tex：HDR 背景色（fbo_hdr_bgcopy，线性）。调用方保证已绑定 HDR 目标。
    void DrawBgMask(unsigned int bg_tex, unsigned int mask_tex, int w, int h,
                    int mode);

private:
    ShaderManager* shader_mgr_ = nullptr;
    unsigned int prog_ = 0;
};

}  // namespace jpov

#endif  // JPOV_SRC_WATER_WATER_REFRACTION_MASK_OVERLAY_H_
