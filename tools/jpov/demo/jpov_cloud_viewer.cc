// JPOV Cloud Viewer — 云层（CloudCommand）交互调试器
//
// 场景与天光配方沿用 release_demos/skylight（三块 PBR 方块 + 地面 + 柱 + 墙），
// 唯一新增的是**云层**：底部面板给出 CloudCommand 的 12 个美术旋钮。
//
// 这个 viewer 的用途是「人眼验收云 pass」：
//   · 云是普通透明层（WBO），所以不需要改场景也能看清它与暗部/天空的合成关系；
//   · 风随时间连续平流（时间来自 JPOV 宿主 FrameTime），长跑不会把云吹空；
//   · F3 调试 HUD 会显示 cloud pass 的 CPU/GPU 耗时（与其他 pass 同一张表）。
//
// 交互：
//   右键拖拽 = 旋转视角，滚轮 = 缩放，Tab = 显示/隐藏面板，F3 = 调试 HUD；
//   1-4 = 天光预设（正午/日落/月夜/重霾），C = 云层开关，T = 冻结/恢复云时间；
//   标题条右侧 = 中/英切换 + 收起/展开。
//
// 命令行：
//   jpov_cloud_viewer                    交互窗口
//   jpov_cloud_viewer --capture out.png  headless 单帧（无面板）
//   jpov_cloud_viewer --ui-capture out.png   headless 单帧 + 面板（检查 UI）
//   jpov_cloud_viewer --size 900x600     指定窗口/截图尺寸
//   jpov_cloud_viewer --time 30          指定截图时的云时间（秒），用于验证平流
//   jpov_cloud_viewer --lang en          启动语言

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

#if defined(_WIN32)
#include <windows.h>

#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include "tools/jpov/include/jpov/jpov.h"  // 负责撤掉 windows.h 的 near/far 宏
#include "tools/jpov/interface/ui.h"

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDeg2Rad = kPi / 180.0f;
constexpr float kBoxHalf = 0.5f;
constexpr float kBoxSpacing = 1.6f;
constexpr float kGroundHalf = 200.0f;

// ── 天光（与 skylight demo 同一套字段）──
struct SkyState {
    float turbidity = 2.0f;
    float season = 0.0f;
    float sun_elev_deg = 18.0f;
    float sun_azim_deg = 214.0f;
    float moon_red = 0.0f;
    float night_blue = 0.0f;
    float intensity = 1.0f;
    bool env_specular = true;
    float env_scale = 0.6f;
    bool auto_cycle = false;
};

SkyState SkyPreset(int index) {
    SkyState sky;
    switch (index) {
        case 1:  // 日落
            sky.turbidity = 5.0f;
            sky.season = 0.7f;
            sky.sun_elev_deg = 12.0f;
            sky.sun_azim_deg = 250.0f;
            break;
        case 2:  // 月夜
            sky.turbidity = 2.0f;
            sky.sun_elev_deg = -32.0f;
            sky.sun_azim_deg = 140.0f;
            sky.moon_red = 0.85f;
            sky.night_blue = 0.6f;
            sky.intensity = 1.5f;
            break;
        case 3:  // 重霾
            sky.turbidity = 8.0f;
            sky.season = 0.15f;
            sky.sun_elev_deg = 40.0f;
            sky.sun_azim_deg = 90.0f;
            break;
        default:  // 正午晴空
            break;
    }
    return sky;
}

// ── 云的 12 个美术旋钮（与 CloudLayer 一一对应）──
struct CloudState {
    int type = 0;                 // CloudType::kCumulus
    float altitude_m = 1800.0f;   // 云底
    float thickness_m = 900.0f;   // 层厚
    float coverage = 0.60f;       // 世界占地面积比
    float extinction_1pm = 0.035f;  // σ_t
    float density = 1.0f;         // 密度倍率
    float feature_scale_m = 600.0f;  // 单团特征半宽
    float erosion = 0.80f;        // 侵蚀
    float verticality = 0.70f;    // 高宽比
    float brightness = 1.35f;     // 受光面曝光
    float wind_speed_ms = 9.0f;   // 吹向速度
    float wind_dir_deg = 90.0f;   // 吹向（0=+x，90=+z）

