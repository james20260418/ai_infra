// JPOV 体积火查看器（volume fire viewer）— 渲染核心 App
//
// 场景 = 灰色地面 + 一个 1m³ 燃料块（无桌子）+ 块顶的**逐像素 raymarch 体积火**。
// 目的：验证「.jpovvol 体纹理 → raymarch → 薄层写进 WBO 透明纹理 → 合成」这条链。
//
// 设计：tools/jpov/docs/jpov_volumetric_fire_design.md

#ifndef JPOV_DEMO_VOLUME_FIRE_VIEWER_APP_H_
#define JPOV_DEMO_VOLUME_FIRE_VIEWER_APP_H_

#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/demo/skylight_scene.h"
#include "tools/jpov/demo/view_config.h"
#include "tools/jpov/demo/viewer_app.h"
#include "tools/jpov/interface/volume_fire_types.h"
#include "tools/jpov/interface/ui.h"
#include <glog/logging.h>

namespace jpov_volume_fire {

using jpov_viewer::kViewerWidth;
using jpov_viewer::kViewerHeight;
using jpov_viewer::kViewerFps;
using jpov_viewer::kViewerFontAlias;

class VolumeFireViewerApp : public JPOV {
public:
    using JPOV::JPOV;

    uint32_t ground_mesh_ = 0;
    jpov::PBRMaterial ground_mat_;
    uint32_t fuel_mesh_ = 0;                 // 1m³ 燃料块
    jpov::PBRMaterial fuel_mat_;
    uint32_t volume_id_ = 0;                  // .jpovvol 体积 id

    jpov_viewer::ViewConfig view_;
    jpov_skylight::SkyDegrees deg_;
    std::string volume_path_;

    // 火焰盒（世界 AABB）：块顶 y=1.0 起，向上含整团火。
    // 火盒 = **篝火资产的世界尺寸**（campfire.jpovvol.json: world_size_m = 1.32x1.92x1.32，
    // emission_axis=+Y，坐地）。以前写死 1.8x2.2x1.8 是对着另一份更大的样例，换成篝火后
    // 会显得火偏小、且四周留一大圈空盒。
    jpov::Vec3f fire_min_ = {-0.57f, 1.0f, -0.56f};
    jpov::Vec3f fire_max_ = {0.57f, 2.14f, 0.56f};

