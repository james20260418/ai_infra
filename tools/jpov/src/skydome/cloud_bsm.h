// JPOV CloudBsm —— 云的 Beer Shadow Map（光空间光学厚度级联）
//
// 参考：Hillaire SIGGRAPH 2020 / UE5 Volumetric Cloud / Taos Explorer。
// 不是"每团云一张"，而是**整个云层共享 2 级光空间图**：
//   tex0 = (A_front_depth, A_thickness, A_od, B_front_depth)
//   tex1 = (B_thickness, B_od, 0, 0)
// 深度都从"级联顶面"（沿太阳方向 +R）往下量；OD 存**无量纲积分 ∫density ds**，
// 运行时再乘 sigma ⇒ 改云量不需要重建。
//
// 支持**两段云**（层叠层云）：单段曲线表达不了"云-空-云"的间隔，
// 两段正好覆盖本轮的测试场景；第三段忽略。
//
// 构建：256²/级，2 级，沿太阳方向 96 步，遍历**所有云盒**（不是只近的那团）。
// Pre-condition: GL context 已激活。

#ifndef JPOV_SRC_SKYDOME_CLOUD_BSM_H_
#define JPOV_SRC_SKYDOME_CLOUD_BSM_H_

#include <vector>

#include "tools/jpov/interface/render_command.h"

namespace jpov {

class ShaderManager;

class CloudBsm {
public:
    static constexpr int kSize = 256;       // 每级 texel 边长
    static constexpr int kCascades = 2;

    CloudBsm() = default;
    ~CloudBsm() = default;

    CloudBsm(const CloudBsm&) = delete;
    CloudBsm& operator=(const CloudBsm&) = delete;

    void Init(ShaderManager* shader_mgr);
    void Finalize();

    // 从**所有云盒**构建。sun_dir 指向太阳（单位向量）。
    void Build(const std::vector<CloudParticle>& clouds,
               const Vec3f& sun_dir,
               const Vec3f& camera_pos,
               float noise_amp,
               float feature_m,
               float extent0,
               float depth_range,
               float aniso,
               const Vec3f& aniso_dir);

    unsigned int tex0(int cascade) const;
    unsigned int tex1(int cascade) const;
    const Vec3f& center(int cascade) const;
    float extent(int cascade) const;
    float depth_range() const { return depth_range_; }

private:
    void EnsureTargets();

    ShaderManager* shader_mgr_ = nullptr;
    unsigned int prog_ = 0;
    unsigned int vao_ = 0;
    unsigned int fbo_ = 0;
    unsigned int tex0_[kCascades] = {0, 0};
    unsigned int tex1_[kCascades] = {0, 0};
    Vec3f center_[kCascades];
    float extent_[kCascades] = {1.0f, 1.0f};
    float depth_range_ = 9000.0f;
    bool initialized_ = false;
    // 静态场景缓存：cloud/sun/extent 不变就不重建（生产里等价于"变更时重建"）。
    uint64_t last_key_ = 0;
    bool has_built_ = false;
};

}  // namespace jpov

#endif  // JPOV_SRC_SKYDOME_CLOUD_BSM_H_
