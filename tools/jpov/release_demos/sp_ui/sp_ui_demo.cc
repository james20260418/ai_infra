// JPOV Feature Demo — 即时模式 UI（jpov::Ui）
//
// 这个 demo 回答的问题是：**一个调试面板该怎么搭？** 它把 Ui 的控件全集摆在一块面板上：
// 滑条 / 复选 / 下拉 / 文本输入 / 色块 / 按钮 / 日志行，外带两个「电机」子面板
// （同一组控件复用两次 —— 这就是即时模式 UI 最常用的写法）。
//
// 两个教学点：
//   ① **最小面板 vs 完整调试台**：80% 的用户只需要 5 个控件。按面板上的按钮切换两种布局，
//      对照「够用」和「全都要」的差别。
//   ② **布局是你自己的事**：Ui 不做自动布局，每个控件都要给 UiRect。
//      窗口拉伸时重算面板宽/列布局 —— 本 demo 的做法就是标准答案。
//
// 交互：右键拖拽 = 转视角，滚轮 = 缩放，Tab = 面板，F3 = JPOV 调试面板（默认开）；
//       M = 切换最小/完整布局。
//
// 构建：tools/jpov/release_demos/sp_ui/build_demo.sh

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "demo_kit.h"
#include "jpov/jpov.h"

namespace {

using demo_kit::Lang;

struct MotorState {
    float speed = 40.0f;   // [0, 100] %
    bool inverted = false;
};

struct State {
    float spin = 0.8f;        // 弧度/秒
    float metallic = 0.35f;   // [0,1]
    bool auto_rotate = true;
    int preset = 1;           // 0 哑光 / 1 半光 / 2 镜面
    char name[64] = "cube";
    bool minimal = false;
    MotorState motor_a;
    MotorState motor_b;
    int last_action = 0;  // 0 就绪 / 1 记录了名字 / 2 电机超速
};

class UiDemo : public JPOV {
public:
    using JPOV::JPOV;

