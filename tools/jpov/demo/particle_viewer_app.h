// JPOV 粒子查看器（particle viewer）— 渲染核心 App
//
// 目的：展示本次试验最终选定的 7 种火焰 puff + 3 种烟 puff + 水花喷泉，并把控制项收敛为一组统一滑条：
//   粒子数 / 时间整体快慢 / 燃料块（正方体；开关 + X/Y/Z 平移 + scale）/
//   烟雾（类型 / 开关 / 照度 / 浓度）/ 火星（开关 / 数量 / 大小）/
//   火焰温度增益（含 3 套温度→颜色映射）/ 软深度（开关 + 过渡距离，A/B 用）/
//   卡片与管线 buff：朝向（view/vertical/facing/自适应）/ 真加性累积 / 火光照明 / 辉光
//
// 设计：
//   * 纹理：5 张 12×6「成对渐变」atlas（kPairMorph，pair_len=12，一块 = 两段形变）
//           + ben7（10×6 循环）+ hwrow（25×1 循环）
//   * 颜色：粒子本身不带温度通道；这里用归一化年龄推导温度 tau，
//           再经 fire_palette.h 的 3 套映射得到颜色（Blackbody / Cinematic / Cute）。

#ifndef JPOV_DEMO_PARTICLE_VIEWER_APP_H_
#define JPOV_DEMO_PARTICLE_VIEWER_APP_H_

#include <algorithm>
#include <array>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/demo/fire_palette.h"
#include "tools/jpov/demo/skylight_scene.h"
#include "tools/jpov/demo/view_config.h"
#include "tools/jpov/demo/viewer_app.h"
#include "tools/jpov/interface/particle_types.h"
#include "tools/jpov/interface/ui.h"
#include "tools/jpov/src/particles/particle_system.h"
#include <glog/logging.h>

