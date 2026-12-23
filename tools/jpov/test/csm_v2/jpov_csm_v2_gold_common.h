// CSM V2 Part 2（逐级联剔除）gold test —— 共享场景与多尺度 shot 表
//
// 目的：Part 2 是 no-op 重构（剔除只跳过「对某级联完全不可见」的 caster），因此用
// 多尺度 gold 对拍：每个 shot = 一组 (cascade 配置, 视角, 太阳)，画面在剔除前后必须
// 逐像素一致。
//
// 场景（自包含，只依赖 primitives + 地面 quad，无外部模型资产）：
//   · 灰地面（casts_shadow=false，只接收）；
//   · 7 排立柱（10 / 30 / 80 / 200 / 500 / 1500 / 2800 m，几何与 csm viewer 同公式）；
//   · 近处一簇小方块（0.25 m，texel 尺寸剔除的靶子）；
//   · 一块跨多级联的长墙（400×10×2 m，大 AABB 的靶子）；
//   · 一把 instanced 小方柱（instanced 路径覆盖）；
//   · 相机身后/侧方的高柱（相机视锥外但影子会落进画面的 caster，防「误用相机视锥剔除」）。
//
// shot 表（不同尺度 / 不同分辨率 / 不同视角）：
//   near      —— first=24, N=4, res=2048（默认尺度，全部级联都有人）；
//   far       —— first=24, N=6, res=2048（覆盖到 5.8 km，远级联吃大物体）；
//   coarse    —— first=96, N=4, res=1024（大 texel，texel 尺寸剔除靶子多）；
//   smallres  —— first=24, N=5, res=1024；
//   topdown   —— 俯视机位（物体在级联盒里外分布更极端）。
//
// 本头文件被 generator 与 test 共用，保证两侧场景/光照/机位完全一致。

#ifndef JPOV_TEST_CSM_V2_JPOV_CSM_V2_GOLD_COMMON_H_
#define JPOV_TEST_CSM_V2_JPOV_CSM_V2_GOLD_COMMON_H_

#include <array>
#include <cmath>
#include <string>
#include <vector>

#include <glog/logging.h>

#include "tools/jpov/demo/skylight_scene.h"
#include "tools/jpov/demo/view_config.h"
#include "tools/jpov/include/jpov/jpov.h"

namespace jpov_csm_v2_gold {

inline constexpr float kPi = 3.14159265358979323846f;

// 与 csm viewer 同一套立柱公式（仅作为"有远近层次的大场景"生成器）。
inline constexpr int kPillarRows = 7;
inline constexpr int kPillarCols = 5;
inline constexpr std::array<float, kPillarRows> kPillarDistances = {
    10.0f, 30.0f, 80.0f, 200.0f, 500.0f, 1500.0f, 2800.0f};

inline float PillarBaseWidth(float distance_m) {
    return std::max(0.5f, 0.05f * distance_m);
}
inline float PillarHeight(float distance_m) {
    return std::max(2.0f, 2.5f * PillarBaseWidth(distance_m));
}

// 一个 shot 的完整自变量（写死，保证 generator/test 一致）。
struct Shot {
    const char* name;
    float first_distance;
    int cascade_count;
    int resolution;
    float fade_fraction;
    float view_r;
    float view_phi_deg;
    float view_theta_deg;
    float sun_elev_deg;
    float sun_azim_deg;
};

inline const Shot kShots[] = {
    {"near",     24.0f, 4, 2048, 0.1f,  80.0f, 15.0f,   0.0f, 15.0f, 214.0f},
    {"far",      24.0f, 6, 2048, 0.1f,  80.0f, 15.0f,   0.0f, 15.0f, 214.0f},
    {"coarse",   96.0f, 4, 1024, 0.1f,  80.0f, 15.0f,   0.0f, 15.0f, 214.0f},
    {"smallres", 24.0f, 5, 1024, 0.1f,  80.0f, 15.0f,   0.0f, 15.0f, 214.0f},
    {"topdown",  24.0f, 4, 2048, 0.1f, 200.0f, 60.0f,  30.0f, 25.0f,  90.0f},
};
inline constexpr int kShotCount = static_cast<int>(sizeof(kShots) / sizeof(kShots[0]));

// 测试 App：固定 shot 参数逐帧写入 cmds->csm_v2；场景自包含。
class CsmV2GoldApp : public JPOV {
public:
    using JPOV::JPOV;