    void Setup(bool panel_available) {
        cube_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.6f, 0.6f, 0.6f));
        platform_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(1.6f, 0.12f, 1.6f));
        ground_mesh_ = RegisterMesh(demo_kit::GroundQuad(40.0f));
        platform_material_ = demo_kit::GrayMaterial(0.34f, 0.0f, 0.85f);
        ground_material_ = demo_kit::GrayMaterial(0.26f, 0.0f, 0.95f);
        // 材质展示卡用到的两张 4×4 翻书图集（UI 的「厉害」就在这里体现）。
        const std::string marble =
            demo_kit::FindAsset("assets/plate_marble_4x4.png");
        const std::string wave =
            demo_kit::FindAsset("assets/plate_wave_ripple_4x4.png");
        jpov::TextureOptions opts;
        opts.repeat = true;   // 板材要平铺 + 滚动
        marble_tex_ = marble.empty() ? 0 : RegisterTexture(marble, opts);
        wave_tex_ = wave.empty() ? 0 : RegisterTexture(wave, opts);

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
        camera_.ApplyInput(input, winfo, 3.0f, 40.0f);
        if (input.GetKey(jpov::KeyCode::Tab).IsClick()) {
            panel_.set_visible(!panel_.visible());
        }
        if (input.GetKey(jpov::KeyCode::M).IsClick()) {
            state_.minimal = !state_.minimal;
        }
        if (state_.auto_rotate) {
            angle_ += static_cast<float>(GetJPOVTime().dt_seconds) * state_.spin;
        }
        if (panel_.visible()) {
            DrawPanel(input, winfo, cmds);
        }

        cmds->camera.position = camera_.Position();
        cmds->camera.target = camera_.target;
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = camera_.fov;
        demo_kit::ApplyDefaultSky(cmds, /*elev=*/38.0f, /*azim=*/215.0f,
                                  /*turbidity=*/2.2f, /*intensity=*/1.0f,
                                  /*env_scale=*/0.55f);

        cmds->DrawObject3D(ground_mesh_, ground_material_, {0.0f, 0.0f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(platform_mesh_, platform_material_, {0.0f, 0.12f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        // 两个小方块 + 一堵矮墙：给画面一点层次和影子，不然只有一个方块太空。
        cmds->DrawObject3D(cube_mesh_, platform_material_, {-1.35f, 0.42f, 0.9f},
                           {0.0f, 1.0f, 0.0f}, {0.6f, 0.0f, 0.8f}, 0.42f);
        cmds->DrawObject3D(cube_mesh_, platform_material_, {1.4f, 0.33f, -0.8f},
                           {0.0f, 1.0f, 0.0f}, {-0.8f, 0.0f, 0.6f}, 0.30f);
        cmds->DrawObject3D(platform_mesh_, platform_material_, {0.0f, 0.75f, -3.4f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, 1.25f);
        const float roughness = (state_.preset == 0) ? 0.85f
                                : (state_.preset == 1) ? 0.35f : 0.05f;
        cube_material_ = jpov::PBRMaterial::SolidColorMR(
            {0.16f, 0.47f, 0.86f, 1.0f}, state_.metallic, roughness);
        // ★ 本 demo 的核心就这 20 行 ────────────────────────────────────────
        cmds->DrawObject3D(cube_mesh_, cube_material_, {0.0f, 0.84f, 0.0f},
                           {0.0f, 1.0f, 0.0f},
                           {std::sin(angle_), 0.0f, std::cos(angle_)});
        // ★ 核心结束（面板代码在下面，属于「怎么搭 UI」，不是渲染教学内容）

        DrawMaterialCards(winfo, cmds);
    }

private:
    // 一个「电机」子面板：同一段代码画两次（A/B），状态各一份。
    void DrawMotor(int row, MotorState* motor, const char* zh, const char* en) {
        const jpov::UiRect cell = panel_.Cell(row, 0);
        const float label_w = cell.size.x() * 0.30f;
        char text[64];
        std::snprintf(text, sizeof(text), "%s %.0f%%", panel_.Tr(zh, en), motor->speed);
        panel_.Label(text, cell.pos.x(), cell.pos.y(), label_w);
        const float sx = cell.pos.x() + label_w + 8.0f;
        panel_.ui().SliderFloat("", &motor->speed,
                                {{sx, cell.pos.y()},
                                 {cell.size.x() - label_w - 8.0f, cell.size.y()}},
                                0.0f, 100.0f, 0);
        panel_.ui().Checkbox(panel_.Tr("反转", "reverse"), &motor->inverted,
                             panel_.Cell(row, 1));
        if (motor->speed > 90.0f) {
            state_.last_action = 2;
        }
    }

    void DrawPanel(const jpov::InputSnapshot& input, const jpov::WindowInfo& winfo,
                   jpov::RenderCommandList* cmds) {
        const int rows = state_.minimal ? 3 : 6;
        if (!panel_.Begin(input, winfo, "JPOV SP-UI Demo", "JPOV SP-UI Demo", rows,
                          /*max_width=*/780.0f)) {
            panel_.End(cmds);
            return;
        }
        const std::vector<const char*> presets = {
            panel_.Tr("哑光", "matte"), panel_.Tr("半光", "satin"),
            panel_.Tr("镜面", "mirror")};

        panel_.Slider(0, 0, "自转速度", "Spin", &state_.spin, 0.0f, 3.0f, 2,
                      "弧度/秒", "rad/s");
        panel_.Check(0, 1, "自动旋转", "Auto rotate", &state_.auto_rotate);
        if (state_.minimal) {
            panel_.Combo(1, 0, "材质预设", "Preset", &state_.preset, presets);
            if (panel_.Button(1, 1, "完整面板（M）", "Full panel (M)")) {
                state_.minimal = false;
            }
            panel_.ui().InputText(panel_.Tr("名字", "Name"), state_.name,
                                  sizeof(state_.name), panel_.Cell(2, 0));
            panel_.Label(state_.last_action == 2 ? panel_.Tr("电机超速警告",
                                                             "motor overspeed")
                                                 : panel_.Tr("就绪", "ready"),
                         panel_.ColX(1), panel_.RowY(2), panel_.ColW());
        } else {
            panel_.Slider(1, 0, "金属度", "Metallic", &state_.metallic, 0.0f, 1.0f,
                          2, "0 塑料 / 1 金属", "0 plastic / 1 metal");
            panel_.Combo(1, 1, "材质预设", "Preset", &state_.preset, presets);
            panel_.ui().InputText(panel_.Tr("名字", "Name"), state_.name,
                                  sizeof(state_.name), panel_.Cell(2, 0));
            if (panel_.Button(2, 1, "最小面板（M）", "Minimal panel (M)")) {
                state_.minimal = true;
            }
            const char* action_text =
                (state_.last_action == 1) ? panel_.Tr("已记录名字", "name logged")
                : (state_.last_action == 2) ? panel_.Tr("电机超速警告", "motor overspeed")
                                            : panel_.Tr("就绪", "ready");
            const std::string action =
                std::string(panel_.Tr("最近操作：", "Last: ")) + action_text;
            panel_.Label(action, panel_.ColX(0), panel_.RowY(3),
                         panel_.InnerW());
            if (panel_.Button(3, 1, "记录名字", "Log name")) {
                state_.last_action = 1;
            }
            DrawMotor(4, &state_.motor_a, "电机 A", "Motor A");
            DrawMotor(5, &state_.motor_b, "电机 B", "Motor B");
        }
        panel_.End(cmds);
    }

    // ★ UI 的「厉害」：两块板材（Plate2D）—— 一块 4×4 翻书、一块平铺+滚动，
    //   全部在一次 draw call 里完成，圆角/边框/材质都是解析 SDF，不是贴图九宫格。
    void DrawMaterialCards(const jpov::WindowInfo& winfo,
                           jpov::RenderCommandList* cmds) {
        const float t = static_cast<float>(GetJPOVTime().elapsed_seconds);
        const float w = std::min(300.0f, winfo.width * 0.28f);
        const float x = winfo.width - w - 24.0f;
        const float card_h = w * 0.56f;

        // 投影：一块无纹理的深色圆角板垫在下面，浮起来才像「同一套光」。
        jpov::Plate2DCommand shadow;
        shadow.pos = {x + 4.0f, 28.0f};
        shadow.size = {w, card_h};
        shadow.radius = 22.0f;
        shadow.fill_color = {0.0f, 0.0f, 0.0f, 0.35f};
        cmds->DrawPlate(shadow);

        jpov::Plate2DCommand card;
        card.pos = {x, 24.0f};
        card.size = {w, card_h};
        card.radius = 22.0f;
        card.fill.texture_id = marble_tex_;
        card.fill.flipbook = {4, 4, 24.0f};   // 大理石流动：4×4、24 fps
        card.border_width = 9.0f;
        card.border_bump = 1.0f;              // 完整圆管剖面 = 假 3D 银边
        card.border_fade = 4.0f;
        card.border_color = {0.78f, 0.80f, 0.86f, 1.0f};
        card.time_seconds = t;
        cmds->DrawPlate(card);

        jpov::Plate2DCommand strip;
        strip.pos = {x, 24.0f + card_h + 12.0f};
        strip.size = {w, 54.0f};
        strip.radius = 14.0f;
        strip.fill.texture_id = wave_tex_;
        strip.fill.flipbook = {4, 4, 8.0f};
        strip.fill.tiling = {3.0f, 1.0f};     // 横向平铺 3 次
        strip.fill.scroll = {t * 0.18f, 0.0f};  // 持续滚动
        strip.border_width = 3.0f;
        strip.border_color = {0.45f, 0.50f, 0.60f, 1.0f};
        strip.time_seconds = t;
        cmds->DrawPlate(strip);

        const jpov::Color caption = {0.92f, 0.94f, 0.98f, 1.0f};
        cmds->DrawText(panel_.Tr("板材：4×4 大理石翻书", "Plate: 4x4 marble flipbook"),
                       {x + 4.0f, 24.0f + card_h + 72.0f}, 15.0f, caption,
                       jpov::TextAlignment::kTopLeft, "ui");
        cmds->DrawText(panel_.Tr("板材：水波平铺 + 滚动", "Plate: tiled + scrolling"),
                       {x + 4.0f, 24.0f + card_h + 94.0f}, 15.0f, caption,
                       jpov::TextAlignment::kTopLeft, "ui");
    }

    uint32_t marble_tex_ = 0;
    uint32_t wave_tex_ = 0;
    uint32_t cube_mesh_ = 0;
    uint32_t platform_mesh_ = 0;
    uint32_t ground_mesh_ = 0;
    jpov::PBRMaterial platform_material_;
    jpov::PBRMaterial ground_material_;
    jpov::PBRMaterial cube_material_;
    demo_kit::Panel panel_;
    demo_kit::OrbitCamera camera_{0.32f, 0.52f, 6.2f, 45.0f,
                                  {0.0f, 0.7f, 0.0f}};
    State state_;
    float angle_ = 0.6f;
};

const char* kUsage =
    "用法:\n"
    "  sp_ui_demo                            交互窗口（右键拖拽 / 滚轮 / M 切布局）\n"
    "  sp_ui_demo --capture out.png          headless 单帧截图（无面板）\n"
    "  sp_ui_demo --ui-capture out.png       headless 单帧，保留面板\n"
    "  sp_ui_demo --size 900x600             窗口/截图尺寸\n"
    "  sp_ui_demo --lang en                  启动语言\n"
    "  sp_ui_demo --selfcheck                确定性自检（stdout JSON）\n";

}  // namespace

int main(int argc, char** argv) {
    demo_kit::Cli cli;
    if (!demo_kit::ParseCli(argc, argv, &cli, kUsage)) {
        const bool help = argc > 1 && (std::string(argv[1]) == "-h" ||
                                       std::string(argv[1]) == "--help");
        return help ? 0 : 2;
    }
    JPOV::Config cfg;
    cfg.title = "JPOV Demo — UI";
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

    UiDemo app(cfg);
    app.Init();
    app.Setup(panel_available);
    app.SetLanguage(cli.lang);
    if (headless && (!cli.ui_capture || cli.panel_off)) {
        app.SetPanelVisible(false);
    }
    app.SetPanelCollapsed(cli.collapsed);

    if (cli.selfcheck) {
        demo_kit::SelfCheck check("sp_ui");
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