    // 旋钮
    // A/B 基准的可复现旋钮默认值（成员初始化与命令行默认共用这一处）。
    // 这两个默认值是**对着篝火资产**调的（campfire.jpovvol：p99 只有 0.046，体素极稀），
    // 旧样例（fire_seq 系）密度高得多，用 4.0 就够。换资产要重调。
    static constexpr float kDefaultSigma = 12.0f;        // 消光 σ = 密度 × 此值 (1/m)
    static constexpr float kDefaultEmission = 4.0f;      // 发射强度（色谱模式定标）
    static constexpr float kDefaultTempKelvin = 2000.0f; // 温度通道归一值 [0,1] → 开尔文（色阶上界）
    static constexpr float kDefaultTempMin = 900.0f;     // 温度下界 K（G=0 → 此值）
    static constexpr float kDefaultTempPow = 4.0f;       // 发射强度随温度的幂（物理 = 4；0 = 关闭）
    static constexpr float kDefaultTempRef = 1000.0f;    // 归一参考温度 K（此处强度 = 发射强度）
    static constexpr float kDefaultRampLo = 0.05f;       // 色谱映射区间（G→ramp 坐标）
    static constexpr float kDefaultRampHi = 0.30f;
    static constexpr float kDefaultColorSat = 1.12f;     // 火发射色饱和度（只作用本团）
    static constexpr float kDefaultSmokeScatter = 3.0f;  // 烟散射注入强度（VDB 无此信息，靠它调；Danis 定）
    // 烟消光倍数默认：烟太厚会把火盖住；散射注入 ∝ σ_smoke，此值同时压低烟厚与烟亮。
    // 0.05 是按「上半 ROI 亮度对齐参考」扫出来的初值（见 docs/jpov_campfire_repro_plan.md §3.3）。
    static constexpr float kDefaultSmokeSigma = 0.05f;
    // 烟的受光色默认（中性偏冷，含强度）；单一来源：成员初始化与 CLI 默认共用。
    static jpov::Vec3f DefaultSmokeLight() { return {0.46f, 0.55f, 0.88f}; }
    // 色熰（Fire Color Ramp）默认：空串 = **自动用资产旁边的 `<volume>.palette.png`**
    // （转换器 `--palette` 会把它烘在资产旁边 → 跟资产走，不依赖 cwd）。
    static const char* DefaultPalette() { return ""; }
    float sigma_scale_ = kDefaultSigma;
    float emission_scale_ = kDefaultEmission;
    float steps_ = 64.0f;           // 步数
    bool  jitter_ = true;           // 抖动
    float fps_ = 24.0f;             // 播放帧率（旋钮；默认值由物理推导，见注释）
    float temp_kelvin_scale_ = kDefaultTempKelvin;  // G(∈[0,1]) → 开尔文（上界）
    float temp_kelvin_min_ = kDefaultTempMin;       // 温度下界 K
    float temp_emission_pow_ = kDefaultTempPow;     // 发射强度随温度的幂（物理 4；0 = 均匀亮度）
    float temp_kelvin_ref_ = kDefaultTempRef;       // 归一参考温度 K
    // 色谱（Fire Color Ramp）：色相查表，亮度仍走 emission_scale·(T/ref)^pow。
    std::string palette_path_ = DefaultPalette();
    float palette_ramp_lo_ = kDefaultRampLo;                 // G → ramp 坐标的映射区间
    float palette_ramp_hi_ = kDefaultRampHi;
    // 后处理旋钮（A/B 扫参）
    bool  bloom_enabled_ = false;
    float bloom_intensity_ = 0.6f;
    float bloom_threshold_ = 1.0f;
    float sat_ = kDefaultColorSat;   // 火发射色饱和度（只作用本团；按 A/B 对参考定标）
    float smoke_pow_ = 1.0f;   // 【实验】烟响应幂律（<1 抬薄烟；生产保持 1.0）
    // 色熰路径解析缓存（优先 palette_path_，否则资产旁的 <volume>.palette.png）
    std::string palette_resolved_;
    std::string palette_resolved_for_;

    static bool FileExists(const std::string& p) {
        std::ifstream f(p);
        return f.good();
    }
    bool  fire_enable_ = true;
    bool  fuel_enable_ = true;      // 燃料块开关（排查伪影用）
    // 烟散射强度（0 = 关）：3 通道资产的 B 通道（烟）受均匀照明散射 → 烟在纯黑底下可见。
    // 见 interface/volume_fire_types.h 的 VolumeFireCommand 注释。
    float smoke_scatter_ = kDefaultSmokeScatter;
    float smoke_sigma_scale_ = kDefaultSmokeSigma;   // 烟消光倍数（同时压低烟厚与烟亮）
    jpov::Vec3f smoke_light_color_ = VolumeFireViewerApp::DefaultSmokeLight();  // 烟的受光色
    bool  fs_debug_ = false;         // 调试：全屏 quad 代替盒光栅化
    float play_time_ = 0.0f;
    int   nframes_ = 64;            // 由 asset 决定（96³×64）

    // ---- A/B 基准模式（P0：钉帧 + 钉相机 + 纯黑背景）----
    // 打开后：不画地面/燃料块（只留孤立火），天光/日月/夜空归零（纯黑底），
    // 火盒 = **居中于世界原点**的立方盒（边 ab_box_m_），帧号钉死 ab_frame_。
    // 相机由调用方（RunAbCapture）钉为正面（+Z 看向原点）。
    // 目的：产出与 EmberGen 官方渲染（同为孤立火 + 黑底）可直接比对的图。
    bool  ab_mode_ = false;
    int   ab_frame_ = 0;            // 钉死的资产帧下标（>=0）
    // A/B 火盒**各轴独立**（米）= 资产真实尺寸 dims×voxel_m。**不立等比/立方盒**——
    // 立方盒会把非立方的资产各向异性拉伸（曾把 1.32×1.92×1.32 拉成 1.92³，x/z 放大 1.45×）。
    jpov::Vec3f ab_size_ = {1.22f, 1.22f, 1.22f};
    // A/B 取景：把火盒整体下移（米，负值=下移），用于与参考画面的**基线对齐**。
    // 纯取景偏移，不动资产数据。默认 -0.10 = 对齐 EmberGen 参考（Danis 2026-10-16 定）。
    float ab_y_shift_ = -0.10f;

