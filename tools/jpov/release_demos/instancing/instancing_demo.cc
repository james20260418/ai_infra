// JPOV Feature Demo — 实例化（DrawInstancedObject）
//
// 这个 demo 只回答一个问题：**同一份 mesh 摆很多份，怎么用一次 draw call 画完？**
// 场景 = 一片方阵（同一个人形/方块模型 × N）+ 灰色地面。N 从 1 拉到 2000，
// 面板上同时显示「draw call 数」和「本帧毫秒」——数量一上去，两种画法的差距就在 ms 里。
//
// 教学 A/B：面板上的「逐个 DrawObject3D」开关会把同一批实例退回 N 次独立 draw。
// 画质应当一致（同样的变换约定、同样的 PBR 着色），差别只在 CPU 提交与驱动开销。
//
// 交互：右键拖拽 = 转视角，滚轮 = 缩放，Tab = 显示/隐藏面板，F3 = JPOV 调试面板（默认开）；
//       1–3 = 三档数量（64 / 512 / 2000）。
//
// 构建：tools/jpov/release_demos/instancing/build_demo.sh

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "demo_kit.h"
#include "jpov/jpov.h"

namespace {

using demo_kit::Lang;

// ── 可调状态（面板上的每一行）──
struct State {
    float count = 64.0f;      // [1, 2000] 实例数量（默认 64：llvmpipe 上必须能跑）
    float spacing = 1.6f;     // [0.8, 6]  方阵间距（米）
    float spin = 0.6f;        // [0, 3]    每秒自转角度（弧度）
    bool tint = true;         // 逐实例换色（InstanceState::base_tint）
    bool per_object = false;  // 教学 A/B：退回逐个 DrawObject3D
};

constexpr float kBoxHalf = 0.35f;
constexpr float kGroundHalf = 60.0f;

jpov::MeshData MakeTintedBox() {
    jpov::MeshData mesh = jpov::MeshData::MakeBox(kBoxHalf, kBoxHalf, kBoxHalf);
    // base tint 分区：整个盒子标成 1 号色（逐实例调色板的第一格）。
    mesh.flags = static_cast<jpov::MeshVertexFlags>(
        static_cast<uint8_t>(mesh.flags) |
        static_cast<uint8_t>(jpov::MeshVertexFlags::kBaseTint));
    mesh.base_tint.assign(mesh.positions.size(), 1);
    mesh.Validate();
    return mesh;
}

// 实例 i 的调色板颜色：绕色相环一圈，饱和度压低（中性灰场景里一个强调色）。
jpov::Color TintFor(int index, int count) {
    const float t = static_cast<float>(index) / static_cast<float>(count);
    const float hue = t * 6.2831853f;
    return {0.55f + 0.38f * std::cos(hue),
            0.55f + 0.38f * std::cos(hue - 2.0944f),
            0.55f + 0.38f * std::cos(hue - 4.1888f), 1.0f};
}

class InstancingDemo : public JPOV {
public:
    using JPOV::JPOV;

    void Setup(bool panel_available) {
        box_mesh_ = RegisterMesh(MakeTintedBox());
        ground_mesh_ = RegisterMesh(demo_kit::GroundQuad(kGroundHalf));
        box_material_ = jpov::PBRMaterial::SolidColorMR({1.0f, 1.0f, 1.0f, 1.0f},
                                                        /*metallic=*/0.1f,
                                                        /*roughness=*/0.45f);
        ground_material_ = demo_kit::GrayMaterial(0.32f, 0.0f, 0.95f);
        panel_.Setup(this, panel_available);
        panel_.set_lang(Lang::kZh);
    }

    void SetState(const State& state) { state_ = state; }
    void SetPanelVisible(bool visible) { panel_.set_visible(visible); }
    void SetPanelCollapsed(bool collapsed) { panel_.set_collapsed(collapsed); }
    void SetLanguage(Lang lang) { panel_.set_lang(lang); }

    int InstanceCount() const {
        int count = static_cast<int>(std::lround(state_.count));
        return std::max(1, std::min(2000, count));
    }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        camera_.ApplyInput(input, winfo, 3.0f, 80.0f);
        if (input.GetKey(jpov::KeyCode::Tab).IsClick()) {
            panel_.set_visible(!panel_.visible());
        }
        if (input.GetKey(jpov::KeyCode::_1).IsClick()) state_.count = 64.0f;
        if (input.GetKey(jpov::KeyCode::_2).IsClick()) state_.count = 512.0f;
        if (input.GetKey(jpov::KeyCode::_3).IsClick()) state_.count = 2000.0f;

        if (panel_.visible()) {
            DrawPanel(input, winfo, cmds);
        }

        cmds->camera.position = camera_.Position();
        cmds->camera.target = camera_.target;
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = camera_.fov;
        demo_kit::ApplyDefaultSky(cmds, /*elev=*/42.0f, /*azim=*/215.0f,
                                  /*turbidity=*/3.0f, /*intensity=*/1.0f,
                                  /*env_scale=*/0.55f);

        cmds->DrawObject3D(ground_mesh_, ground_material_, {0.0f, 0.0f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});

