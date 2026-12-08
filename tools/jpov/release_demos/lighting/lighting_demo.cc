// JPOV Feature Demo — 光照与材质（点光源 / tile culling / PCF / 曝光）
//
// 这个 demo 回答的问题是：**同一批材质，在「灯怎么摆、灯多大、怎么采样阴影」下会怎么变？**
// 场景固定：3×3 材质阶梯（roughness 0.05/0.30/0.80 × metallic 0/0.5/1.0）+ 3 盏彩色点光
// + 一盏低角太阳 + 地面与两个道具（柱/墙，专门用来看阴影）。
//
// 三个教学点：
//   ① **灯越大，高光越宽（不是越亮）** —— 拖「物理半径」，高光斑变宽；拖「强度」只是变亮。
//   ② **tile culling 是近似** —— 关掉/打开，观察灯影响范围边界处有没有分界线。
//   ③ **PCF 核** —— 3×3 网格 vs 黄金角螺旋，同一张 shadow map 的两种采样。
//
// 交互：右键拖拽 = 转视角，滚轮 = 缩放，Tab = 面板，F3 = JPOV 调试面板（默认开）；
//       1–3 = 选中第 1/2/3 盏灯（面板上的滑条跟着换）。
//
// 构建：tools/jpov/release_demos/lighting/build_demo.sh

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
    int selected_light = 0;
    float intensity[3] = {6.0f, 4.0f, 5.0f};
    float physical_radius[3] = {0.06f, 0.25f, 0.08f};  // 米：越大高光越宽
    float linear_radius[3] = {7.0f, 9.0f, 6.0f};       // 米：有效距离
    float sun_elev = 22.0f;
    bool tile_culling = true;
    int pcf_mode = 1;   // 0 = 3×3 网格，1 = 黄金角螺旋
    float ev = 0.0f;
};

constexpr float kGroundHalf = 25.0f;
constexpr float kBoxHalf = 0.55f;
constexpr float kLadderSpacing = 1.75f;

const jpov::Color kLightColors[3] = {
    {1.00f, 0.55f, 0.25f, 1.0f},   // 暖橙
    {0.30f, 0.75f, 1.00f, 1.0f},   // 冷青
    {0.95f, 0.35f, 0.75f, 1.0f},   // 品红
};
const jpov::Vec3f kLightPositions[3] = {
    {-2.8f, 1.7f, 2.2f},
    {2.9f, 2.3f, -1.4f},
    {0.2f, 2.6f, 3.2f},
};

class LightingDemo : public JPOV {
public:
    using JPOV::JPOV;

