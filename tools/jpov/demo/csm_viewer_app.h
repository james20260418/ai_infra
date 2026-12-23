// JPOV CSM viewer — 阴影（CSM）专用场景查看器
//
// 目的：把当前所有能复现 CSM 问题的场景收进一个可交互的联合场景，便于调优时
// 一眼对比（不按场景切换，全部同时在场）：
//   ① §1.6 海面条纹 —— 纯水皮（介质关）+ 无波浪 + 太阳 20°/214° 时，大平面上的
//      1 px 明暗折线（known_issue §1.6 验收清单的复现机位）；
//   ② §1.2 蓝人肩膀漏光 —— skylight 标定场布局（三方块 + 三个 T-pose 蓝人）；
//   ③ 立柱方阵 —— 沿 -Z 由近及远 10/30/80/200/500/1500/2800 m 各一排立柱
//      （每排 5 根），远处等比加粗保证可见；面板「立柱薄厚」滑条统一调粗细，
//      用来专门观察柱脚处的漏光；
//   ④ 叶卡柳树 —— vegetation_tool_v2 烘出的 willow_baked.glb（叶卡镂空阴影
//      有特征，专门看 cutout 阴影/自遮挡）。
//
// 场景统一尺度：地面 y=0（6000×6000 m），水面预设 level_y=3.5 m（水深 3.5 m）。
// 视角：ViewConfig（右键拖拽旋转 / 滚轮缩放 / 方向键 5° 步进 / **中键上下 pan**）。
// 天光：沿用 skylight viewer 的 SkyDegrees（仰角/方位角/浊度等），掠射可测。
//
// 阴影配置：默认覆盖到 2800 m（否则 500 m 以外的立柱没有影子，方阵失去意义）：
//   cascade_ranges = {24, 90, 300, 800, 2800}
//   cascade_sizes  = {2304, 1824, 1824, 1680, 1824}  （720p 屏幕纹素足迹 ≈ 2.5 px）
//   fade_start/fade_end = 1867 / 2800
// 另提供 `--shadow-default` 启动参数退回 ShadowConfig::Default()（0~440 m）做对照。

#ifndef JPOV_DEMO_CSM_VIEWER_APP_H_
#define JPOV_DEMO_CSM_VIEWER_APP_H_

#include <algorithm>
#include <array>
#include <limits>
#include <string>
#include <vector>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/demo/skylight_scene.h"
#include "tools/jpov/demo/view_config.h"
#include "tools/jpov/demo/viewer_app.h"
#include "tools/jpov/interface/ui.h"
#include "tools/jpov/interface/water_config.h"

namespace jpov_csm {

using jpov_viewer::kViewerWidth;
using jpov_viewer::kViewerHeight;
using jpov_viewer::kViewerFps;
using jpov_viewer::kViewerFontAlias;

// 地面：6000×6000 m（覆盖 2800 m 立柱的最远一排和两侧立柱）。
inline constexpr float kGroundHalf = 3000.0f;

// 水面（仅「纯水皮」预设打开）：level_y = 3.5 m，水深 3.5 m ⇒ 海底就是地面 y=0。
// 与 §1.6 复现场景等价（整体相对原场景抬高 3.5 m，相机目标 y 同步 +3.5）。
inline constexpr float kWaterLevelY = 3.5f;
inline constexpr float kWaterDepthM = 3.5f;

// 立柱方阵：7 排（距离 m）× 5 列。
inline constexpr int kPillarRows = 7;
inline constexpr int kPillarCols = 5;
inline constexpr std::array<float, kPillarRows> kPillarDistances = {
    10.0f, 30.0f, 80.0f, 200.0f, 500.0f, 1500.0f, 2800.0f};

// 柱宽基准：0.05×距离（各排角宽一致 ≈ 2.9°，远近都看得见）。
inline float PillarBaseWidth(float distance_m) {
    return std::max(0.5f, 0.05f * distance_m);
}
// 柱高：随距离增长（角高 ≈ 7°，同时保证近排不是小块）。
inline float PillarHeight(float distance_m) {
    return std::max(2.0f, 2.5f * PillarBaseWidth(distance_m));
}

// 预设（「收集的 CSM 场景」）：选一个就把天光/相机/水皮拨到该场景的复现条件。
enum class Preset : int {
    kFree = 0,
    kOceanStripe = 1,   // §1.6 海面条纹
    kBlueManShoulder = 2,   // §1.2 蓝人肩膀漏光（skylight 标定场）
    kPillarGrazing = 3,   // 柱阵掠射
};

// CSM viewer 渲染核心 App。
class CsmApp : public JPOV {
public:
    using JPOV::JPOV;