        // ★ 本 demo 的核心就这 20 行 ────────────────────────────────────────
        // 一次命令 = 一次 instanced draw：同一 mesh、N 份摆放、逐实例 tint。
        const int count = InstanceCount();
        const int side = static_cast<int>(std::ceil(std::sqrt(count)));
        const float t = static_cast<float>(GetJPOVTime().elapsed_seconds);
        std::vector<jpov::InstanceState> instances;
        instances.reserve(static_cast<size_t>(count));
        for (int i = 0; i < count; ++i) {
            const int cx = i % side;
            const int cz = i / side;
            const float half = static_cast<float>(side - 1) * 0.5f;
            jpov::InstanceState inst;
            inst.transform.center = {(static_cast<float>(cx) - half) * state_.spacing,
                                     kBoxHalf,
                                     (static_cast<float>(cz) - half) * state_.spacing};
            const float yaw = t * state_.spin + static_cast<float>(i) * 0.37f;
            inst.transform.up = {0.0f, 1.0f, 0.0f};
            inst.transform.front = {std::sin(yaw), 0.0f, std::cos(yaw)};
            inst.transform.scale = 1.0f;
            inst.base_tint.enabled = state_.tint;
            inst.base_tint.color[0] = TintFor(i, count);
            instances.push_back(inst);
        }
        if (state_.per_object) {
            // 对照档：同样的摆放，退回 N 次独立 draw（画质应一致，开销不同）。
            for (const jpov::InstanceState& inst : instances) {
                jpov::PBRMaterial material = box_material_;
                material.base_tint = inst.base_tint;
                cmds->DrawObject3D(box_mesh_, material, inst.transform.center,
                                   inst.transform.up, inst.transform.front,
                                   inst.transform.scale);
            }
        } else {
            cmds->DrawInstancedObject(box_mesh_, box_material_, instances);
        }
        // ★ 核心结束 ────────────────────────────────────────────────────────
    }

private:
    void DrawPanel(const jpov::InputSnapshot& input,
                   const jpov::WindowInfo& winfo,
                   jpov::RenderCommandList* cmds) {
        if (!panel_.Begin(input, winfo, "JPOV 实例化 Demo",
                          "JPOV Instancing Demo", /*content_rows=*/3)) {
            panel_.End(cmds);
            return;
        }
        panel_.Slider(0, 0, "实例数量", "Instances", &state_.count, 1.0f, 2000.0f,
                      0, "1..2000", "1..2000");
        panel_.Slider(1, 0, "方阵间距", "Spacing", &state_.spacing, 0.8f, 6.0f, 1,
                      "米", "meters");
        panel_.Slider(2, 0, "自转速度", "Spin", &state_.spin, 0.0f, 3.0f, 1,
                      "弧度/秒", "rad/s");
        panel_.Check(0, 1, "逐实例换色", "Per-instance tint", &state_.tint);
        panel_.Check(1, 1, "逐个 draw（对照）", "Per-object draw (A/B)",
                     &state_.per_object);

        const int count = InstanceCount();
        char text[128];
        const float ms =
            static_cast<float>(GetJPOVTime().dt_seconds * 1000.0);
        std::snprintf(text, sizeof(text),
                      panel_.Tr("本帧 %.1f ms ／ draw call = %d", "%.1f ms ／ %d draws"),
                      ms, state_.per_object ? count : 1);
        panel_.Label(text, panel_.ColX(1), panel_.RowY(2), panel_.ColW());
        if (count > 500) {
            const char* warn = panel_.Tr(">500：llvmpipe 上会很慢", ">500: slow on llvmpipe");
            panel_.Label(warn, panel_.ColX(1), panel_.RowY(2) + panel_.RowH(),
                         panel_.ColW());
        }
        panel_.End(cmds);
    }

    uint32_t box_mesh_ = 0;
    uint32_t ground_mesh_ = 0;
    jpov::PBRMaterial box_material_;
    jpov::PBRMaterial ground_material_;
    demo_kit::Panel panel_;
    demo_kit::OrbitCamera camera_{/*phi=*/0.30f, /*theta=*/0.55f,
                                  /*radius=*/11.0f, /*fov=*/45.0f,
                                  /*target=*/{0.0f, 0.9f, 0.0f}};
    State state_;
};

const char* kUsage =
    "用法:\n"
    "  instancing_demo                    交互窗口（右键拖拽 / 滚轮 / 1-3 数量档）\n"
    "  instancing_demo --capture out.png   headless 单帧截图（无面板）\n"
    "  instancing_demo --ui-capture out.png  headless 单帧，保留面板\n"
    "  instancing_demo --size 900x600       窗口/截图尺寸\n"
    "  instancing_demo --lang en            启动语言\n"
    "  instancing_demo --selfcheck          确定性自检（stdout JSON）\n";

}  // namespace

int main(int argc, char** argv) {
    demo_kit::Cli cli;
    if (!demo_kit::ParseCli(argc, argv, &cli, kUsage)) {
        return (argc > 1 && (std::string(argv[1]) == "-h" ||
                             std::string(argv[1]) == "--help"))
                   ? 0
                   : 2;
    }

    JPOV::Config cfg;
    cfg.title = "JPOV Demo — Instancing";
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

    InstancingDemo app(cfg);
    app.Init();
    app.Setup(panel_available);
    app.SetLanguage(cli.lang);
    if (headless && (!cli.ui_capture || cli.panel_off)) {
        app.SetPanelVisible(false);
    }
    app.SetPanelCollapsed(cli.collapsed);
    if (cli.lang == Lang::kEn) {
        // nothing else to do: panel owns its own language state
    }

    if (cli.selfcheck) {
        demo_kit::SelfCheck check("instancing");
        check.Check("panel_fonts", panel_available);
        check.Check("instance_count", app.InstanceCount() > 0,
                    std::to_string(app.InstanceCount()));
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
