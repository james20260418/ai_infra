// JPOV CloudRenderer —— 体积云 pass（产品接口 CloudCommand 的渲染实现）
//
// 输入：CloudCommand（12 个美术旋钮 + 时间戳 + 质量档）。
// 输出：一个 WBO 透明层（accum / reveal / depth），交给 fog_composite 与粒子 /
//       条带 / 水皮一起按代表深度合成。**不直接画进 HDR**。
//
// 做法（沿用 2026-12-07 预实验的体积档）：
//   · 一个云盒 = 一个屏幕对齐 quad；VS 用八角角向包围盒覆盖真实屏幕投影；
//   · FS 里 ray-box 求交 → 只在这段弦内 march 连续密度场；
//   · 密度场 = 平底/圆顶剖面 + 双层包络 + 三尺度侵蚀（cloud_volume_glsl.h）；
//   · 视线积分前向累积（1−exp(−τ)），逐采样做太阳方向短程光程（自阴影）；
//   · 与不透明场景深度比较：穿过山体/建筑时按 soft_depth_m 淡出（逐采样）；
//   · 结果按 McGuire WBO 权重写入 accum/reveal/depth。
//
// 与云盒布局的分工：
//   cloud_layout.cc 只回答「几个盒、在哪、多大、多密」；
//   本类只回答「这段弦里长什么样、怎么着色、怎么写进 WBO」。
//
// Pre-condition: Init() 已调用；GL context 已激活。

#ifndef JPOV_SRC_SKYDOME_CLOUD_RENDERER_H_
#define JPOV_SRC_SKYDOME_CLOUD_RENDERER_H_

#include <vector>

#include "tools/jpov/interface/camera.h"
#include "tools/jpov/interface/render_command.h"
#include "tools/jpov/src/instance_buffer.h"
#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/transparent_layer.h"
#include "tools/jpov/src/wbo/wbo_target.h"

namespace jpov {

// per-instance 属性布局（loc0..2；与 VS 的 layout 逐字对应）。
inline constexpr InstanceAttrSpec kCloudPuffCenterSpec{/*base_loc*/ 0, /*slot_count*/ 1,
                                                       /*slot_components*/ 3, /*stride*/ 3};
inline constexpr InstanceAttrSpec kCloudPuffRadiiSpec{/*base_loc*/ 1, /*slot_count*/ 1,
                                                      /*slot_components*/ 4, /*stride*/ 4};
inline constexpr InstanceAttrSpec kCloudPuffRotSpec{/*base_loc*/ 2, /*slot_count*/ 1,
                                                    /*slot_components*/ 4, /*stride*/ 4};

class CloudRenderer {
public:
    // 云 WBO 的解算分辨率系数。云是低频体积介质，半分辨率 + LINEAR 上采样
    // 与粒子同一套（llvmpipe 上成本直接 /4）。
    static constexpr float kScale = 0.5f;
    CloudRenderer() = default;
    ~CloudRenderer() = default;

    CloudRenderer(const CloudRenderer&) = delete;
    CloudRenderer& operator=(const CloudRenderer&) = delete;

    void Init(ShaderManager* shader_mgr);
    void Finalize();

    // 帧首：确保全分辨率 WBO 目标存在并 clear。不画东西。
    // Pre-condition: Init 已调用；full_w/full_h > 0。
    void Begin(int full_w, int full_h);

    // 把整个 CloudCommand（可多层）累加画进 WBO。
    // Pre-condition: Begin 已调用；scene_depth_tex 非 0；cmd.time_s 已填（宿主授时）。
    void Draw(const CloudCommand& cmd,
              const Camera& camera,
              const float view_proj[16],
              const Vec3f& sun_toward,
              const Color& sun_color,
              const Color& ambient_color,
              float pixel_angle_rad,
              unsigned int scene_depth_tex,
              int full_w, int full_h);

    // 本帧这一层（未 Begin / 无内容时返回 invalid()）。
    TransparentLayer layer() const;

private:
    void DrawLayer(const CloudLayer& layer,
                   const Camera& camera,
                   const float view_proj[16],
                   const Vec3f& sun,
                   const Color& sun_color,
                   const Color& ambient_color,
                   float pixel_angle_rad,
                   double time_s,
                   uint32_t seed,
                   float max_distance_m,
                   float soft_depth_m,
                   int view_steps,
                   int full_w, int full_h);

    bool initialized_ = false;
    ShaderManager* shader_mgr_ = nullptr;
    unsigned int prog_ = 0;
    unsigned int vao_ = 0;
    WboTarget wbo_;
    bool has_content_ = false;
    int full_w_ = 0;
    int full_h_ = 0;

    InstanceBuffer center_buf_{kCloudPuffCenterSpec};
    InstanceBuffer radii_buf_{kCloudPuffRadiiSpec};
    InstanceBuffer rot_buf_{kCloudPuffRotSpec};

    // 逐层临时数据（避免每帧堆分配抖动；容量只增不减）。
    std::vector<float> centers_;
    std::vector<float> radii_;
    std::vector<float> rots_;
};

}  // namespace jpov

#endif  // JPOV_SRC_SKYDOME_CLOUD_RENDERER_H_
