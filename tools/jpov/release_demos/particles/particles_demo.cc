// JPOV Feature Demo — 广告牌粒子（DrawParticles）
//
// 这个 demo 回答的问题是：**一批已经解算好的粒子面片，怎么分成「发光」与「吸收」两类画？**
// 场景 = 黄昏篝火（火 + 火星 + 烟 + 炭床）+ 右侧一座水花喷泉。
//
// 火/烟/火星三层**直接照搬 particle viewer 的发射内核与参数**（见 viewer_particles.h：
// 与 src/particles/particle_system 同源），只保留本场景的火塘石圈基座；
// 水花用 S5 FLOW 图集（水柱核心 + 顶点水花两层）。
//
// 三个教学点：
//   ① **发光体求和、吸收体求覆盖**：火/水花走 emissive=true（不遮挡背景，叠加变亮）；
//      烟必须 emissive=false（否则变成「不遮挡背景的发光霾」）。
//   ② **朝向**：火与水花用 kView（面向相机，俯瞰不穿帮），火星用 kVelocity。
//   ③ **软深度**：soft_depth_m 让粒子贴近地面时淡出，而不是一刀切。
//
// 交互：右键拖拽 = 转视角，滚轮 = 缩放，Tab = 面板，F3 = JPOV 调试面板（默认开）；
//       1–4 = 单独看某一层（再按一次恢复全部）。
//
// 构建：tools/jpov/release_demos/particles/build_demo.sh

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "demo_kit.h"
#include "jpov/jpov.h"
#include "viewer_particles.h"

