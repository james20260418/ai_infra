// CSM V2 — 独立实现（不依赖旧 ShadowConfig / DrawShadowPass / 旧采样 chunk）。
//
// 职责：
//   1. 维护最多 2 张 resolution² 的 RGBA32F 阴影纹理（每张 4 个级联：R/G/B/A 通道），
//      配套 FBO + 深度 renderbuffer（每张一份，4 个级联顺序复用一个深度缓冲）。
//   2. BeginFrame：校验配置、算各级联光空间 ViewProj + 线性深度矩阵、清空通道。
//   3. BeginCascade：绑定该级联所在 FBO / 通道写入掩码 / viewport，清深度并设置
//      阴影 pass 所需 GL 状态（深度 LESS + 背面剔除）。调用方随后用 vp(c)/depth_vp()
//      画该级联的所有 caster。
//   4. EndFrame：恢复 GL 状态（glPushAttrib/glPopAttrib 配对，含 colorMask）。
//   5. shadow_data()：给消费端（PBR / fog / strip / water）的值拷贝快照。
//
// 与旧 CSM 的隔离：本类不引用 ShadowConfig / CascadeFBO / shadow_fbos_ /
// DrawShadowPass / csm_shadow_glsl.h；级联几何数学（切片包围球 + texel snapping）
// 是本文件私有实现（从旧路径抄来后不再共享，避免两边漂移相互拖累）。
//
// 级联几何与旧 v1 的差异：
//   · 级联数 1..8、统一 resolution（旧每级独立 size）；
//   · 级联边界为固定等比数列 far_i = first_distance · 3^(i+1)（旧手调 ranges）；
//   · 无每级独立 bias / override（仍用逐 tap receiver-plane bias + depth_error eps）。

#ifndef JPOV_SRC_CSM_V2_CSM_V2_H_
#define JPOV_SRC_CSM_V2_CSM_V2_H_

#include "tools/jpov/interface/camera.h"
#include "tools/jpov/interface/csm_v2.h"
#include "tools/jpov/interface/render_command.h"

namespace jpov {

class ShaderManager;

class CsmV2 {
public:
    CsmV2();
    ~CsmV2();
    CsmV2(const CsmV2&) = delete;
    CsmV2& operator=(const CsmV2&) = delete;

    // 每帧开始：校验并（必要时重建）资源、算各级联矩阵、清空阴影纹理。
    // Pre-condition: GL context 已激活；cfg 合法（ValidateCsmV2Config）。
    void BeginFrame(const CsmV2Config& cfg, const Camera& camera,
                    const DirectionalLight& sun);

    // 绑定第 cascade 个级联的输出目标（FBO / 通道写入掩码 / viewport）并清深度。
    // Pre-condition: BeginFrame 已调用；0 <= cascade < cascade_count。
    void BeginCascade(int cascade);

    // 每帧结束：恢复被阴影 pass 改动的 GL 状态。
    void EndFrame();

    // 第 cascade 个级联的光空间 ViewProj（列主序，16 float）。
    const float* vp(int cascade) const;
    // 光空间线性深度 ViewProj（各级联共用）。
    const float* depth_vp() const;

    int cascade_count() const { return data_.cascade_count; }

    // 该级联的阴影正交盒（光空间 x/y 矩形）是否与一个世界空间球相交（保守，含盒的
    // texel 扩边）。用于逐级联 caster 剔除：盒**不是**相机视锥，所以视锥外但影子会
    // 落进级联的 caster 不会被误剔。Pre-condition: BeginFrame 已调用；cascade 合法。
    bool SphereIntersectsCascade(int cascade, float cx, float cy, float cz,
                                 float radius) const;
    const CsmV2ShadowData& shadow_data() const { return data_; }

    // 释放 GL 资源（Renderer::Finalize / 析构调用）。
    void Finalize();

private:
    void EnsureResources(const CsmV2Config& cfg);
    void DestroyResources();

    bool has_cfg_ = false;
    CsmV2Config cfg_{};
    int map_count_ = 0;
    unsigned int tex_[2] = {0, 0};
    unsigned int fbo_[2] = {0, 0};
    unsigned int depth_rb_[2] = {0, 0};
    CsmV2ShadowData data_{};

    // 逐级联的剔除盒（BeginFrame 里从光 view 基向量 + 正交盒写入）：
    // 条件 dot(axis, p) + origin ∈ [lo - r, hi + r]。
    float cull_x_axis_[kCsmV2MaxCascades][3] = {};
    float cull_y_axis_[kCsmV2MaxCascades][3] = {};
    float cull_origin_[kCsmV2MaxCascades][2] = {};
    float cull_min_[kCsmV2MaxCascades][2] = {};   // [0]=x(left) [1]=y(bottom)
    float cull_max_[kCsmV2MaxCascades][2] = {};   // [0]=x(right) [1]=y(top)
};

// 把 CSM V2 的 shadow uniform 上传到 prog。
//   data == nullptr（或 data->valid == false）⇒ 只写 uUseCsmV2 = 0（让 shader 走旧路径）。
//   data 有效 ⇒ 写 uUseCsmV2 = 1 + 全部 V2 uniform，并把两张阴影纹理绑到固定单元。
// Pre-condition: prog 已是当前 program（调用方刚 glUseProgram 过）。
void UploadCsmV2ShadowUniforms(ShaderManager& shader_mgr, unsigned int prog,
                               const CsmV2ShadowData* data, float depth_tol_gain);

}  // namespace jpov

#endif  // JPOV_SRC_CSM_V2_CSM_V2_H_