    // ── 场景静态资源（Init() 后装配一次）──
    uint32_t ground_mesh_ = 0;   // 6000×6000 地面 quad
    uint32_t box_mesh_ = 0;      // 1×1×1 方块（三方块共用）
    std::array<uint32_t, kPillarRows> pillar_mesh_{};   // 每排一种尺寸的柱体
    jpov::PBRMaterial mat_ground_;   // 标定场灰地面
    jpov::PBRMaterial mat_seabed_;   // §1.6 海底砂面（纯水皮场景用）
    jpov::PBRMaterial mat_low_;
    jpov::PBRMaterial mat_high_;
    jpov::PBRMaterial mat_metal_;
    jpov::PBRMaterial mat_pillar_;

    // 额外模型（叶卡柳树等）：由 demo 主程序在 InstallModels 里装配。
    struct ModelSlot {
        jpov::GltfObject obj;
        jpov::Vec3f center;
        jpov::Vec3f up;
        jpov::Vec3f front;
        float scale = 1.0f;
    };
    std::vector<ModelSlot> models_;

    // ── 蓝人（mixamo_male）：同 skylight 场景，三方块顶面各一个 T-pose 实例 ──
    uint32_t person_mesh_ = 0;
    uint32_t person_skeleton_id_ = 0;
    jpov::PBRMaterial person_material_;
    jpov::GltfObject person_gltf_;
    std::vector<jpov::SkinnedInstanceState> person_instances_;

    // ── 视角 / 天光自由度 ──
    jpov_viewer::ViewConfig view_;
    jpov_viewer::ArrowKeyState key_turn_;
    float view_target_y_ = 0.0f;   // 中键上下 pan 的注视点 Y 偏移
    jpov_skylight::SkyDegrees deg_;

    // ── 水皮（纯水皮、介质关）──
    bool water_on_ = false;
    // CSM 深度比较容差增益（1.0 = src/depth_error.h 默认；验收/排查时可直接拉滑条看是否
    // 属于容差问题；乘在 JpovShadowDepthCompareEps 上，不动 receiver-plane bias / PCF 核）。
    float shadow_gain_ = 1.0f;
    // 蓝人（蒙皮）per-draw CSM 深度容差增益（默认 1.0；只调人物，不动地面/方块/柱子）。
    float person_tol_gain_ = 1.0f;
    jpov::water::WaterConfig water_cfg_;
    jpov::water::WaterQuality water_quality_;
    jpov::WaterWaves water_waves_;
    jpov::water::WaterReadout water_readout_;
    bool water_derived_dirty_ = true;
    jpov::SsrConfig water_ssr_ = jpov::DefaultWaterSsrConfig();

    // ── CSM V2 开关与参数（每帧写进 cmds；Panel / CLI 控制）──
    bool csm_v2_on_ = false;
    float csm_v2_cascades_ = 4.0f;     // 级联数 N [1, 8]（滑条用 float，提交时取整）
    float csm_v2_first_ = 24.0f;       // first_distance（米）

    // ── 面板状态 ──
    float pillar_thickness_ = 1.0f;  // 立柱薄厚倍率 [0.2, 2.0]
    int preset_sel_ = 0;

    void SetShowPanel(bool show) { show_panel_ = show; }
    void InstallTextMeasure() {
        ui_.SetTextMeasure(&CsmApp::AppTextWidth, this);
    }

    // 装配场景静态资源（mesh/材质/立柱）。Pre-condition: Init() 已调用。
    void InstallBaseScene() {
        ground_mesh_ = RegisterMesh(
            jpov_skylight::MakeGroundQuad(kGroundHalf, kGroundHalf));
        box_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(
            jpov_skylight::kBoxHalf, jpov_skylight::kBoxHalf,
            jpov_skylight::kBoxHalf));
        for (int i = 0; i < kPillarRows; ++i) {
            const float d = kPillarDistances[i];
            const float w = PillarBaseWidth(d) * pillar_thickness_;
            const float h = PillarHeight(d);
            pillar_mesh_[i] = RegisterMesh(
                jpov::MeshData::MakeBox(w * 0.5f, h * 0.5f, w * 0.5f));
        }
        mat_ground_ = jpov_skylight::GroundMaterial();
        mat_seabed_ = jpov_skylight::SeabedMaterial(1.0f);
        mat_low_ = jpov_skylight::MaterialLowGloss();
        mat_high_ = jpov_skylight::MaterialHighGloss();
        mat_metal_ = jpov_skylight::MaterialMetal();
        mat_pillar_ = jpov::PBRMaterial::SolidColorMR(
            /*color*/ {0.62f, 0.60f, 0.56f, 1.0f},
            /*metallic*/ 0.0f,
            /*roughness*/ 0.85f);