    void InstallTextMeasure() { ui_.SetTextMeasure(&VolumeFireViewerApp::TextWidth, this); }
    void SetShowPanel(bool show) { show_panel_ = show; }
    void SetShowCamInfo(bool show) { show_cam_info_ = show; }

    // 相机 + 火盒 + 关键旋钮的一行文本（屏上叠字 / 控制台打印共用）。
    std::string CamString() const {
        const jpov::Vec3f p = view_.Position();
        const double kDeg = 180.0 / 3.14159265358979323846;
        char b[640];
        std::snprintf(
            b, sizeof(b),
            "cam pos=(%.3f,%.3f,%.3f) R=%.3f phi=%.1fdeg theta=%.1fdeg | "
            "box=(%.2f,%.2f,%.2f)-(%.2f,%.2f,%.2f) | sigma=%.2f emis=%.2f steps=%d jit=%d Tmax=%.0f frame=%.2f",
            p.x(), p.y(), p.z(), view_.R, view_.phi * kDeg, view_.theta * kDeg,
            fire_min_.x(), fire_min_.y(), fire_min_.z(),
            fire_max_.x(), fire_max_.y(), fire_max_.z(),
            sigma_scale_, emission_scale_, static_cast<int>(steps_ + 0.5f),
            jitter_ ? 1 : 0, temp_kelvin_scale_,
            std::fmod(play_time_ * fps_, static_cast<float>(nframes_)));
        return std::string(b);
    }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        // 按 P（或 C）→ 控制台打印当前相机信息（供截图对位/复现）。
        if (input.GetKey(jpov::KeyCode::P).IsClick() ||
            input.GetKey(jpov::KeyCode::C).IsClick()) {
            LOG(INFO) << "[camera] " << CamString();
        }
        cmds->camera.fbo_3d_width_ = kViewerWidth;
        cmds->camera.fbo_3d_height_ = kViewerHeight;
        if (show_panel_) {
            float dx = 0.0f, dy = 0.0f, scroll = 0.0f;
            if (input.right.IsDrag()) { dx = input.mouse_dx; dy = input.mouse_dy; }
            if (input.scroll_delta != 0.0f) { scroll = input.scroll_delta; }
            jpov_viewer::ApplyInput(&view_, dx, dy, scroll,
                                    static_cast<int>(winfo.width),
                                    static_cast<int>(winfo.height));
        }
        cmds->camera.position = view_.Position();
        cmds->camera.target = jpov_viewer::ViewConfig::Target();
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = 60.0f;
        cmds->camera.near = 0.05f;
        cmds->camera.far = 1000.0f;

        jpov_skylight::SkyLighting nl =
            jpov_skylight::MakeSkyLighting(deg_, /*tricolor_ambient=*/false);
        if (ab_mode_) {
            // A/B 基准：天光/日月/夜空/地色全部归零 → 纯黑背景（与官方参考渲染同底）。
            MakeBlackBackground(&nl);
            // 火盒 = 资产**真实尺寸**（各轴独立，不拉伸），整体可下移对齐参考基线。
            const float hx = 0.5f * ab_size_.x();
            const float hy = 0.5f * ab_size_.y();
            const float hz = 0.5f * ab_size_.z();
            fire_min_ = {-hx, -hy + ab_y_shift_, -hz};
            fire_max_ = {hx, hy + ab_y_shift_, hz};
        }
        cmds->sky = nl.sky;
        cmds->sun = nl.dir_light;
        cmds->ambient = nl.ambient;
        cmds->tone_mapping = true;
        // 辉光（扫参用）：默认关。
        if (bloom_enabled_) {
            jpov::BloomConfig bc;
            bc.enabled = true;
            bc.intensity = bloom_intensity_;
            bc.threshold = bloom_threshold_;
            cmds->bloom = bc;
        }

