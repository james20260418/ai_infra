// JPOV dark_side viewer — 渲染核心 App（场景渲染体 + 交互面板宿主）
//
// 场景 = skylight 标定场布局（三方块 + 灰地面 + 桌子/橡树 + 蓝人）+
//        倒 L 遮挡体（巨大顶盖 + 后墙，挡住太阳），见 dark_side_scene.h。
// 光照 = SkyCommand 推导的主平行光 + **单色** ambient（明确不用三色；三色梯度会
//        把「AO 压暗」和「环境方向性明暗」混在一起，没法判读 AO）。
// AO   = SSAO / HBAO / GTAO 三选一（或关闭），由面板切换；参数（半径/强度/降噪/
//        调试视图）走 AoConfig。
//
// 交互面板（单列）：
//   0 AO 算法（关 / SSAO / HBAO / GTAO）
//   1 AO 半径（米）
//   2 AO 强度 [0,1]
//   3 AO 深度感知降噪（开关）
//   4 仅显示 AO 系数（灰度调试图）
//
// 视角变换沿用 model viewer / skylight viewer 的 ViewConfig（右键拖拽/滚轮缩放 +
// 方向键 5° 步进）。

#ifndef JPOV_DEMO_DARK_SIDE_VIEWER_APP_H_
#define JPOV_DEMO_DARK_SIDE_VIEWER_APP_H_

#include <string>
#include <vector>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/demo/dark_side_scene.h"
#include "tools/jpov/demo/skylight_scene.h"
#include "tools/jpov/demo/view_config.h"
#include "tools/jpov/demo/viewer_app.h"   // 复用 kViewerWidth/Height/Fps/FontAlias
#include "tools/jpov/interface/ui.h"

namespace jpov_dark_side {

using jpov_viewer::kViewerWidth;
using jpov_viewer::kViewerHeight;
using jpov_viewer::kViewerFps;
using jpov_viewer::kViewerFontAlias;

// dark_side viewer 渲染核心 App。
class DarkSideApp : public JPOV {
public:
    using JPOV::JPOV;

    // ── 场景静态资源（Init() 后装配一次，不在 OneIteration 里重复上传）──
    uint32_t box_mesh_ = 0;       // 1×1×1 方块（三块共用，来自 skylight 场景）
    uint32_t ground_mesh_ = 0;    // 40×40 地面
    uint32_t roof_mesh_ = 0;      // 倒 L 顶盖
    uint32_t wall_mesh_ = 0;      // 倒 L 后墙
    jpov::PBRMaterial mat_low_;   // 低反（rough=1.0, metal=0）
    jpov::PBRMaterial mat_high_;  // 高光（rough=0.05, metal=0）
    jpov::PBRMaterial mat_metal_; // 金属（metal=1, rough=0.15）
    jpov::PBRMaterial mat_ground_;
    jpov::PBRMaterial mat_roof_;
    jpov::PBRMaterial mat_wall_;

    // ── 额外模型（桌子 / 橡树）──
    struct ModelSlot {
        jpov::GltfObject obj;
        jpov::Vec3f center;
        jpov::Vec3f up;
        jpov::Vec3f front;
        float scale = 1.0f;
    };
    std::vector<ModelSlot> models_;

    void AddModel(jpov::GltfObject obj, jpov::Vec3f center,
                  jpov::Vec3f up, jpov::Vec3f front, float scale = 1.0f) {
        models_.push_back({std::move(obj), center, up, front, scale});
    }

    // ── 蓝人（mixamo_male）：同一份蒙皮 mesh + 骨架，每个方块顶面一个 T-pose 实例 ──
    uint32_t person_mesh_ = 0;
    uint32_t person_skeleton_id_ = 0;
    jpov::PBRMaterial person_material_;
    jpov::GltfObject person_gltf_;
    std::vector<jpov::SkinnedInstanceState> person_instances_;

    // ── 视角 / 天光自由度 ──
    jpov_viewer::ViewConfig view_;
    jpov_viewer::ArrowKeyState key_turn_;
    jpov_skylight::SkyDegrees deg_;

    // ── AO 配置（单色 ambient 场景下对比三种算法）──
    // 默认开 GTAO（资料说它最准）；面板可切到 关/SSAO/HBAO/GTAO。
    // （AoConfig 自身默认 enabled=false 是为了渲染器零回归；查看器手动默认开。）
    jpov::AoConfig ao_ = []() {
        jpov::AoConfig c;
        c.enabled = true;
        c.algorithm = jpov::AoAlgorithm::kGtao;
        // 当前对比阶段：先看原始算法（不要后处理模糊）。
        c.blur = false;
        return c;
    }();

    // 交互窗口是否绘制面板（headless 拍摄 = false，截图即纯 3D 场景）。
    void SetShowPanel(bool show) { dark_show_panel_ = show; }