namespace jpov_particle {

using jpov_viewer::kViewerWidth;
using jpov_viewer::kViewerHeight;
using jpov_viewer::kViewerFps;
using jpov_viewer::kViewerFontAlias;

// 7 种正式火焰纹理的采样方式。
enum class FirePlay : uint8_t {
    kLoop = 0,   // 整张 atlas 按 fps 循环（ben7 / hwrow）
    kPair = 1,   // 每粒子随机选一块，寿命走完块首→块尾（12×6 形变 atlas）
};

struct FireTexEntry {
    const char* label;
    const char* file;
    int tx;
    int ty;
    FirePlay play;
    int pair_len;   // kPair 用
    float fps;      // kLoop 用
};

inline const FireTexEntry kFireTexes[] = {
    {"V4  手绘+M5",        "mp/flames_pairs_v4_12x6.png",   12, 6, FirePlay::kPair, 12, 0.0f},
    {"V3.4 F5_v3/S平滑",   "mp/flames_pairs_v34_12x6.png",  12, 6, FirePlay::kPair, 12, 0.0f},
    {"V7.1 F5=手绘",       "mp/flames_pairs_v71_12x6.png",  12, 6, FirePlay::kPair, 12, 0.0f},
    {"V6.1 S5=手绘",       "mp/flames_pairs_v61_12x6.png",  12, 6, FirePlay::kPair, 12, 0.0f},
    {"V8  可爱",           "mp/flames_pairs_v8_12x6.png",   12, 6, FirePlay::kPair, 12, 0.0f},
    {"ben7",               "candidates/cand07_ben7.png",    10, 6, FirePlay::kLoop,  2, 24.0f},
    {"hwrow",              "candidates/cand10_hwrow.png",   25, 1, FirePlay::kLoop,  2, 12.0f},
};
inline constexpr int kFireTexCount =
    static_cast<int>(sizeof(kFireTexes) / sizeof(kFireTexes[0]));

struct SmokeTexEntry {
    const char* label;
    const char* file;
    int tx;
    int ty;
    int pair_len;       // kPairMorph 每块帧数
    float alpha_scale;  // 密度归一化（见下方注释）
};

// 烟纹理列表（全部为 12×6 成对形变图集，kPairMorph）。
// alpha_scale = 密度归一化系数：
//   先按「整张 atlas 的平均 alpha」估初值，再用 viewer 实际渲染的 ROI 平均变暗量
//   迭代微调（同一火、同一发射参数，测 y=40..400 / x=430..850 相对同帧无烟 baseline）。
//   不同来源贴图的白度/覆盖率/空间分布不同，不做这一步换烟类型时整体浓淡会突变。
//   当前实测平均变暗量（每种类型从同一初始状态起算）：
//   v7.1 4.59 / danis-soft 4.47 / danis-repaint 4.43（差 <4%）。
inline const SmokeTexEntry kSmokeTexes[] = {
    {"火7.1 冒充烟",           "mp/flames_pairs_v71_12x6.png", 12, 6, 12, 0.84f},
    {"danis S5 柔边",          "smoke/danis_smoke_s5orig_soft_12x6.png", 12, 6, 12, 0.56f},
    {"danis 重绘 S1..S5",      "smoke/danis_repaint_12x6.png", 12, 6, 12, 0.75f},
};
inline constexpr int kSmokeTexCount =
    static_cast<int>(sizeof(kSmokeTexes) / sizeof(kSmokeTexes[0]));

// ── 水花（water splash）────────────────────────────────────────────────────
// 素材：/james_pm/danis/water_splash.png 里横排的 5 个水花（F1..F5）。
// 产线：S_i = 相邻关键帧的 FLOW 形变中点 → 6 条两段链 × 12 帧 → 12×6 图集。
// 2026-11-02 Danis 定稿：**flipbook 只保留 S5 FLOW 这一版**（F5 直出偏硬、
// S5 PROFILE 会「充气」，两版都删了）。水柱核心与顶点水花共用这一张图集。
inline constexpr const char* kWaterAtlasFile = "water/water_s5_flow_12x6.png";
inline constexpr const char* kEmberSpriteFile = "particles/ember_soft_dot.png";
inline constexpr int kWaterTilesX = 12;
inline constexpr int kWaterTilesY = 6;
inline constexpr int kWaterPairLen = 12;

inline jpov::particles::EmitterConfig MakeFireConfig() {
    jpov::particles::EmitterConfig c;
    c.origin = {0.0f, 0.22f, 0.0f};
    c.rate = 220.0f;
    c.shape = jpov::particles::ShapeKind::kCone;
    c.radius = 0.10f;
    c.cone_half_angle_deg = 32.0f;
    c.lifetime = {0.75f, 1.10f};
    c.speed = {0.20f, 0.45f};
    c.size_start = {0.15f, 0.21f};
    c.rotation = {0.0f, 6.2831853f};
    c.rotation_speed = {-1.4f, 1.4f};    // 出生随机自旋（弧度/秒）
    c.rotation_speed_decay = 0.85f;      // 自旋随寿命衰减，顶部不乱转
    c.gravity = {0.0f, 0.55f, 0.0f};
    c.drag = 1.0f;
    c.noise_enabled = true;
    c.noise_amp = 0.9f;
    c.noise_freq = 1.8f;
    c.use_color_over_life = false;     // 颜色由温度映射接管
    c.use_size_over_life = false;      // 形变由 atlas 负责，尺寸恒定
    c.flipbook = true;
    c.tiles_x = 12;
    c.tiles_y = 6;
    c.sheet_time_mode = jpov::particles::SheetTimeMode::kPairMorph;
    c.pair_len = 12;
    c.start_frame_random = true;
    c.align = jpov::AlignMode::kView;
    return c;
}

// 烟：参考备份 PR #196 的发射方式（小火团、慢速上浮、寿命长、尺寸持续放大），
// 团本身走 flipbook（kAlpha over），不是单张静态贴图。
inline jpov::particles::EmitterConfig MakeSmokeConfig() {
    jpov::particles::EmitterConfig c;
    c.origin = {0.0f, 0.55f, 0.0f};
    c.rate = 0.0f;                       // 只在火焰粒子死亡处 spawn
    c.shape = jpov::particles::ShapeKind::kCone;
    c.radius = 0.10f;
    c.cone_half_angle_deg = 26.0f;
    c.lifetime = {2.4f, 3.4f};
    c.speed = {0.14f, 0.30f};
    c.size_start = {0.08f, 0.14f};       // 出生小，靠 size_curve 长大
    c.rotation = {0.0f, 6.2831853f};
    c.gravity = {0.0f, 0.30f, 0.0f};
    c.drag = 0.55f;
    c.noise_enabled = true;
    c.noise_amp = 0.5f;
    c.noise_freq = 1.1f;
    c.use_color_over_life = true;
    jpov::particles::Gradient g;
    g.keys = {
        {0.00f, jpov::Color{0.10f, 0.10f, 0.12f, 0.10f}},
        {0.15f, jpov::Color{0.12f, 0.12f, 0.14f, 0.38f}},
        {0.60f, jpov::Color{0.16f, 0.16f, 0.18f, 0.26f}},
        {1.00f, jpov::Color{0.20f, 0.20f, 0.22f, 0.00f}},
    };
    c.color_over_life = g;
    c.use_size_over_life = true;
    c.size_curve.keys = {{0.0f, 0.90f}, {0.5f, 2.00f}, {1.0f, 3.40f}};
    c.flipbook = true;                   // 由具体烟类型设置 tiles / pair_len
    c.tiles_x = 12;
    c.tiles_y = 6;
    c.start_frame_random = true;         // kPairMorph 用它随机选块
    c.align = jpov::AlignMode::kView;
    c.emissive = false;   // 烟 = 吸收介质（渲染时求覆盖，不是发光求和）
    return c;
}

// 火星/余烬：极小、短命的发光点，从火焰上方冒出，受重力回落。
// 纯色（texture_id=0，texel=(1,1,1,1)），加法混合，无 flipbook。
inline jpov::particles::EmitterConfig MakeEmberConfig() {
    jpov::particles::EmitterConfig c;
    c.origin = {0.0f, 0.40f, 0.0f};
    c.rate = 20.0f;                      // 由 UI 的「火星数量」重算
    c.shape = jpov::particles::ShapeKind::kCone;
    c.radius = 0.10f;
    c.cone_half_angle_deg = 35.0f;
    c.lifetime = {0.6f, 1.4f};
    c.speed = {0.25f, 0.70f};
    c.size_start = {0.006f, 0.010f};     // 由 UI 的「火星大小」重算
    c.rotation = {0.0f, 6.2831853f};
    c.gravity = {0.0f, 0.25f, 0.0f};     // 先上升，随后被重力拉回
    c.drag = 0.70f;
    c.noise_enabled = true;
    c.noise_amp = 1.2f;
    c.noise_freq = 2.2f;
    c.use_color_over_life = true;
    jpov::particles::Gradient g;
    g.keys = {
        {0.00f, jpov::Color{1.80f, 1.40f, 0.60f, 0.00f}},   // 出生淡入
        {0.10f, jpov::Color{2.00f, 1.50f, 0.55f, 1.00f}},   // 白热
        {0.45f, jpov::Color{1.40f, 0.55f, 0.08f, 0.90f}},   // 橙
        {0.75f, jpov::Color{0.80f, 0.12f, 0.02f, 0.55f}},   // 暗红
        {1.00f, jpov::Color{0.25f, 0.02f, 0.00f, 0.00f}},   // 熄灭
    };
    c.color_over_life = g;
    c.use_size_over_life = true;
    c.size_curve.keys = {{0.0f, 0.60f}, {0.30f, 1.00f}, {1.0f, 0.30f}};
    c.flipbook = false;
    c.texture_id = 0;
    c.align = jpov::AlignMode::kVelocity;   // 火星沿速度方向对齐（见 renderer 的 kVelocity 分支）
    return c;
}

// 水花喷泉（单座），只用两层：
//   ① 水柱核心（MakeWaterCoreConfig）：窄锥，寿命 = t_apex = v/g，只活到抛物线顶点
//   ② 顶点水花（MakeWaterSplashConfig）：rate = 0，只在①的死亡点 SpawnAt
// 两层共用同一张 S5 FLOW 水花图集（kWaterAtlasFile），对齐一律 kView。
// 「外抛水滴」「落点泡沫」两层按 Danis 2026-11-02 反馈不做 —— 先看最简单结构。
inline jpov::particles::EmitterConfig MakeWaterSplashConfig() {
    jpov::particles::EmitterConfig c;
    c.origin = {0.0f, 0.06f, 0.0f};
    c.rate = 0.0f;                       // 只在核心死亡点 spawn
    c.shape = jpov::particles::ShapeKind::kCone;
    c.radius = 0.02f;
    c.cone_half_angle_deg = 85.0f;       // 朝上 + 85° ≈ 水平外抛
    c.emit_dir = {0.0f, 1.0f, 0.0f};
    c.lifetime = {0.45f, 0.65f};
    c.speed = {0.20f, 0.75f};
    c.size_start = {0.09f, 0.13f};
    c.rotation = {0.0f, 6.2831853f};
    c.rotation_speed = {-0.35f, 0.35f};   // 轻微自旋（不要翻跟头）
    c.rotation_speed_decay = 0.85f;
    c.gravity = {0.0f, -8.0f, 0.0f};      // 真重力方向：落回来
    c.drag = 0.10f;
    c.noise_enabled = true;
    c.noise_amp = 0.25f;
    c.noise_freq = 1.4f;
    c.use_color_over_life = true;
    // 水色：冷白（略偏蓝），alpha 两端 0 → 出生淡入、死亡淡出，避免硬弹。
    jpov::particles::Gradient g;
    g.keys = {
        {0.00f, jpov::Color{0.45f, 0.70f, 0.95f, 0.00f}},
        {0.12f, jpov::Color{0.55f, 0.78f, 1.00f, 0.55f}},
        {0.55f, jpov::Color{0.68f, 0.86f, 1.00f, 0.62f}},
        {0.86f, jpov::Color{0.82f, 0.93f, 1.00f, 0.32f}},
        {1.00f, jpov::Color{1.00f, 1.00f, 1.00f, 0.00f}},
    };
    c.color_over_life = g;
    c.use_size_over_life = true;
    // 出生偏小（刚溅起的一小团）→ 中段铺开 → 末段保持
    c.size_curve.keys = {{0.0f, 0.35f}, {0.30f, 1.00f}, {1.0f, 1.00f}};
    c.flipbook = true;
    c.tiles_x = kWaterTilesX;
    c.tiles_y = kWaterTilesY;
    c.sheet_time_mode = jpov::particles::SheetTimeMode::kPairMorph;
    c.pair_len = kWaterPairLen;
    c.start_frame_random = true;
    c.align = jpov::AlignMode::kView;   // 面向相机：俯瞰时不会穿帮
    c.emissive = true;   // 加法集：水花的亮部叠加（覆盖混合会糊成白烟）
    return c;
}

// 水柱核心：极窄锥 + 高发射率。贴图与顶点水花共用同一张水花图集，
// 体积由小到大（size_curve 0.20 → 1.00）⇒ 底部细、到顶铺开。
// 下面这些数值只是「速度倍率 = 1.0」的基准，运行时按面板/CLI 覆盖。
inline jpov::particles::EmitterConfig MakeWaterCoreConfig() {
    jpov::particles::EmitterConfig c;
    c.origin = {0.0f, 0.06f, 0.0f};
    c.rate = 90.0f;
    c.shape = jpov::particles::ShapeKind::kCone;
    c.radius = 0.020f;
    c.cone_half_angle_deg = 2.0f;
    c.emit_dir = {0.0f, 1.0f, 0.0f};
    c.lifetime = {0.25f, 0.30f};          // 基准；运行时 × 速度倍率（t_apex = v/g）
    c.speed = {2.60f, 2.85f};
    c.size_start = {0.018f, 0.030f};
    c.rotation = {0.0f, 6.2831853f};      // 随机滚转：打散"同一张贴图复制"感
    c.rotation_speed = {-0.5f, 0.5f};
    c.rotation_speed_decay = 1.0f;
    c.gravity = {0.0f, -6.0f, 0.0f};
    c.drag = 0.10f;
    c.noise_enabled = true;
    c.noise_amp = 0.08f;
    c.noise_freq = 1.4f;
    c.use_color_over_life = true;
    jpov::particles::Gradient g;
    g.keys = {
        {0.00f, jpov::Color{0.50f, 0.62f, 0.80f, 0.00f}},
        {0.10f, jpov::Color{0.72f, 0.84f, 1.02f, 0.80f}},
        {0.60f, jpov::Color{0.65f, 0.78f, 0.98f, 0.68f}},
        {1.00f, jpov::Color{0.50f, 0.60f, 0.80f, 0.00f}},
    };
    c.color_over_life = g;
    c.use_size_over_life = true;
    // 体积由小到大：刚离开喷口是一小团，升到顶点铺开
    c.size_curve.keys = {{0.0f, 0.20f}, {0.55f, 0.65f}, {1.0f, 1.00f}};
    c.flipbook = true;     // 由 viewer 换成水花图集
    c.sheet_time_mode = jpov::particles::SheetTimeMode::kPairMorph;
    c.pair_len = kWaterPairLen;
    // 水花不需要沿速度拉伸，用 kView 面向相机（俯瞰时也不会穿帮）。
    c.align = jpov::AlignMode::kView;
    c.stretched = false;
    c.emissive = true;
    return c;
}

class ParticleViewerApp : public JPOV {
public:
    using JPOV::JPOV;