        // 场景：地面 + 1m³ 燃料块（A/B 模式下不画——只留孤立火）。
        if (!ab_mode_) {
            cmds->DrawObject3D(ground_mesh_, ground_mat_, {0.0f, 0.0f, 0.0f},
                               {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
            if (fuel_enable_) {
                cmds->DrawObject3D(fuel_mesh_, fuel_mat_, {0.0f, 0.5f, 0.0f},
                                   {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
            }
        }

        // 懒加载体积。
        if (volume_id_ == 0 && !volume_path_.empty()) {
            volume_id_ = RegisterVolumeTexture(volume_path_);
            const int nf = VolumeFrameCount(volume_id_);
            if (nf > 0) { nframes_ = nf; }
            LOG(INFO) << "[volume_fire_viewer] volume id = " << volume_id_
                      << " frames = " << nframes_ << " path = " << volume_path_;
        }
        // 色谱路径解析（随体积变更一次）：优先 palette_path_，否则资产旁的 <volume>.palette.png。
        if (palette_resolved_for_ != volume_path_) {
            palette_resolved_for_ = volume_path_;
            palette_resolved_.clear();
            if (!palette_path_.empty() && FileExists(palette_path_)) {
                palette_resolved_ = palette_path_;
            } else if (!volume_path_.empty() && FileExists(volume_path_ + ".palette.png")) {
                palette_resolved_ = volume_path_ + ".palette.png";
            }
            LOG(INFO) << "[volume_fire_viewer] palette = "
                      << (palette_resolved_.empty() ? std::string("(none→blackbody)") : palette_resolved_);
        }

        // 体积火（逐像素 raymarch → 薄层写 WBO）。
        if (fire_enable_ && volume_id_ != 0) {
            const float dt = 1.0f / static_cast<float>(kViewerFps);
            play_time_ += dt;
            jpov::VolumeFireCommand vc;
            vc.volume_id = volume_id_;
            vc.aabb_min = fire_min_;
            vc.aabb_max = fire_max_;
            vc.sigma_scale = sigma_scale_;
            vc.emission_scale = emission_scale_;
            vc.temp_kelvin_scale = temp_kelvin_scale_;
            vc.temp_kelvin_min = temp_kelvin_min_;
            vc.temp_emission_pow = temp_emission_pow_;
            vc.temp_kelvin_ref = temp_kelvin_ref_;
            vc.palette_png = palette_resolved_.empty() ? nullptr : palette_resolved_.c_str();
            vc.palette_ramp_lo = palette_ramp_lo_;
            vc.palette_ramp_hi = palette_ramp_hi_;
            vc.color_sat = sat_;
            vc.smoke_pow = smoke_pow_;
            vc.steps = static_cast<int>(steps_ + 0.5f);
            vc.jitter = jitter_;
            vc.debug_fullscreen = fs_debug_;
            vc.smoke_scatter = smoke_scatter_;
            vc.smoke_sigma_scale = smoke_sigma_scale_;
            vc.light_color = smoke_light_color_;
            // A/B 模式：帧号钉死（可复现）；常规模式：按播放时间推进。
            vc.frame = ab_mode_ ? static_cast<float>(ab_frame_)
                                : std::fmod(play_time_ * fps_, static_cast<float>(nframes_));
            cmds->DrawVolumeFire(std::move(vc));
        }

        if (show_panel_) {
            DrawPanel(input);
            ui_.End();
            ui_.Emit(cmds);
        }
        // 相机信息叠字（右上角）—— 截图自带参数。
        if (show_cam_info_) {
            cmds->DrawText(CamString(), {static_cast<float>(kViewerWidth) - 8.0f, 8.0f},
                           13.0f, {1.0f, 1.0f, 1.0f, 1.0f},
                           jpov::TextAlignment::kTopRight, jpov::kFontBuiltinLatin);
        }
    }

private:
    // A/B 基准背景：把 SkyCommand 的天光亮度 / 日盘 / 月盘 / 夜色 / 地色全部归零，
    // 并把主平行光与环境光强度清零 → 画面只剩火自身的自发光（纯黑底）。
    // 仅 ab_mode_ 调用；常规查看器的天光不受影响。
    static void MakeBlackBackground(jpov_skylight::SkyLighting* nl /*inout*/) {
        CHECK_NOTNULL(nl);
        nl->sky.intensity = 0.0f;
        nl->sky.sun_radius = 0.0f;
        nl->sky.sun_brightness = 0.0f;
        nl->sky.sun_glow = 0.0f;
        nl->sky.moon_radius = 0.0f;
        nl->sky.moon_brightness = 0.0f;
        nl->sky.moon_glow = 0.0f;
        nl->sky.night_zenith_color = {0.0f, 0.0f, 0.0f, 1.0f};
        nl->sky.night_horizon_color = {0.0f, 0.0f, 0.0f, 1.0f};
        nl->sky.ground_color = {0.0f, 0.0f, 0.0f, 1.0f};
        nl->dir_light.intensity = 0.0f;
        nl->ambient.intensity = 0.0f;
    }

    static float TextWidth(const char* text, float font_size, const char* /*alias*/,
                           void* userdata) {
        VolumeFireViewerApp* app = static_cast<VolumeFireViewerApp*>(userdata);
        return app->MeasureTextWidth(std::string(), text ? text : "", font_size);
    }

    void DrawPanel(const jpov::InputSnapshot& input) {
        const float w = static_cast<float>(kViewerWidth);
        const float h = static_cast<float>(kViewerHeight);
        jpov::UiTheme theme = jpov::UiTheme::Default(15.0f);
        theme.font_alias = kViewerFontAlias;
        ui_.Begin(input, theme, w, h, 1000.0f / kViewerFps);
        const float colw = 0.26f * w;
        const float cx = 0.02f * w;
        const float top = h - 16.0f - (11 * 24.0f + 10 * 5.0f);
        auto row = [&](int i) {
            return jpov::UiRect{{cx, top + i * 29.0f}, {colw, 24.0f}};
        };
        ui_.Checkbox("体积火", &fire_enable_, row(0));
        ui_.SliderFloat("消光 σ (1/m)", &sigma_scale_, row(1), 0.0f, 30.0f, 2);
        ui_.SliderFloat("发射强度", &emission_scale_, row(2), 0.0f, 5.0f, 2);
        ui_.SliderFloat("步数", &steps_, row(3), 8.0f, 256.0f, 0);
        ui_.Checkbox("抖动", &jitter_, row(4));
        ui_.SliderFloat("帧率 fps", &fps_, row(5), 4.0f, 60.0f, 0);
        ui_.SliderFloat("温度上限 K", &temp_kelvin_scale_, row(6), 800.0f, 6000.0f, 0);
        ui_.SliderFloat("温度下界 K", &temp_kelvin_min_, row(12), 800.0f, 3000.0f, 0);
        ui_.SliderFloat("发射∝T^γ", &temp_emission_pow_, row(11), 0.0f, 6.0f, 2);
        ui_.SliderFloat("色谱 lo", &palette_ramp_lo_, row(13), 0.0f, 1.0f, 2);
        ui_.SliderFloat("色谱 hi", &palette_ramp_hi_, row(14), 0.0f, 1.0f, 2);
        ui_.Checkbox("相机信息", &show_cam_info_, row(7));
        ui_.Checkbox("燃料块", &fuel_enable_, row(8));
        ui_.Checkbox("全屏quad(调试)", &fs_debug_, row(9));
        ui_.SliderFloat("烟散射", &smoke_scatter_, row(10), 0.0f, 20.0f, 2);
    }

    bool show_panel_ = true;
    bool show_cam_info_ = true;
    jpov::Ui ui_;
};

}  // namespace jpov_volume_fire

#endif  // JPOV_DEMO_VOLUME_FIRE_VIEWER_APP_H_