    bool enabled = true;
    bool freeze_time = false;
};

const char* const kCloudTypeNames[] = {"cumulus", "stratocumulus", "altocumulus",
                                       "cirrus"};

struct OrbitCamera {
    float phi = -0.06f;
    float theta = 3.211f;
    float radius = 14.0f;
    float fov = 60.0f;

    jpov::Vec3f Target() const { return {0.0f, 2.4f, 0.0f}; }

    jpov::Vec3f Position() const {
        const jpov::Vec3f target = Target();
        const float cp = std::cos(phi);
        return {target.x() + radius * cp * std::sin(theta),
                target.y() + radius * std::sin(phi),
                target.z() + radius * cp * std::cos(theta)};
    }
};

jpov::PBRMaterial SolidMaterial(float metallic, float roughness) {
    return jpov::PBRMaterial::SolidColorMR({0.55f, 0.55f, 0.55f, 1.0f},
                                           /*metallic=*/metallic,
                                           /*roughness=*/roughness);
}

jpov::PBRMaterial GrayMaterial(float value, float metallic, float roughness) {
    return jpov::PBRMaterial::SolidColorMR({value, value, value, 1.0f},
                                           /*metallic=*/metallic,
                                           /*roughness=*/roughness);
}

jpov::MeshData MakeGroundQuad() {
    jpov::MeshData mesh;
    mesh.flags = static_cast<jpov::MeshVertexFlags>(
        static_cast<uint8_t>(jpov::MeshVertexFlags::kPosition) |
        static_cast<uint8_t>(jpov::MeshVertexFlags::kNormal));
    const float h = kGroundHalf;
    mesh.positions = {{-h, 0.0f, h}, {h, 0.0f, h}, {h, 0.0f, -h}, {-h, 0.0f, -h}};
    mesh.normals = {{0.0f, 1.0f, 0.0f},
                    {0.0f, 1.0f, 0.0f},
                    {0.0f, 1.0f, 0.0f},
                    {0.0f, 1.0f, 0.0f}};
    mesh.indices = {0, 1, 2, 0, 2, 3};
    mesh.Validate();
    return mesh;
}

jpov::Vec3f BoxCenter(int index) {
    const float x = (static_cast<float>(index) - 1.0f) * kBoxSpacing;
    return {x, kBoxHalf, 0.0f};
}

jpov::Vec3f DirFromAngles(float elev_deg, float azim_deg) {
    const float elev = elev_deg * kDeg2Rad;
    const float azim = azim_deg * kDeg2Rad;
    const float ce = std::cos(elev);
    return {ce * std::sin(azim), std::sin(elev), ce * std::cos(azim)};
}

jpov::Color LerpColor(const jpov::Color& a, const jpov::Color& b, float t) {
    const float k = std::clamp(t, 0.0f, 1.0f);
    return {a.r + (b.r - a.r) * k, a.g + (b.g - a.g) * k,
            a.b + (b.b - a.b) * k, a.a + (b.a - a.a) * k};
}

bool FileExists(const std::string& path) {
    std::ifstream file(path);
    return file.good();
}

// 字体按 exe 同级目录找（双击启动时 CWD 不保证是 exe 目录）。
std::string FindAsset(const char* relative) {
    std::string exe_dir;
#if defined(_WIN32)
    char exe_path[MAX_PATH] = {0};
    if (GetModuleFileNameA(nullptr, exe_path, MAX_PATH) > 0) {
        const std::string exe(exe_path);
        const size_t slash = exe.find_last_of("\\/");
        if (slash != std::string::npos) {
            exe_dir = exe.substr(0, slash + 1);
        }
    }
#else
    char buffer[4096] = {0};
    const ssize_t n = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (n > 0) {
        const std::string exe(buffer, static_cast<size_t>(n));
        const size_t slash = exe.find_last_of('/');
        if (slash != std::string::npos) {
            exe_dir = exe.substr(0, slash + 1);
        }
    }
#endif
    if (exe_dir.empty()) {
        return std::string();
    }
    const std::string candidate = exe_dir + relative;
    return FileExists(candidate) ? candidate : std::string();
}

