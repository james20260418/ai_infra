// JPOV WaterRefractionWarpMask —— 「参与扭曲」的 mask（全分辨率，R16F）。
//
// 定义（Danis 2026-12-08 定）：**水皮是一切折射的源头**，所以只看水皮像素自己：
//
//     mask(p) = [水皮覆盖 p] ∧ [水皮z(p) + margin < 实心背景z(p)]
//
// 两个输入都取自几何本身，不再用「水位平面 y」这种近似：
//   · 水皮覆盖 / 水皮z：水皮 WBO 的 att1（reveal = Π(1−α)）与 att3（Σ t·α，射线距离）；
//     代表射线距离 t̄ = Σ t·α / (1 − reveal)；
//   · 实心背景z：opaque 场景深度（MRT#1 的窗口 z；1.0 = 远平面）。
// 比较统一在**视空间深度**（米）：t̄ × (rd·camFwd)（同一像素的 rd 相同，与射线距离同序）。
//
// 保守（Danis 明确要求）：严格小于 + 深度裕度 —— 贴着阈值的像素一律**不**参与扭曲。
// 宁可少扭曲一处，也不拿「水皮几乎贴着实心」的像素去采背景。
//
// 两个消费者（同一张 mask，两种采样位置）：
//   ① 源像素：mask = 0 ⇒ 这一像素不参与扭曲（warp 不做偏移，原样采样）；
//   ② 命中像素：mask = 0 ⇒ 采到的背景不是「水下实心」（天空 / 水上物体 / 水面之后），不可采。
//
// ⚠️ 必须在**水皮 pass 之后**算（要读它这一帧的 WBO 输出），所以调用点在合成链路里、
//    warp 之前。水皮着色趟自己拿不到它 —— 这也是「命中点 mask 判定」从着色趟搬到
//    warp 的原因（命中点判定在 water_refraction_warp.cc 的 SampleMaskedColorDepth）。
//
// 调用方绑定目标 FBO（R16F，color0）；本类保存/恢复 blend/depth/cull 与 0..3 号纹理单元。

#ifndef JPOV_SRC_WATER_WATER_REFRACTION_WARP_MASK_H_
#define JPOV_SRC_WATER_WATER_REFRACTION_WARP_MASK_H_

#include "tools/jpov/interface/camera.h"
#include "tools/jpov/src/shader_manager.h"

namespace jpov {

class WaterRefractionWarpMask {
public:
    WaterRefractionWarpMask() = default;
    ~WaterRefractionWarpMask();
    WaterRefractionWarpMask(const WaterRefractionWarpMask&) = delete;
    WaterRefractionWarpMask& operator=(const WaterRefractionWarpMask&) = delete;

    void Init(ShaderManager* shader_mgr);
    void Finalize();

    // 全屏：水皮 WBO 的 reveal/depth + 实心场景深度 → 扭曲 mask。
    // water_reveal_tex：R16F（Π(1−α)）；water_depth_tex：R32F（Σ t·α，射线距离）；
    // solid_depth_tex：R32F（窗口 z，1.0 = 远平面）。
    // Pre-condition: 三个纹理均非 0；w/h > 0；GL context 已激活。
    // level_y：水面世界高度；mask 额外要求「实心点 y < level_y」（水面以下的实心才算
    // 折射源），杜绝水上物体的像素混进 mask。
    void Draw(unsigned int water_reveal_tex, unsigned int water_depth_tex,
              unsigned int solid_depth_tex, const Camera& cam, float level_y,
              int w, int h);

private:
    ShaderManager* shader_mgr_ = nullptr;
    unsigned int prog_ = 0;
};

}  // namespace jpov

#endif  // JPOV_SRC_WATER_WATER_REFRACTION_WARP_MASK_H_
