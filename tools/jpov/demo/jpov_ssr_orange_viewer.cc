// JPOV SSR hint 橙色像素分析工具（独立 viewer，与 skylight viewer 解耦）
//
// 用途：固定测试集统计 SSR hint 四色状态（重点橙色）像素数，作为持续压橙色的
// issue-driven 基线。**无 UI、无交互、不依赖 SkylightApp**；场景、机位、
// SSR 测试配置全部在本文件里硬编码。
//
// 用法：
//   jpov_ssr_orange_viewer --out <dir> [--set key=value ...]
// 输出：
//   <dir>/<case>.png            干净状态图（只剩状态色/黑底）
//   <dir>/ssr_orange_report.txt 每 case 的 green/red/blue/orange 计数与占比
//   <dir>/ssr_orange_config.txt 本次生效的 SSR 测试配置
//
// SSR 测试配置统一管理：整套测试只有一个 `jpov::SsrConfig`，实心大镜面
// （cmds.ssr）与水皮（water.ssr）共用同一份，不再经过两套 app 默认值。
// 想扫参数时用 `--set key=value`（可重复），例如：
//   --set max_ray_pixels=90 --set resolution_scale=0.25
//
// 场景（硬编码）：
//   · 镜面地板（镜面地板 + 24 个固定散布方块 + 一棵方块树）：3 个机位；
//   · 海面（海面 + 立柱 + 帆船剪影）：5 个机位。
// 两个场景的几何/光照/水面参数均按原 skylight 场景 1 / 场景 4 的硬编码值复刻，
// 仅把外部 glb 资产（橡树/帆船）替换成等价尺寸的方块代理，保持工具零外部资产依赖。

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

#include <glog/logging.h>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/interface/skeleton_types.h"
#include "tools/common/utils.h"

#include "third_party/stb/stb_image.h"
#include "third_party/stb/stb_image_write.h"