enum class Lang {
    kZh,
    kEn,
};

class CloudViewer : public JPOV {
public:
    using JPOV::JPOV;

    void Setup(bool panel_available) {
        ground_mesh_ = RegisterMesh(MakeGroundQuad());
        box_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(kBoxHalf, kBoxHalf, kBoxHalf));
        pillar_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.35f, 1.8f, 0.35f));
        wall_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(2.4f, 0.9f, 0.18f));

        mat_low_ = SolidMaterial(/*metallic=*/0.0f, /*roughness=*/1.0f);
        mat_high_ = SolidMaterial(/*metallic=*/0.0f, /*roughness=*/0.05f);
        mat_metal_ = SolidMaterial(/*metallic=*/1.0f, /*roughness=*/0.15f);
        mat_ground_ = GrayMaterial(/*value=*/0.35f, /*metallic=*/0.0f,
                                   /*roughness=*/1.0f);
        mat_stone_ = GrayMaterial(/*value=*/0.45f, /*metallic=*/0.0f,
                                  /*roughness=*/0.85f);

        panel_available_ = panel_available;
        panel_visible_ = panel_available;
        if (panel_available_) {
            ui_.SetTextMeasure(&CloudViewer::MeasureThunk, this);
        }
    }

    void SetSkyState(const SkyState& sky) { sky_ = sky; }
    void SetPanelVisible(bool visible) { panel_visible_ = panel_available_ && visible; }
    void SetPanelCollapsed(bool collapsed) { panel_collapsed_ = collapsed; }
    void SetLanguage(Lang lang) { lang_ = lang; }

    void OneIteration(int64_t frame_count,
                      const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds /*output*/) override {
        (void)frame_count;
        ApplyCameraInput(input, winfo);
        HandleShortcuts(input);
        AdvanceAutoCycle();

        cmds->camera.position = camera_.Position();
        cmds->camera.target = camera_.Target();
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = camera_.fov;

        if (panel_visible_) {
            DrawPanel(input, winfo, cmds);
        }

        ApplySky(cmds);
        ApplyCloud(cmds);
    }

