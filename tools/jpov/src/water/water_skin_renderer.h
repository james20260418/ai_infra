// JPOV WaterSkinRenderer —— 无限水平平面的「水皮」层（只产层，不合成）
//
// 定位（契约 docs/jpov_water_contract.md §2）：
//   水皮只画**界面**这一层：菲涅尔反射 + 透射（水上）/ Snell 窗 + 深海积分反射（水下）。
//   界面的**合成**由合成器负责（它按「场段 ↔ 层」交替积分），本类只产出一层 WBO 覆盖集：
//     accum = (C, α)、reveal = α、att3 = t·α（**射线距离**）。
//
// 为什么不在本类里 composite（Danis 2026-11-16 定）：
//   合成顺序只能有一个出处。水皮自己 over 会把「相机 → 水面」那段水体的注入整段盖掉
//   （环外 α=1 时尤其明显）。层交给合成器后，那一段由场的差分自动补上。
//
// 画法：全屏三角形 + FS 里解析求交（见 water_skin_shader.h 顶部为什么不用网格）。
// 不采样场景颜色（背景由合成器的 dst 提供），也不需要抓帧副本。

#ifndef JPOV_SRC_WATER_WATER_SKIN_RENDERER_H_
#define JPOV_SRC_WATER_WATER_SKIN_RENDERER_H_

#include "tools/jpov/interface/camera.h"
#include "tools/jpov/src/lighting/ggx_specular.h"   // 天体角半径默认值（唯一出处）
#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/transparent_layer.h"
#include "tools/jpov/src/water/water_medium_math.h"
#include "tools/jpov/src/water/water_skin_math.h"
#include "tools/jpov/src/water/water_wave_math.h"
#include "tools/jpov/src/wbo/wbo_target.h"

namespace jpov {

class WaterSkinRenderer {
public:
    // 一次水面 pass 的全部输入（POD，值语义，便于 GPU 测试直接构造）。
    struct Inputs {
        Camera camera;                  // 位置/朝向/近远/fov
        int full_w = 0;                 // 3D FBO 宽（= 水面 pass 的目标分辨率）
        int full_h = 0;
        unsigned int scene_depth_tex = 0;   // MRT#1 场景深度（R32F，1.0 = 背景）
        unsigned int env_cube_tex = 0;      // 天光探针（SkyOutput::kEnvProbe 渲的 cubemap）
        float env_scale = 1.0f;             // 天光反射消费量（= EnvSpecular::sky_scale）
        float level_y = 0.0f;               // 水面世界高度（米）
        float ior = water::kWaterIorDefault;  // 水的折射率（> 0）
        // ── 背景折射（只有 V2 水上支路消费）──
        // 整体强度倍率（1 = 物理量；0 = 关）。
        float refraction_scale = 0.0f;
        // 两个夹断（0 = 不限制）：光程上限（米）/ 位移像素上限（屏幕像素）。
        // 生产契约：Renderer 开启折射时 CHECK 两者都 > 0（推荐 10 m / 32 px）。
        float refraction_max_path_m = 0.0f;      // 光程上限（米）
        float refraction_max_offset_px = 0.0f;   // 位移像素上限（屏幕像素）
        // 水体介质（水下支路的「深海积分反射」要用它；nullptr = 无介质 ⇒ S_P(∞) = 0）。
        const water::WaterMediumSample* medium = nullptr;

        // ── 每帧时钟与平底深度（2026-11-20 从 WaterWaves 迁出）──
        // 时间由 WaterCommand::time_s（double）来，这里已经是**上传给 GLSL 的 float**
        //（uniform 就是 float）；单调，允许负值 = 回溯。非有限值会被上传侧 CHECK 拦住。
        float wave_time_s = 0.0f;
        // 平底深度（米）：只改色散 ω=√(gk·tanh(kd))；介质积分仍是半空间。
        float wave_depth_m = 300.0f;

        // ── 水面波浪（法线扰动 / 高度置换）──
        // nullptr / !enabled / num_waves = 0 ⇒ 纯平面（与旧版逐字节一致）。
        // 波浪只改界面几何（求交与法线）；水体介质仍按 level_y 的半空间积分。
        const WaterWaves* waves = nullptr;
        // flow map 的 GL 2D 纹理（RG 编码 (flow*0.5+0.5)；0 = 无 flow）。
        // 由 Renderer 从 WaterWaves::flow_texture_id 经 TextureManager 解析。
        unsigned int wave_flow_tex = 0;
        // 调试档：0 = 走生产 program（正常出图）；非 0 ⇒ 走对应的调试 program。
        //   1 = 交点法线编码成颜色；2 = 像素内法线方差；3 = 跳过深度拒绝（A/B 对照）；
        //   6 = 覆盖纯红；7 = α；8 = 求交成功；9 = cos_i；11 = 探针 LOD；
        //   12 = 探针反射色；13 = 反射率 F。全部见 kWaterSkinDebugGlsl::EmitDebug。
        int wave_debug = 0;