namespace {

inline constexpr int kWidth = 1280;
inline constexpr int kHeight = 720;
inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kDegToRad = kPi / 180.0f;

// ── 场景/机位（全部硬编码）────────────────────────────────────────────────

enum class SceneKind { kGroundMirror, kWater, kSsrMirror };

struct CaseDef {
    const char* name;
    SceneKind kind;
    float phi_deg;
    float theta_deg;
    float R;
    jpov::Vec3f target = {0.0f, 0.0f, 0.0f};
    float fov_deg = 60.0f;
    float near_plane = 0.05f;
    float far_plane = 3000.0f;
    float env_scale = 1.0f;
};

struct View {
    float phi = 0.0f;
    float theta = 0.0f;
    float R = 10.0f;
};

jpov::Vec3f ViewPosition(const View& v) {
    const float cosp = std::cos(v.phi);
    const float sint = std::sin(v.theta);
    const float cost = std::cos(v.theta);
    return {v.R * cosp * sint, v.R * std::sin(v.phi), v.R * cosp * cost};
}

const CaseDef kCases[] = {
    // 镜面地板（原场景 1）：掠视 / 俯视 / 近看树。
    {"ground_mirror_graze",   SceneKind::kGroundMirror, 12.0f, 34.0f, 45.0f},
    {"ground_mirror_topdown", SceneKind::kGroundMirror, 63.0f, 34.0f, 40.0f},
    {"tree_mirror",           SceneKind::kGroundMirror, 11.5f, 34.0f, 12.0f},
    // 海面（原场景 4）：近场 / 远场 / 掠视 / 俯视 / 帆船机位。
    {"water_near_45deg_5m",     SceneKind::kWater, 45.0f, 34.0f,
     5.0f / std::sin(45.0f * kDegToRad)},
    {"water_far_25deg_20m",     SceneKind::kWater, 25.0f, 34.0f, 20.0f},
    {"water_graze_10deg_18m",   SceneKind::kWater, 10.0f, 34.0f, 18.0f},
    {"water_topdown_60deg_40m", SceneKind::kWater, 60.0f, 34.0f, 40.0f},
    {"water_ship_20deg_25m",    SceneKind::kWater, 20.0f, 34.0f, 25.0f},
    // SSR Mirror release demo（四段地面 + 道具/树/蓝人），截图中机位：
    // pos (-26.5629272, 8.9114404, -15.135931) → target (0, 1, -1)，fov 45。
    {"ssr_mirror_demo_view", SceneKind::kSsrMirror, 14.7310877f, -118.0204644f,
     31.1127713f, {0.0f, 1.0f, -1.0f}, 45.0f, 0.1f, 1000.0f, 0.6f},
};

// ── 统一的 SSR 测试配置 ──────────────────────────────────────────────────
//
// 实心镜面与水皮共用**同一个** jpov::SsrConfig 对象。基础取水皮默认值
// （水面需要的补洞/离群滤波默认开），再把实心原来的两处差异对齐：
//   · roughness_cutoff=0.60：实心原值；水皮 query rough 恒 0，不会触发跳过；
//   · backface_use_ssr=true：仅实心合成消费，水皮链路忽略该字段。
// hint 打开且固定为四色状态档（本工具唯一要看的东西）。
jpov::SsrConfig DefaultSsrTestConfig() {
    jpov::SsrConfig c = jpov::DefaultWaterSsrConfig();
    c.enabled = true;
    c.resolution_scale = 0.5f;
    c.max_distance_m = 1000.0f;
    c.max_ray_pixels = 220;
    c.roughness_cutoff = 0.60f;
    c.roughness_to_lod = 8.0f;
    c.filter_hole_fill = true;
    c.filter_outlier_clamp = true;
    c.filter_atrous = false;
    c.backface_use_ssr = true;
    c.backface_dim = 1.0f;
    c.hint_enabled = true;
    c.hint_debug = 1;
    return c;
}

bool ParseFloatStrict(const std::string& text, float* out) {
    if (text.empty()) {
        return false;
    }
    char* end = nullptr;
    const float v = std::strtof(text.c_str(), &end);
    if (end == nullptr || *end != '\0') {
        return false;
    }
    *out = v;
    return true;
}

bool ParseIntStrict(const std::string& text, int* out) {
    if (text.empty()) {
        return false;
    }
    char* end = nullptr;
    const long v = std::strtol(text.c_str(), &end, 10);
    if (end == nullptr || *end != '\0') {
        return false;
    }
    *out = static_cast<int>(v);
    return true;
}

bool ParseBoolStrict(const std::string& text, bool* out) {
    if (text == "1" || text == "true" || text == "on") {
        *out = true;
        return true;
    }
    if (text == "0" || text == "false" || text == "off") {
        *out = false;
        return true;
    }
    return false;
}

template <typename T>
struct SsrField {
    const char* name;
    T jpov::SsrConfig::* member;
};

const SsrField<float> kFloatFields[] = {
    {"resolution_scale",        &jpov::SsrConfig::resolution_scale},
    {"thickness_pixels",        &jpov::SsrConfig::thickness_pixels},
    {"min_thickness_m",         &jpov::SsrConfig::min_thickness_m},
    {"max_distance_m",          &jpov::SsrConfig::max_distance_m},
    {"roughness_cutoff",        &jpov::SsrConfig::roughness_cutoff},
    {"roughness_to_lod",        &jpov::SsrConfig::roughness_to_lod},
    {"slab_min_thickness",      &jpov::SsrConfig::slab_min_thickness},
    {"slab_gate_rel",           &jpov::SsrConfig::slab_gate_rel},
    {"slab_gate_cos",           &jpov::SsrConfig::slab_gate_cos},
    {"grazing_fade_start",      &jpov::SsrConfig::grazing_fade_start},
    {"grazing_fade_end",        &jpov::SsrConfig::grazing_fade_end},
    {"fade_budget_pixels",      &jpov::SsrConfig::fade_budget_pixels},
    {"fade_edge_pixels",        &jpov::SsrConfig::fade_edge_pixels},
    {"fade_hit_edge_pixels",    &jpov::SsrConfig::fade_hit_edge_pixels},
    {"filter_clamp_sigma",      &jpov::SsrConfig::filter_clamp_sigma},
    {"backface_dim",            &jpov::SsrConfig::backface_dim},
    {"upsample_depth_tolerance",&jpov::SsrConfig::upsample_depth_tolerance},
    {"upsample_hard_cut",       &jpov::SsrConfig::upsample_hard_cut},
    {"upsample_weight_floor",   &jpov::SsrConfig::upsample_weight_floor},
    {"ao",                      &jpov::SsrConfig::ao},
};

const SsrField<int> kIntFields[] = {
    {"max_ray_pixels",           &jpov::SsrConfig::max_ray_pixels},
    {"tile_size",                &jpov::SsrConfig::tile_size},
    {"filter_atrous_iterations", &jpov::SsrConfig::filter_atrous_iterations},
    {"normal_polish_mode",       &jpov::SsrConfig::normal_polish_mode},
    {"normal_polish_iterations", &jpov::SsrConfig::normal_polish_iterations},
};

const SsrField<bool> kBoolFields[] = {
    {"enabled",                  &jpov::SsrConfig::enabled},
    {"filter_hole_fill",         &jpov::SsrConfig::filter_hole_fill},
    {"filter_outlier_clamp",     &jpov::SsrConfig::filter_outlier_clamp},
    {"filter_atrous",            &jpov::SsrConfig::filter_atrous},
    {"backface_use_ssr",         &jpov::SsrConfig::backface_use_ssr},
    {"hint_enabled",             &jpov::SsrConfig::hint_enabled},
};

// 返回 false = 未知 key 或值非法（调用方打印错误并退出）。
bool ApplySsrOverride(jpov::SsrConfig* c, const std::string& key,
                      const std::string& value) {
    for (const SsrField<float>& f : kFloatFields) {
        if (key == f.name) {
            float v = 0.0f;
            if (!ParseFloatStrict(value, &v)) {
                return false;
            }
            c->*f.member = v;
            return true;
        }
    }
    for (const SsrField<int>& f : kIntFields) {
        if (key == f.name) {
            int v = 0;
            if (!ParseIntStrict(value, &v)) {
                return false;
            }
            c->*f.member = v;
            return true;
        }
    }
    for (const SsrField<bool>& f : kBoolFields) {
        if (key == f.name) {
            bool v = false;
            if (!ParseBoolStrict(value, &v)) {
                return false;
            }
            c->*f.member = v;
            return true;
        }
    }
    return false;
}

// ── 计数与报告 ────────────────────────────────────────────────────────────
//
// 状态色（见 src/ssr/ssr_hint_debug_glsl.h）：
//   绿 = 窗口内命中；橙 = 窗口外命中；蓝 = 有窗口未命中；红 = 无窗口；
//   灰 = 没有有效 Q（不计入四色）。
// 按 HSV 色相分类（容忍 A / tonemap 的亮度变化）：橙 18–55°、红 <15°/≥345°、
// 绿 85–160°、蓝 195–265°；灰阶/过暗/低饱和不计入四色。

struct StateCounts {
    int green = 0;
    int red = 0;
    int blue = 0;
    int orange = 0;
    int fb_gtmiss = 0;   // 高分 GT 不命中、低分 fallback 反而命中（紫红 state 6）
    int colored() const { return green + red + blue + orange + fb_gtmiss; }
};

StateCounts MaskAndCountOrangeStatePng(const std::string& state_path,
                                       const std::string& mask_path) {
    int w = 0;
    int h = 0;
    int comp = 0;
    unsigned char* px = stbi_load(state_path.c_str(), &w, &h, &comp, 3);
    CHECK(px != nullptr) << "读取状态图失败: " << state_path;

    // 水皮状态图里非水面像素仍是正常场景（天空/帆船），不能参与四色统计：
    // 用 water debug 6（纯红覆盖水面）生成 mask，把非水面像素清成黑色后再统计/落盘。
    if (!mask_path.empty()) {
        int mw = 0;
        int mh = 0;
        int mcomp = 0;
        unsigned char* mp = stbi_load(mask_path.c_str(), &mw, &mh, &mcomp, 3);
        CHECK(mp != nullptr) << "读取水面 mask 失败: " << mask_path;
        CHECK_EQ(mw, w);
        CHECK_EQ(mh, h);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t i = (static_cast<size_t>(y) * w + x) * 3;
                const float mr = static_cast<float>(mp[i + 0]) / 255.0f;
                const float mg = static_cast<float>(mp[i + 1]) / 255.0f;
                const float mb = static_cast<float>(mp[i + 2]) / 255.0f;
                const bool water = mr > 0.55f && mg < 0.20f && mb < 0.20f;
                if (!water) {
                    px[i + 0] = 0;
                    px[i + 1] = 0;
                    px[i + 2] = 0;
                }
            }
        }
        stbi_image_free(mp);
        CHECK(stbi_write_png(state_path.c_str(), w, h, 3, px, w * 3) != 0)
            << "写清理后的状态图失败: " << state_path;
    }

    StateCounts c;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const unsigned char* p = px + (static_cast<size_t>(y) * w + x) * 3;
            const float r = static_cast<float>(p[0]) / 255.0f;
            const float g = static_cast<float>(p[1]) / 255.0f;
            const float b = static_cast<float>(p[2]) / 255.0f;
            const float mx = std::max(r, std::max(g, b));
            const float mn = std::min(r, std::min(g, b));
            const float d = mx - mn;
            if (mx < 0.03f || d < 1.0e-4f) {
                continue;
            }
            const float sat = d / mx;
            if (sat < 0.30f) {
                continue;
            }
            float hue = 0.0f;
            if (mx == r) {
                hue = std::fmod((g - b) / d + 6.0f, 6.0f);
            } else if (mx == g) {
                hue = (b - r) / d + 2.0f;
            } else {
                hue = (r - g) / d + 4.0f;
            }
            hue *= 60.0f;
            if (hue >= 18.0f && hue < 55.0f) {
                ++c.orange;
            } else if (hue < 15.0f || hue >= 345.0f) {
                ++c.red;
            } else if (hue >= 85.0f && hue < 160.0f) {
                ++c.green;
            } else if (hue >= 195.0f && hue < 265.0f) {
                ++c.blue;
            } else if (hue >= 270.0f && hue < 340.0f) {
                ++c.fb_gtmiss;
            }
        }
    }
    stbi_image_free(px);
    return c;
}

