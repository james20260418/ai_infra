// JPOV Feature Demo — 屏幕空间反射（SSR）：四种地面的反射阶梯
//
// 这个 demo 回答的问题是：**同一个 SSR 链路，在不同粗糙度/金属度的地面上各是什么样？**
// 场景 = 一块 20 m 平台，沿 X 四段各 5 m：
//
//   镜面（metallic=1, roughness=0.02）  ← 蓝人（蒙皮）站在这里
//   金属（metallic=1, roughness=0.30）  ← 叶卡树（alpha 薄片）立在这里
//   光滑石砖（metallic=0, roughness=0.20）
//   粗糙岩石（metallic=0, roughness=0.85）→ 基本退回环境探针
//
// 三个教学点：
//   ① **锐 → 糊 → 退 env** 的阶梯：SSR 只提供「屏幕里有的东西」的反射，
//      粗糙度越高越依赖预滤波，最后交回 env_specular。
//   ② **SSR 是屏幕空间**：相机转到让蓝人离开屏幕，他的倒影会**消失**（不是变黑）——
//      这是屏幕空间反射最重要的限制，任何 SSR 实现都逃不掉。
//   ③ **SSR 的前提是 env_specular**：不开环境镜面，SSR 合成的兜底项没有来源。
//
// 交互：右键拖拽 = 转视角，滚轮 = 缩放，Tab = 面板，F3 = JPOV 调试面板（默认开）；
//       1 = hero 机位，2 = 低机位掠射，3 = 屏幕边界（把蓝人转出画面）。
//
// 构建：tools/jpov/release_demos/ssr-mirror/build_demo.sh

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
    bool ssr = true;
    int downscale = 2;        // 1..4 → resolution_scale = 1/N
    float ray_pixels = 220.0f;
    bool hole_fill = false;
    bool outlier_clamp = false;
    bool atrous = false;
    bool hint = false;        // SSR hint 细化（"喷雾"）：全分辨率重求交，让反射更清晰
    bool backface = true;     // 背面命中：射线从反射源的背面穿出时仍用 SSR 颜色
    float env_scale = 0.6f;
};

constexpr float kSegmentWidth = 5.0f;
constexpr float kPlatformDepth = 20.0f;

// 一段地面（沿 X 居中于 center_x，宽 kSegmentWidth，深 kPlatformDepth）。
jpov::MeshData MakeFloorSegment() {
    jpov::MeshData mesh;
    mesh.flags = static_cast<jpov::MeshVertexFlags>(
        static_cast<uint8_t>(jpov::MeshVertexFlags::kPosition) |
        static_cast<uint8_t>(jpov::MeshVertexFlags::kNormal));
    const float hx = kSegmentWidth * 0.5f;
    const float hz = kPlatformDepth * 0.5f;
    mesh.positions = {{-hx, 0.0f, hz}, {hx, 0.0f, hz}, {hx, 0.0f, -hz},
                      {-hx, 0.0f, -hz}};
    mesh.normals = {{0.0f, 1.0f, 0.0f},
                    {0.0f, 1.0f, 0.0f},
                    {0.0f, 1.0f, 0.0f},
                    {0.0f, 1.0f, 0.0f}};
    mesh.indices = {0, 1, 2, 0, 2, 3};
    mesh.Validate();
    return mesh;
}

class SsrMirrorDemo : public JPOV {
public:
    using JPOV::JPOV;