    uint32_t ground_mesh_ = 0;
    jpov::PBRMaterial ground_mat_;
    uint32_t fuel_mesh_ = 0;
    jpov::PBRMaterial fuel_mat_;
    // 喷泉水池底座（扁平石台）。
    uint32_t basin_mesh_ = 0;
    uint32_t pool_mesh_ = 0;   // 水面（扁平大盒）
    jpov::PBRMaterial basin_mat_ =
        jpov::PBRMaterial::SolidColorMR({0.52f, 0.54f, 0.55f, 1.0f}, 0.0f, 0.85f);
    jpov::PBRMaterial pool_mat_ =
        jpov::PBRMaterial::SolidColorMR({0.20f, 0.32f, 0.40f, 1.0f}, 0.0f, 0.16f);
    jpov::PBRMaterial water_ground_mat_ =
        jpov::PBRMaterial::SolidColorMR({0.07f, 0.12f, 0.16f, 1.0f}, 0.0f, 0.25f);

    jpov_viewer::ViewConfig view_;
    jpov_skylight::SkyDegrees deg_;

    bool fire_enable_ = true;
    bool smoke_enable_ = true;
    bool ember_enable_ = true;
    int ui_scene_ = 0;   // 0 = 火焰（原样）；1 = 水花喷泉
    int last_scene_ = 0;
    jpov::particles::EmitterConfig fire_cfg_ = MakeFireConfig();
    jpov::particles::EmitterConfig smoke_cfg_ = MakeSmokeConfig();
    jpov::particles::EmitterConfig ember_cfg_ = MakeEmberConfig();
    jpov::particles::EmitterConfig water_cfg_ = MakeWaterSplashConfig();
    jpov::particles::EmitterConfig water_core_cfg_ = MakeWaterCoreConfig();
    jpov::particles::ParticleEmitter fire_emitter_;
    jpov::particles::ParticleEmitter smoke_emitter_;
    jpov::particles::ParticleEmitter ember_emitter_;
    jpov::particles::ParticleEmitter water_emitter_;
    jpov::particles::ParticleEmitter water_core_emitter_;
    bool fire_needs_reset_ = true;
    bool smoke_needs_reset_ = true;
    bool ember_needs_reset_ = true;
    bool water_needs_reset_ = true;
    int fire_choice_ = 0;
    int smoke_choice_ = 0;
    int smoke_choice_applied_ = 0;
    std::array<uint32_t, kFireTexCount> fire_choice_tex_{};
    std::array<uint32_t, kSmokeTexCount> smoke_choice_tex_{};
    uint32_t water_tex_ = 0;   // 水花图集（全场景一张）
    uint32_t ember_tex_ = 0;   // 火星软圆点（单张，纯 alpha 形状）
    bool frame_blend_ = true;