// ── 独立 App（只做这两套固定场景的渲染）────────────────────────────────

jpov::MeshData MakeGroundQuad(float half_x, float half_z) {
    jpov::MeshData mesh;
    mesh.flags = static_cast<jpov::MeshVertexFlags>(
        static_cast<uint8_t>(jpov::MeshVertexFlags::kPosition) |
        static_cast<uint8_t>(jpov::MeshVertexFlags::kNormal));
    mesh.positions = {{-half_x, 0.0f, half_z},  {half_x, 0.0f, half_z},
                      {half_x, 0.0f, -half_z},  {-half_x, 0.0f, -half_z}};
    mesh.normals = {{0.0f, 1.0f, 0.0f},
                    {0.0f, 1.0f, 0.0f},
                    {0.0f, 1.0f, 0.0f},
                    {0.0f, 1.0f, 0.0f}};
    mesh.indices = {0, 1, 2, 0, 2, 3};
    mesh.Validate();
    return mesh;
}

jpov::PBRMaterial SolidColorMR(float r, float g, float b, float metallic,
                               float roughness) {
    return jpov::PBRMaterial::SolidColorMR({r, g, b, 1.0f}, metallic, roughness);
}

jpov::Vec3f DirFromAngles(float elev_deg, float azim_deg) {
    const float elev = elev_deg * kDegToRad;
    const float azim = azim_deg * kDegToRad;
    const float ce = std::cos(elev);
    return {ce * std::sin(azim), std::sin(elev), ce * std::cos(azim)};
}

struct ClutterBox {
    jpov::Vec3f center;
    jpov::Vec3f front;
    float scale = 1.0f;
};

enum class RenderMode { kState, kBeauty, kBeautyHintOff, kHintSample };

class SsrOrangeApp : public JPOV {
public:
    using JPOV::JPOV;

    RenderMode render_mode_ = RenderMode::kState;

    // 统一的 SSR 测试配置（由 main 注入；实心/水皮共用）。
    jpov::SsrConfig test_ssr_;

    bool water_scene_ = false;
    bool mirror_scene_ = false;
    bool water_mask_pass_ = false;   // true = water debug 6（纯红水面 mask）
    View view_;
    jpov::Vec3f camera_target_ = {0.0f, 0.0f, 0.0f};
    float camera_fov_ = 60.0f;
    float camera_near_ = 0.05f;
    float camera_far_ = 3000.0f;
    float env_scale_ = 1.0f;
    float sun_elev_deg_ = 35.0f;
    float sun_azim_deg_ = 60.0f;
    float turbidity_ = 2.0f;