    jpov::CsmV2Config csm_v2_cfg_;
    jpov_viewer::ViewConfig view_{};
    float sun_elev_deg_ = 15.0f;
    float sun_azim_deg_ = 214.0f;

    // 场景资源（Init 之后装一次）。
    uint32_t ground_mesh_ = 0;
    uint32_t box_mesh_ = 0;
    uint32_t instanced_mesh_ = 0;
    std::array<uint32_t, kPillarRows> pillar_mesh_{};
    uint32_t wall_mesh_ = 0;
    uint32_t small_mesh_ = 0;
    uint32_t behind_mesh_ = 0;
    jpov::PBRMaterial mat_ground_;
    jpov::PBRMaterial mat_pillar_;
    jpov::PBRMaterial mat_wall_;
    jpov::PBRMaterial mat_small_;
    std::vector<jpov::InstanceState> instanced_instances_;

    // 装配场景（只做一次，与 shot 无关）。
    void AssembleScene() {
        ground_mesh_ = RegisterMesh(
            jpov_skylight::MakeGroundQuad(3000.0f, 3000.0f));
        box_mesh_ = RegisterMesh(
            jpov::MeshData::MakeBox(0.5f, 0.5f, 0.5f));
        instanced_mesh_ = box_mesh_;
        for (int i = 0; i < kPillarRows; ++i) {
            const float d = kPillarDistances[i];
            const float w = PillarBaseWidth(d);
            const float h = PillarHeight(d);
            pillar_mesh_[i] = RegisterMesh(
                jpov::MeshData::MakeBox(w * 0.5f, h * 0.5f, w * 0.5f));
        }
        wall_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(200.0f, 5.0f, 1.0f));
        small_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.125f, 0.125f, 0.125f));
        behind_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(1.5f, 20.0f, 1.5f));

        mat_ground_ = jpov_skylight::GroundMaterial();
        mat_pillar_ = jpov::PBRMaterial::SolidColorMR(
            /*color*/ {0.62f, 0.60f, 0.56f, 1.0f},
            /*metallic*/ 0.0f, /*roughness*/ 0.85f);
        mat_wall_ = jpov::PBRMaterial::SolidColorMR(
            /*color*/ {0.55f, 0.58f, 0.63f, 1.0f},
            /*metallic*/ 0.0f, /*roughness*/ 0.8f);
        mat_small_ = jpov::PBRMaterial::SolidColorMR(
            /*color*/ {0.30f, 0.30f, 0.30f, 1.0f},
            /*metallic*/ 0.0f, /*roughness*/ 0.9f);

        instanced_instances_.clear();
        for (int i = 0; i < 24; ++i) {
            jpov::InstanceState inst;
            const float x = (static_cast<float>(i % 6) - 2.5f) * 3.0f;
            const float z = -5.0f - static_cast<float>(i / 6) * 40.0f;
            const float s = 0.8f + 0.15f * static_cast<float>(i % 4);
            inst.transform.center = {x, 0.5f * s, z};
            inst.transform.up = {0.0f, 1.0f, 0.0f};
            inst.transform.front = {0.0f, 0.0f, 1.0f};
            inst.transform.scale = s;
            instanced_instances_.push_back(inst);
        }
    }

    void ApplyShot(const Shot& shot) {
        csm_v2_cfg_.first_distance = shot.first_distance;
        csm_v2_cfg_.cascade_count = shot.cascade_count;
        csm_v2_cfg_.resolution = shot.resolution;
        csm_v2_cfg_.fade_fraction = shot.fade_fraction;
        view_ = jpov_viewer::DefaultView();
        view_.R = shot.view_r;
        view_.phi = shot.view_phi_deg * kPi / 180.0f;
        view_.theta = shot.view_theta_deg * kPi / 180.0f;
        sun_elev_deg_ = shot.sun_elev_deg;
        sun_azim_deg_ = shot.sun_azim_deg;
    }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        (void)input;
        (void)winfo;
        const jpov_viewer::CameraPlacement cam =
            jpov_viewer::MakePannedCamera(view_, 0.0f);
        cmds->camera.position = cam.position;
        cmds->camera.target = cam.target;
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = 60.0f;
        cmds->camera.near = 0.05f;
        cmds->camera.far = 12000.0f;
        cmds->camera.fbo_3d_width_ = 1280.0f;
        cmds->camera.fbo_3d_height_ = 720.0f;

        jpov_skylight::SkyDegrees deg;
        deg.sun_elev_deg = sun_elev_deg_;
        deg.sun_azim_deg = sun_azim_deg_;
        deg.turbidity = 2.0f;
        const jpov_skylight::SkyLighting nl =
            jpov_skylight::MakeSkyLighting(deg, /*tricolor_ambient=*/false);
        cmds->sky = nl.sky;
        cmds->sun = nl.dir_light;
        cmds->ambient = nl.ambient;
        cmds->tone_mapping = true;
        cmds->exposure = 1.0f;

        cmds->use_csm_v2 = true;
        cmds->csm_v2 = csm_v2_cfg_;

        // 地面只接收不投射。
        cmds->DrawObject3D(ground_mesh_, mat_ground_,
                           /*center*/ {0.0f, 0.0f, 0.0f},
                           /*up*/ {0.0f, 1.0f, 0.0f},
                           /*front*/ {0.0f, 0.0f, 1.0f},
                           /*scale*/ 1.0f, /*highlight*/ false, /*picking_id*/ 0,
                           /*wind*/ std::nullopt, /*ssr_reflector*/ false,
                           /*casts_shadow*/ false);

        // 7 排立柱方阵。
        for (int i = 0; i < kPillarRows; ++i) {
            const float d = kPillarDistances[i];
            const float w0 = PillarBaseWidth(d);
            const float h = PillarHeight(d);
            const float spacing = 3.0f * w0;
            for (int c = 0; c < kPillarCols; ++c) {
                const float x =
                    (static_cast<float>(c) - 0.5f * (kPillarCols - 1)) * spacing;
                cmds->DrawObject3D(pillar_mesh_[i], mat_pillar_,
                                   /*center*/ {x, 0.45f * h, -d},
                                   /*up*/ {0.0f, 1.0f, 0.0f},
                                   /*front*/ {0.0f, 0.0f, 1.0f});
            }
        }

        // 跨级联的大墙（在 z=-120，450×10×2）。
        cmds->DrawObject3D(wall_mesh_, mat_wall_,
                           /*center*/ {0.0f, 5.0f, -120.0f},
                           /*up*/ {0.0f, 1.0f, 0.0f},
                           /*front*/ {0.0f, 0.0f, 1.0f});

        // 近处小方块簇（0.25 m，texel 剔除靶子）。
        for (int i = 0; i < 16; ++i) {
            const float x = (static_cast<float>(i % 4) - 1.5f) * 1.8f;
            const float z = -6.0f - static_cast<float>(i / 4) * 3.0f;
            cmds->DrawObject3D(small_mesh_, mat_small_,
                               /*center*/ {x, 0.125f, z},
                               /*up*/ {0.0f, 1.0f, 0.0f},
                               /*front*/ {0.0f, 0.0f, 1.0f});
        }

        // instanced 批（近中景 24 根小方柱）。
        cmds->DrawInstancedObject(instanced_mesh_, mat_small_, instanced_instances_);

        // 相机后方 / 侧方的高柱（相机视锥外但影子落进画面，验证剔除用的是光空间盒）。
        // 机位 R=80、仰角 15° ⇒ 相机在 z≈+77，所以「后方」放到 z=+140 才是真的在背后。
        cmds->DrawObject3D(behind_mesh_, mat_pillar_,
                           /*center*/ {0.0f, 20.0f, 140.0f},
                           /*up*/ {0.0f, 1.0f, 0.0f},
                           /*front*/ {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(behind_mesh_, mat_pillar_,
                           /*center*/ {-150.0f, 20.0f, -40.0f},
                           /*up*/ {0.0f, 1.0f, 0.0f},
                           /*front*/ {0.0f, 0.0f, 1.0f});
    }
};

}  // namespace jpov_csm_v2_gold

#endif  // JPOV_TEST_CSM_V2_JPOV_CSM_V2_GOLD_COMMON_H_
