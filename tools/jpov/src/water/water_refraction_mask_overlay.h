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

private:
    ShaderManager* shader_mgr_ = nullptr;
    unsigned int prog_ = 0;
};

}  // namespace jpov

#endif  // JPOV_SRC_WATER_WATER_REFRACTION_MASK_OVERLAY_H_