        water_cfg_.SetWind(0.0f, 0.0f);
        water_cfg_.fetch_km = std::numeric_limits<float>::infinity();
        water_cfg_.SetSwell(0.0f, 9.5f, 0.0f);
        water_cfg_.depth_m = kWaterDepthM;
        water_cfg_.level_y = kWaterLevelY;
        water_derived_dirty_ = true;
    }

    // 应用预设：把天光/相机/水皮拨到该 CSM 场景的复现条件。
    void ApplyPreset(Preset p) {
        preset_sel_ = static_cast<int>(p);
        if (p == Preset::kOceanStripe) {
            // known_issue §1.6 复现机位：R=150 / phi=41° / theta=36.5°，
            // 太阳 20°/214°，纯水皮（介质关）+ 无波浪。
            water_on_ = true;
            deg_.sun_elev_deg = 20.0f;
            deg_.sun_azim_deg = 214.0f;
            deg_.turbidity = 2.0f;
            view_ = jpov_viewer::DefaultView();
            view_.R = 150.0f;
            view_.phi = 41.0f * 3.14159265358979323846f / 180.0f;
            view_.theta = 36.5f * 3.14159265358979323846f / 180.0f;
            view_target_y_ = kWaterLevelY;
            pillar_thickness_ = 1.0f;
        } else if (p == Preset::kBlueManShoulder) {
            // §1.2：skylight 标定场默认天光（45°/45°），默认机位。
            water_on_ = false;
            deg_.sun_elev_deg = 45.0f;
            deg_.sun_azim_deg = 45.0f;
            deg_.turbidity = 2.0f;
            view_ = jpov_viewer::DefaultView();
            view_.R = 9.5;
            view_.phi = 0.35;
            view_.theta = 3.14159265358979323846 / 4.0;
            view_target_y_ = 0.0f;
        } else if (p == Preset::kPillarGrazing) {
            // 柱阵掠射：低太阳 + 沿柱阵纵深方向看。
            water_on_ = false;
            deg_.sun_elev_deg = 15.0f;
            deg_.sun_azim_deg = 214.0f;
            deg_.turbidity = 2.0f;
            view_ = jpov_viewer::DefaultView();
            view_.R = 80.0;
            view_.phi = 15.0f * 3.14159265358979323846f / 180.0f;
            view_.theta = 0.0;
            view_target_y_ = 0.0f;
        }
    }

    // 更新立柱网格尺寸（滑条变化时按新宽度重建）。
    void UpdatePillarMeshes() {
        for (int i = 0; i < kPillarRows; ++i) {
            const float d = kPillarDistances[i];
            const float w = PillarBaseWidth(d) * pillar_thickness_;
            const float h = PillarHeight(d);
            UpdateMesh(pillar_mesh_[i], jpov::MeshData::MakeBox(
                                            w * 0.5f, h * 0.5f, w * 0.5f));
        }
        pillar_thickness_applied_ = pillar_thickness_;
    }

    // ⭐ 唯一渲染体：交互与 headless 拍摄共用。
    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;

        cmds->camera.fbo_3d_width_ = kViewerWidth;
        cmds->camera.fbo_3d_height_ = kViewerHeight;

        // 交互输入 → 改视角（右键拖拽 / 滚轮 / 方向键 / 中键上下 pan）。
        if (show_panel_) {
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
            if (input.middle.IsDrag()) {
                view_target_y_ += jpov_viewer::VerticalPanDeltaY(
                    input.mouse_dy, winfo.height);
            }
            constexpr double kKeyStep = 5.0 * 3.14159265358979323846 / 180.0;
            jpov_viewer::ApplyArrowKeys(input, kKeyStep, &key_turn_, &view_);
        }

        const jpov_viewer::CameraPlacement cam =
            jpov_viewer::MakePannedCamera(view_, view_target_y_);
        cmds->camera.position = cam.position;
        cmds->camera.target = cam.target;
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = 60.0f;
        cmds->camera.near = 0.05f;
        cmds->camera.far = 12000.0f;

        const jpov_skylight::SkyLighting nl =
            jpov_skylight::MakeSkyLighting(deg_, /*tricolor_ambient=*/false);
        cmds->sky = nl.sky;
        cmds->sun = nl.dir_light;
        cmds->ambient = nl.ambient;
        cmds->tone_mapping = true;
        cmds->exposure = 1.0f;
        cmds->shadow_depth_tol_gain = shadow_gain_;
        // CSM V2（与旧 CSM 二选一；v1 的 ShadowConfig 来自 Config::shadow，v2 参数面板可调）。
        cmds->use_csm_v2 = csm_v2_on_;
        if (csm_v2_on_) {
            cmds->csm_v2.cascade_count =
                std::max(1, std::min(8, static_cast<int>(csm_v2_cascades_ + 0.5f)));
            cmds->csm_v2.first_distance = csm_v2_first_;
            cmds->csm_v2.resolution = 2048;
            cmds->csm_v2.fade_fraction = 0.1f;
        }