    void InstallScene() {
        ground_mesh_ = RegisterMesh(MakeGroundQuad(/*half_x=*/20.0f, /*half_z=*/20.0f));
        floor_segment_mesh_ = RegisterMesh(MakeGroundQuad(/*half_x=*/2.5f, /*half_z=*/10.0f));
        box_mesh_ = RegisterMesh(
            jpov::MeshData::MakeBox(0.5f, 0.5f, 0.5f));
        prop_box_mesh_ = RegisterMesh(
            jpov::MeshData::MakeBox(0.45f, 0.45f, 0.45f));
        pillar_mesh_ = RegisterMesh(
            jpov::MeshData::MakeBox(0.6f, 6.0f, 0.6f));
        trunk_mesh_ = RegisterMesh(
            jpov::MeshData::MakeBox(0.22f, 1.9f, 0.22f));
        canopy_mesh_ = RegisterMesh(
            jpov::MeshData::MakeBox(1.5f, 1.4f, 1.5f));
        hull_mesh_ = RegisterMesh(
            jpov::MeshData::MakeBox(9.0f, 2.0f, 2.5f));
        mast_mesh_ = RegisterMesh(
            jpov::MeshData::MakeBox(0.18f, 10.0f, 0.18f));
        sail_mesh_ = RegisterMesh(
            jpov::MeshData::MakeBox(0.08f, 4.0f, 4.0f));

        mat_mirror_ = SolidColorMR(0.90f, 0.90f, 0.90f, 1.0f, 0.02f);
        mat_clutter_ = SolidColorMR(0.55f, 0.52f, 0.48f, 0.0f, 0.6f);
        mat_tree_ = SolidColorMR(0.32f, 0.24f, 0.14f, 0.0f, 0.75f);
        mat_seabed_ = SolidColorMR(0.62f, 0.56f, 0.44f, 0.0f, 0.9f);
        mat_pillar_ = SolidColorMR(0.72f, 0.70f, 0.66f, 0.0f, 0.9f);
        mat_ship_ = SolidColorMR(0.38f, 0.30f, 0.22f, 0.0f, 0.65f);
        mat_sail_ = SolidColorMR(0.78f, 0.76f, 0.70f, 0.0f, 0.85f);
        mat_prop_ = SolidColorMR(0.62f, 0.62f, 0.62f, 0.0f, 0.55f);
        mirror_floors_[0] = SolidColorMR(0.56f, 0.56f, 0.56f, 1.0f, 0.02f);
        mirror_floors_[1] = SolidColorMR(0.56f, 0.56f, 0.56f, 1.0f, 0.30f);
        mirror_floors_[2] = SolidColorMR(0.56f, 0.56f, 0.56f, 0.0f, 0.20f);
        mirror_floors_[3] = SolidColorMR(0.56f, 0.56f, 0.56f, 0.0f, 0.85f);

        BuildClutter();
        LoadMirrorActors();

        jpov::water::WaterConfig wc;
        wc.SetWind(8.0f, 34.0f * kDegToRad);
        wc.fetch_km = 250.0f;
        wc.duration_h = std::numeric_limits<float>::infinity();
        wc.swell.height_m = 0.0f;
        wc.swell.period_s = 9.5f;
        wc.sigma_a = {0.50f, 0.054f, 0.014f};
        wc.sigma_s = 0.04f;
        wc.phase_g = 0.35f;
        wc.depth_m = 3.5f;
        wc.level_y = 0.0f;
        wc.ior = 1.333f;
        jpov::water::WaterQuality quality;
        jpov::water::BuildWater(wc, quality, &water_waves_, &water_readout_);
        water_cfg_ = wc;
    }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        (void)input;
        (void)winfo;
        cmds->camera.fbo_3d_width_ = kWidth;
        cmds->camera.fbo_3d_height_ = kHeight;
        const jpov::Vec3f rel = ViewPosition(view_);
        cmds->camera.position = {camera_target_.x() + rel.x(),
                                 camera_target_.y() + rel.y(),
                                 camera_target_.z() + rel.z()};
        cmds->camera.target = camera_target_;
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = camera_fov_;
        cmds->camera.near = camera_near_;
        cmds->camera.far = camera_far_;

        const jpov::Vec3f sun_dir = DirFromAngles(sun_elev_deg_, sun_azim_deg_);
        const jpov::Vec3f moon_dir = {-sun_dir.x(), -sun_dir.y(), -sun_dir.z()};
        const jpov::SkyCommand sky = jpov::CreateDefaultSkyCommand(
            turbidity_, jpov::Color{1.0f, 1.0f, 1.0f, 1.0f}, sun_dir, moon_dir);
        cmds->sky = sky;
        cmds->sun = jpov::DirectionalLight{
            {-sun_dir.x(), -sun_dir.y(), -sun_dir.z()},
            sky.SunDirectionalColor(), sky.SunDirectionalIntensity()};
        cmds->ambient = jpov::AmbientLight{
            .color = sky.AmbientColor(),
            .intensity = sky.AmbientIntensity(),
        };
        cmds->tone_mapping = true;
        cmds->exposure = water_scene_ ? 0.6f : 1.0f;
        cmds->env_specular = jpov::EnvSpecular{env_scale_};

        if (!water_scene_) {
            if (mirror_scene_) {
                DrawSsrMirrorScene(cmds);
            } else {
                DrawGroundScene(cmds);
            }
            jpov::SsrConfig sc = test_ssr_;
            if (render_mode_ == RenderMode::kState) {
                sc.debug_coverage = 3;   // 直出 SSR 辐亮度（状态色 × A）
                sc.hint_debug = 1;
            } else if (render_mode_ == RenderMode::kBeauty) {
                sc.debug_coverage = 0;
                sc.hint_debug = 0;
                sc.hint_enabled = true;
            } else if (render_mode_ == RenderMode::kBeautyHintOff) {
                sc.debug_coverage = 0;
                sc.hint_debug = 0;
                sc.hint_enabled = false;
            } else {
                sc.debug_coverage = 0;
                sc.hint_enabled = true;
                sc.hint_debug = 5;
                sc.hint_debug_ratio = 50;
                sc.hint_debug_state = 5;
            }
            cmds->ssr = sc;
        } else {
            DrawWaterScene(cmds);
        }
    }