private:
    const char* Tr(const char* zh, const char* en) const {
        return (lang_ == Lang::kZh) ? zh : en;
    }

    void ApplySky(jpov::RenderCommandList* cmds /*output*/) {
        const jpov::Vec3f sun = DirFromAngles(sky_.sun_elev_deg, sky_.sun_azim_deg);
        const jpov::Vec3f moon = {-sun.x(), -sun.y(), -sun.z()};
        constexpr float kSeasonTintSpan = 0.25f;
        const float season = std::clamp(sky_.season, -1.0f, 1.0f);
        const jpov::Color daylight_tint = {1.0f + kSeasonTintSpan * season, 1.0f,
                                           1.0f - kSeasonTintSpan * season, 1.0f};

        jpov::SkyParams params;
        params.turbidity = sky_.turbidity;
        params.daylight_season = daylight_tint;
        params.sun_dir = sun;
        params.moon_dir = moon;
        params.intensity = sky_.intensity;
        const float red = std::clamp(sky_.moon_red, 0.0f, 1.0f);
        params.moon_season = {1.0f, 1.0f - 0.65f * red, 1.0f - 0.93f * red, 1.0f};
        const float blue = std::clamp(sky_.night_blue, 0.0f, 1.0f);
        params.night_zenith_color =
            LerpColor({0.010f, 0.013f, 0.024f, 1.0f}, {0.020f, 0.045f, 0.110f, 1.0f},
                      blue);
        params.night_horizon_color =
            LerpColor({0.055f, 0.048f, 0.045f, 1.0f}, {0.070f, 0.095f, 0.170f, 1.0f},
                      blue);
        const jpov::SkyCommand sky = jpov::CreateSkyCommand(params);
        cmds->sky = sky;

        if (sun.y() >= 0.0f) {
            cmds->sun = jpov::DirectionalLight{
                /*direction=*/{-sun.x(), -sun.y(), -sun.z()},
                /*color=*/sky.SunDirectionalColor(),
                /*intensity=*/sky.SunDirectionalIntensity(),
            };
        } else {
            cmds->sun = jpov::DirectionalLight{
                /*direction=*/sun,
                /*color=*/sky.MoonDirectionalColor(),
                /*intensity=*/sky.MoonDirectionalIntensity(),
            };
        }
        cmds->ambient = jpov::AmbientLight{
            .color = sky.AmbientColor(),
            .intensity = sky.AmbientIntensity(),
        };
        if (sky_.env_specular && sky_.env_scale > 0.0f) {
            cmds->env_specular = jpov::EnvSpecular{sky_.env_scale};
        }

        cmds->DrawObject3D(ground_mesh_, mat_ground_, {0.0f, 0.0f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_low_, BoxCenter(0),
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_high_, BoxCenter(1),
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_metal_, BoxCenter(2),
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(pillar_mesh_, mat_stone_, {-3.4f, 1.8f, -2.2f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(wall_mesh_, mat_stone_, {3.6f, 0.9f, -2.4f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
    }

    void ApplyCloud(jpov::RenderCommandList* cmds /*output*/) {
        jpov::CloudLayer layer;
        layer.type = static_cast<jpov::CloudType>(std::clamp(cloud_.type, 0, 3));
        layer.altitude_m = cloud_.altitude_m;
        layer.thickness_m = cloud_.thickness_m;
        layer.coverage = cloud_.coverage;
        layer.medium.extinction_1pm = cloud_.extinction_1pm;
        layer.medium.density = cloud_.density;
        layer.feature_scale_m = cloud_.feature_scale_m;
        layer.erosion = cloud_.erosion;
        layer.verticality = cloud_.verticality;
        layer.brightness = cloud_.brightness;
        layer.wind_speed_ms = cloud_.wind_speed_ms;
        layer.wind_dir_deg = cloud_.wind_dir_deg;
        // 场景摆放：不是 12 个美术旋钮，固定成"能看清一朵云"的尺度。
        layer.field_radius_m = 16000.0f;
        layer.field_azimuth_deg = 0.0f;
        layer.field_spread_deg = 360.0f;

        jpov::CloudCommand command;
        command.layers.push_back(layer);
        command.enabled = cloud_.enabled;
        // 时间由一个口径给：宿主 FrameTime。冻结时停在进入冻结那一帧的时间。
        command.time_s = cloud_.freeze_time
                             ? frozen_time_s_
                             : GetJPOVTime().elapsed_seconds;
        command.seed = 20261209u;
        command.view_steps = 128;
        command.soft_depth_m = 20.0f;
        cmds->cloud = command;
    }

    void AdvanceAutoCycle() {
        if (!sky_.auto_cycle) {
            return;
        }
        constexpr float kCycleSeconds = 24.0f;
        cycle_phase_ += GetJPOVTime().dt_seconds / kCycleSeconds;
        cycle_phase_ -= std::floor(cycle_phase_);
        sky_.sun_elev_deg = -20.0f + 45.0f * std::sin(cycle_phase_ * 2.0f * kPi);
    }

    void HandleShortcuts(const jpov::InputSnapshot& input) {
        if (input.GetKey(jpov::KeyCode::Tab).IsClick() && panel_available_) {
            panel_visible_ = !panel_visible_;
        }
        if (input.GetKey(jpov::KeyCode::_1).IsClick()) {
            SetSkyState(SkyPreset(0));
        }
        if (input.GetKey(jpov::KeyCode::_2).IsClick()) {
            SetSkyState(SkyPreset(1));
        }
        if (input.GetKey(jpov::KeyCode::_3).IsClick()) {
            SetSkyState(SkyPreset(2));
        }
        if (input.GetKey(jpov::KeyCode::_4).IsClick()) {
            SetSkyState(SkyPreset(3));
        }
        if (input.GetKey(jpov::KeyCode::C).IsClick()) {
            cloud_.enabled = !cloud_.enabled;
        }
        if (input.GetKey(jpov::KeyCode::T).IsClick()) {
            cloud_.freeze_time = !cloud_.freeze_time;
            if (cloud_.freeze_time) {
                frozen_time_s_ = GetJPOVTime().elapsed_seconds;
            }
        }
    }

    void ApplyCameraInput(const jpov::InputSnapshot& input,
                          const jpov::WindowInfo& winfo) {
        if (winfo.width <= 0.0f || winfo.height <= 0.0f) {
            return;
        }
        if (input.right.IsDrag()) {
            camera_.theta += input.mouse_dx * (2.0f * kPi / winfo.width);
            camera_.phi -= input.mouse_dy * (kPi / winfo.height);
            camera_.phi = std::clamp(camera_.phi, -1.45f, 1.45f);
        }
        if (input.scroll_delta != 0.0f) {
            camera_.radius *= std::pow(std::sqrt(2.0f), -input.scroll_delta);
            camera_.radius = std::clamp(camera_.radius, 4.0f, 80.0f);
        }
    }

    static float MeasureThunk(const char* text, float font_size,
                              const char* font_alias, void* userdata) {
        CloudViewer* self = static_cast<CloudViewer*>(userdata);
        return self->MeasureTextWidth(font_alias ? font_alias : "",
                                      text ? text : "", font_size);
    }

    void DrawPanel(const jpov::InputSnapshot& input,
                   const jpov::WindowInfo& winfo,
                   jpov::RenderCommandList* cmds /*output*/) {
        constexpr float kMargin = 16.0f;
        constexpr float kMaxPanelW = 1040.0f;
        constexpr float kTitleH = 30.0f;
        constexpr float kInnerGap = 8.0f;
        constexpr int kSliderRows = 6;   // 两列 × 6 行 = 12 个旋钮
        constexpr int kLayoutRows = kSliderRows + 1;  // 末行两个 checkbox

        if (winfo.width < 320.0f || winfo.height < 220.0f) {
            return;
        }
        const float panel_w = std::min(kMaxPanelW, winfo.width - 2.0f * kMargin);
        const bool compact = (winfo.height < 620.0f);
        const float row_h = compact ? 23.0f : 26.0f;
        const float row_gap = compact ? 3.0f : 5.0f;
        const float pad = compact ? 10.0f : 14.0f;

        const float expanded_h = pad * 2.0f + kTitleH + 8.0f +
                                 static_cast<float>(kLayoutRows) * row_h +
                                 static_cast<float>(kLayoutRows - 1) * row_gap;
        const float panel_h = panel_collapsed_ ? kTitleH : expanded_h;
        const float x = (winfo.width - panel_w) * 0.5f;
        float y = winfo.height - panel_h - kMargin;
        if (y < kMargin) {
            y = kMargin;
        }

        cmds->DrawRect({x - 1.0f, y - 1.0f}, {panel_w + 2.0f, panel_h + 2.0f},
                       {0.26f, 0.26f, 0.28f, 1.0f});
        cmds->DrawRect({x, y}, {panel_w, panel_h},
                       {0.015f, 0.015f, 0.018f, 0.96f});
        cmds->DrawRect({x, y}, {panel_w, kTitleH}, {0.075f, 0.075f, 0.085f, 1.0f});
        cmds->DrawRect({x, y + kTitleH - 1.0f}, {panel_w, 1.0f},
                       {0.22f, 0.22f, 0.25f, 1.0f});

        jpov::UiTheme theme = jpov::UiTheme::Default(16.0f);
        theme.font_alias = "ui";
        const float dt_ms = static_cast<float>(GetJPOVTime().dt_seconds * 1000.0);
        ui_.Begin(input, theme, winfo.width, winfo.height, dt_ms);

        const float btn_h = kTitleH - 8.0f;
        const float btn_y = y + 4.0f;
        const float collapse_w = 74.0f;
        const float lang_w = 58.0f;
        const float collapse_x = x + panel_w - pad - collapse_w;
        const float en_x = collapse_x - kInnerGap - lang_w;
        const float zh_x = en_x - 4.0f - lang_w;
        const float title_max_w = std::max(60.0f, zh_x - (x + pad) - 8.0f);

        const char* title = Tr("JPOV 云层调试", "JPOV Cloud Viewer");
        const float title_w =
            std::min(MeasureTextWidth("ui", title, 16.0f), title_max_w);
        ui_.Text(title, {{x + pad, btn_y}, {title_w, btn_h}},
                 /*stretch_w=*/false, /*stretch_h=*/false);

        const char* zh_label = (lang_ == Lang::kZh) ? "[中文]" : "中文";
        const char* en_label = (lang_ == Lang::kEn) ? "[EN]" : "EN";
        if (ui_.Button(zh_label, {{zh_x, btn_y}, {lang_w, btn_h}})) {
            lang_ = Lang::kZh;
        }
        if (ui_.Button(en_label, {{en_x, btn_y}, {lang_w, btn_h}})) {
            lang_ = Lang::kEn;
        }
        const char* collapse_label =
            panel_collapsed_ ? Tr("展开", "Show") : Tr("收起", "Hide");
        if (ui_.Button(collapse_label, {{collapse_x, btn_y}, {collapse_w, btn_h}})) {
            panel_collapsed_ = !panel_collapsed_;
        }

        if (!panel_collapsed_) {
            const float inner_w = panel_w - pad * 2.0f;
            const bool two_columns = (panel_w >= 680.0f);
            const float col_gap = 18.0f;
            const float col_w = two_columns ? (inner_w - col_gap) * 0.5f : inner_w;
            const float label_w = col_w * 0.40f;
            const float slider_w = col_w - label_w - kInnerGap;
            const float rows_y = y + kTitleH + 8.0f;

            auto row_y = [&](int index) {
                return rows_y + static_cast<float>(index) * (row_h + row_gap);
            };
            auto label = [&](const char* text, float px, float py, float max_w) {
                const float tw = std::min(MeasureTextWidth("ui", text, 16.0f), max_w);
                if (tw > 0.0f) {
                    ui_.Text(text, {{px, py}, {tw, row_h}},
                             /*stretch_w=*/false, /*stretch_h=*/false);
                }
            };
            auto column_x = [&](int column) {
                return x + pad + (column == 0 ? 0.0f : col_w + col_gap);
            };
            auto slider_row = [&](int index, int column, const char* zh,
                                  const char* en, float* value, float min,
                                  float max, int decimals) {
                const float cx = column_x(column);
                const float py = row_y(index);
                char text[96];
                std::snprintf(text, sizeof(text), "%s: %.*f", Tr(zh, en), decimals,
                              *value);
                label(text, cx, py, label_w);
                const float sx = cx + label_w + kInnerGap;
                ui_.SliderFloat("", value, {{sx, py}, {slider_w, row_h}}, min, max,
                                decimals);
            };

            // 左列：云型 + 几何/介质。
            {
                const float cx = column_x(0);
                const float py = row_y(0);
                label(Tr("云型", "Type"), cx, py, label_w);
                const std::vector<const char*> items(kCloudTypeNames,
                                                     kCloudTypeNames + 4);
                const float sx = cx + label_w + kInnerGap;
                ui_.Combo("", &cloud_.type, items, {{sx, py}, {slider_w, row_h}});
            }
            slider_row(1, 0, "云底高 m", "Altitude m", &cloud_.altitude_m, 500.0f,
                       8000.0f, 0);
            slider_row(2, 0, "层厚 m", "Thickness m", &cloud_.thickness_m, 80.0f,
                       3000.0f, 0);
            slider_row(3, 0, "云量", "Coverage", &cloud_.coverage, 0.02f, 0.95f, 2);
            slider_row(4, 0, "消光 1/m", "Extinction", &cloud_.extinction_1pm,
                       0.004f, 0.080f, 3);
            slider_row(5, 0, "密度倍率", "Density", &cloud_.density, 0.1f, 1.6f, 2);

            // 右列：形状 + 风。
            slider_row(0, 1, "特征尺度 m", "Feature m", &cloud_.feature_scale_m,
                       150.0f, 3000.0f, 0);
            slider_row(1, 1, "侵蚀", "Erosion", &cloud_.erosion, 0.0f, 1.0f, 2);
            slider_row(2, 1, "高宽比", "Verticality", &cloud_.verticality, 0.10f,
                       0.90f, 2);
            slider_row(3, 1, "亮度", "Brightness", &cloud_.brightness, 0.2f, 3.0f,
                       2);
            slider_row(4, 1, "风速 m/s", "Wind speed", &cloud_.wind_speed_ms, 0.0f,
                       40.0f, 1);
            slider_row(5, 1, "风向 °", "Wind dir", &cloud_.wind_dir_deg, 0.0f,
                       360.0f, 0);

            const float cb_y = row_y(kSliderRows);
            const float half_w = (inner_w - col_gap) * 0.5f;
            ui_.Checkbox(Tr("云层（C）", "Cloud layer (C)"), &cloud_.enabled,
                         {{x + pad, cb_y}, {half_w, row_h}});
            const bool freeze_changed =
                ui_.Checkbox(Tr("冻结时间（T）", "Freeze time (T)"),
                             &cloud_.freeze_time,
                             {{x + pad + half_w + col_gap, cb_y},
                              {half_w, row_h}});
            if (freeze_changed && cloud_.freeze_time) {
                frozen_time_s_ = GetJPOVTime().elapsed_seconds;
            }
        }

        ui_.Emit(cmds);
    }

    uint32_t ground_mesh_ = 0;
    uint32_t box_mesh_ = 0;
    uint32_t pillar_mesh_ = 0;
    uint32_t wall_mesh_ = 0;
    jpov::PBRMaterial mat_low_;
    jpov::PBRMaterial mat_high_;
    jpov::PBRMaterial mat_metal_;
    jpov::PBRMaterial mat_ground_;
    jpov::PBRMaterial mat_stone_;
    jpov::Ui ui_;
    SkyState sky_;
    CloudState cloud_;
    OrbitCamera camera_;
    bool panel_available_ = false;
    bool panel_visible_ = false;
    bool panel_collapsed_ = false;
    Lang lang_ = Lang::kZh;
    float cycle_phase_ = 0.0f;
    double frozen_time_s_ = 0.0;
};

void PrintUsage(const char* argv0) {
    std::printf(
        "用法:\n"
        "  %s                          交互窗口（右键拖拽 / 滚轮 / 1-4 预设 / C 云 / T 冻结）\n"
        "  %s --capture <out.png>      headless 单帧截图（不带面板）\n"
        "  %s --ui-capture <out.png>   headless 单帧，保留面板\n"
        "  %s --size <W>x<H>           窗口/截图尺寸（如 900x600）\n"
        "  %s --time <seconds>         截图时的云时间（验证平流，默认 0）\n"
        "  %s --lang <zh|en>           启动语言\n"
        "  %s --collapsed              配合 --ui-capture：面板起始折叠\n",
        argv0, argv0, argv0, argv0, argv0, argv0, argv0);
}

// Config::FontEntry 只存 const char*：路径必须活到 Init 之后，放静态存储。
std::string g_font_ui_path;
std::string g_font_latin_path;

bool RegisterFonts(JPOV::Config* cfg /*output*/) {
    const std::string cjk = FindAsset("fonts/NotoSansCJK-Regular.ttc");
    g_font_ui_path = cjk.empty() ? FindAsset("fonts/DejaVuSans.ttf") : cjk;
    g_font_latin_path = FindAsset("fonts/DejaVuSans.ttf");
    if (!g_font_ui_path.empty()) {
        cfg->fonts.push_back({g_font_ui_path.c_str(), 0, "ui"});
    }
    if (!g_font_latin_path.empty()) {
        cfg->fonts.push_back({g_font_latin_path.c_str(), 0, "latin"});
    }
    return !cjk.empty();
}

}  // namespace

int main(int argc, char** argv) {
    const char* out_png = nullptr;
    bool smoke_visible = false;
    bool ui_capture = false;
    bool start_collapsed = false;
    bool diag = false;
    int width = 1280;
    int height = 720;
    double capture_time_s = 0.0;
    Lang start_lang = Lang::kZh;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--capture") == 0 && i + 1 < argc) {
            out_png = argv[++i];
        } else if (std::strcmp(argv[i], "--ui-capture") == 0 && i + 1 < argc) {
            out_png = argv[++i];
            ui_capture = true;
        } else if (std::strcmp(argv[i], "--collapsed") == 0) {
            start_collapsed = true;
        } else if (std::strcmp(argv[i], "--lang") == 0 && i + 1 < argc) {
            const char* text = argv[++i];
            if (std::strcmp(text, "zh") == 0) {
                start_lang = Lang::kZh;
            } else if (std::strcmp(text, "en") == 0) {
                start_lang = Lang::kEn;
            } else {
                std::fprintf(stderr, "非法 --lang: %s（zh / en）\n", text);
                return 2;
            }
        } else if (std::strcmp(argv[i], "--size") == 0 && i + 1 < argc) {
            const char* text = argv[++i];
            if (std::sscanf(text, "%dx%d", &width, &height) != 2 || width <= 0 ||
                height <= 0) {
                std::fprintf(stderr, "非法 --size: %s（示例 900x600）\n", text);
                return 2;
            }
        } else if (std::strcmp(argv[i], "--time") == 0 && i + 1 < argc) {
            capture_time_s = std::atof(argv[++i]);
        } else if (std::strcmp(argv[i], "--diag") == 0) {
            diag = true;
        } else if (std::strcmp(argv[i], "--smoke") == 0 && i + 1 < argc) {
            out_png = argv[++i];
            smoke_visible = true;
        } else if (std::strcmp(argv[i], "-h") == 0 ||
                   std::strcmp(argv[i], "--help") == 0) {
            PrintUsage(argv[0]);
            return 0;
        } else {
            std::fprintf(stderr, "未知参数: %s\n", argv[i]);
            PrintUsage(argv[0]);
            return 2;
        }
    }

    const bool headless = (out_png != nullptr) && !smoke_visible;

    JPOV::Config cfg;
    cfg.title = "JPOV — Cloud Viewer";
    cfg.width = width;
    cfg.height = height;
    cfg.resizable = true;
    cfg.min_width = 900;
    cfg.min_height = 600;
    cfg.debug_overlay = (!headless) || ui_capture;
    cfg.headless = headless;
    cfg.target_fps = 60;
    cfg.debug_log = true;
    cfg.debug_log_in_headless = true;
    const bool panel_available = RegisterFonts(&cfg);

    CloudViewer app(cfg);
    app.Init();
    app.Setup(panel_available);
    app.SetLanguage(start_lang);
    if (headless && !ui_capture) {
        app.SetPanelVisible(false);
    }
    if (start_collapsed) {
        app.SetPanelCollapsed(true);
    }

    const jpov::WindowInfo winfo{static_cast<float>(cfg.width),
                                 static_cast<float>(cfg.height)};

    if (out_png != nullptr) {
        jpov::FrameTime time = JPOV::DefaultZeroFrameTime();
        time.elapsed_seconds = capture_time_s;
        time.frame_index = static_cast<int64_t>(capture_time_s * 60.0);
        app.RunOnce(time, jpov::InputSnapshot{}, winfo, out_png);
        std::printf("截图已写出: %s\n", out_png);
        if (diag) {
            std::printf("%s\n", app.debug().DebugString().c_str());
        }
    } else {
        app.Run();
    }

    app.Finalize();
    return 0;
}
