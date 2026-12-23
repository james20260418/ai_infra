// CSM V2 — 配置与消费端快照（对外接口）
//
// CSM V2 与旧 CSM（ShadowConfig，下称 v1）**完全隔离**：新布局、新参数、新采样 chunk。
// 两者由 RenderCommandList::use_csm_v2 二选一，过渡期共存。
//
// 布局：每级联一张 `resolution²` 的 RGBA32F 纹理，**4 个级联打包进同一张纹理的
// R/G/B/A 通道**（map0 = 级联 0..3，map1 = 级联 4..7）。级联数上限因此是 8。
// 级联边界用写死的等比数列（kCsmV2CascadeRatio），所以级联数与首级远端一起决定
// 总阴影距离：far = first_distance · ratio^(cascade_count-1)。
//
// 参数面（只有这 4 个）：
//   cascade_count  加大 = 外扩一档（最远 ×ratio），各级清晰度不变；
//   resolution     加大 = 范围不变、所有级联更细；
//   first_distance 加大 = 整套阶梯整体缩放（最远与纹素世界尺寸同比放大）；
//   fade_fraction  最后这一比例的距离上开始淡出影子。
//
// 级联带宽增长倍率 / 混合带宽度 / PCF 核全部写死（不暴露）。

#ifndef JPOV_INTERFACE_CSM_V2_H_
#define JPOV_INTERFACE_CSM_V2_H_

#include <cmath>

namespace jpov {

// 级联数上限：一张 RGBA32F 的 4 个通道装 4 级，最多 2 张纹理。
inline constexpr int kCsmV2MaxCascades = 8;
// 级联带宽增长倍率（固定）：far_i = first_distance · 3^i。
inline constexpr float kCsmV2CascadeRatio = 3.0f;
// 级联间混合带宽度（占该级跨度的比例，固定）。
inline constexpr float kCsmV2BlendFraction = 0.2f;
// 无遮挡哨兵（与 v1 同一口径）：线性深度（米）的「最深」哨兵。
inline constexpr float kCsmV2DepthClear = 1.0e5f;

struct CsmV2Config {
    float first_distance = 24.0f;  // 首级（最细一级）远端 = 整套阶梯的距离缩放因子（米）
    int   cascade_count = 4;       // [1, kCsmV2MaxCascades]
    int   resolution = 2048;       // 每级纹理边长（像素）；级联共用（RGBA 通道打包）
    float fade_fraction = 0.1f;    // 最后这一比例的距离上淡出影子；fade_start = far·(1−f)

    // 第 i 级联远端（米）= first_distance · ratio^i（i=0 即 first_distance 本身）。
    float CascadeFar(int i) const {
        return first_distance * std::pow(kCsmV2CascadeRatio, static_cast<float>(i));
    }
    // 总阴影距离 = 末级联远端。
    float FarDistance() const { return CascadeFar(cascade_count - 1); }
    // 淡出起点 = far·(1−fade_fraction)。
    float FadeStart() const { return FarDistance() * (1.0f - fade_fraction); }
};

// 校验配置（非法直接 LOG(FATAL) crash）。在 Renderer 适配每帧配置时调用。
void ValidateCsmV2Config(const CsmV2Config& cfg);

// 消费端只读快照：由 CsmV2 每帧填好，值拷贝，不持有 V2 类指针。
// 三个 PBR 渲染器 / fog / strip / water 的单级联采样都读这一份。
struct CsmV2ShadowData {
    bool valid = false;           // 本帧有太阳且级联已算；false ⇒ 消费端必须回退到无影
    int  cascade_count = 0;
    int  resolution = 0;
    float texel_step = 0.0f;      // 1 / resolution（uv → 连续纹素坐标）
    float ranges[kCsmV2MaxCascades] = {};       // 各级联 far（米，严格递增）
    float texel_world[kCsmV2MaxCascades] = {};  // 各级联单纹素世界边长（米）
    float vp[kCsmV2MaxCascades][16] = {};       // 各级联光空间 ViewProj（列主序）
    float depth_vp[16] = {};                    // 光空间线性深度 ViewProj（各级联共用）
    float fade_start = 0.0f;
    float fade_end = 0.0f;
    unsigned int map0 = 0;        // 级联 0..3 的 RGBA32F 纹理（R/G/B/A）
    unsigned int map1 = 0;        // 级联 4..7（级联数 ≤4 时为 0）
};

}  // namespace jpov

#endif  // JPOV_INTERFACE_CSM_V2_H_