    void Setup(bool panel_available) {
        box_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(kBoxHalf, kBoxHalf, kBoxHalf));
        ground_mesh_ = RegisterMesh(demo_kit::GroundQuad(kGroundHalf));
        pillar_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.3f, 1.6f, 0.3f));
        wall_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(2.2f, 0.9f, 0.15f));

        for (int m = 0; m < 3; ++m) {
            for (int r = 0; r < 3; ++r) {
                const float metallic = 0.5f * static_cast<float>(m);
                const float roughness = (r == 0) ? 0.05f : (r == 1 ? 0.30f : 0.80f);
                ladder_[m][r] = demo_kit::GrayMaterial(0.55f, metallic, roughness);
            }
        }
        ground_material_ = demo_kit::GrayMaterial(0.30f, 0.0f, 0.95f);
        panel_.Setup(this, panel_available);
    }

    void SetPanelVisible(bool visible) { panel_.set_visible(visible); }
    void SetPanelCollapsed(bool collapsed) { panel_.set_collapsed(collapsed); }
    void SetLanguage(Lang lang) { panel_.set_lang(lang); }
    void SetState(const State& state) { state_ = state; }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        camera_.ApplyInput(input, winfo, 4.0f, 60.0f);
        if (input.GetKey(jpov::KeyCode::Tab).IsClick()) {
            panel_.set_visible(!panel_.visible());
        }
        for (int i = 0; i < 3; ++i) {
            const jpov::KeyCode key = (i == 0) ? jpov::KeyCode::_1
                                      : (i == 1) ? jpov::KeyCode::_2
                                                 : jpov::KeyCode::_3;
            if (input.GetKey(key).IsClick()) {
                state_.selected_light = i;
            }
        }
        if (panel_.visible()) {
            DrawPanel(input, winfo, cmds);
        }

        cmds->camera.position = camera_.Position();
        cmds->camera.target = camera_.target;
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = camera_.fov;
        demo_kit::ApplyDefaultSky(cmds, state_.sun_elev, /*azim=*/225.0f,
                                  /*turbidity=*/2.5f, /*intensity=*/1.0f,
                                  /*env_scale=*/0.4f);

        // ★ 本 demo 的核心就这 20 行 ────────────────────────────────────────
        // 3 盏点光：intensity 只定亮度；physical_radius 定高光带宽；
        // linear_radius 定有效距离。顺序 = tile culling 的优先级（先到先得）。
        cmds->point_lights.clear();
        for (int i = 0; i < 3; ++i) {
            cmds->point_lights.push_back(jpov::PointLight{
                /*position=*/kLightPositions[i],
                /*color=*/kLightColors[i],
                /*linear_radius=*/state_.linear_radius[i],
                /*physical_radius=*/state_.physical_radius[i],
                /*intensity=*/state_.intensity[i],
            });
        }
        cmds->tile_culling = state_.tile_culling;
        cmds->shadow_pcf.mode = state_.pcf_mode == 0
                                    ? jpov::ShadowPcfConfig::Mode::kGrid
                                    : jpov::ShadowPcfConfig::Mode::kGoldenSpiral;
        cmds->exposure = std::pow(2.0f, state_.ev);
        // ★ 核心结束 ────────────────────────────────────────────────────────

        cmds->DrawObject3D(ground_mesh_, ground_material_, {0.0f, 0.0f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});

        // 材质阶梯：列 = roughness，行 = metallic。
        for (int m = 0; m < 3; ++m) {
            for (int r = 0; r < 3; ++r) {
                const jpov::Vec3f center{
                    (static_cast<float>(r) - 1.0f) * kLadderSpacing, kBoxHalf,
                    (static_cast<float>(m) - 1.0f) * kLadderSpacing - 1.0f};
                cmds->DrawObject3D(box_mesh_, ladder_[m][r], center,
                                   {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
            }
        }
        cmds->DrawObject3D(pillar_mesh_, ground_material_, {-5.4f, 1.6f, 1.4f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(wall_mesh_, ground_material_, {5.2f, 0.9f, 1.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
    }

private:
    void DrawPanel(const jpov::InputSnapshot& input,
                   const jpov::WindowInfo& winfo,
                   jpov::RenderCommandList* cmds) {
        if (!panel_.Begin(input, winfo, "JPOV 光照 Demo", "JPOV Lighting Demo",
                          /*content_rows=*/4)) {
            panel_.End(cmds);
            return;
        }
        const std::vector<const char*> lights = {
            panel_.Tr("暖橙", "warm"), panel_.Tr("冷青", "cold"),
            panel_.Tr("品红", "magenta")};
        panel_.Combo(0, 0, "选中灯（1-3）", "Light (1-3)", &state_.selected_light,
                     lights);
        panel_.Slider(1, 0, "灯光强度", "Intensity", &state_.intensity[state_.selected_light],
                      0.0f, 20.0f, 1, "只改亮度", "brightness only");
        panel_.Slider(2, 0, "物理半径", "Physical radius",
                      &state_.physical_radius[state_.selected_light], 0.02f, 0.6f, 2,
                      "大 = 高光宽", "bigger = wider");
        panel_.Slider(3, 0, "有效距离", "Range",
                      &state_.linear_radius[state_.selected_light], 1.0f, 20.0f, 1,
                      "线性衰减到 0", "falls to 0");

        panel_.Slider(0, 1, "太阳仰角", "Sun elevation", &state_.sun_elev, 2.0f, 80.0f,
                      0, "度", "degrees");
        panel_.Check(1, 1, "tile 光源裁剪", "Tile culling", &state_.tile_culling);
        const std::vector<const char*> pcf = {
            panel_.Tr("3×3 网格", "3x3 grid"),
            panel_.Tr("黄金角螺旋", "golden spiral")};
        panel_.Combo(2, 1, "阴影采样核", "PCF kernel", &state_.pcf_mode, pcf);
        panel_.Slider(3, 1, "曝光 EV", "Exposure EV", &state_.ev, -3.0f, 3.0f, 2,
                      "2^EV", "2^EV");
        panel_.End(cmds);
    }

    uint32_t box_mesh_ = 0;
    uint32_t ground_mesh_ = 0;
    uint32_t pillar_mesh_ = 0;
    uint32_t wall_mesh_ = 0;
    jpov::PBRMaterial ladder_[3][3];
    jpov::PBRMaterial ground_material_;
    demo_kit::Panel panel_;
    demo_kit::OrbitCamera camera_{/*phi=*/0.34f, /*theta=*/0.40f,
                                  /*radius=*/10.5f, /*fov=*/42.0f,
                                  /*target=*/{0.0f, 0.8f, -0.4f}};
    State state_;
};

const char* kUsage =
    "用法:\n"
    "  lighting_demo                      交互窗口（右键拖拽 / 滚轮 / 1-3 选灯）\n"
    "  lighting_demo --capture out.png    headless 单帧截图（无面板）\n"
    "  lighting_demo --ui-capture out.png headless 单帧，保留面板\n"
    "  lighting_demo --size 900x600       窗口/截图尺寸\n"
    "  lighting_demo --lang en            启动语言\n"
    "  lighting_demo --selfcheck          确定性自检（stdout JSON）\n";

}  // namespace

int main(int argc, char** argv) {
    demo_kit::Cli cli;
    if (!demo_kit::ParseCli(argc, argv, &cli, kUsage)) {
        const bool help = argc > 1 && (std::string(argv[1]) == "-h" ||
                                       std::string(argv[1]) == "--help");
        return help ? 0 : 2;
    }
    JPOV::Config cfg;
    cfg.title = "JPOV Demo — Lighting";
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

    LightingDemo app(cfg);
    app.Init();
    app.Setup(panel_available);
    app.SetLanguage(cli.lang);
    if (headless && (!cli.ui_capture || cli.panel_off)) {
        app.SetPanelVisible(false);
    }
    app.SetPanelCollapsed(cli.collapsed);

    if (cli.selfcheck) {
        demo_kit::SelfCheck check("lighting");
        check.Check("panel_fonts", panel_available);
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
