// JPOV Feature Demo — 广告牌粒子（DrawParticles）
//
// 这个 demo 回答的问题是：**一批已经解算好的粒子面片，怎么分成「发光」与「吸收」两类画？**
// 场景 = 黄昏篝火（火 + 火星 + 烟 + 炭床）+ 右侧一座水花喷泉。
//
// 火的配置**照抄 particle viewer 的最好看一档**：V4 手绘火焰图集（12×6 成对形变）
// + Cinematic 温度调色 + kView 朝向；水花用 S5 FLOW 图集（水柱核心 + 顶点水花两层）。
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

namespace {

using demo_kit::Lang;

struct State {
    bool fire = true;
    bool embers = true;
    bool smoke = true;
    bool splash = true;
    float density = 1.0f;     // [0.25, 3] 每层数量倍数
    float wind = 0.6f;        // [0, 2]  横向风（米/秒）
    float fire_height = 1.0f; // [0.4, 2] 火苗上冲速度倍数
    float soft_depth = 0.35f; // [0.02, 1] 软深度过渡距离（米）
};

constexpr float kPi = 3.14159265358979323846f;
constexpr float kGroundHalf = 60.0f;
const jpov::Vec3f kFire = {0.0f, 0.30f, 0.0f};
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

        const float t = static_cast<float>(GetJPOVTime().elapsed_seconds);
        if (state_.fire) {
            Emit(FireSpec(0), t, cmds, 0.0f);
            Emit(FireSpec(1), t, cmds, 0.37f);
            Emit(FireSpec(2), t, cmds, 0.71f);
        }
        if (state_.embers) Emit(EmberSpec(), t, cmds);
        if (state_.smoke) Emit(SmokeSpec(), t, cmds);
        if (state_.splash) {
            Emit(WaterCoreSpec(), t, cmds);
            Emit(WaterSplashSpec(), t, cmds);
        }
    }

private:
    // ── 参数表：数值抄自 tools/jpov/demo/particle_viewer_app.h 的「最好看」档 ──
    // 火焰分三片：外焰 / 内焰 / 芯。三片共用同一张图集、只差数量/尺寸/速度，
    // 叠在一起才有「几条舌头互相舔」的内部结构，而不是一整团发光雾。
    LayerSpec FireSpec(int layer) const {
        if (layer == 1) {
            return {Kind::kFire, 70.0f, 0.55f, 0.90f, 1.7f, kFire, 0.10f,
                    2.10f, 3.10f, 0.0f, 0.50f, 0.20f, 0.30f, 1.0f, 26.0f, 0.0f,
                    true, false, 1.0f, true, true, fire_tex_, 12, 6};
        }
        if (layer == 2) {
            return {Kind::kFire, 45.0f, 0.70f, 1.00f, 1.1f, kFire, 0.34f,
                    1.10f, 1.90f, 0.0f, 0.65f, 0.30f, 0.44f, 1.0f, 18.0f, 0.0f,
                    true, false, 1.0f, true, true, fire_tex_, 12, 6};
        }
        return {Kind::kFire, 120.0f, 0.70f, 1.05f, 1.3f, kFire, 0.24f,
                1.60f, 2.60f, 0.0f, 0.60f, 0.28f, 0.44f, 1.0f, 22.0f, 0.0f,
                true, false, 1.0f, true, true, fire_tex_, 12, 6};
    }
    LayerSpec EmberSpec() const {
        return {Kind::kEmber, 90.0f, 0.6f, 1.4f, 1.0f,
                {kFire.x(), kFire.y() + 0.40f, kFire.z()}, 0.14f, 0.9f, 1.6f,
                0.0f, -1.2f, 0.018f, 0.032f, 1.0f, 0.0f, 0.8f, false, false,
                1.0f, true, false, ember_tex_, 1, 1};
    }
    LayerSpec SmokeSpec() const {
        // 参数逐项照抄 particle viewer 的 MakeSmokeConfig + danis S5 柔边：
        // 出生在火焰上方 0.55、极慢上浮（0.14–0.30 m/s）、寿命 2.4–3.4s、
        // 尺寸 0.08–0.14 出生后放大到 3.4 倍、kView、吸收介质（emissive=false）。
        return {Kind::kSmoke, 260.0f, 2.4f, 3.4f, 0.5f,
                {kFire.x(), 1.35f, kFire.z()}, 0.10f, 0.14f, 0.30f,
                0.0f, 0.30f, 0.08f, 0.14f, 3.78f, 12.0f, 0.55f,
                /*align_view=*/true, false, 1.0f, false, /*chain=*/true,
                smoke_tex_, 12, 6};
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
        const int count = std::max(1, static_cast<int>(spec.count * state_.density));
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
            if (spec.kind == Kind::kFire) rise *= state_.fire_height;
            const float wind = state_.wind * spec.wind;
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
        panel_.Slider(0, 1, "数量倍数", "Density", &state_.density, 0.25f, 3.0f, 2,
                      "每层粒子数", "particles per layer");
        panel_.Slider(1, 1, "风力", "Wind", &state_.wind, 0.0f, 2.0f, 2, "米/秒", "m/s");
        panel_.Slider(2, 1, "火苗高度", "Flame height", &state_.fire_height, 0.4f,
                      2.0f, 2, "上冲速度", "rise speed");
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