    // 成本对比用（仅 --bench 路径打开）：把地面标成 ssr_reflector 并挂上
    // env_specular + SSR，用来在同一场景/分辨率下量 SSR 的 pass 耗时对标 AO。
    bool bench_ssr_enabled_ = false;
    float bench_ssr_scale_ = 0.5f;   // 1/N；0.5 = N=2

    // headless 拍摄用显式旋钮（不走 UI）。
    void SetAoEnabled(bool on) { ao_.enabled = on; }
    void SetAoAlgorithm(jpov::AoAlgorithm a) {
        ao_.enabled = true;
        ao_.algorithm = a;
    }
    void SetAoRadius(float r) { ao_.radius_m = r; }
    void SetAoStrength(float s) { ao_.strength = s; }
    void SetAoBlur(bool b) { ao_.blur = b; }
    void SetAoDebugView(int v) { ao_.debug_view = v; }

    void InstallTextMeasure() {
        dark_ui_.SetTextMeasure(&DarkSideApp::AppTextWidth, this);
    }

    // 场景静态资源（mesh + 材质）。Pre-condition: Init() 已调用。
    void InstallBaseScene() {
        box_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(
            jpov_skylight::kBoxHalf, jpov_skylight::kBoxHalf, jpov_skylight::kBoxHalf));
        ground_mesh_ = RegisterMesh(jpov_skylight::MakeGroundQuad());
        roof_mesh_ = RegisterMesh(jpov_dark_side::MakeRoofMesh());
        wall_mesh_ = RegisterMesh(jpov_dark_side::MakeWallMesh());
        mat_low_ = jpov_skylight::MaterialLowGloss();
        mat_high_ = jpov_skylight::MaterialHighGloss();
        mat_metal_ = jpov_skylight::MaterialMetal();
        mat_ground_ = jpov_skylight::GroundMaterial();
        mat_roof_ = jpov_dark_side::RoofMaterial();
        mat_wall_ = jpov_dark_side::WallMaterial();
    }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;

        cmds->camera.fbo_3d_width_ = kViewerWidth;
        cmds->camera.fbo_3d_height_ = kViewerHeight;

        // 交互输入 → 改视角（同 model/skylight viewer 的 ApplyInput）。
        if (dark_show_panel_) {
            float dx = 0.0f;
            float dy = 0.0f;
            float scroll = 0.0f;
            if (input.right.IsDrag()) {
                dx = input.mouse_dx;
                dy = input.mouse_dy;
            }
            if (input.scroll_delta != 0.0f) {
                scroll = input.scroll_delta;
            }
            jpov_viewer::ApplyInput(&view_, dx, dy, scroll,
                                    static_cast<int>(winfo.width),
                                    static_cast<int>(winfo.height));
            constexpr double kKeyStep = 5.0 * 3.14159265358979323846 / 180.0;
            jpov_viewer::ApplyArrowKeys(input, kKeyStep, &key_turn_, &view_);
        }

        // 相机由 view_ 推导（target = 原点）。
        const jpov::Vec3f rel = view_.Position();
        cmds->camera.position = rel;
        cmds->camera.target = {0.0f, 0.0f, 0.0f};
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = 60.0f;
        cmds->camera.near = 0.05f;
        cmds->camera.far = 3000.0f;

        // 天光 + 光照：由自由度推导；ambient **强制单色**（tricolor=false）。
        const jpov_skylight::SkyLighting nl = jpov_skylight::MakeSkyLighting(deg_, false);
        cmds->sky = nl.sky;
        cmds->sun = nl.dir_light;      // 太阳被倒 L 挡住（只剩 ambient）
        // 单色 ambient：本场景直射光被倒 L 全挡掉 ⇒ 画面只剩 ambient（原始亮度
        // 很暗）。查看器把 ambient 强度 ×2.5 抬到一个能看清 AO 暗部的范围
        // （纯查看器提亮：颜色仍是单色、不改天空/曝光；AO 系数图不受影响）。
        jpov::AmbientLight ambient = nl.ambient;
        ambient.intensity *= 2.5f;
        cmds->ambient = ambient;
        cmds->tone_mapping = true;

