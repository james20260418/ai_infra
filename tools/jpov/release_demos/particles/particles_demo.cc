// JPOV Feature Demo — 广告牌粒子（DrawParticles）
//
// 这个 demo 回答的问题是：**一批已经解算好的粒子面片，怎么分成「发光」与「吸收」两类画？**
// 场景 = 黄昏篝火（火 + 余烬 + 烟）+ 右侧一座小水花喷泉。每层各发一条
// `ParticleRenderCommand`，差别只在四个字段：align / stretched / emissive / soft_depth。
//
// 三个教学点：
//   ① **发光体求和、吸收体求覆盖**：火走 emissive=true（不遮挡背景，叠加变亮）；
//      烟必须 emissive=false（否则变成「不遮挡背景的发光霾」）。
//   ② **朝向**：火用 kVertical（火苗永远朝上，不随相机转），火星用 kVelocity + stretched。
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
constexpr float kGravity = 9.8f;
constexpr float kGroundHalf = 60.0f;
const jpov::Vec3f kFire = {0.0f, 0.30f, 0.0f};
const jpov::Vec3f kFountain = {2.9f, 1.05f, 0.2f};

// 确定性伪随机：同一份输入每帧/每次运行都一样（截图可复现）。
float Hash01(uint32_t seed) {
    seed ^= seed >> 16;
    seed *= 0x7feb352du;
    seed ^= seed >> 15;
    seed *= 0x846ca68bu;
    seed ^= seed >> 16;
    return static_cast<float>(seed & 0xFFFFFFu) / static_cast<float>(0x1000000);
}

// 一层粒子的全部差异都在这张表里 —— 下面 MakeLayer() 是同一段代码。
enum class Kind { kFire, kCore, kCoal, kEmber, kSmoke, kSplash };
struct LayerSpec {
    Kind kind;
    float count;           // 基础数量（× density）
    float life_min, life_max;
    float cycle;           // 每秒推进多少个「寿命」（1.0 = 平均活 1 秒）
    jpov::Vec3f origin;
    float radius;          // 出生点半径
    float rise_min, rise_max;
    float gravity;         // 负 = 受重力
    float size0, size1;    // 出生 / 死亡尺寸（米）
    float height_ratio;    // 面片高 / 宽
    float frame_speed;     // flipbook 帧推进速度（帧/秒）
    float wind;            // 风系数（0 = 不受风）
    bool align_vertical;   // true = kVertical，false = kVelocity
    bool stretched;
    float stretch_scale;
    bool emissive;
    uint32_t texture;
    int tiles_x, tiles_y;
    bool flipbook;
};

jpov::Color ColorFor(Kind kind, float age01, float rand01, float t, int index) {
    switch (kind) {
        case Kind::kFire: {
            const float a = std::sin(kPi * std::min(1.0f, age01 * 1.15f));
            return {1.0f, 0.35f + 0.55f * (1.0f - age01),
                    0.08f + 0.35f * (1.0f - age01), std::clamp(a * 0.7f, 0.0f, 1.0f)};
        }
        case Kind::kCore:
            return {1.0f, 0.90f - 0.25f * age01, 0.55f - 0.35f * age01,
                    std::clamp((1.0f - age01) * 0.85f, 0.0f, 1.0f)};
        case Kind::kCoal: {
            const float flicker = 0.75f + 0.25f * std::sin(t * 3.1f + index);
            return {1.0f, 0.32f + 0.18f * flicker, 0.05f, 0.80f * flicker};
        }
        case Kind::kEmber:
            return {1.0f, 0.55f + 0.35f * age01, 0.2f,
                    std::clamp(1.0f - age01, 0.0f, 1.0f)};
        case Kind::kSmoke:
            return {0.34f, 0.34f, 0.37f, std::sin(kPi * age01) * 0.18f};
        case Kind::kSplash:
            return {0.72f, 0.82f, 0.92f,
                    std::clamp(0.75f * (1.0f - age01 * age01), 0.0f, 1.0f)};
    }
    (void)rand01;
    return {1.0f, 1.0f, 1.0f, 1.0f};
}

class ParticlesDemo : public JPOV {
public:
    using JPOV::JPOV;