    void Setup(bool panel_available) {
        floor_mesh_ = RegisterMesh(MakeFloorSegment());
        box_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.45f, 0.45f, 0.45f));

        // 四段地面材质：metallic 决定有没有「自己的颜色」，roughness 决定多糊。
        floors_[0] = jpov::PBRMaterial::SolidColorMR({0.56f, 0.56f, 0.56f, 1.0f}, 1.0f, 0.02f);
        floors_[1] = jpov::PBRMaterial::SolidColorMR({0.56f, 0.56f, 0.56f, 1.0f}, 1.0f, 0.30f);
        floors_[2] = jpov::PBRMaterial::SolidColorMR({0.56f, 0.56f, 0.56f, 1.0f}, 0.0f, 0.20f);
        floors_[3] = jpov::PBRMaterial::SolidColorMR({0.56f, 0.56f, 0.56f, 1.0f}, 0.0f, 0.85f);
        prop_material_ = demo_kit::GrayMaterial(0.62f, 0.0f, 0.55f);

        LoadActors();
        panel_.Setup(this, panel_available);
    }

    void SetPanelVisible(bool visible) { panel_.set_visible(visible); }
    void SetPanelCollapsed(bool collapsed) { panel_.set_collapsed(collapsed); }
    void SetLanguage(Lang lang) { panel_.set_lang(lang); }
    void SetState(const State& state) { state_ = state; }
    bool ActorsOk() const { return person_mesh_ != 0 && tree_primitives_ > 0; }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        camera_.ApplyInput(input, winfo, 6.0f, 60.0f);
        if (input.GetKey(jpov::KeyCode::Tab).IsClick()) {
            panel_.set_visible(!panel_.visible());
        }
        if (input.GetKey(jpov::KeyCode::_1).IsClick()) SetCameraPreset(0);
        if (input.GetKey(jpov::KeyCode::_2).IsClick()) SetCameraPreset(1);
        if (input.GetKey(jpov::KeyCode::_3).IsClick()) SetCameraPreset(2);
        if (panel_.visible()) {
            DrawPanel(input, winfo, cmds);
        }

        cmds->camera.position = camera_.Position();
        cmds->camera.target = camera_.target;
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = camera_.fov;
        demo_kit::ApplyDefaultSky(cmds, /*elev=*/34.0f, /*azim=*/202.0f,
                                  /*turbidity=*/2.5f, /*intensity=*/1.0f,
                                  /*env_scale=*/state_.env_scale);

        // ★ 本 demo 的核心就这 20 行 ────────────────────────────────────────
        // SSR 的前提是 env_specular（兜底项来源）；四段地面都是反射体，
        // 粗糙度/金属度逐像素从材质里取，所以同一条链路能出「阶梯」。
        jpov::SsrConfig ssr;
        ssr.enabled = state_.ssr;
        ssr.resolution_scale = 1.0f / static_cast<float>(state_.downscale);
        ssr.max_ray_pixels = static_cast<int>(state_.ray_pixels);
        ssr.thickness_pixels = 6.0f;
        ssr.tile_size = 2;
        ssr.filter_hole_fill = state_.hole_fill;
        ssr.filter_outlier_clamp = state_.outlier_clamp;
        ssr.filter_atrous = state_.atrous;
        ssr.hint_enabled = state_.hint;   // ★ 高清喷雾：升采样趟里做全分辨率重求交
        // ★ 背面命中：默认交回 env，开了就用 SSR 颜色（倒影更连续，代价是背面近似色）
        ssr.backface_use_ssr = state_.backface;
        ssr.backface_dim = 0.85f;
        cmds->ssr = ssr;
        // ★ 核心结束 ────────────────────────────────────────────────────────

        for (int i = 0; i < 4; ++i) {
            const jpov::Vec3f center{(static_cast<float>(i) - 1.5f) * kSegmentWidth,
                                     0.0f, 0.0f};
            cmds->DrawObject3D(floor_mesh_, floors_[i], center, {0.0f, 1.0f, 0.0f},
                               {0.0f, 0.0f, 1.0f}, 1.0f, /*highlight=*/false,
                               /*picking_id=*/0, std::nullopt,
                               /*ssr_reflector=*/true);
        }

        // 道具：两把凳子 + 一个方块（给四段地面提供可辨认的倒影形状）。
        for (int i = 0; i < 4; ++i) {
            const float x = -9.0f + static_cast<float>(i) * 6.0f;
            cmds->DrawObject3D(box_mesh_, prop_material_, {x, 0.45f, -2.6f},
                               {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        }

        DrawPerson(cmds);
        DrawTree(cmds);
    }

private:
    void SetCameraPreset(int preset) {
        if (preset == 0) {
            camera_ = {0.34f, 0.10f, 22.0f, 45.0f, {0.0f, 1.0f, -1.0f}};
        } else if (preset == 1) {
            camera_ = {0.055f, 0.05f, 13.0f, 45.0f, {-2.0f, 0.7f, 0.0f}};
        } else {
            // 把蓝人转到画面外：相机朝 +X 侧看，蓝人在 -X 背后。
            camera_ = {0.30f, 2.30f, 16.0f, 45.0f, {2.0f, 1.0f, 0.0f}};
        }
    }

    void LoadActors() {
        const std::string person_path = demo_kit::FindAsset("assets/mixamo_male.glb");
        if (!person_path.empty()) {
            person_gltf_ = LoadGltf(person_path);
            if (!person_gltf_.empty() && person_gltf_.bounds_valid) {
                const float asset_h =
                    person_gltf_.bounds_max[1] - person_gltf_.bounds_min[1];
                if (asset_h > 1.0e-6f) {
                    person_scale_ = 1.80f / asset_h;
                    person_min_y_ = person_gltf_.bounds_min[1];
                    person_mesh_ = person_gltf_.primitives[0].mesh_id;
                    person_material_ = person_gltf_.primitives[0].material;
                    std::vector<jpov::SkeletonType> skins;
                    if (jpov::LoadGltfSkeleton(person_path, &skins) && !skins.empty()) {
                        jpov::SkeletonType type = skins[0];
                        type.Validate();
                        person_skeleton_ = RegisterSkeleton(
                            type, {jpov::SkeletonPose::Identity(type.bone_count())});
                    }
                }
            }
        }
        const std::string tree_path =
            demo_kit::FindAsset("assets/willow_small.glb");
        if (!tree_path.empty()) {
            tree_gltf_ = LoadGltf(tree_path);
            tree_primitives_ = static_cast<int>(tree_gltf_.primitives.size());
            if (tree_gltf_.bounds_valid) {
                const float h = tree_gltf_.bounds_max[1] - tree_gltf_.bounds_min[1];
                if (h > 1.0e-6f) {
                    tree_scale_ = 5.4f / h;
                    tree_min_y_ = tree_gltf_.bounds_min[1];
                }
            }
        }
    }

    void DrawPerson(jpov::RenderCommandList* cmds) {
        if (person_mesh_ == 0 || person_skeleton_ == 0) {
            return;
        }
        jpov::SkinnedInstanceState inst;
        inst.transform.center = {-7.4f, -person_scale_ * person_min_y_ + 0.02f, 1.4f};
        inst.transform.up = {0.0f, 1.0f, 0.0f};
        inst.transform.front = {0.0f, 0.0f, 1.0f};
        inst.transform.scale = person_scale_;
        inst.pose_a = 0;
        inst.pose_b = 0;
        inst.ratio = 0.0f;
        cmds->DrawMeshWithSkeleton(person_mesh_, person_skeleton_, person_material_,
                                   {inst});
    }

    void DrawTree(jpov::RenderCommandList* cmds) {
        if (tree_gltf_.empty()) {
            return;
        }
        // 资产包围盒的最低点是「叶子尖」，树干比它高 —— 直接按包围盒落地会让树干悬空。
        // 这里补一个向下的偏置，让树干真正插进地面（偏置 = 树干与包围盒底的差）。
        constexpr float kTreeGroundBiasM = -0.70f;
        const jpov::Vec3f center{-1.1f,
                                 -tree_scale_ * tree_min_y_ + kTreeGroundBiasM,
                                 -3.2f};
        for (const jpov::GltfPrimitive& primitive : tree_gltf_.primitives) {
            cmds->DrawObject3D(primitive.mesh_id, primitive.material, center,
                               {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                               tree_scale_);
        }
    }

    void DrawPanel(const jpov::InputSnapshot& input, const jpov::WindowInfo& winfo,
                   jpov::RenderCommandList* cmds) {
        if (!panel_.Begin(input, winfo, "JPOV 屏幕空间反射 Demo",
                          "JPOV SSR Mirror Demo", /*content_rows=*/5)) {
            panel_.End(cmds);
            return;
        }
        panel_.Check(0, 0, "SSR 开关", "SSR enabled", &state_.ssr);
        const std::vector<const char*> scales = {"1/1", "1/2", "1/3", "1/4"};
        int scale_index = std::max(0, std::min(3, state_.downscale - 1));
        if (panel_.Combo(1, 0, "降采样", "Downscale", &scale_index, scales)) {
            state_.downscale = scale_index + 1;
        }
        panel_.Slider(2, 0, "射线预算", "Ray budget", &state_.ray_pixels, 40.0f,
                      400.0f, 0, "屏幕像素", "pixels");
        panel_.Slider(3, 0, "环境镜面强度", "Env specular", &state_.env_scale, 0.0f,
                      1.0f, 2, "SSR 的兜底", "SSR fallback");

        panel_.Check(0, 1, "补洞（1px 缝）", "Hole fill", &state_.hole_fill);
        panel_.Check(1, 1, "离群点夹回", "Outlier clamp", &state_.outlier_clamp);
        panel_.Check(2, 1, "à-trous 平滑", "à-trous", &state_.atrous);
        panel_.Check(3, 1, "背面命中", "Backface hits", &state_.backface);
        panel_.Check(4, 0, "高清喷雾（hint）", "Hint spray (sharper)", &state_.hint);
        panel_.TextRow(4, 1, "1/2/3 = 机位预设", "1/2/3 = camera preset");
        panel_.End(cmds);
    }

    uint32_t floor_mesh_ = 0;
    uint32_t box_mesh_ = 0;
    jpov::PBRMaterial floors_[4];
    jpov::PBRMaterial prop_material_;

    jpov::GltfObject person_gltf_;
    uint32_t person_mesh_ = 0;
    uint32_t person_skeleton_ = 0;
    jpov::PBRMaterial person_material_;
    float person_scale_ = 1.0f;
    float person_min_y_ = 0.0f;

    jpov::GltfObject tree_gltf_;
    int tree_primitives_ = 0;
    float tree_scale_ = 1.0f;
    float tree_min_y_ = 0.0f;

    demo_kit::Panel panel_;
    demo_kit::OrbitCamera camera_{0.34f, 0.10f, 22.0f, 45.0f,
                                  {0.0f, 1.0f, -1.0f}};
    State state_;
};

const char* kUsage =
    "用法:\n"
    "  ssr-mirror_demo                    交互窗口（右键拖拽 / 滚轮 / 1-3 机位）\n"
    "  ssr-mirror_demo --capture out.png  headless 单帧截图（无面板）\n"
    "  ssr-mirror_demo --ui-capture out.png headless 单帧，保留面板\n"
    "  ssr-mirror_demo --size 900x600      窗口/截图尺寸\n"
    "  ssr-mirror_demo --lang en           启动语言\n"
    "  ssr-mirror_demo --selfcheck         确定性自检（stdout JSON）\n";

}  // namespace

int main(int argc, char** argv) {
    demo_kit::Cli cli;
    if (!demo_kit::ParseCli(argc, argv, &cli, kUsage)) {
        const bool help = argc > 1 && (std::string(argv[1]) == "-h" ||
                                       std::string(argv[1]) == "--help");
        return help ? 0 : 2;
    }
    JPOV::Config cfg;
    cfg.title = "JPOV Demo — SSR Mirror";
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

    SsrMirrorDemo app(cfg);
    app.Init();
    app.Setup(panel_available);
    app.SetLanguage(cli.lang);
    if (headless && (!cli.ui_capture || cli.panel_off)) {
        app.SetPanelVisible(false);
    }
    app.SetPanelCollapsed(cli.collapsed);

    if (cli.selfcheck) {
        demo_kit::SelfCheck check("ssr-mirror");
        check.Check("panel_fonts", panel_available);
        check.Check("actors", app.ActorsOk(), "mixamo_male + willow");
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