namespace {

using demo_kit::Lang;

struct State {
    bool fire = true;
    bool embers = true;
    bool smoke = true;
    bool splash = true;
    // 以下四个 = particle viewer 面板上的同名滑条，默认值也照抄 viewer。
    float fire_count = 80.0f;   // [1, 100] 火焰目标存活粒子数
    float fire_size = 0.18f;    // [0.05, 0.5] 火焰单粒子世界尺寸（米）
    float time_scale = 1.0f;    // [0.2, 2] 时间快慢（发射/上浮整体缩放）
    float soft_depth = 0.08f;   // [0.02, 1] 软深度过渡距离（米，viewer 默认 0.08）
};

constexpr float kPi = 3.14159265358979323846f;
constexpr float kGroundHalf = 60.0f;
// 火塘基座（石圈 + 柴）保留；火焰发射原点 = 基座顶面 + 0.01，与 viewer 的
// 「fuel 顶面 + 0.01」同一约定（gold 里就是 0.26）。
const jpov::Vec3f kFire = {0.0f, 0.26f, 0.0f};
const jpov::Vec3f kFountain = {2.9f, 0.10f, 0.2f};

// 确定性伪随机：同一份输入每帧/每次运行都一样（截图可复现）。
float Hash01(uint32_t seed) {
    seed ^= seed >> 16;
    seed *= 0x7feb352du;
    seed ^= seed >> 15;
    seed *= 0x846ca68bu;
    seed ^= seed >> 16;
    return static_cast<float>(seed & 0xFFFFFFu) / static_cast<float>(0x1000000);
}

struct Stop {
    float t, r, g, b, a;
};
jpov::Color Ramp(const Stop* stops, int n, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    if (t <= stops[0].t) return {stops[0].r, stops[0].g, stops[0].b, stops[0].a};
    for (int i = 1; i < n; ++i) {
        if (t <= stops[i].t) {
            const float span = std::max(stops[i].t - stops[i - 1].t, 1e-6f);
            const float f = (t - stops[i - 1].t) / span;
            return {stops[i - 1].r + (stops[i].r - stops[i - 1].r) * f,
                    stops[i - 1].g + (stops[i].g - stops[i - 1].g) * f,
                    stops[i - 1].b + (stops[i].b - stops[i - 1].b) * f,
                    stops[i - 1].a + (stops[i].a - stops[i - 1].a) * f};
        }
    }
    return {stops[n - 1].r, stops[n - 1].g, stops[n - 1].b, stops[n - 1].a};
}

enum class Kind { kFire, kEmber, kSmoke, kWaterCore, kWaterSplash };

// 一层粒子的全部差异都在这张表里 —— 下面 Emit() 是同一段代码。
struct LayerSpec {
    Kind kind;
    float count;           // 基础数量（× density）
    float life_min, life_max;
    float cycle;           // 每秒推进多少个「寿命」
    jpov::Vec3f origin;
    float radius;          // 出生点半径
    float rise_min, rise_max;
    float outward;         // 横向初速（水花外抛）
    float gravity;         // 正 = 浮力上冲，负 = 下落
    float size0, size1;    // 出生 / 死亡尺寸（米）
    float size_curve;      // 尺寸随寿命的额外增长系数（1 = 线性）
    float frame_speed;     // flipbook 每秒推进的帧数（行内）
    float wind;            // 风系数（0 = 不受风）
    bool align_view;       // true = kView，false = kVelocity
    bool stretched;
    float stretch_scale;
    bool emissive;
    bool chain;            // true = 12 帧/行的成对形变图集
    uint32_t texture;
    int tiles_x, tiles_y;
};

jpov::Color ColorFor(Kind kind, float age01) {
    switch (kind) {
        case Kind::kFire: {
            // Cinematic 温度映射（与 particle viewer 的默认调色一致）。
            // tau = 1 最热；年龄越大越冷。
            static const Stop kStops[] = {
                {0.00f, 0.10f, 0.010f, 0.000f, 1.0f},
                {0.25f, 0.70f, 0.090f, 0.010f, 1.0f},
                {0.50f, 1.20f, 0.380f, 0.040f, 1.0f},
                {0.75f, 1.55f, 0.820f, 0.180f, 1.0f},
                {1.00f, 1.80f, 1.550f, 1.150f, 1.0f},
            };
            jpov::Color c = Ramp(kStops, 5, 1.0f - age01);
            const float fade_in = std::min(1.0f, age01 / 0.05f);
            const float fade_out = 1.0f - std::max(0.0f, (age01 - 0.72f) / 0.28f);
            c.a = std::clamp(fade_in * fade_out * 0.55f, 0.0f, 1.0f);
            return c;
        }
        case Kind::kEmber: {
            static const Stop kStops[] = {
                {0.00f, 1.80f, 1.40f, 0.60f, 0.00f},
                {0.10f, 2.00f, 1.50f, 0.55f, 1.00f},
                {0.45f, 1.40f, 0.55f, 0.08f, 0.90f},
                {0.75f, 0.80f, 0.12f, 0.02f, 0.55f},
                {1.00f, 0.25f, 0.02f, 0.00f, 0.00f},
            };
            return Ramp(kStops, 5, age01);
        }
        case Kind::kSmoke: {
            // danis S5 柔边：色带照抄 particle viewer 的 MakeSmokeConfig，
            // alpha 再乘该烟类型的归一化系数 0.56（见 kSmokeTexes）。
            static const Stop kStops[] = {
                {0.00f, 0.10f, 0.10f, 0.12f, 0.10f},
                {0.15f, 0.12f, 0.12f, 0.14f, 0.38f},
                {0.60f, 0.16f, 0.16f, 0.18f, 0.26f},
                {1.00f, 0.20f, 0.20f, 0.22f, 0.00f},
            };
            jpov::Color c = Ramp(kStops, 4, age01);
            c.a *= 0.56f;
            return c;
        }
        case Kind::kWaterCore: {
            static const Stop kStops[] = {
                {0.00f, 0.50f, 0.62f, 0.80f, 0.00f},
                {0.10f, 0.72f, 0.84f, 1.02f, 0.80f},
                {0.60f, 0.65f, 0.78f, 0.98f, 0.68f},
                {1.00f, 0.50f, 0.60f, 0.80f, 0.00f},
            };
            return Ramp(kStops, 4, age01);
        }
        case Kind::kWaterSplash: {
            static const Stop kStops[] = {
                {0.00f, 0.45f, 0.70f, 0.95f, 0.00f},
                {0.12f, 0.55f, 0.78f, 1.00f, 0.55f},
                {0.55f, 0.68f, 0.86f, 1.00f, 0.62f},
                {0.86f, 0.82f, 0.93f, 1.00f, 0.32f},
                {1.00f, 1.00f, 1.00f, 1.00f, 0.00f},
            };
            return Ramp(kStops, 5, age01);
        }
    }
    return {1.0f, 1.0f, 1.0f, 1.0f};
}

class ParticlesDemo : public JPOV {
public:
    using JPOV::JPOV;