private:
    void DrawGroundScene(jpov::RenderCommandList* cmds) const {
        cmds->DrawObject3D(ground_mesh_, mat_mirror_,
                           /*center*/ {0.0f, 0.0f, 0.0f},
                           /*up*/ {0.0f, 1.0f, 0.0f},
                           /*front*/ {0.0f, 0.0f, 1.0f},
                           /*scale*/ 5.0f, /*highlight*/ false, /*picking_id*/ 0,
                           /*wind*/ std::nullopt, /*ssr_reflector*/ true);
        for (const ClutterBox& c : clutter_) {
            cmds->DrawObject3D(box_mesh_, mat_clutter_, c.center,
                               {0.0f, 1.0f, 0.0f}, c.front, c.scale);
        }
        // 方块树（替代原 demo 的橡树 glb）：树干 + 树冠两层，落在原橡树机位。
        const jpov::Vec3f tree_center{3.2f, 0.0f, -0.6f};
        cmds->DrawObject3D(trunk_mesh_, mat_tree_,
                           {tree_center.x(), 1.9f, tree_center.z()},
                           {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f});
        cmds->DrawObject3D(canopy_mesh_, mat_tree_,
                           {tree_center.x(), 4.6f, tree_center.z()},
                           {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f});
        cmds->DrawObject3D(canopy_mesh_, mat_tree_,
                           {tree_center.x() + 0.3f, 6.6f, tree_center.z() - 0.2f},
                           {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 0.7f);
    }

    void DrawSsrMirrorScene(jpov::RenderCommandList* cmds) const {
        for (int i = 0; i < 4; ++i) {
            const jpov::Vec3f center{(static_cast<float>(i) - 1.5f) * 5.0f,
                                     0.0f, 0.0f};
            cmds->DrawObject3D(floor_segment_mesh_, mirror_floors_[i], center,
                               {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, 1.0f,
                               false, 0, std::nullopt, /*ssr_reflector*/ true);
        }
        for (int i = 0; i < 4; ++i) {
            const float x = -9.0f + static_cast<float>(i) * 6.0f;
            cmds->DrawObject3D(prop_box_mesh_, mat_prop_, {x, 0.45f, -2.6f},
                               {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, 1.0f);
        }
        // 蓝人（蒙皮）：单实例 identity pose，位置/缩放同 release demo。
        if (person_mesh_ != 0 && person_skeleton_id_ != 0) {
            jpov::SkinnedInstanceState inst;
            inst.transform.center = {-7.4f, -person_scale_ * person_min_y_ + 0.02f,
                                     1.4f};
            inst.transform.up = {0.0f, 1.0f, 0.0f};
            inst.transform.front = {0.0f, 0.0f, 1.0f};
            inst.transform.scale = person_scale_;
            inst.pose_a = 0;
            inst.pose_b = 0;
            inst.ratio = 0.0f;
            cmds->DrawMeshWithSkeleton(person_mesh_, person_skeleton_id_,
                                       person_material_, {inst});
        }
        // 柳树（含 alpha-cutout 叶片）：位置/落地偏置同 release demo。
        if (!tree_gltf_.empty()) {
            const jpov::Vec3f center{-1.1f,
                                     -tree_scale_ * tree_min_y_ - 0.70f,
                                     -3.2f};
            cmds->DrawGltfObject(tree_gltf_, center, {0.0f, 1.0f, 0.0f},
                                 {0.0f, 0.0f, 1.0f}, tree_scale_);
        }
    }

    void DrawWaterScene(jpov::RenderCommandList* cmds) const {
        const float bed_y = water_cfg_.level_y - water_cfg_.depth_m;
        cmds->DrawObject3D(pillar_mesh_, mat_pillar_,
                           {-6.0f, bed_y + 6.0f, -6.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, 1.0f);
        cmds->DrawObject3D(ground_mesh_, mat_seabed_,
                           {0.0f, bed_y, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, 5.0f);

        // 帆船剪影（替代原 dutch_ship.glb）：船体 + 双桅 + 方帆，位置沿原船方位。
        const jpov::Vec3f ship_dir{-0.5547f, 0.0f, -0.8321f};
        const jpov::Vec3f ship_center{ship_dir.x() * 72.0f, 0.4f,
                                      ship_dir.z() * 72.0f};
        cmds->DrawObject3D(hull_mesh_, mat_ship_, ship_center,
                           {0.0f, 1.0f, 0.0f}, ship_dir, 1.0f);
        for (int i = 0; i < 2; ++i) {
            const float offset = (i == 0) ? -4.0f : 4.0f;
            const jpov::Vec3f mast_center{
                ship_center.x() + ship_dir.x() * offset, 12.4f,
                ship_center.z() + ship_dir.z() * offset};
            cmds->DrawObject3D(mast_mesh_, mat_ship_, mast_center,
                               {0.0f, 1.0f, 0.0f}, ship_dir, 1.0f);
            cmds->DrawObject3D(sail_mesh_, mat_sail_,
                               {mast_center.x(), 13.0f, mast_center.z()},
                               {0.0f, 1.0f, 0.0f}, ship_dir, 1.0f);
        }

        jpov::WaterCommand w;
        w.level_y = water_cfg_.level_y;
        w.skin = true;
        w.ior = water_cfg_.ior;
        w.time_s = 7.0;                    // 冻结时刻：差异只来自 SSR
        w.depth_m = water_cfg_.depth_m;
        w.medium.enabled = true;
        w.medium.sigma_a = water_cfg_.sigma_a;
        w.medium.sigma_s = {water_cfg_.sigma_s, water_cfg_.sigma_s,
                            water_cfg_.sigma_s};
        w.medium.phase_g = water_cfg_.phase_g;
        w.waves = water_waves_;
        w.waves.v2 = true;
        w.waves.v2_sample_count = 4;
        w.waves.v2_truncate_px_main = 0.0f;
        w.waves.v2_truncate_px_detail = 1.0f;
        w.waves.v2_env_lod = true;
        w.waves.v2_m1 = true;
        w.waves.v2_m2 = true;
        w.waves.v2_m3 = false;
        w.waves.debug = water_mask_pass_ ? 6 : 21;
        w.ssr = test_ssr_;
        w.ssr_normal_truncate_main_px = 1.0f;
        w.ssr_normal_truncate_detail_px = 1.0f;
        w.ssr_clamp_normal_above_horizon = true;
        w.ssr_streak = true;
        cmds->water = w;
    }

    std::string FindFirstAsset(const char* const* candidates, int count) const {
        for (int i = 0; i < count; ++i) {
            const std::string p = jpov::ResolveResourcePath(candidates[i]);
            if (FILE* f = std::fopen(p.c_str(), "rb")) {
                std::fclose(f);
                return p;
            }
        }
        return std::string();
    }

    void LoadMirrorActors() {
        const char* const person_candidates[] = {
            "assets/mixamo_male.glb",
            "tools/jpov/assets/models/characters/mixamo_male.glb",
        };
        const std::string person_path = FindFirstAsset(
            person_candidates, static_cast<int>(sizeof(person_candidates) /
                                                sizeof(person_candidates[0])));
        CHECK(!person_path.empty())
            << "找不到 mixamo_male.glb（运行 build_jpov_ssr_orange_viewer.sh "
               "拷贝 assets/，或从仓库根目录运行）";
        person_gltf_ = LoadGltf(person_path);
        CHECK(!person_gltf_.empty() && person_gltf_.bounds_valid)
            << "加载蓝人失败: " << person_path;
        const float asset_h =
            person_gltf_.bounds_max[1] - person_gltf_.bounds_min[1];
        CHECK_GT(asset_h, 1.0e-6f);
        person_scale_ = 1.80f / asset_h;
        person_min_y_ = person_gltf_.bounds_min[1];
        person_mesh_ = person_gltf_.primitives[0].mesh_id;
        person_material_ = person_gltf_.primitives[0].material;
        std::vector<jpov::SkeletonType> skins;
        CHECK(jpov::LoadGltfSkeleton(person_path, &skins) && !skins.empty())
            << "LoadGltfSkeleton 失败: " << person_path;
        jpov::SkeletonType type = skins[0];
        type.Validate();
        person_skeleton_id_ = RegisterSkeleton(
            type, {jpov::SkeletonPose::Identity(type.bone_count())});

        const char* const tree_candidates[] = {
            "assets/willow_small.glb",
            "tools/jpov/legacy/vegetation/samples/willow_small_tex.glb",
        };
        const std::string tree_path = FindFirstAsset(
            tree_candidates, static_cast<int>(sizeof(tree_candidates) /
                                              sizeof(tree_candidates[0])));
        CHECK(!tree_path.empty())
            << "找不到 willow_small.glb（运行 build_jpov_ssr_orange_viewer.sh "
               "拷贝 assets/，或从仓库根目录运行）";
        tree_gltf_ = LoadGltf(tree_path);
        CHECK(!tree_gltf_.empty()) << "加载柳树失败: " << tree_path;
        if (tree_gltf_.bounds_valid) {
            const float h = tree_gltf_.bounds_max[1] - tree_gltf_.bounds_min[1];
            if (h > 1.0e-6f) {
                tree_scale_ = 5.4f / h;
                tree_min_y_ = tree_gltf_.bounds_min[1];
            }
        }
    }

    void BuildClutter() {
        clutter_.clear();
        uint32_t s = 20261030u;
        auto rnd = [&s]() {
            s ^= s << 13;
            s ^= s >> 17;
            s ^= s << 5;
            return static_cast<float>(s & 0xFFFFFFu) /
                   static_cast<float>(0x1000000u);
        };
        for (int i = 0; i < 24; ++i) {
            const float ang = rnd() * 6.2831853f;
            const float r = 5.0f + rnd() * 25.0f;
            const float sc = 0.5f + rnd() * 3.0f;
            const float yaw = rnd() * 6.2831853f;
            ClutterBox c;
            c.center = {r * std::cos(ang), 0.5f * sc, r * std::sin(ang)};
            c.front = {std::sin(yaw), 0.0f, std::cos(yaw)};
            c.scale = sc;
            clutter_.push_back(c);
        }
    }

    uint32_t ground_mesh_ = 0;
    uint32_t floor_segment_mesh_ = 0;
    uint32_t box_mesh_ = 0;
    uint32_t prop_box_mesh_ = 0;
    uint32_t pillar_mesh_ = 0;
    uint32_t trunk_mesh_ = 0;
    uint32_t canopy_mesh_ = 0;
    uint32_t hull_mesh_ = 0;
    uint32_t mast_mesh_ = 0;
    uint32_t sail_mesh_ = 0;

    jpov::PBRMaterial mat_mirror_;
    jpov::PBRMaterial mat_clutter_;
    jpov::PBRMaterial mat_tree_;
    jpov::PBRMaterial mat_seabed_;
    jpov::PBRMaterial mat_pillar_;
    jpov::PBRMaterial mat_ship_;
    jpov::PBRMaterial mat_sail_;
    jpov::PBRMaterial mat_prop_;
    jpov::PBRMaterial mirror_floors_[4];

    std::vector<ClutterBox> clutter_;

    jpov::GltfObject person_gltf_;
    uint32_t person_mesh_ = 0;
    uint32_t person_skeleton_id_ = 0;
    jpov::PBRMaterial person_material_;
    float person_scale_ = 1.0f;
    float person_min_y_ = 0.0f;

    jpov::GltfObject tree_gltf_;
    float tree_scale_ = 1.0f;
    float tree_min_y_ = 0.0f;

    jpov::water::WaterConfig water_cfg_;
    jpov::WaterWaves water_waves_;
    jpov::water::WaterReadout water_readout_;
};

std::string DescribeSsrConfig(const jpov::SsrConfig& c) {
    std::string out;
    char line[256];
    std::snprintf(line, sizeof(line),
                  "enabled=%d resolution_scale=%.4f thickness_pixels=%.3f "
                  "min_thickness_m=%.6f max_distance_m=%.1f max_ray_pixels=%d\n",
                  c.enabled ? 1 : 0, c.resolution_scale, c.thickness_pixels,
                  c.min_thickness_m, c.max_distance_m, c.max_ray_pixels);
    out += line;
    std::snprintf(line, sizeof(line),
                  "roughness_cutoff=%.3f roughness_to_lod=%.3f "
                  "slab_min_thickness=%.4f slab_gate_rel=%.4f slab_gate_cos=%.4f\n",
                  c.roughness_cutoff, c.roughness_to_lod, c.slab_min_thickness,
                  c.slab_gate_rel, c.slab_gate_cos);
    out += line;
    std::snprintf(line, sizeof(line),
                  "grazing_fade_start=%.3f grazing_fade_end=%.3f "
                  "fade_budget_pixels=%.2f fade_edge_pixels=%.2f "
                  "fade_hit_edge_pixels=%.2f\n",
                  c.grazing_fade_start, c.grazing_fade_end,
                  c.fade_budget_pixels, c.fade_edge_pixels,
                  c.fade_hit_edge_pixels);
    out += line;
    std::snprintf(line, sizeof(line),
                  "filter_hole_fill=%d filter_outlier_clamp=%d filter_atrous=%d "
                  "filter_atrous_iterations=%d filter_clamp_sigma=%.3f "
                  "backface_use_ssr=%d backface_dim=%.3f\n",
                  c.filter_hole_fill ? 1 : 0, c.filter_outlier_clamp ? 1 : 0,
                  c.filter_atrous ? 1 : 0, c.filter_atrous_iterations,
                  c.filter_clamp_sigma, c.backface_use_ssr ? 1 : 0,
                  c.backface_dim);
    out += line;
    std::snprintf(line, sizeof(line),
                  "upsample_depth_tolerance=%.4f upsample_hard_cut=%.4f "
                  "upsample_weight_floor=%.6f tile_size=%d ao=%.3f "
                  "normal_polish_mode=%d normal_polish_iterations=%d "
                  "hint_enabled=%d hint_debug=%d\n",
                  c.upsample_depth_tolerance, c.upsample_hard_cut,
                  c.upsample_weight_floor, c.tile_size, c.ao,
                  c.normal_polish_mode, c.normal_polish_iterations,
                  c.hint_enabled ? 1 : 0, c.hint_debug);
    out += line;
    return out;
}

struct Row {
    std::string name;
    StateCounts counts;
};

void SetupCaseScene(SsrOrangeApp* app, const CaseDef& c);

int RunCapture(const std::string& out_dir, const jpov::SsrConfig& test_ssr) {
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);
    CHECK(!ec) << "创建输出目录失败: " << out_dir << " (" << ec.message() << ")";

    JPOV::Config cfg;
    cfg.title = "JPOV — SSR hint 橙色像素测试工具";
    cfg.width = kWidth;
    cfg.height = kHeight;
    cfg.headless = true;

    SsrOrangeApp app(cfg);
    app.test_ssr_ = test_ssr;
    app.Init();
    app.InstallScene();

    jpov::WindowInfo winfo;
    winfo.width = kWidth;
    winfo.height = kHeight;
    jpov::InputSnapshot input{};

    std::vector<Row> rows;
    for (const CaseDef& c : kCases) {
        app.render_mode_ = RenderMode::kState;
        SetupCaseScene(&app, c);

        const std::string path = out_dir + "/" + c.name + ".png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
        std::string mask_path;
        if (app.water_scene_) {
            mask_path = out_dir + "/" + c.name + "_mask.png";
            app.water_mask_pass_ = true;
            app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo,
                        mask_path.c_str());
            app.water_mask_pass_ = false;
        }
        Row row;
        row.name = c.name;
        row.counts = MaskAndCountOrangeStatePng(path, mask_path);
        if (!mask_path.empty()) {
            std::error_code rm_ec;
            std::filesystem::remove(mask_path, rm_ec);
        }
        rows.push_back(row);
        LOG(INFO) << "ssr orange " << c.name << " -> " << path;
    }

    std::string report;
    char line[256];
    std::snprintf(line, sizeof(line),
                  "%-26s %9s %9s %9s %9s %9s %9s %9s %9s\n",
                  "case", "green", "red", "blue", "orange", "fb_gtmiss",
                  "colored", "orange%", "orange/frame%");
    report += line;
    StateCounts total;
    int total_px = 0;
    for (const Row& r : rows) {
        const int colored = r.counts.colored();
        const int all = kWidth * kHeight;
        total.green += r.counts.green;
        total.red += r.counts.red;
        total.blue += r.counts.blue;
        total.orange += r.counts.orange;
        total.fb_gtmiss += r.counts.fb_gtmiss;
        total_px += all;
        std::snprintf(line, sizeof(line),
                      "%-26s %9d %9d %9d %9d %9d %9d %8.2f%% %8.3f%%\n",
                      r.name.c_str(), r.counts.green, r.counts.red,
                      r.counts.blue, r.counts.orange, r.counts.fb_gtmiss, colored,
                      colored > 0 ? 100.0 * r.counts.orange / colored : 0.0,
                      all > 0 ? 100.0 * r.counts.orange / all : 0.0);
        report += line;
    }
    const int total_colored = total.colored();
    std::snprintf(line, sizeof(line),
                  "%-26s %9d %9d %9d %9d %9d %9d %8.2f%% %8.3f%%\n",
                  "TOTAL", total.green, total.red, total.blue, total.orange,
                  total.fb_gtmiss, total_colored,
                  total_colored > 0 ? 100.0 * total.orange / total_colored : 0.0,
                  total_px > 0 ? 100.0 * total.orange / total_px : 0.0);
    report += line;

    const std::string report_path = out_dir + "/ssr_orange_report.txt";
    std::ofstream rf(report_path);
    CHECK(rf.good()) << "写报告失败: " << report_path;
    rf << report;
    rf.close();

    const std::string config_path = out_dir + "/ssr_orange_config.txt";
    std::ofstream cf(config_path);
    CHECK(cf.good()) << "写配置失败: " << config_path;
    cf << DescribeSsrConfig(test_ssr);
    cf.close();

    std::printf("%s", report.c_str());
    LOG(INFO) << "SSR orange report written to " << report_path;

    app.Finalize();
    return 0;
}

void SetupCaseScene(SsrOrangeApp* app, const CaseDef& c) {
    app->water_scene_ = (c.kind == SceneKind::kWater);
    app->mirror_scene_ = (c.kind == SceneKind::kSsrMirror);
    if (app->mirror_scene_) {
        app->sun_elev_deg_ = 34.0f;
        app->sun_azim_deg_ = 202.0f;
        app->turbidity_ = 2.5f;
    } else {
        app->sun_elev_deg_ = 35.0f;
        app->sun_azim_deg_ = app->water_scene_ ? 214.0f : 60.0f;
        app->turbidity_ = 2.0f;
    }
    app->camera_target_ = c.target;
    app->camera_fov_ = c.fov_deg;
    app->camera_near_ = c.near_plane;
    app->camera_far_ = c.far_plane;
    app->env_scale_ = c.env_scale;
    app->view_.phi = c.phi_deg * kDegToRad;
    app->view_.theta = c.theta_deg * kDegToRad;
    app->view_.R = c.R;
}

int RunVisualCapture(const std::string& out_dir, const jpov::SsrConfig& test_ssr) {
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);
    CHECK(!ec) << "创建输出目录失败: " << out_dir << " (" << ec.message() << ")";

    JPOV::Config cfg;
    cfg.title = "JPOV — SSR hint 视觉对照";
    cfg.width = kWidth;
    cfg.height = kHeight;
    cfg.headless = true;

    SsrOrangeApp app(cfg);
    app.test_ssr_ = test_ssr;
    app.Init();
    app.InstallScene();

    jpov::WindowInfo winfo;
    winfo.width = kWidth;
    winfo.height = kHeight;
    jpov::InputSnapshot input{};

    const char* const names[] = {"tree_mirror", "ssr_mirror_demo_view"};
    for (const char* name : names) {
        const CaseDef* chosen = nullptr;
        for (const CaseDef& c : kCases) {
            if (std::strcmp(c.name, name) == 0) {
                chosen = &c;
                break;
            }
        }
        CHECK(chosen != nullptr) << "找不到 case: " << name;
        SetupCaseScene(&app, *chosen);

        struct Variant { RenderMode mode; const char* suffix; };
        const Variant kVars[] = {
            {RenderMode::kBeauty, "_beauty.png"},
            {RenderMode::kBeautyHintOff, "_hint_off.png"},
            {RenderMode::kHintSample, "_hint_sample.png"},
        };
        for (const Variant& v : kVars) {
            app.render_mode_ = v.mode;
            const std::string path = out_dir + "/" + name + v.suffix;
            app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
            LOG(INFO) << "visual: " << path;
        }
    }
    app.Finalize();
    return 0;
}

void PrintUsage(const char* argv0) {
    std::printf(
        "用法: %s --out <out_dir> [--set key=value ...]\n"
        "       %s --visuals <out_dir>   # tree_mirror / ssr_mirror_demo_view 的\n"
        "                              # beauty / hint_off / hint_sample 对照图\n"
        "  --out <dir>       输出目录（橙色统计模式必填）\n"
        "  --set key=value  覆盖统一 SSR 测试配置（可重复），例如：\n"
        "                    --set max_ray_pixels=90 --set resolution_scale=0.25\n",
        argv0, argv0);
}

}  // namespace