    // ---- 统一滑条（Danis 指定）----
    float ui_particle_count_ = 40.0f;    // 目标粒子数（1..100）
    float ui_fire_size_ = 0.18f;         // 粒子世界尺寸（size_start 的上界）
    float ui_time_scale_ = 1.0f;         // 时间整体快慢
    bool ui_fuel_enable_ = true;         // 燃料块（正方体，可平移/缩放）
    float ui_fuel_x_ = 0.0f;             // 燃料块平移 X
    float ui_fuel_y_ = 0.0f;             // 燃料块平移 Y（上下）
    float ui_fuel_z_ = 0.0f;             // 燃料块平移 Z
    float ui_fuel_scale_ = 0.125f;       // 燃料块整体 scale（正方体边长）
    float ui_smoke_bright_ = 1.0f;       // 烟雾整体照度
    float ui_smoke_density_ = 1.0f;      // 烟雾浓度（在 alpha_scale 之外的整体乘子）
    float ui_ember_count_ = 60.0f;       // 火星目标数量（0..80）
    float ui_ember_size_ = 0.020f;       // 火星世界尺寸（米，2..40mm；软圆点核心比 quad 小）
    // 火星朝向：true = kVelocity（沿速度对齐 + 拉伸成短流线，火花的正确画法）；
    // false = kView（旧行为，只做 A/B 用）。
    bool ui_ember_velocity_align_ = true;
    float ui_ember_stretch_ = 3.0f;      // 拉伸系数（每 m/s，仅 kVelocity 时生效）
    float ui_water_count_ = 100.0f;       // 喷泉目标存活粒子数（40..200，含核心+水花）
    float ui_water_size_ = 0.36f;        // 水花世界尺寸（米）
    float ui_water_speed_ = 1.2f;        // 喷射速度倍率（喷泉高度）
    float ui_water_spread_ = 1.0f;       // 锥角倍率（张开程度）
    float ui_water_opacity_ = 0.55f;     // 水花整体不透明度（叠乘在逐粒子 alpha 上）
    bool ui_water_emissive_ = true;      // true = 水花走加法集（水花是亮→暗的叠加，观感最像水）
    float ui_temp_gain_ = 1.0f;          // 火焰温度增益
    bool ui_soft_depth_ = true;          // 软深度开关（关 = 旧 2cm 硬切，便于 A/B）
    float ui_soft_depth_m_ = 0.08f;      // 软深度淡出过渡距离（视空间米）
    int ui_align_mode_ = 0;              // 广告牌朝向：0=view 1=vertical 2=facing 3=自适应 blend
    bool ui_fire_light_ = false;         // 火光照明（跟随火焰的点光源）
    float ui_fire_light_intensity_ = 6.0f;  // 火光强度
    bool ui_bloom_ = false;              // 辉光（tone map 前的高亮提取 + 多级模糊）
    float ui_bloom_intensity_ = 0.8f;    // 辉光强度
    float ui_bloom_threshold_ = 0.6f;    // 辉光亮度门槛（HDR 线性；越低越"发光"）
    int ui_palette_ = 1;                 // 0=Blackbody 1=Cinematic 2=Cute

    jpov::particles::Rng sub_rng_{20261015u};
    jpov::particles::Rng water_rng_{20261110u};

    void InstallTextMeasure() { ui_.SetTextMeasure(&ParticleViewerApp::TextWidth, this); }
    void SetShowPanel(bool show) { show_panel_ = show; }

    // 本帧软深度设置：开着就带过渡距离，关着就 nullopt（= 旧硬判据，零回归）。
    // 火焰 / 烟 / 火星三层共用同一个 UI 值 —— 验收只关心这一个开关。
    // 本帧广告牌朝向（火/烟两层共用面板上的「朝向」下拉）。
    // 火星层由自己的「火星速度对齐」开关控制（kVelocity / kView），不受它影响。
    jpov::AlignMode AlignForCommand() const {
        switch (ui_align_mode_) {
            case 1:
                return jpov::AlignMode::kVertical;
            case 2:
                return jpov::AlignMode::kFacing;
            case 3:
                return jpov::AlignMode::kViewVerticalBlend;
            default:
                return jpov::AlignMode::kView;
        }
    }

    std::optional<float> SoftDepthForCommand() const {
        if (!ui_soft_depth_) {
            return std::nullopt;
        }
        return ui_soft_depth_m_;
    }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        cmds->camera.fbo_3d_width_ = kViewerWidth;
        cmds->camera.fbo_3d_height_ = kViewerHeight;
        if (show_panel_) {
            float dx = 0.0f, dy = 0.0f, scroll = 0.0f;
            if (input.right.IsDrag()) { dx = input.mouse_dx; dy = input.mouse_dy; }
            if (input.scroll_delta != 0.0f) { scroll = input.scroll_delta; }
            jpov_viewer::ApplyInput(&view_, dx, dy, scroll,
                                    static_cast<int>(winfo.width),
                                    static_cast<int>(winfo.height));
        }
        if (ui_scene_ != last_scene_) {
            if (ui_scene_ == 1) {
                // 切到水花场景：默认机位 + 清空旧粒子（否则会看到冻结的一帧突然复活）。
                view_.R = 1.15;
                view_.phi = 0.10;
                view_.theta = 0.30;
                water_needs_reset_ = true;
            }
            last_scene_ = ui_scene_;
        }
        cmds->camera.position = view_.Position();
        // 水花喷泉整体在 y∈[0, 0.9]，把视点抬到 0.32 才能居中（火焰仍看原点）。
        cmds->camera.target = (ui_scene_ == 1) ? jpov::Vec3f{0.0f, 0.22f, 0.0f}
                                               : jpov_viewer::ViewConfig::Target();
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = 60.0f;
        cmds->camera.near = 0.05f;
        cmds->camera.far = 1000.0f;