        // ── 场景：skylight 标定场布局 + 倒 L 遮挡体 ──
        cmds->DrawObject3D(ground_mesh_, mat_ground_,
                           /*center*/ {0.0f, 0.0f, 0.0f},
                           /*up*/ {0.0f, 1.0f, 0.0f}, /*front*/ {0.0f, 0.0f, 1.0f},
                           /*scale*/ 1.0f, /*highlight*/ false, /*picking_id*/ 0,
                           /*wind*/ std::nullopt,
                           /*ssr_reflector*/ bench_ssr_enabled_);
        if (bench_ssr_enabled_) {
            jpov::EnvSpecular es;
            es.sky_scale = 1.0f;
            cmds->env_specular = es;
            jpov::SsrConfig sc;
            sc.enabled = true;
            sc.resolution_scale = bench_ssr_scale_;
            cmds->ssr = sc;
        }
        cmds->DrawObject3D(box_mesh_, mat_low_, jpov_skylight::BoxCenter(0),
                           /*up*/ {0.0f, 1.0f, 0.0f}, /*front*/ {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_high_, jpov_skylight::BoxCenter(1),
                           /*up*/ {0.0f, 1.0f, 0.0f}, /*front*/ {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_metal_, jpov_skylight::BoxCenter(2),
                           /*up*/ {0.0f, 1.0f, 0.0f}, /*front*/ {0.0f, 0.0f, 1.0f});
        for (const ModelSlot& m : models_) {
            cmds->DrawGltfObject(m.obj, m.center, m.up, m.front, m.scale);
        }
        if (person_mesh_ != 0 && !person_instances_.empty()) {
            cmds->DrawMeshWithSkeleton(person_mesh_, person_skeleton_id_,
                                       person_material_, person_instances_);
        }
        // 倒 L 遮挡体：顶盖 + 后墙。
        cmds->DrawObject3D(roof_mesh_, mat_roof_,
                           /*center*/ {0.0f, jpov_dark_side::kRoofCenterY, 0.0f},
                           /*up*/ {0.0f, 1.0f, 0.0f}, /*front*/ {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(wall_mesh_, mat_wall_,
                           /*center*/ {0.0f, jpov_dark_side::kWallCenterY,
                                       jpov_dark_side::kWallCenterZ},
                           /*up*/ {0.0f, 1.0f, 0.0f}, /*front*/ {0.0f, 0.0f, 1.0f});

        // AO 配置交给 Renderer（不透明 3D 之后按此跑 SSAO/HBAO/GTAO）。
        if (ao_.enabled) {
            cmds->ao = ao_;
        }

        // 面板（仅交互窗口）。
        if (dark_show_panel_) {
            DrawPanel(input);
            dark_ui_.End();
            dark_ui_.Emit(cmds);
        }
    }

private:
    static float AppTextWidth(const char* text, float font_size,
                              const char* /*font_alias*/, void* userdata) {
        DarkSideApp* app = static_cast<DarkSideApp*>(userdata);
        return app->MeasureTextWidth(/*alias=*/std::string(),
                                     /*text=*/text ? text : "", font_size);
    }

    // 单列面板：AO 算法 + 参数。行数固定 5。
    void DrawPanel(const jpov::InputSnapshot& input) {
        const float w = static_cast<float>(kViewerWidth);
        const float h = static_cast<float>(kViewerHeight);
        jpov::UiTheme theme = jpov::UiTheme::Default(kSliderFontSize);
        theme.font_alias = kViewerFontAlias;
        const float frame_dt_ms = 1000.0f / kViewerFps;
        dark_ui_.Begin(input, theme, w, h, frame_dt_ms);

        const float kColW = 0.45f * w;
        const float kColX = 0.025f * w;
        const float kRowH = 24.0f;
        const float kSpacing = 5.0f;
        const float kBottom = 16.0f;
        const int kRows = 5;
        const float top = h - kBottom
                        - (static_cast<float>(kRows) * kRowH
                           + static_cast<float>(kRows - 1) * kSpacing);
        auto row = [&](int i) {
            return jpov::UiRect{{kColX, top + static_cast<float>(i) * (kRowH + kSpacing)},
                                {kColW, kRowH}};
        };

        // 行 0：AO 算法（关 / SSAO / HBAO / GTAO）。
        {
            const std::vector<const char*> algos = {"AO 关", "SSAO", "HBAO", "GTAO"};
            int sel = ao_.enabled ? (1 + static_cast<int>(ao_.algorithm)) : 0;
            if (dark_ui_.Combo("AO 算法", &sel, algos, row(0))) {
                if (sel == 0) {
                    ao_.enabled = false;
                } else {
                    ao_.enabled = true;
                    ao_.algorithm = static_cast<jpov::AoAlgorithm>(sel - 1);
                }
            }
        }
        // 行 1：AO 半径（米）。
        dark_ui_.SliderFloat("AO 半径 m", &ao_.radius_m, row(1), 0.1f, 3.0f, 2);
        // 行 2：AO 强度 [0,1]（0=不压暗，1=原样相乘）。
        dark_ui_.SliderFloat("AO 强度", &ao_.strength, row(2), 0.0f, 1.0f, 2);
        // 行 3：深度感知降噪。
        dark_ui_.Checkbox("AO 降噪（5×5 深度双边）", &ao_.blur, row(3));
        // 行 4：调试视图（AO 系数灰度图）。
        {
            bool debug_on = ao_.debug_view != 0;
            if (dark_ui_.Checkbox("仅显示 AO 系数（灰度）", &debug_on, row(4))) {
                ao_.debug_view = debug_on ? 1 : 0;
            }
        }
    }

    jpov::Ui dark_ui_;
    bool dark_show_panel_ = true;
    static constexpr float kSliderFontSize = 15.0f;
};

}  // namespace jpov_dark_side

#endif  // JPOV_DEMO_DARK_SIDE_VIEWER_APP_H_