int main(int argc, char** argv) {
    std::string out_dir;
    std::string visuals_dir;
    jpov::SsrConfig test_ssr = DefaultSsrTestConfig();

    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (std::strcmp(arg, "--out") == 0 && i + 1 < argc) {
            out_dir = argv[++i];
        } else if (std::strcmp(arg, "--visuals") == 0 && i + 1 < argc) {
            visuals_dir = argv[++i];
        } else if (std::strcmp(arg, "--set") == 0 && i + 1 < argc) {
            const std::string kv = argv[++i];
            const size_t eq = kv.find('=');
            if (eq == std::string::npos) {
                std::fprintf(stderr, "非法 --set（需要 key=value）: %s\n",
                             kv.c_str());
                return 1;
            }
            const std::string key = kv.substr(0, eq);
            const std::string value = kv.substr(eq + 1);
            if (!ApplySsrOverride(&test_ssr, key, value)) {
                std::fprintf(stderr, "未知参数或非法值: %s\n", kv.c_str());
                return 1;
            }
        } else if (std::strcmp(arg, "-h") == 0 ||
                   std::strcmp(arg, "--help") == 0) {
            PrintUsage(argv[0]);
            return 0;
        } else {
            std::fprintf(stderr, "未知参数: %s\n", arg);
            PrintUsage(argv[0]);
            return 1;
        }
    }
    if (!visuals_dir.empty()) {
        return RunVisualCapture(visuals_dir, test_ssr);
    }
    if (out_dir.empty()) {
        std::fprintf(stderr, "缺少 --out <out_dir>\n");
        PrintUsage(argv[0]);
        return 1;
    }
    return RunCapture(out_dir, test_ssr);
}