        // 水花场景：把太阳拍高一点（45°）——低太阳下地面/水面几乎是黑的，
        // 白色水花飘在黑底上会读成“烟花/雪”；亮环境下才有水的反光。
        jpov_skylight::SkyDegrees sky_deg = deg_;
        if (ui_scene_ == 1) {
            sky_deg.sun_elev_deg = 45.0f;
            sky_deg.sun_azim_deg = 35.0f;
            sky_deg.turbidity = 3.0f;
        }
        const jpov_skylight::SkyLighting nl =
            jpov_skylight::MakeSkyLighting(sky_deg, /*tricolor_ambient=*/false);
        cmds->sky = nl.sky;
        cmds->sun = nl.dir_light;
        cmds->ambient = nl.ambient;
        cmds->tone_mapping = true;

        if (ui_bloom_) {
            jpov::BloomConfig bc;
            bc.enabled = true;
            bc.intensity = ui_bloom_intensity_;
            bc.threshold = ui_bloom_threshold_;
            cmds->bloom = bc;
        }

        cmds->DrawObject3D(ground_mesh_,
                           (ui_scene_ == 1) ? water_ground_mat_ : ground_mat_,
                           {0.0f, 0.0f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        if (ui_fuel_enable_ && ui_scene_ == 0) {
            const float s = ui_fuel_scale_;
            cmds->DrawObject3D(fuel_mesh_, fuel_mat_,
                               {ui_fuel_x_, ui_fuel_y_ + 0.5f * s, ui_fuel_z_},
                               {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                               /*scale=*/s);
        }

        // ── 火光照明：一个跟随火焰的暖色点光源（火焰本身不受光，受光的是地面/燃料块）──
        // 强度按帧号做轻微闪烁（±8%）+ 位置微抖，避免"死灯"感。
        if (ui_fire_light_) {
            const float base_y = ui_fuel_enable_
                ? (ui_fuel_y_ + ui_fuel_scale_ + 0.12f) : 0.22f;
            const float ph = static_cast<float>(frame_count) * 0.37f;
            const float flicker =
                1.0f + 0.08f * std::sin(ph * 6.1f) + 0.04f * std::sin(ph * 17.3f);
            jpov::PointLight light;
            light.position = {ui_fuel_x_ + 0.01f * std::sin(ph * 3.7f),
                              base_y, ui_fuel_z_ + 0.01f * std::cos(ph * 4.3f)};
            light.color = {1.0f, 0.52f, 0.18f, 1.0f};
            light.linear_radius = 2.5f;
            light.physical_radius = 0.06f;
            light.intensity = ui_fire_light_intensity_ * flicker;
            cmds->point_lights.push_back(light);
        }

        // ── 懒加载纹理 ──
        const int fc = (fire_choice_ < 0) ? 0
                     : ((fire_choice_ >= kFireTexCount) ? kFireTexCount - 1 : fire_choice_);
        if (kFireTexes[fc].file[0] != '\0' && fire_choice_tex_[fc] == 0) {
            const std::string rel = std::string("textures/") + kFireTexes[fc].file;
            const std::string p = FindTexture(rel.c_str());
            if (!p.empty()) {
                fire_choice_tex_[fc] = RegisterTexture(p);
                LOG(INFO) << "[particle_viewer] fire tex = " << p;
            }
        }
        const int sc = (smoke_choice_ < 0) ? 0
                     : ((smoke_choice_ >= kSmokeTexCount) ? kSmokeTexCount - 1
                                                          : smoke_choice_);
        if (sc != smoke_choice_applied_) {
            smoke_choice_applied_ = sc;
            smoke_needs_reset_ = true;   // 换烟类型：清空旧粒子，避免新旧 atlas 混在一帧
        }
        if (smoke_choice_tex_[sc] == 0 && kSmokeTexes[sc].file[0] != '\0') {
            const std::string rel = std::string("textures/") + kSmokeTexes[sc].file;
            const std::string p = FindTexture(rel.c_str());
            if (!p.empty()) {
                smoke_choice_tex_[sc] = RegisterTexture(p);
                LOG(INFO) << "[particle_viewer] smoke tex = " << p;
            }
        }

        const float life_avg = 0.5f * (fire_cfg_.lifetime.min + fire_cfg_.lifetime.max);
        const float dt = (1.0f / static_cast<float>(kViewerFps)) * ui_time_scale_;

        // ── 火焰 ──
        std::vector<jpov::Vec3f> flame_deaths;
        std::vector<jpov::ParticleInstance> finst;
        if (ui_scene_ == 0 && fire_enable_) {
            fire_cfg_.rate = ui_particle_count_ / std::max(life_avg, 1e-3f);
            fire_cfg_.size_start = {ui_fire_size_ * 0.6f, ui_fire_size_};
            const float base_y = ui_fuel_enable_
                ? (ui_fuel_y_ + ui_fuel_scale_ + 0.01f) : 0.22f;
            fire_cfg_.origin = {ui_fuel_x_, base_y, ui_fuel_z_};
            fire_cfg_.tiles_x = kFireTexes[fc].tx;
            fire_cfg_.tiles_y = kFireTexes[fc].ty;
            fire_cfg_.start_frame_random = true;
            if (kFireTexes[fc].play == FirePlay::kPair) {
                fire_cfg_.sheet_time_mode = jpov::particles::SheetTimeMode::kPairMorph;
                fire_cfg_.pair_len = kFireTexes[fc].pair_len;
                // 火恒为发光体（emissive 默认 true）：贡献 = col.rgb·col.a，
                // 「RGB=白 / A=形状」的掩膜图集形状照样正确 —— 不再需要按图集类型切混合模式。
            } else {
                fire_cfg_.sheet_time_mode = jpov::particles::SheetTimeMode::kFps;
                fire_cfg_.sheet_fps = kFireTexes[fc].fps;
            }
            if (fire_needs_reset_) {
                fire_emitter_.SetConfig(fire_cfg_);
                fire_emitter_.Reset(20261019u);
                fire_needs_reset_ = false;
            }
            fire_emitter_.SetConfig(fire_cfg_);
            fire_emitter_.Update(dt, &finst, &flame_deaths);

            // 温度 → 颜色（统一调色入口）
            for (jpov::ParticleInstance& p : finst) {
                const float age = std::clamp(p.age01, 0.0f, 1.0f);
                const float tau = std::clamp((1.0f - age) * ui_temp_gain_, 0.0f, 1.0f);
                jpov::Color c = FirePaletteColor(ui_palette_, tau);
                const float fade_in = std::min(1.0f, age / 0.05f);
                const float fade_out = 1.0f - std::max(0.0f, (age - 0.72f) / 0.28f);
                c.a = std::clamp(fade_in * fade_out, 0.0f, 1.0f);
                p.color = c;
            }
        }

        // ── 烟 ──
        // 发射逻辑参考备份 PR #196：火焰死亡点概率 spawn，小团慢速上浮，寿命内放大。
        if (ui_scene_ == 0 && smoke_enable_) {
    const SmokeTexEntry& smoke = kSmokeTexes[sc];
    smoke_cfg_.tiles_x = smoke.tx;
    smoke_cfg_.tiles_y = smoke.ty;
    smoke_cfg_.flipbook = true;
    smoke_cfg_.sheet_cycles = 1.0f;
    smoke_cfg_.sheet_time_mode = jpov::particles::SheetTimeMode::kPairMorph;
    smoke_cfg_.pair_len = smoke.pair_len;
    smoke_cfg_.start_frame_random = true;   // 随机选一条形变链
            if (smoke_needs_reset_) {
                smoke_emitter_.SetConfig(smoke_cfg_);
                smoke_emitter_.Reset(20261015u);
                smoke_needs_reset_ = false;
            }
            const float smoke_y = ui_fuel_enable_
                ? (ui_fuel_y_ + ui_fuel_scale_ + 0.25f) : 0.55f;
            smoke_cfg_.origin = {ui_fuel_x_, smoke_y, ui_fuel_z_};
            smoke_emitter_.SetConfig(smoke_cfg_);
            for (const jpov::Vec3f& dp : flame_deaths) {
                if (sub_rng_.Next01() < 0.55f) { smoke_emitter_.SpawnAt(dp); }
            }
            std::vector<jpov::ParticleInstance> sinst;
            smoke_emitter_.Update(dt, &sinst);
            const float density = smoke.alpha_scale * ui_smoke_density_;
            for (jpov::ParticleInstance& si : sinst) {
                si.color.r *= ui_smoke_bright_;
                si.color.g *= ui_smoke_bright_;
                si.color.b *= ui_smoke_bright_;
                si.color.a = std::clamp(si.color.a * density, 0.0f, 1.0f);
            }
            if (!sinst.empty() && smoke_choice_tex_[sc] != 0) {
                jpov::ParticleRenderCommand spc;
                spc.particles = std::move(sinst);
                spc.texture_id = smoke_choice_tex_[sc];
                spc.tiles_x = smoke_cfg_.tiles_x;
                spc.tiles_y = smoke_cfg_.tiles_y;
                spc.flipbook = true;
                spc.align = AlignForCommand();
                // 烟是**吸收介质**：走覆盖集（会遮挡背景），不是发光求和。
                spc.emissive = false;
                spc.frame_blend = frame_blend_;
                spc.soft_depth_m = SoftDepthForCommand();
                cmds->DrawParticles(std::move(spc));
            }
        }

        const uint32_t fire_tex = fire_choice_tex_[fc];
        if (ui_scene_ == 0 && fire_enable_ && !finst.empty() && fire_tex != 0) {
            jpov::ParticleRenderCommand pc;
            pc.particles = std::move(finst);
            pc.texture_id = fire_tex;
            pc.tiles_x = fire_cfg_.tiles_x;
            pc.tiles_y = fire_cfg_.tiles_y;
            pc.flipbook = fire_cfg_.flipbook;
            pc.align = AlignForCommand();
            pc.frame_blend = frame_blend_;
            pc.soft_depth_m = SoftDepthForCommand();
            cmds->DrawParticles(std::move(pc));
        }

        // ── 火星 / 余烬 ──
        // 一层：软圆点 + 沿速度拉伸（kVelocity），从火焰上方冒出；数量/大小只由 UI 控制。
        {
            if (ember_tex_ == 0) {
                const std::string rel = std::string("textures/") + kEmberSpriteFile;
                const std::string p = FindTexture(rel.c_str());
                if (!p.empty()) {
                    // 火星屏幕上只有几像素：不开 mipmap 会闪成噪点。
                    jpov::TextureOptions opts;
                    opts.mipmap = true;
                    ember_tex_ = RegisterTexture(p, opts);
                    LOG(INFO) << "[particle_viewer] ember tex = " << p;
                }
            }
            const float life_avg = 0.5f * (ember_cfg_.lifetime.min + ember_cfg_.lifetime.max);
            ember_cfg_.rate = (ui_scene_ == 0 && ember_enable_)
                ? ui_ember_count_ / std::max(life_avg, 1e-3f) : 0.0f;
            ember_cfg_.size_start = {ui_ember_size_ * 0.6f, ui_ember_size_};
            const float base_y = ui_fuel_enable_
                ? (ui_fuel_y_ + ui_fuel_scale_ + 0.18f) : 0.35f;
            ember_cfg_.origin = {ui_fuel_x_, base_y, ui_fuel_z_};
            if (ember_needs_reset_) {
                ember_emitter_.SetConfig(ember_cfg_);
                ember_emitter_.Reset(20261019u);
                ember_needs_reset_ = false;
            }
            ember_emitter_.SetConfig(ember_cfg_);
            std::vector<jpov::ParticleInstance> einst;
            ember_emitter_.Update(dt, &einst);
            if (ui_scene_ == 0 && ember_enable_ && !einst.empty()) {
                jpov::ParticleRenderCommand ec;
                ec.particles = std::move(einst);
                ec.texture_id = ember_tex_;   // 0 = 回退纯色（未找到贴图时仍是可见的方块）
                ec.flipbook = false;
                ec.align = ui_ember_velocity_align_ ? jpov::AlignMode::kVelocity
                                                    : jpov::AlignMode::kView;
                // 拉伸只对 kVelocity 有意义（up 轴 = 速度在屏幕上的投影）。
                ec.stretched = ui_ember_velocity_align_;
                ec.stretch_scale = ui_ember_stretch_;
                ec.soft_depth_m = SoftDepthForCommand();
                cmds->DrawParticles(std::move(ec));
            }
        }

        // ── 水花喷泉（单座）──
        // 两层：
        //   ① 水柱核心：窄锥，活到抛物线顶点（t_apex = v/g），体积由小到大
        //   ② 顶点水花：rate=0，只在①的死亡点 SpawnAt，朝上 85° 锥 + 重力落回
        // 两层共用同一张 S5 FLOW 水花图集；对齐一律 kView（俯瞰不穿帮）。
        if (ui_scene_ == 1) {
            if (water_tex_ == 0) {
                const std::string rel = std::string("textures/") + kWaterAtlasFile;
                const std::string p = FindTexture(rel.c_str());
                if (!p.empty()) {
                    // 粒子只有几厘米，256px/cell 的图集不开 mipmap 会严重闪烁、像盐粒。
                    jpov::TextureOptions opts;
                    opts.mipmap = true;
                    water_tex_ = RegisterTexture(p, opts);
                    LOG(INFO) << "[particle_viewer] water tex = " << p;
                }
            }

            // 核心寿命 = t_apex = v/g，与「喷射高度」成正比 → 无论喷多高都死在顶点。
            // 基准 {0.25,0.30}s 是「速度倍率 1.0」的值；默认 1.2 时即 {0.30,0.36}s。
            const float spd = ui_water_speed_;
            water_core_cfg_.lifetime = {0.25f * spd, 0.30f * spd};
            const float core_life =
                0.5f * (water_core_cfg_.lifetime.min + water_core_cfg_.lifetime.max);
            // 预算 40..200（默认 100）：核心占 55%，其余留给顶点水花。
            water_core_cfg_.rate =
                ui_water_count_ * 0.55f / std::max(core_life, 1e-3f);
            // 速度区间收窄 ⇒ 相邻水花间距均匀，不会一段密一段稀（串珠）。
            water_core_cfg_.speed = {2.60f * spd, 2.85f * spd};
            water_core_cfg_.cone_half_angle_deg =
                std::clamp(2.0f * ui_water_spread_, 0.5f, 60.0f);
            water_core_cfg_.size_start = {ui_water_size_ * 0.16f, ui_water_size_ * 0.26f};
            water_core_cfg_.tiles_x = kWaterTilesX;
            water_core_cfg_.tiles_y = kWaterTilesY;
            water_core_cfg_.pair_len = kWaterPairLen;

            water_cfg_.size_start = {ui_water_size_ * 0.55f, ui_water_size_ * 0.75f};
            water_cfg_.speed = {0.20f * ui_water_speed_, 0.75f * ui_water_speed_};
            water_cfg_.tiles_x = kWaterTilesX;
            water_cfg_.tiles_y = kWaterTilesY;
            water_cfg_.pair_len = kWaterPairLen;

            if (water_needs_reset_) {
                water_emitter_.SetConfig(water_cfg_);
                water_emitter_.Reset(20261110u);
                water_core_emitter_.SetConfig(water_core_cfg_);
                water_core_emitter_.Reset(20261111u);
                water_needs_reset_ = false;
            }

            // 底座石台 + 水面（纯平面 quad，避免扁盒子的侧壁暗边）。
            cmds->DrawObject3D(pool_mesh_, pool_mat_, {0.0f, 0.008f, 0.0f},
                               {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
            cmds->DrawObject3D(basin_mesh_, basin_mat_, {0.0f, 0.030f, 0.0f},
                               {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                               /*scale=*/0.34f);

            // ① 水柱核心：上升段 + 收集死亡点（≈ 抛物线顶点）
            water_core_emitter_.SetConfig(water_core_cfg_);
            std::vector<jpov::Vec3f> core_deaths;
            std::vector<jpov::ParticleInstance> cinst;
            water_core_emitter_.Update(dt, &cinst, &core_deaths);

            // ② 顶点水花：每个死亡点原地生成一朵
            water_emitter_.SetConfig(water_cfg_);
            for (const jpov::Vec3f& p : core_deaths) {
                water_emitter_.SpawnAt(p);
            }
            std::vector<jpov::ParticleInstance> winst;
            water_emitter_.Update(dt, &winst);

            const float walpha = std::clamp(ui_water_opacity_, 0.0f, 2.0f);
            for (jpov::ParticleInstance& p : winst) {
                p.color.a = std::clamp(p.color.a * walpha, 0.0f, 1.0f);
                if (ui_water_emissive_) {
                    // 加法集：多层叠加会累加，颜色要压暗一点（略偏青蓝）
                    p.color.r *= 0.30f;
                    p.color.g *= 0.34f;
                    p.color.b *= 0.40f;
                }
            }

            if (!winst.empty() && water_tex_ != 0) {
                jpov::ParticleRenderCommand wpc;
                wpc.particles = std::move(winst);
                wpc.texture_id = water_tex_;
                wpc.tiles_x = kWaterTilesX;
                wpc.tiles_y = kWaterTilesY;
                wpc.flipbook = true;
                wpc.align = jpov::AlignMode::kView;
                wpc.emissive = ui_water_emissive_;
                wpc.frame_blend = frame_blend_;
                wpc.soft_depth_m = SoftDepthForCommand();
                cmds->DrawParticles(std::move(wpc));
            }

            // 水柱核心那一批
            if (!cinst.empty() && water_tex_ != 0) {
                jpov::ParticleRenderCommand cpc;
                cpc.particles = std::move(cinst);
                cpc.texture_id = water_tex_;
                cpc.tiles_x = kWaterTilesX;
                cpc.tiles_y = kWaterTilesY;
                cpc.flipbook = true;
                cpc.align = jpov::AlignMode::kView;
                cpc.frame_blend = frame_blend_;
                cpc.emissive = true;
                cpc.soft_depth_m = SoftDepthForCommand();
                cmds->DrawParticles(std::move(cpc));
            }
        }


        if (show_panel_) {
            DrawPanel(input);
            ui_.End();
            ui_.Emit(cmds);
        }
    }

private:
    static float TextWidth(const char* text, float font_size, const char* /*alias*/,
                           void* userdata) {
        ParticleViewerApp* app = static_cast<ParticleViewerApp*>(userdata);
        return app->MeasureTextWidth(std::string(), text ? text : "", font_size);
    }

    static bool FileExists(const char* path) {
        std::ifstream f(path);
        return f.good();
    }
    static std::string ExeDir() {
#ifndef _WIN32
        char buf[4096];
        const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
        if (n > 0) {
            buf[n] = '\0';
            const std::string p(buf);
            const size_t s = p.find_last_of('/');
            if (s != std::string::npos) { return p.substr(0, s); }
        }
#endif
        return std::string();
    }
    static std::string FindTexture(const char* rel) {
        const std::string d = ExeDir();
        if (!d.empty()) {
            const std::string p = d + "/" + rel;
            if (FileExists(p.c_str())) { return p; }
        }
        if (FileExists(rel)) { return std::string(rel); }
        return std::string();
    }

    void DrawPanel(const jpov::InputSnapshot& input) {
        const float w = static_cast<float>(kViewerWidth);
        const float h = static_cast<float>(kViewerHeight);
        jpov::UiTheme theme = jpov::UiTheme::Default(15.0f);
        theme.font_alias = kViewerFontAlias;
        ui_.Begin(input, theme, w, h, 1000.0f / kViewerFps);

        const float x0 = 0.02f * w;
        const float labw = 52.0f;
        const float combo_x = x0 + labw + 6.0f;

        // 场景下拉：两种场景共用；选中哪个只画哪个的控件。
        {
            ui_.Text("场景", jpov::UiRect{{x0, 8.0f}, {labw, 26.0f}});
            std::vector<const char*> scenes = {"火焰", "水花喷泉"};
            ui_.Combo("场景", &ui_scene_, scenes,
                      jpov::UiRect{{combo_x, 8.0f}, {0.46f * w, 26.0f}});
        }

        if (ui_scene_ == 1) {
            // ── 水花场景：只留水花自己的参数（不出现火焰/烟/火星/燃料块）──
            const float colw = 0.30f * w;
            const float top = 48.0f;
            auto wrow = [&](int i) {
                return jpov::UiRect{{x0, top + i * 34.0f}, {colw, 24.0f}};
            };
            ui_.SliderFloat("水花数量", &ui_water_count_, wrow(0), 40.0f, 200.0f, 0);
            ui_.SliderFloat("水花大小", &ui_water_size_, wrow(1), 0.04f, 0.40f, 3);
            ui_.SliderFloat("喷射高度", &ui_water_speed_, wrow(2), 0.3f, 2.0f, 2);
            ui_.SliderFloat("张开", &ui_water_spread_, wrow(3), 0.3f, 2.0f, 2);
            ui_.SliderFloat("水花不透明度", &ui_water_opacity_, wrow(4), 0.05f, 1.5f, 2);
            ui_.Checkbox("水花加法（关 = 覆盖混合）", &ui_water_emissive_, wrow(5));
        } else {
            {
                ui_.Text("火焰", jpov::UiRect{{x0, 42.0f}, {labw, 26.0f}});
                std::vector<const char*> items;
                items.reserve(static_cast<size_t>(kFireTexCount));
                for (int i = 0; i < kFireTexCount; ++i) { items.push_back(kFireTexes[i].label); }
                ui_.Combo("火焰纹理", &fire_choice_, items,
                          jpov::UiRect{{combo_x, 42.0f}, {0.30f * w, 26.0f}});
            }
            {
                ui_.Text("烟", jpov::UiRect{{x0, 76.0f}, {labw, 26.0f}});
                std::vector<const char*> items;
                items.reserve(static_cast<size_t>(kSmokeTexCount));
                for (int i = 0; i < kSmokeTexCount; ++i) { items.push_back(kSmokeTexes[i].label); }
                ui_.Combo("烟纹理", &smoke_choice_, items,
                          jpov::UiRect{{combo_x, 76.0f}, {0.30f * w, 26.0f}});
            }
            {
                ui_.Text("温度", jpov::UiRect{{x0, 110.0f}, {labw, 26.0f}});
                std::vector<const char*> items;
                for (int i = 0; i < kFirePaletteCount; ++i) {
                    items.push_back(kFirePaletteNames[i]);
                }
                ui_.Combo("温度映射", &ui_palette_, items,
                          jpov::UiRect{{combo_x, 110.0f}, {0.30f * w, 26.0f}});
            }
            // 两列布局：第一列 = 火焰/烟/燃料块/软深度（17 行），第二列 = buff 类开关。
            const float colw = 0.24f * w;
            const float col2x = x0 + colw + 14.0f;
            const float top = h - 16.0f - (17 * 24.0f + 16 * 5.0f);
            auto row = [&](int i) {
                return jpov::UiRect{{x0, top + i * 29.0f}, {colw, 24.0f}};
            };
            auto row2 = [&](int i) {
                return jpov::UiRect{{col2x, top + i * 29.0f}, {colw, 24.0f}};
            };
            ui_.Checkbox("粒子火", &fire_enable_, row(0));
            ui_.SliderFloat("粒子数", &ui_particle_count_, row(1), 1.0f, 100.0f, 0);
            ui_.SliderFloat("时间快慢", &ui_time_scale_, row(2), 0.1f, 2.5f, 2);
            ui_.Checkbox("燃料块", &ui_fuel_enable_, row(3));
            ui_.SliderFloat("燃料块 X", &ui_fuel_x_, row(4), -0.8f, 0.8f, 2);
            ui_.SliderFloat("燃料块 Y", &ui_fuel_y_, row(5), -0.3f, 0.8f, 2);
            ui_.SliderFloat("燃料块 Z", &ui_fuel_z_, row(6), -0.8f, 0.8f, 2);
            ui_.SliderFloat("燃料块 scale", &ui_fuel_scale_, row(7), 0.05f, 0.6f, 2);
            ui_.Checkbox("烟雾", &smoke_enable_, row(8));
            ui_.SliderFloat("烟雾照度", &ui_smoke_bright_, row(9), 0.0f, 3.0f, 2);
            ui_.SliderFloat("烟雾浓度", &ui_smoke_density_, row(10), 0.0f, 3.0f, 2);
            ui_.Checkbox("火星", &ember_enable_, row(11));
            ui_.SliderFloat("火星数量", &ui_ember_count_, row(12), 0.0f, 80.0f, 0);
            ui_.SliderFloat("火星大小", &ui_ember_size_, row(13), 0.002f, 0.040f, 3);
            ui_.SliderFloat("温度增益", &ui_temp_gain_, row(14), 0.5f, 2.0f, 2);
            ui_.Checkbox("软深度", &ui_soft_depth_, row(15));
            ui_.SliderFloat("软深度距离", &ui_soft_depth_m_, row(16), 0.01f, 0.5f, 3);

            // ── 第二列：卡片/管线 buff ──
            {
                std::vector<const char*> align_items;
                align_items.push_back("视图 view");
                align_items.push_back("竖直 vertical");
                align_items.push_back("面向 facing");
                align_items.push_back("自适应 blend");
                ui_.Combo("朝向", &ui_align_mode_, align_items, row2(0));
            }
            ui_.Checkbox("火光照明", &ui_fire_light_, row2(1));
            ui_.SliderFloat("火光强度", &ui_fire_light_intensity_, row2(2), 0.0f, 20.0f, 1);
            ui_.Checkbox("辉光 Bloom", &ui_bloom_, row2(3));
            ui_.SliderFloat("辉光强度", &ui_bloom_intensity_, row2(4), 0.0f, 2.0f, 2);
            ui_.SliderFloat("辉光门槛", &ui_bloom_threshold_, row2(5), 0.2f, 2.0f, 2);
            ui_.Checkbox("火星速度对齐", &ui_ember_velocity_align_, row2(6));
            ui_.SliderFloat("火星拉伸", &ui_ember_stretch_, row2(7), 0.0f, 8.0f, 1);
        }
    }

    bool show_panel_ = true;
    jpov::Ui ui_;
};

}  // namespace jpov_particle

#endif  // JPOV_DEMO_PARTICLE_VIEWER_APP_H_