        // ── 太阳的像（解析 GGX，盘状光源）──
        // 与介质那份 sun 分开：介质可以关，水面依然该有日盘像。
        // has_sun = false ⇒ 这一项恒 0（不是“用强度 0 蹭过去”）。
        bool has_sun = false;
        Vec3f sun_toward = {0.0f, 1.0f, 0.0f};      // 指向太阳（气侧，单位）
        Vec3f sun_irradiance = {0.0f, 0.0f, 0.0f};  // color × intensity（辐照度语义）
        // 盘角半径（弧度，> 0）。默认太阳；场景覆盖。
        float sun_angular_radius = lighting::kSunAngularRadiusRad;
        // 像素足迹带宽开关：1 = 开（默认，掠射抗闪）；0 = 关（CPU 对拍测试用，
        // 因为着色器里的 dFdx 无法在 CPU 复现）。
        float sun_footprint = 1.0f;

        // ── SSR 的反射结果（2026-11-27；V2 水上/水下两条支路都消费）──
        // 全分辨率 RGBA32F：rgb = 命中辐亮度 L（纯辐亮度），a = 覆盖率 A。
        // 语义：水上 refl_i = mix(env_i, L, A)（0 = 纯探针）；
        //       水下 refl_i = mix(S_P(∞), L, A)（0 = 纯深海积分）。
        // V1 永远不消费（它的反射项走自己的口径，保持零回归）。
        // 所有权：调用方（Renderer/SsrChain）所有，本类只借不改。
        unsigned int ssr_reflection_tex = 0;
        // 全分辨率 R32F：SSR 命中点 Q → 反射点 P 的世界距离（米；0 = 无覆盖）。
        // 水下支路在 ssr_underwater_attenuation 打开时用它算 exp(-σt·|PQ|)。
        unsigned int ssr_hit_dist_tex = 0;
        bool ssr_underwater_attenuation = false;

        // ── 横向拉丝修补的依据（2026-11-30；**只有 V2 水上支路**消费）──
        // 水下支路不做横向拉丝（它没有 env / 主波截断补偿链），着色趟不读这个纹理。
        // = query 趟的**法线**纹理（全分辨率 RGBA16F，视空间法线 + a = 有水面）。
        // 着色趟从这里取"装置真正 marched 的那条射线"的基准法线：每个样本 i 用自己的主波
        // 残差相对它做横向位移（见 water_skin_v2_shader.h 的 SsrStreakFrame）。
        // 0 = 关闭（uSsrStreakOn = 0 ⇒ 采样点仍在像素中心 ⇒ 逐字节等于旧行为）。
        // 所有权：调用方（= WaterSkinV2Renderer 的 query 目标）所有，本类只借不改。
        unsigned int ssr_streak_tex = 0;
        // query 趟的主波谱截断乘数（= WaterCommand::ssr_normal_truncate_main_px）。着色趟
        // 要用**同一个值**算"该样本被丢掉的主波斜率"；T = 0 ⇒ 残差恒 0 ⇒ 拉丝自动关闭。
        float ssr_streak_truncate_main_px = 0.0f;
    };

    WaterSkinRenderer();
    ~WaterSkinRenderer();

    WaterSkinRenderer(const WaterSkinRenderer&) = delete;
    WaterSkinRenderer& operator=(const WaterSkinRenderer&) = delete;

    // Pre-condition: shader_mgr != nullptr；GL context 已激活。
    void Init(ShaderManager* shader_mgr);

    // 释放 WBO 附件 / VAO。可重复调用（须在 GL context 存活时）。
    void Finalize();

    // 建/清本帧的 WBO 目标（尺寸变化会重建）。不画东西。
    // Pre-condition: 已 Init；full_w/full_h > 0。
    void Begin(int full_w, int full_h);

    // 画水面到 WBO 目标（只写层，不碰 HDR 颜色）。
    // Pre-condition: Begin 已调用；inputs.scene_depth_tex 非 0；camera.fbo_3d_* 与 full_w/h 一致。
    void Draw(const Inputs& inputs);

    // 本帧这一层的三张附件（交给合成器的 TransparentLayerSet）。
    // 未 Begin / 没画过内容时返回的层 invalid()。
    TransparentLayer layer() const;

private:
    void EnsureTarget(int w, int h);
    void UploadCommonUniforms(unsigned int prog, const Inputs& inputs);
    // 按「水上/水下 × 生产/调试」选 program（水上水下由相机 y vs level 决定，每帧常量；
    // 调试由 wave_debug != 0 决定）。
    unsigned int SelectProgram(const Inputs& inputs) const;

    ShaderManager* shader_mgr_ = nullptr;
    unsigned int prog_above_ = 0;         // 水上 · 生产
    unsigned int prog_below_ = 0;         // 水下 · 生产
    unsigned int prog_above_debug_ = 0;   // 水上 · 调试
    unsigned int prog_below_debug_ = 0;   // 水下 · 调试
    unsigned int vao_ = 0;
    WboTarget wbo_;
    bool has_content_ = false;
    bool initialized_ = false;
};

}  // namespace jpov

#endif  // JPOV_SRC_WATER_WATER_SKIN_RENDERER_H_