        // 环境镜面（金属方块验收 + 水皮反射必须有它）。
        jpov::EnvSpecular es;
        es.sky_scale = 1.0f;
        cmds->env_specular = es;

        if (pillar_thickness_applied_ != pillar_thickness_) {
            UpdatePillarMeshes();
        }

        // 地面（y=0），6000×6000。纯水皮场景用砂面（§1.6 同款），其余用标定场灰地面。
        const jpov::PBRMaterial& ground_mat = water_on_ ? mat_seabed_ : mat_ground_;
        cmds->DrawObject3D(ground_mesh_, ground_mat,
                           /*center*/ {0.0f, 0.0f, 0.0f},
                           /*up*/ {0.0f, 1.0f, 0.0f},
                           /*front*/ {0.0f, 0.0f, 1.0f},
                           /*scale*/ 1.0f, /*highlight*/ false, /*picking_id*/ 0,
                           /*wind*/ std::nullopt, /*ssr_reflector*/ false,
                           /*casts_shadow*/ false);

        // 标定场三方块 + 蓝人（§1.2 场景）。
        cmds->DrawObject3D(box_mesh_, mat_low_, jpov_skylight::BoxCenter(0),
                           /*up*/ {0.0f, 1.0f, 0.0f},
                           /*front*/ {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_high_, jpov_skylight::BoxCenter(1),
                           /*up*/ {0.0f, 1.0f, 0.0f},
                           /*front*/ {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_metal_, jpov_skylight::BoxCenter(2),
                           /*up*/ {0.0f, 1.0f, 0.0f},
                           /*front*/ {0.0f, 0.0f, 1.0f});
        if (person_mesh_ != 0 && !person_instances_.empty()) {
            cmds->DrawMeshWithSkeleton(person_mesh_, person_skeleton_id_,
                                       person_material_, person_instances_,
                                       /*highlight*/ false, /*ssr_reflector*/ false,
                                       /*shadow_depth_tol_gain*/ person_tol_gain_);
        }

        // 额外模型（叶卡柳树）。
        for (const ModelSlot& m : models_) {
            cmds->DrawGltfObject(m.obj, m.center, m.up, m.front, m.scale);
        }

        // 立柱方阵：7 排（距离）× 5 列（柱脚下沉 5% 高度插入地面）。
        for (int i = 0; i < kPillarRows; ++i) {
            const float d = kPillarDistances[i];
            const float w0 = PillarBaseWidth(d);
            const float h = PillarHeight(d);
            const float spacing = 3.0f * w0;   // 薄厚 2× 时仍不互相重叠
            for (int c = 0; c < kPillarCols; ++c) {
                const float x =
                    (static_cast<float>(c) - 0.5f * (kPillarCols - 1)) * spacing;
                // 柱脚再往下沉 5% 高度，确保插进地面（不留悬空缝）。
                cmds->DrawObject3D(pillar_mesh_[i], mat_pillar_,
                                   /*center*/ {x, 0.45f * h, -d},
                                   /*up*/ {0.0f, 1.0f, 0.0f},
                                   /*front*/ {0.0f, 0.0f, 1.0f});
            }
        }

        // 纯水皮（介质关）+ 无波浪：§1.6 场景。
        if (water_on_) {
            if (water_derived_dirty_) {
                jpov::water::BuildWater(water_cfg_, water_quality_,
                                        &water_waves_, &water_readout_);
                water_derived_dirty_ = false;
            }
            jpov::WaterCommand w;
            w.level_y = kWaterLevelY;
            w.depth_m = kWaterDepthM;
            w.skin = true;
            w.medium.enabled = false;
            w.waves = water_waves_;
            w.waves.v2 = true;
            w.ssr = water_ssr_;
            cmds->water = w;
        }

        if (show_panel_) {
            DrawPanel(input);
            ui_.End();
            ui_.Emit(cmds);
        }
    }

private:
    static float AppTextWidth(const char* text, float font_size,
                              const char* /*font_alias*/, void* userdata) {
        CsmApp* app = static_cast<CsmApp*>(userdata);
        return app->MeasureTextWidth(/*alias=*/std::string(),
                                     /*text=*/text ? text : "", font_size);
    }

    // 单列面板：预设 + 天光角度 + 立柱薄厚 + 水皮开关。
    void DrawPanel(const jpov::InputSnapshot& input) {
        const float w = static_cast<float>(kViewerWidth);
        const float h = static_cast<float>(kViewerHeight);
        jpov::UiTheme theme = jpov::UiTheme::Default(kSliderFontSize);
        theme.font_alias = kViewerFontAlias;
        const float frame_dt_ms = 1000.0f / kViewerFps;
        ui_.Begin(input, theme, w, h, frame_dt_ms);

        const float kColW = 0.42f * w;
        const float kColX = 0.025f * w;
        const float kRowH = 24.0f;
        const float kSpacing = 5.0f;
        const float kBottom = 16.0f;
        constexpr int kRows = 11;
        const float top = h - kBottom
                        - (static_cast<float>(kRows) * kRowH
                           + static_cast<float>(kRows - 1) * kSpacing);
        auto row = [&](int i) {
            return jpov::UiRect{
                {kColX, top + static_cast<float>(i) * (kRowH + kSpacing)},
                {kColW, kRowH}};
        };

        // 行 0：预设（收集的 CSM 场景）。
        {
            const std::vector<const char*> opts = {
                "自由", "§1.6 海面条纹", "§1.2 蓝人肩部", "柱阵掠射"};
            const int prev = preset_sel_;
            ui_.Combo("预设", &preset_sel_, opts, row(0));
            if (preset_sel_ != prev) {
                ApplyPreset(static_cast<Preset>(preset_sel_));
            }
        }
        // 行 1：太阳仰角。
        if (ui_.SliderFloat("太阳仰角 °", &deg_.sun_elev_deg, row(1),
                            /*min*/ 0.0f, /*max*/ 90.0f,
                            /*decimal_places*/ 0)) {
            preset_sel_ = 0;
        }
        // 行 2：太阳方位角。
        if (ui_.SliderFloat("太阳方位角 °", &deg_.sun_azim_deg, row(2),
                            /*min*/ 0.0f, /*max*/ 360.0f,
                            /*decimal_places*/ 0)) {
            preset_sel_ = 0;
        }
        // 行 3：浊度。
        if (ui_.SliderFloat("浊度", &deg_.turbidity, row(3),
                            /*min*/ 0.0f, /*max*/ 8.0f,
                            /*decimal_places*/ 1)) {
            preset_sel_ = 0;
        }
        // 行 4：立柱薄厚（倍率）。
        if (ui_.SliderFloat("立柱薄厚 ×", &pillar_thickness_, row(4),
                            /*min*/ 0.2f, /*max*/ 2.0f,
                            /*decimal_places*/ 2)) {
            preset_sel_ = 0;
        }
        // 行 5：纯水皮开关（§1.6 场景）。
        if (ui_.Checkbox("纯水皮（介质关，§1.6）", &water_on_, row(5))) {
            preset_sel_ = 0;
        }
        // 行 6：CSM 深度误差容差增益（1.0 = 默认；排查“是否容差问题”的旋钮）。
        ui_.SliderFloat("深度容差增益 ×", &shadow_gain_, row(6),
                        /*min*/ 0.0f, /*max*/ 100.0f,
                        /*decimal_places*/ 1);
        // 行 7：蓝人 per-draw 容差增益（只影响蒙皮蓝人，默认 1.0）。
        ui_.SliderFloat("蓝人容差增益 ×", &person_tol_gain_, row(7),
                        /*min*/ 1.0f, /*max*/ 8.0f,
                        /*decimal_places*/ 1);
        // 行 8：CSM V2 开关（与旧 CSM 二选一）。
        ui_.Checkbox("CSM V2", &csm_v2_on_, row(8));
        // 行 9：V2 级联数 N（1..8；加大 = 外扩一档，各级清晰度不变）。
        ui_.SliderFloat("V2 级联数 N", &csm_v2_cascades_, row(9),
                        /*min*/ 1.0f, /*max*/ 8.0f,
                        /*decimal_places*/ 0);
        // 行 10：V2 first_distance（整套阶梯的距离缩放因子，米）。
        ui_.SliderFloat("V2 首级距离 m", &csm_v2_first_, row(10),
                        /*min*/ 4.0f, /*max*/ 128.0f,
                        /*decimal_places*/ 0);
    }

    jpov::Ui ui_;
    bool show_panel_ = true;
    float pillar_thickness_applied_ = 1.0f;
    static constexpr float kSliderFontSize = 15.0f;
};

}  // namespace jpov_csm

#endif  // JPOV_DEMO_CSM_VIEWER_APP_H_