    void Setup(bool panel_available) {
        ground_mesh_ = RegisterMesh(demo_kit::GroundQuad(kGroundHalf));
        stone_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.22f, 0.16f, 0.22f));
        log_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.09f, 0.09f, 0.7f));
        bowl_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.34f, 0.12f, 0.34f));
        ground_material_ = demo_kit::GrayMaterial(0.22f, 0.0f, 0.75f);
        stone_material_ = demo_kit::GrayMaterial(0.48f, 0.0f, 0.90f);
        log_material_ = demo_kit::GrayMaterial(0.28f, 0.0f, 0.9f);
        bowl_material_ = demo_kit::GrayMaterial(0.45f, 0.0f, 0.55f);
        coal_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.10f, 0.06f, 0.10f));
        coal_material_ = jpov::PBRMaterial::SolidColorMR({0.05f, 0.02f, 0.01f, 1.0f},
                                                        0.0f, 0.95f);
        // 自发光 >1：炭火的核心比 tone map 的白点低一档，但明显在「发光」。
        coal_material_.emissive = {3.2f, 0.85f, 0.16f, 1.0f};

        const std::string fire = demo_kit::FindAsset("assets/flames_12x6.png");
        const std::string smoke = demo_kit::FindAsset("assets/smoke_12x6.png");
        const std::string ember = demo_kit::FindAsset("assets/ember.png");
        fire_tex_ = fire.empty() ? 0 : RegisterTexture(fire);
        smoke_tex_ = smoke.empty() ? 0 : RegisterTexture(smoke);
        if (!ember.empty()) {
            jpov::TextureOptions opts;
            opts.mipmap = true;
            ember_tex_ = RegisterTexture(ember, opts);
        }
        assets_ok_ = fire_tex_ != 0 && smoke_tex_ != 0 && ember_tex_ != 0;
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

        // 固定道具：火塘石圈 + 交叉木柴 + 喷泉小水盆。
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
        cmds->DrawObject3D(log_mesh_, log_material_, {0.0f, 0.16f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.55f, 0.0f, 0.83f});
        cmds->DrawObject3D(log_mesh_, log_material_, {0.0f, 0.26f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {-0.83f, 0.0f, 0.55f});
        cmds->DrawObject3D(bowl_mesh_, bowl_material_, {kFountain.x(), 0.90f, kFountain.z()},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        // 炭床：几何 + 自发光。粒子会被火焰盖住，几何不会 —— 火要有「燃料源」。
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
            Emit(FireSpec(Kind::kFire), t, cmds);
            Emit(FireSpec(Kind::kCore), t, cmds);
            Emit(FireSpec(Kind::kCoal), t, cmds);
        }
        if (state_.embers) Emit(EmberSpec(), t, cmds);
        if (state_.smoke) Emit(SmokeSpec(), t, cmds);
        if (state_.splash) Emit(SplashSpec(), t, cmds);
    }