    void Setup(bool panel_available) {
        ground_mesh_ = RegisterMesh(demo_kit::GroundQuad(kGroundHalf));
        stone_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.22f, 0.16f, 0.22f));
        log_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.09f, 0.09f, 0.7f));
        basin_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.62f, 0.06f, 0.62f));
        water_surface_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.56f, 0.010f, 0.56f));
        coal_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.10f, 0.06f, 0.10f));
        ground_material_ = demo_kit::GrayMaterial(0.22f, 0.0f, 0.75f);
        stone_material_ = demo_kit::GrayMaterial(0.48f, 0.0f, 0.90f);
        log_material_ = demo_kit::GrayMaterial(0.28f, 0.0f, 0.9f);
        bowl_material_ = demo_kit::GrayMaterial(0.45f, 0.0f, 0.55f);
        coal_material_ = jpov::PBRMaterial::SolidColorMR({0.05f, 0.02f, 0.01f, 1.0f},
                                                         0.0f, 0.95f);
        water_surface_material_ =
            jpov::PBRMaterial::SolidColorMR({0.05f, 0.13f, 0.17f, 1.0f}, 0.6f, 0.05f);
        coal_material_.emissive = {3.2f, 0.85f, 0.16f, 1.0f};

        const std::string fire = demo_kit::FindAsset("assets/flames_v71_12x6.png");
        const std::string smoke = demo_kit::FindAsset("assets/smoke_12x6.png");
        const std::string water = demo_kit::FindAsset("assets/water_12x6.png");
        const std::string ember = demo_kit::FindAsset("assets/ember.png");
        fire_tex_ = fire.empty() ? 0 : RegisterTexture(fire);
        smoke_tex_ = smoke.empty() ? 0 : RegisterTexture(smoke);
        water_tex_ = water.empty() ? 0 : RegisterTexture(water);
        if (!ember.empty()) {
            jpov::TextureOptions opts;
            opts.mipmap = true;
            ember_tex_ = RegisterTexture(ember, opts);
        }
        assets_ok_ = fire_tex_ != 0 && smoke_tex_ != 0 && water_tex_ != 0 &&
                     ember_tex_ != 0;
        panel_.Setup(this, panel_available);

        // 与 particle viewer / particle_gold 同源：三层发射器 + 同款种子 + 240 帧预演。
        // 预演让 headless 单帧截图和交互窗口第 0 帧都处在稳定状态。
        fire_emitter_ = demo_particles::ParticleEmitter(ViewerFireConfig());
        smoke_emitter_ = demo_particles::ParticleEmitter(ViewerSmokeConfig());
        ember_emitter_ = demo_particles::ParticleEmitter(ViewerEmberConfig());
        fire_emitter_.Reset(20261019u);
        smoke_emitter_.Reset(20261015u);
        ember_emitter_.Reset(20261019u);
        for (int i = 0; i < 240; ++i) {
            StepEmitters(1.0f / 60.0f);
        }
    }

    void SetPanelVisible(bool visible) { panel_.set_visible(visible); }
    void SetPanelCollapsed(bool collapsed) { panel_.set_collapsed(collapsed); }
    void SetLanguage(Lang lang) { panel_.set_lang(lang); }
    void SetState(const State& state) { state_ = state; }
    bool AssetsOk() const { return assets_ok_; }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        camera_.ApplyInput(input, winfo, 2.5f, 40.0f);
        if (input.GetKey(jpov::KeyCode::Tab).IsClick()) {
            panel_.set_visible(!panel_.visible());
        }
        if (input.GetKey(jpov::KeyCode::_1).IsClick()) SoloLayer(0);
        if (input.GetKey(jpov::KeyCode::_2).IsClick()) SoloLayer(1);
        if (input.GetKey(jpov::KeyCode::_3).IsClick()) SoloLayer(2);
        if (input.GetKey(jpov::KeyCode::_4).IsClick()) SoloLayer(3);
        if (panel_.visible()) {
            DrawPanel(input, winfo, cmds);
        }

        cmds->camera.position = camera_.Position();
        cmds->camera.target = camera_.target;
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = camera_.fov;
        demo_kit::ApplyDefaultSky(cmds, /*elev=*/7.0f, /*azim=*/248.0f,
                                  /*turbidity=*/4.0f, /*intensity=*/1.0f,
                                  /*env_scale=*/0.35f);
        cmds->point_lights.push_back(jpov::PointLight{
            /*position=*/{kFire.x(), 0.75f, kFire.z()},
            /*color=*/{1.0f, 0.55f, 0.22f, 1.0f},
            /*linear_radius=*/6.0f, /*physical_radius=*/0.12f,
            /*intensity=*/5.0f});

        // 固定道具：火塘石圈 + 交叉木柴 + 炭床 + 喷泉水盆。
        cmds->DrawObject3D(ground_mesh_, ground_material_, {0.0f, 0.0f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        for (int i = 0; i < 9; ++i) {
            const float angle = static_cast<float>(i) * (2.0f * kPi / 9.0f);
            cmds->DrawObject3D(
                stone_mesh_, stone_material_,
                {kFire.x() + 0.62f * std::cos(angle), 0.16f,
                 kFire.z() + 0.62f * std::sin(angle)},
                {0.0f, 1.0f, 0.0f}, {std::cos(angle), 0.0f, std::sin(angle)});
        }
        cmds->DrawObject3D(log_mesh_, log_material_, {0.0f, 0.10f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.55f, 0.0f, 0.83f});
        cmds->DrawObject3D(log_mesh_, log_material_, {0.0f, 0.18f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {-0.83f, 0.0f, 0.55f});
        cmds->DrawObject3D(basin_mesh_, bowl_material_,
                           {kFountain.x(), 0.06f, kFountain.z()},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(water_surface_mesh_, water_surface_material_,
                           {kFountain.x(), 0.125f, kFountain.z()},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        for (int i = 0; i < 9; ++i) {
            const float angle = static_cast<float>(i) * 2.4f;
            const float r = 0.06f + 0.26f * Hash01(static_cast<uint32_t>(i) * 97u + 3u);
            cmds->DrawObject3D(
                coal_mesh_, coal_material_,
                {kFire.x() + r * std::cos(angle), 0.09f,
                 kFire.z() + r * std::sin(angle)},
                {0.0f, 1.0f, 0.0f}, {std::cos(angle), 0.0f, std::sin(angle)},
                0.7f + 0.9f * Hash01(static_cast<uint32_t>(i) * 31u + 7u));
        }

        const float dt = std::min(
            static_cast<float>(GetJPOVTime().dt_seconds), 0.05f) *
            state_.time_scale;
        StepEmitters(dt);

        if (state_.fire) DrawFire(cmds);
        if (state_.embers) DrawEmbers(cmds);
        if (state_.smoke) DrawSmoke(cmds);
        if (state_.splash) {
            const float t = static_cast<float>(GetJPOVTime().elapsed_seconds);
            Emit(WaterCoreSpec(), t, cmds);
            Emit(WaterSplashSpec(), t, cmds);
        }
    }

private:
    // ── 发射器配置：逐项照搬 particle viewer / particle_gold 的 MakeFireConfig ———
    // 唯一的场景适配是 origin：把发射点放在火塘基座顶面，其余参数一个不改。
    demo_particles::EmitterConfig ViewerFireConfig() const {
        demo_particles::EmitterConfig c;
        c.origin = kFire;
        const float life_avg = 0.5f * (0.75f + 1.10f);
        c.rate = state_.fire_count / std::max(life_avg, 1e-3f);
        c.shape = demo_particles::ShapeKind::kCone;
        c.radius = 0.10f;
        c.cone_half_angle_deg = 32.0f;
        c.lifetime = {0.75f, 1.10f};
        c.speed = {0.20f, 0.45f};
        c.size_start = {state_.fire_size * 0.6f, state_.fire_size};
        c.rotation = {0.0f, 6.2831853f};
        c.rotation_speed = {-1.4f, 1.4f};
        c.rotation_speed_decay = 0.85f;
        c.gravity = {0.0f, 0.55f, 0.0f};
        c.drag = 1.0f;
        c.noise_enabled = true;
        c.noise_amp = 0.9f;
        c.noise_freq = 1.8f;
        c.use_color_over_life = false;
        c.use_size_over_life = false;
        c.flipbook = true;
        c.tiles_x = 12;
        c.tiles_y = 6;
        c.sheet_time_mode = demo_particles::SheetTimeMode::kPairMorph;
        c.pair_len = 12;
        c.start_frame_random = true;
        c.align = jpov::AlignMode::kView;
        return c;
    }
    demo_particles::EmitterConfig ViewerSmokeConfig() const {
        demo_particles::EmitterConfig c;
        c.origin = {kFire.x(), kFire.y() + 0.25f, kFire.z()};
        c.rate = 0.0f;  // 只在火焰粒子死亡处 spawn
        c.shape = demo_particles::ShapeKind::kCone;
        c.radius = 0.10f;
        c.cone_half_angle_deg = 26.0f;
        c.lifetime = {2.4f, 3.4f};
        c.speed = {0.14f, 0.30f};
        c.size_start = {0.08f, 0.14f};
        c.rotation = {0.0f, 6.2831853f};
        c.gravity = {0.0f, 0.30f, 0.0f};
        c.drag = 0.55f;
        c.noise_enabled = true;
        c.noise_amp = 0.5f;
        c.noise_freq = 1.1f;
        c.use_color_over_life = true;
        c.color_over_life.keys = {
            {0.00f, {0.10f, 0.10f, 0.12f, 0.10f}},
            {0.15f, {0.12f, 0.12f, 0.14f, 0.38f}},
            {0.60f, {0.16f, 0.16f, 0.18f, 0.26f}},
            {1.00f, {0.20f, 0.20f, 0.22f, 0.00f}},
        };
        c.use_size_over_life = true;
        c.size_curve.keys = {{0.0f, 0.90f}, {0.5f, 2.00f}, {1.0f, 3.40f}};
        c.flipbook = true;
        c.tiles_x = 12;
        c.tiles_y = 6;
        c.sheet_time_mode = demo_particles::SheetTimeMode::kPairMorph;
        c.pair_len = 12;
        c.start_frame_random = true;
        c.align = jpov::AlignMode::kView;
        c.emissive = false;
        return c;
    }
    demo_particles::EmitterConfig ViewerEmberConfig() const {
        demo_particles::EmitterConfig c;
        c.origin = {kFire.x(), kFire.y() + 0.17f, kFire.z()};
        const float life_avg = 0.5f * (0.6f + 1.4f);
        c.rate = 60.0f / std::max(life_avg, 1e-3f);  // viewer 默认火星数 60
        c.shape = demo_particles::ShapeKind::kCone;
        c.radius = 0.10f;
        c.cone_half_angle_deg = 35.0f;
        c.lifetime = {0.6f, 1.4f};
        c.speed = {0.25f, 0.70f};
        c.size_start = {0.020f * 0.6f, 0.020f};  // viewer 默认火星大小 0.020
        c.rotation = {0.0f, 6.2831853f};
        c.gravity = {0.0f, 0.25f, 0.0f};
        c.drag = 0.70f;
        c.noise_enabled = true;
        c.noise_amp = 1.2f;
        c.noise_freq = 2.2f;
        c.use_color_over_life = true;
        c.color_over_life.keys = {
            {0.00f, {1.80f, 1.40f, 0.60f, 0.00f}},
            {0.10f, {2.00f, 1.50f, 0.55f, 1.00f}},
            {0.45f, {1.40f, 0.55f, 0.08f, 0.90f}},
            {0.75f, {0.80f, 0.12f, 0.02f, 0.55f}},
            {1.00f, {0.25f, 0.02f, 0.00f, 0.00f}},
        };
        c.use_size_over_life = true;
        c.size_curve.keys = {{0.0f, 0.60f}, {0.30f, 1.00f}, {1.0f, 0.30f}};
        c.flipbook = false;
        c.texture_id = 0;
        c.align = jpov::AlignMode::kVelocity;
        return c;
    }

    void StepEmitters(float dt) {
        fire_emitter_.SetConfig(ViewerFireConfig());
        std::vector<jpov::Vec3f> deaths;
        std::vector<jpov::ParticleInstance> fire;
        fire_emitter_.Update(dt, &fire, &deaths);

        smoke_emitter_.SetConfig(ViewerSmokeConfig());
        for (const jpov::Vec3f& d : deaths) {
            if (sub_rng_.Next01() < 0.55f) {
                smoke_emitter_.SpawnAt(d);
            }
        }
        std::vector<jpov::ParticleInstance> smoke;
        smoke_emitter_.Update(dt, &smoke);

        ember_emitter_.SetConfig(ViewerEmberConfig());
        std::vector<jpov::ParticleInstance> ember;
        ember_emitter_.Update(dt, &ember);

        fire_inst_ = std::move(fire);
        smoke_inst_ = std::move(smoke);
        ember_inst_ = std::move(ember);
    }

    void DrawFire(jpov::RenderCommandList* cmds) {
        if (fire_inst_.empty() || fire_tex_ == 0) return;
        std::vector<jpov::ParticleInstance> fire = fire_inst_;
        for (jpov::ParticleInstance& p : fire) {
            // 温度 → 颜色：与 viewer 的 Cinematic 调色完全一致。
            const float age = std::clamp(p.age01, 0.0f, 1.0f);
            const float tau = std::clamp(1.0f - age, 0.0f, 1.0f);
            jpov::Color c = FireColor(tau);
            const float fade_in = std::min(1.0f, age / 0.05f);
            const float fade_out = 1.0f - std::max(0.0f, (age - 0.72f) / 0.28f);
            c.a = std::clamp(fade_in * fade_out, 0.0f, 1.0f);
            p.color = c;
        }
        jpov::ParticleRenderCommand pc;
        pc.particles = std::move(fire);
        pc.texture_id = fire_tex_;
        pc.tiles_x = 12;
        pc.tiles_y = 6;
        pc.flipbook = true;
        pc.align = jpov::AlignMode::kView;
        pc.soft_depth_m = state_.soft_depth;
        cmds->DrawParticles(std::move(pc));
    }

    void DrawSmoke(jpov::RenderCommandList* cmds) {
        if (smoke_inst_.empty() || smoke_tex_ == 0) return;
        std::vector<jpov::ParticleInstance> smoke = smoke_inst_;
        for (jpov::ParticleInstance& p : smoke) {
            // danis S5 柔边的归一化系数（particle viewer 的 alpha_scale = 0.56）。
            p.color.a = std::clamp(p.color.a * 0.56f, 0.0f, 1.0f);
        }
        jpov::ParticleRenderCommand sc;
        sc.particles = std::move(smoke);
        sc.texture_id = smoke_tex_;
        sc.tiles_x = 12;
        sc.tiles_y = 6;
        sc.flipbook = true;
        sc.align = jpov::AlignMode::kView;
        sc.emissive = false;  // 烟 = 吸收介质：覆盖，不遮挡背景
        sc.soft_depth_m = state_.soft_depth;
        cmds->DrawParticles(std::move(sc));
    }

    void DrawEmbers(jpov::RenderCommandList* cmds) {
        if (ember_inst_.empty() || ember_tex_ == 0) return;
        jpov::ParticleRenderCommand ec;
        ec.particles = ember_inst_;
        ec.texture_id = ember_tex_;
        ec.flipbook = false;
        ec.align = jpov::AlignMode::kVelocity;
        ec.stretched = true;
        ec.stretch_scale = 3.0f;
        ec.soft_depth_m = state_.soft_depth;
        cmds->DrawParticles(std::move(ec));
    }

    // Cinematic 温度调色（与 particle viewer 的 FirePaletteColor(1, tau) 同表）。
    static jpov::Color FireColor(float tau) {
        static const Stop kStops[] = {
            {0.00f, 0.10f, 0.010f, 0.000f, 1.0f},
            {0.25f, 0.70f, 0.090f, 0.010f, 1.0f},
            {0.50f, 1.20f, 0.380f, 0.040f, 1.0f},
            {0.75f, 1.55f, 0.820f, 0.180f, 1.0f},
            {1.00f, 1.80f, 1.550f, 1.150f, 1.0f},
        };
        return Ramp(kStops, 5, tau);
    }

    LayerSpec WaterCoreSpec() const {
        return {Kind::kWaterCore, 70.0f, 0.25f, 0.30f, 1.0f, kFountain, 0.02f,
                2.60f, 2.85f, 0.0f, -6.0f, 0.018f, 0.030f, 5.0f, 26.0f, 0.0f,
                /*align_view=*/true, false, 1.0f, true, /*chain=*/true,
                water_tex_, 12, 6};
    }
    LayerSpec WaterSplashSpec() const {
        return {Kind::kWaterSplash, 220.0f, 0.45f, 0.65f, 1.6f,
                {kFountain.x(), 1.10f, kFountain.z()}, 0.04f,
                0.20f, 0.75f, 0.55f, -8.0f, 0.085f, 0.130f, 1.0f, 22.0f, 0.0f,
                /*align_view=*/true, false, 1.0f, true, /*chain=*/true,
                water_tex_, 12, 6};
    }

    // ★ 本 demo 的核心就这 20 行 ────────────────────────────────────────────
    // 一条命令 = 一层粒子。各层的区别只有四个字段：
    //   emissive      发光求和 vs 吸收覆盖
    //   align         面片朝向（kView / kVelocity）
    //   stretched     沿速度拉伸
    //   soft_depth_m  靠近地面时淡出
    void Emit(const LayerSpec& spec, float t, jpov::RenderCommandList* cmds,
              float variant = 0.0f) {
        const int count = std::max(1, static_cast<int>(spec.count));
        std::vector<jpov::ParticleInstance> particles;
        particles.reserve(static_cast<size_t>(count));
        for (int i = 0; i < count; ++i) {
            const uint32_t seed = static_cast<uint32_t>(i) * 7919u + 11u +
                                  static_cast<uint32_t>(variant * 9973.0f);
            const float r0 = Hash01(seed);
            const float r1 = Hash01(seed + 101u);
            const float life = spec.life_min + (spec.life_max - spec.life_min) * r1;
            const float age = std::fmod(t * spec.cycle + r0 * life, life);
            const float age01 = age / life;
            const float angle = 6.2831853f * Hash01(seed + 17u);
            const float radius = spec.radius * std::sqrt(Hash01(seed + 31u));
            float rise = spec.rise_min + (spec.rise_max - spec.rise_min) * r1;
            const float wind = 0.0f;  // 风不是 particle viewer 的参数，已移除
            const float horizontal = spec.outward * age;
            // 湍流：没有它，所有粒子沿直线上升 ⇒ 叠成一团光滑的「火柱」。
            // 幅度随年龄增长（底部聚拢、顶部散开），三轴各给一个不同频率的正弦。
            const float turb_amp = (spec.kind == Kind::kFire)    ? 0.26f
                                   : (spec.kind == Kind::kEmber) ? 0.20f
                                   : (spec.kind == Kind::kSmoke) ? 0.16f
                                                                 : 0.03f;
            const float turb = turb_amp * age;
            const float phase = static_cast<float>(i) * 0.73f + variant * 5.0f;
            jpov::ParticleInstance p;
            p.position = {spec.origin.x() + radius * std::cos(angle) +
                              horizontal * std::cos(angle) + wind * age +
                              turb * std::sin(3.1f * angle + 2.7f * t + phase),
                          spec.origin.y() + rise * age +
                              0.5f * spec.gravity * age * age +
                              0.35f * turb * std::sin(2.3f * t + phase),
                          spec.origin.z() + radius * std::sin(angle) +
                              horizontal * std::sin(angle) +
                              turb * std::cos(2.3f * angle + 2.1f * t + phase)};
            p.velocity = {horizontal * std::cos(angle) + wind,
                          rise + spec.gravity * age,
                          horizontal * std::sin(angle)};
            const float grow = (spec.size_curve == 1.0f)
                                   ? 1.0f
                                   : (1.0f + (spec.size_curve - 1.0f) * age01);
            const float size =
                (spec.size0 + (spec.size1 - spec.size0) * age01) * grow;
            const float jitter = 0.78f + 0.44f * Hash01(seed + 71u);
            p.width = size * jitter;
            p.height = size * jitter * (spec.kind == Kind::kFire ? 1.15f : 1.0f);
            p.rotation = angle;
            p.color = ColorFor(spec.kind, age01);
            if (spec.chain) {
                const int row = static_cast<int>(Hash01(seed + 53u) * 5.999f);
                const float col = std::fmod(t * spec.frame_speed + r0 * 12.0f, 12.0f);
                p.frame = static_cast<float>(row * 12) + col;
            } else {
                p.frame = 0.0f;
            }
            p.age01 = age01;
            particles.push_back(p);
        }
        jpov::ParticleRenderCommand cmd;
        cmd.particles = std::move(particles);
        cmd.texture_id = spec.texture;
        cmd.tiles_x = spec.tiles_x;
        cmd.tiles_y = spec.tiles_y;
        cmd.flipbook = spec.chain;
        cmd.align = spec.align_view ? jpov::AlignMode::kView
                                    : jpov::AlignMode::kVelocity;
        cmd.stretched = spec.stretched;
        cmd.stretch_scale = spec.stretch_scale;
        cmd.emissive = spec.emissive;   // ★ 发光体求和 / 吸收体求覆盖
        cmd.soft_depth_m = state_.soft_depth;
        cmds->DrawParticles(std::move(cmd));
    }
    // ★ 核心结束 ────────────────────────────────────────────────────────────

    void SoloLayer(int layer) {
        bool* flags[4] = {&state_.fire, &state_.embers, &state_.smoke, &state_.splash};
        const bool all_on = state_.fire && state_.embers && state_.smoke && state_.splash;
        const bool only_this = *flags[layer] && !state_.fire && !state_.embers &&
                               !state_.smoke && !state_.splash;
        for (int i = 0; i < 4; ++i) {
            *flags[i] = all_on ? (i == layer) : (only_this ? true : (i == layer));
        }
    }

    void DrawPanel(const jpov::InputSnapshot& input, const jpov::WindowInfo& winfo,
                   jpov::RenderCommandList* cmds) {
        if (!panel_.Begin(input, winfo, "JPOV 粒子 Demo", "JPOV Particles Demo",
                          /*content_rows=*/4)) {
            panel_.End(cmds);
            return;
        }
        panel_.Check(0, 0, "火焰（1）", "Fire (1)", &state_.fire);
        panel_.Check(1, 0, "火星（2）", "Embers (2)", &state_.embers);
        panel_.Check(2, 0, "烟（3）", "Smoke (3)", &state_.smoke);
        panel_.Check(3, 0, "水花（4）", "Splash (4)", &state_.splash);
        panel_.Slider(0, 1, "粒子数", "Count", &state_.fire_count, 1.0f, 100.0f, 0,
                      "火焰存活粒子", "live fire particles");
        panel_.Slider(1, 1, "火焰尺寸", "Fire size", &state_.fire_size, 0.05f, 0.5f,
                      2, "米", "m");
        panel_.Slider(2, 1, "时间快慢", "Time scale", &state_.time_scale, 0.2f, 2.0f,
                      2, "倍速", "x");
        panel_.Slider(3, 1, "软深度", "Soft depth", &state_.soft_depth, 0.02f, 1.0f,
                      2, "米：贴地淡出", "m: fade near ground");
        panel_.End(cmds);
    }

    uint32_t ground_mesh_ = 0, stone_mesh_ = 0, log_mesh_ = 0, bowl_mesh_ = 0,
             basin_mesh_ = 0, water_surface_mesh_ = 0, coal_mesh_ = 0;
    jpov::PBRMaterial ground_material_, stone_material_, log_material_, bowl_material_,
                     coal_material_, water_surface_material_;
    uint32_t fire_tex_ = 0, smoke_tex_ = 0, water_tex_ = 0, ember_tex_ = 0;
    bool assets_ok_ = false;
    demo_particles::ParticleEmitter fire_emitter_;
    demo_particles::ParticleEmitter smoke_emitter_;
    demo_particles::ParticleEmitter ember_emitter_;
    demo_particles::Rng sub_rng_{20261015u};
    std::vector<jpov::ParticleInstance> fire_inst_;
    std::vector<jpov::ParticleInstance> smoke_inst_;
    std::vector<jpov::ParticleInstance> ember_inst_;
    demo_kit::Panel panel_;
    demo_kit::OrbitCamera camera_{0.20f, 0.55f, 5.8f, 45.0f, {0.6f, 0.9f, 0.0f}};
    State state_;
};

const char* kUsage =
    "用法:\n"
    "  particles_demo                     交互窗口（右键拖拽 / 滚轮 / 1-4 单层）\n"
    "  particles_demo --capture out.png   headless 单帧截图（无面板）\n"
    "  particles_demo --ui-capture out.png headless 单帧，保留面板\n"
    "  particles_demo --size 900x600      窗口/截图尺寸\n"
    "  particles_demo --lang en           启动语言\n"
    "  particles_demo --selfcheck         确定性自检（stdout JSON）\n";

}  // namespace

int main(int argc, char** argv) {
    demo_kit::Cli cli;
    if (!demo_kit::ParseCli(argc, argv, &cli, kUsage)) {
        const bool help = argc > 1 && (std::string(argv[1]) == "-h" ||
                                       std::string(argv[1]) == "--help");
        return help ? 0 : 2;
    }
    JPOV::Config cfg;
    cfg.title = "JPOV Demo — Particles";
    cfg.width = cli.width;
    cfg.height = cli.height;
    cfg.resizable = true;
    cfg.min_width = 900;
    cfg.min_height = 600;
    const bool headless = cli.headless();
    cfg.debug_overlay = (!headless) || cli.ui_capture;
    cfg.headless = headless;
    cfg.target_fps = 60;
    cfg.debug_log = true;
    cfg.debug_log_in_headless = true;
    const bool panel_available = demo_kit::RegisterFonts(&cfg);

    ParticlesDemo app(cfg);
    app.Init();
    app.Setup(panel_available);
    app.SetLanguage(cli.lang);
    if (headless && (!cli.ui_capture || cli.panel_off)) {
        app.SetPanelVisible(false);
    }
    app.SetPanelCollapsed(cli.collapsed);

    if (cli.selfcheck) {
        demo_kit::SelfCheck check("particles");
        check.Check("panel_fonts", panel_available);
        check.Check("textures", app.AssetsOk(), "flames + smoke + water + ember");
        app.SetPanelVisible(false);
        const jpov::WindowInfo winfo{static_cast<float>(cli.width),
                                     static_cast<float>(cli.height)};
        app.RunOnce(JPOV::DefaultZeroFrameTime(), jpov::InputSnapshot{}, winfo,
                    cli.capture_png);
        check.CheckRendered(cli.capture_png);
        return check.Finish();
    }
    const int rc = demo_kit::RunApp(app, cli);
    app.Finalize();
    return rc;
}
