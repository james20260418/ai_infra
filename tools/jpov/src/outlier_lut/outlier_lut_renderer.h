// JPOV OutlierLutRenderer —— 离群点（坏点）修复后处理 pass（与 SmaaRenderer 平级）
//
// 定位（2026-11-30）：后处理链里**紧挨在 SMAA 之前**的一站。tone map 把 HDR 压成
// LDR、写进主 FBO 的 viewport 矩形后，本渲染器在**输出（viewport）分辨率**下做一趟
// 「坏的孤立像素 → 邻域可信均值」，再用 SMAA 抗锯齿。
//
// ⭐ 为什么在 tone map 之后、SMAA 之前：
//   · 坏点是**感知**现象（8-bit LDR 上的一个亮点），判据必须建立在最终 gamma 空间亮度上；
//   · 必须**先于** SMAA：反过来 AA 会先把单点坏点摊成一小片半透明灰斑，9 邻居就都不再
//     "孤立"，判据直接失效（这正是 à-trous 系的通病：只摊平、不判别）。
//
// 装置形态（照 SMAA 的猫画虎）：**GL 侧只有一趟、没有策略**。策略全部在 512 项 R8
// 表里（outlier_lut_table.h/.cc，纯 CPU 可单测）；shader 只做「邻域 → 索引 → 查表 →
// 按 α 混合」。与 SMAA 用 AreaTex 存覆盖率、代码只做索引是同一种分工。
//
// 复用输入缓冲的方式也与 SMAA 完全一致（零回归的关键）：
//   tone map 照旧写主 FBO → blit 一份到本渲染器的 scene FBO → 本 pass 读 scene、
//   写回主 FBO 同一矩形。不启用时本渲染器完全不被触碰。
//
// 生命周期：Init（编译 program + 上传 LUT）→ 每帧 EnsureSceneFBO + Apply → Finalize。
//
// Pre-condition（Apply）：Init 已调用；EnsureSceneFBO(w,h) 已调用且场景已写入；
//   mad_k > 0；luma_floor >= 0；strength ∈ [0,1]。

#ifndef JPOV_SRC_OUTLIER_LUT_OUTLIER_LUT_RENDERER_H_
#define JPOV_SRC_OUTLIER_LUT_OUTLIER_LUT_RENDERER_H_

#include "tools/jpov/src/shader_manager.h"

namespace jpov {

class OutlierLutRenderer {
public:
    OutlierLutRenderer();
    ~OutlierLutRenderer();

    OutlierLutRenderer(const OutlierLutRenderer&) = delete;
    OutlierLutRenderer& operator=(const OutlierLutRenderer&) = delete;

    // 编译一趟 program + 上传 512×1 R8 决策表。
    // Pre-condition: GL context 已激活（Renderer::Init 内调用）。
    void Init(ShaderManager* shader_mgr);
    void Finalize();

    // 确保 LDR「场景」FBO（本 pass 的输入）存在，尺寸 = 输出分辨率 w×h。幂等。
    // 返回后调用方应把 tone map 的结果 blit 进来，随后调 Apply。
    void EnsureSceneFBO(int w, int h);
    unsigned int scene_fbo() const { return scene_fbo_; }
    unsigned int scene_tex() const { return scene_tex_; }

    // 跑一趟修复：读 scene_tex()，把结果写进 target_fbo 的视口矩形
    // (vp_x, vp_y, w, h)。
    //   mad_k      : MAD 倍数（越小越激进）
    //   luma_floor : tol 的绝对下限（LDR luma，0..1；防 MAD=0 误判）
    //   strength   : 全局修复强度 [0,1]
    // Pre-condition: 见文件头。w,h ∈ (0, 4096]（与 Renderer::kMaxFboDim 一致）；
    //   target_fbo != 0。
    void Apply(float mad_k, float luma_floor, float strength,
               int w, int h,
               unsigned int target_fbo, int vp_x, int vp_y);

private:
    void DestroyTargets();
    void UploadLookupTable();

    ShaderManager* shader_mgr_ = nullptr;
    unsigned int prog_ = 0;          // 单趟修复 program

    unsigned int lut_tex_ = 0;       // 512×1 R8 决策表

    unsigned int scene_fbo_ = 0;     // LDR 场景（本 pass 输入）
    unsigned int scene_tex_ = 0;
    int tex_w_ = 0;
    int tex_h_ = 0;

    bool initialized_ = false;
};

}  // namespace jpov

#endif  // JPOV_SRC_OUTLIER_LUT_OUTLIER_LUT_RENDERER_H_