private:
    // ── 四层的参数表（本课的全部差异都在这里）─────────────────────────────
    LayerSpec FireSpec(Kind kind) const {
        if (kind == Kind::kCoal) {
            return {kind, 40.0f, 1.0f, 1.0f, 0.0f, {kFire.x(), 0.19f, kFire.z()}, 0.34f,
                    0.0f, 0.0f, 0.0f, 0.15f, 0.22f, 1.0f, 0.0f, 0.0f,
                    /*align_vertical=*/true, false, 1.0f, true, ember_tex_, 1, 1,
                    false};
        }
        if (kind == Kind::kCore) {
            return {kind, 60.0f, 0.42f, 0.64f, 1.7f, kFire, 0.09f, 0.75f, 0.75f, 0.0f,
                    0.085f, 0.135f, 1.2f, 30.0f, 0.0f, true, false, 1.0f, true,
                    fire_tex_, 12, 6, true};
        }
        return {kind, 150.0f, 0.55f, 0.90f, 1.35f, kFire, 0.24f, 1.35f, 1.35f, 0.0f,
                0.13f, 0.25f, 1.35f, 24.0f, 0.0f, true, false, 1.0f, true,
                fire_tex_, 12, 6, true};
    }
    LayerSpec EmberSpec() const {
        return {Kind::kEmber, 160.0f, 1.1f, 2.0f, 0.9f, {kFire.x(), kFire.y() + 0.55f, kFire.z()},
                0.30f, 2.6f, 2.6f, -kGravity, 0.07f, 0.13f, 1.0f, 0.0f, 1.0f,
                false, true, 0.06f, true, ember_tex_, 1, 1, false};
    }
    LayerSpec SmokeSpec() const {
        return {Kind::kSmoke, 90.0f, 2.2f, 3.6f, 0.55f, {kFire.x(), kFire.y() + 1.05f, kFire.z()},
                0.35f, 0.85f, 0.85f, 0.0f, 0.12f, 0.48f, 1.0f, 12.0f, 0.55f,
                false, false, 1.0f, false, smoke_tex_, 12, 6, true};
    }
    LayerSpec SplashSpec() const {
        return {Kind::kSplash, 200.0f, 0.62f, 0.62f, 1.6f, kFountain, 0.02f, 2.4f, 3.3f,
                -kGravity, 0.06f, 0.06f, 1.0f, 0.0f, 0.0f, false, true, 0.03f,
                true, ember_tex_, 1, 1, false};
    }

    // ★ 本 demo 的核心就这 20 行 ────────────────────────────────────────────
    // 一条命令 = 一层粒子。四层的区别只有四个字段：
    //   emissive      发光求和 vs 吸收覆盖
    //   align         面片朝向（火苗竖直 / 火星沿速度）
    //   stretched     沿速度拉伸
    //   soft_depth_m  靠近地面时淡出
    void Emit(const LayerSpec& spec, float t, jpov::RenderCommandList* cmds) {
        const int count = std::max(1, static_cast<int>(spec.count * state_.density));
        std::vector<jpov::ParticleInstance> particles;
        particles.reserve(static_cast<size_t>(count));
        for (int i = 0; i < count; ++i) {
            const uint32_t seed = static_cast<uint32_t>(i) * 7919u + 11u;
            const float r0 = Hash01(seed);
            const float r1 = Hash01(seed + 101u);
            const float life = spec.life_min + (spec.life_max - spec.life_min) * r1;
            const float age = std::fmod(t * spec.cycle + r0 * life, life);
            const float age01 = age / life;
            const float angle = 6.2831853f * Hash01(seed + 17u);
            const float radius = spec.radius * std::sqrt(Hash01(seed + 31u));
            const float rise = spec.rise_min + (spec.rise_max - spec.rise_min) * r1;
            const float speed = (spec.kind == Kind::kFire ||
                                 spec.kind == Kind::kCore) ? rise * state_.fire_height : rise;
            const float shrink = (spec.kind == Kind::kCoal) ? 1.0f : (1.0f - 0.4f * age01);
            jpov::ParticleInstance p;
            p.position = {spec.origin.x() + radius * std::cos(angle) * shrink +
                              state_.wind * spec.wind * age,
                          spec.origin.y() + speed * age + 0.5f * spec.gravity * age * age,
                          spec.origin.z() + radius * std::sin(angle) * shrink};
            p.velocity = {state_.wind * spec.wind, speed + spec.gravity * age, 0.0f};
            const float size = spec.size0 + (spec.size1 - spec.size0) * age01;
            p.width = size * (0.8f + 0.4f * r0);
            p.height = p.width * spec.height_ratio;
            p.rotation = angle;
            p.color = ColorFor(spec.kind, age01, r0, t, i);
            p.frame = spec.flipbook
                          ? std::fmod(t * spec.frame_speed + r0 * 71.0f, 71.0f)
                          : 0.0f;
            p.age01 = age01;
            particles.push_back(p);
        }
        jpov::ParticleRenderCommand cmd;
        cmd.particles = std::move(particles);
        cmd.texture_id = spec.texture;
        cmd.tiles_x = spec.tiles_x;
        cmd.tiles_y = spec.tiles_y;
        cmd.flipbook = spec.flipbook;
        cmd.align = spec.align_vertical ? jpov::AlignMode::kVertical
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
        panel_.Check(1, 0, "余烬（2）", "Embers (2)", &state_.embers);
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
             coal_mesh_ = 0;
    jpov::PBRMaterial ground_material_, stone_material_, log_material_, bowl_material_,
                     coal_material_;
    uint32_t fire_tex_ = 0, smoke_tex_ = 0, ember_tex_ = 0;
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
        check.Check("textures", app.AssetsOk(), "flames + smoke + ember");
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
