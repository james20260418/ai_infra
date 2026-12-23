// JPOV CSM viewer — 主程序（装配 + 事件循环 + headless 拍摄）
//
// 场景与渲染体见 csm_viewer_app.h。这里只做：
//   · 资源路径与资产装配（蓝人 / 叶卡柳树）；
//   · 阴影配置（默认「宽覆盖」到 2800 m；`--shadow-default` 退回默认 0~440 m 对照）；
//   · 交互主循环 / `--capture <out_dir>` 预设出图（3 预设 + UI 面板 + 柳树近景）。
//
// 交互：右键拖拽旋转 / 滚轮缩放 / 方向键 5° 步进 / **中键上下 pan**。
// 面板：预设 / 太阳仰角 / 太阳方位角 / 浊度 / 立柱薄厚 / 纯水皮开关。

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <glog/logging.h>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/demo/csm_viewer_app.h"
#include "tools/jpov/demo/skylight_scene.h"
#include "tools/jpov/demo/view_config.h"
#include "tools/jpov/demo/viewer_render_preference.h"
#include "tools/jpov/interface/skeleton_types.h"
#include "tools/common/utils.h"

namespace {

inline constexpr const char* kMaleModelPath = "models/mixamo_male.glb";
inline constexpr const char* kWillowModelPath = "models/willow.glb";

// 宽覆盖阴影配置：5 级覆盖到 2800 m（立柱最远一排）。
// sizes 按原权威注释的标定关系对新区间换算后整体 ×1.5（720p 屏足迹 ≈3.8→2.5 px）：
//   size_c ∝ (2·1.178·far_c) / mid_c
jpov::ShadowConfig MakeWideShadowConfig() {
    jpov::ShadowConfig s;
    s.cascade_count = 5;
    s.cascade_ranges[0] = 24.0f;
    s.cascade_ranges[1] = 90.0f;
    s.cascade_ranges[2] = 300.0f;
    s.cascade_ranges[3] = 800.0f;
    s.cascade_ranges[4] = 2800.0f;
    // 原 1536/1216/1216/1120/1216：720p 下逐级纹素屏幕足迹约 3.8 px（偏糊）。
    // 整体 ×1.5 提清晰度：足迹 ~2.5 px；总纹素 8.0M→18.1M（RGBA32F ~129→290 MB）。
    s.cascade_sizes[0] = 2304;
    s.cascade_sizes[1] = 1824;
    s.cascade_sizes[2] = 1824;
    s.cascade_sizes[3] = 1680;
    s.cascade_sizes[4] = 1824;
    s.fade_start = 1867.0f;
    s.fade_end = 2800.0f;
    return s;
}

// 叶卡柳树：vegetation_tool_v2 烘出的 willow_baked.glb，按目标高度归一。
void InstallModels(jpov_csm::CsmApp& app) {
    jpov::GltfObject willow = app.LoadGltf(kWillowModelPath);
    CHECK(!willow.empty()) << "LoadGltf failed: " << kWillowModelPath
                           << "（分发态需 build 脚本把模型拷到 exe 旁 models/）";
    CHECK(willow.bounds_valid) << "柳树资产无包围盒: " << kWillowModelPath;
    const float h = willow.bounds_max[1] - willow.bounds_min[1];
    CHECK_GT(h, 1.0e-6f) << "柳树资产 Y 向高度≈0: " << kWillowModelPath;
    const float scale = 7.0f / h;
    // 资产底部不平（叶卡/树干根梢有缺口）：再往下沉 1 m，确保树根插进地面。
    const jpov::Vec3f center{5.5f, -scale * willow.bounds_min[1] - 1.0f, -1.0f};
    app.models_.push_back({std::move(willow), center,
                           /*up*/ {0.0f, 1.0f, 0.0f},
                           /*front*/ {1.0f, 0.0f, 0.0f}, scale});
}

// 蓝人（mixamo_male）：三方块顶面各一个 T-pose 实例（同 skylight 场景）。
void InstallPerson(jpov_csm::CsmApp& app) {
    jpov::GltfObject obj = app.LoadGltf(kMaleModelPath);
    CHECK(!obj.empty()) << "LoadGltf failed: " << kMaleModelPath
                        << "（分发态需 build 脚本把模型拷到 exe 旁 models/）";
    CHECK(!obj.primitives.empty());
    CHECK(obj.bounds_valid) << "蓝人资产无包围盒: " << kMaleModelPath;
    const float asset_h = obj.bounds_max[1] - obj.bounds_min[1];
    CHECK_GT(asset_h, 1.0e-6f) << "蓝人资产 Y 向高度≈0: " << kMaleModelPath;
    const float scale = jpov_skylight::kPersonTargetHeight / asset_h;
    const float min_y = obj.bounds_min[1];

    app.person_mesh_ = obj.primitives[0].mesh_id;
    app.person_material_ = obj.primitives[0].material;
    CHECK_NE(app.person_mesh_, 0u) << "蓝人真皮网格句柄为 0（加载失败）";

    const std::string skel_path = jpov::ResolveResourcePath(kMaleModelPath);
    std::vector<jpov::SkeletonType> skins;
    CHECK(jpov::LoadGltfSkeleton(skel_path, &skins) && !skins.empty())
        << "LoadGltfSkeleton 失败或无 skin: " << skel_path;
    jpov::SkeletonType type = skins[0];
    type.Validate();
    const std::vector<jpov::SkeletonPose> poses = {
        jpov::SkeletonPose::Identity(type.bone_count())};
    const int pose_count = static_cast<int>(poses.size());
    app.person_skeleton_id_ = app.RegisterUnfilledSkeletonManager(type, pose_count);
    for (int i = 0; i < jpov::SkeletonUploadSliceCount(type.bone_count(), pose_count); ++i) {
        app.FillSkeletonManagerSlice(app.person_skeleton_id_, i, poses);
    }

    app.person_instances_.clear();
    app.person_instances_.reserve(3);
    for (int i = 0; i < 3; ++i) {
        const jpov::Vec3f top = jpov_skylight::BoxTopCenter(i);
        jpov::SkinnedInstanceState inst;
        inst.transform.center = {top.x(), top.y() - scale * min_y, top.z()};
        inst.transform.up = {0.0f, 1.0f, 0.0f};
        inst.transform.front = {0.0f, 0.0f, 1.0f};
        inst.transform.scale = scale;
        inst.pose_a = 0;
        inst.pose_b = 0;
        inst.ratio = 0.0f;
        app.person_instances_.push_back(inst);
    }
    app.person_gltf_ = std::move(obj);
}

JPOV::Config MakeConfig(bool headless, bool shadow_default) {
    JPOV::Config cfg;
    cfg.title = "JPOV — CSM viewer（阴影场景集合）";
    cfg.width = jpov_csm::kViewerWidth;
    cfg.height = jpov_csm::kViewerHeight;
    cfg.resizable = false;
    cfg.target_fps = static_cast<int>(jpov_csm::kViewerFps);
    cfg.headless = headless;
    cfg.shadow = shadow_default ? jpov::ShadowConfig::Default()
                                : MakeWideShadowConfig();
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf", 0, jpov::kFontBuiltinLatin},
    };
    return cfg;
}

// headless 拍摄：3 个预设 + UI 面板 + 柳树近景（供视觉自检）。
int RunCapture(const std::string& out_dir, bool shadow_default, bool csm_v2,
               float csm_v2_n, float csm_v2_first) {
    JPOV::Config cfg = MakeConfig(/*headless=*/true, shadow_default);
    jpov_csm::CsmApp app(cfg);
    app.SetShowPanel(false);
    app.csm_v2_on_ = csm_v2;
    app.csm_v2_cascades_ = csm_v2_n;
    app.csm_v2_first_ = csm_v2_first;
    app.Init();
    app.InstallTextMeasure();
    app.InstallBaseScene();
    InstallModels(app);
    InstallPerson(app);

    jpov::WindowInfo winfo;
    winfo.width = jpov_csm::kViewerWidth;
    winfo.height = jpov_csm::kViewerHeight;
    jpov::InputSnapshot input{};

    struct Shot {
        jpov_csm::Preset preset;
        const char* name;
    };
    const Shot shots[] = {
        {jpov_csm::Preset::kOceanStripe, "01_ocean_stripe"},
        {jpov_csm::Preset::kBlueManShoulder, "02_blue_man_shoulder"},
        {jpov_csm::Preset::kPillarGrazing, "03_pillar_grazing"},
    };
    for (const Shot& s : shots) {
        app.ApplyPreset(s.preset);
        const std::string path = out_dir + "/" + s.name + ".png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
        LOG(INFO) << "capture: " << path;
    }
    // 面板版一张（检查 UI 布局）。
    app.ApplyPreset(jpov_csm::Preset::kPillarGrazing);
    app.SetShowPanel(true);
    {
        const std::string path = out_dir + "/05_ui.png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
        LOG(INFO) << "capture: " << path;
    }
    app.SetShowPanel(false);

    // 额外一张：柳树近景（检查叶卡/镂空阴影）。
    app.ApplyPreset(jpov_csm::Preset::kBlueManShoulder);
    app.view_.R = 12.0;
    app.view_.phi = 20.0f * 3.14159265358979323846f / 180.0f;
    app.view_.theta = -80.0f * 3.14159265358979323846f / 180.0f;
    {
        const std::string path = out_dir + "/04_willow.png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
        LOG(INFO) << "capture: " << path;
    }
    app.Finalize();
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::string capture_out_dir;
    bool shadow_default = false;
    bool csm_v2 = false;
    float csm_v2_n = 6.0f;
    float csm_v2_first = 12.0f;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--capture") == 0 && i + 1 < argc) {
            capture_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--shadow-default") == 0) {
            shadow_default = true;
        } else if (std::strcmp(argv[i], "--csm-v2") == 0) {
            csm_v2 = true;
        } else if (std::strcmp(argv[i], "--csm-v2-n") == 0 && i + 1 < argc) {
            csm_v2_n = static_cast<float>(std::atof(argv[i + 1]));
        } else if (std::strcmp(argv[i], "--csm-v2-first") == 0 && i + 1 < argc) {
            csm_v2_first = static_cast<float>(std::atof(argv[i + 1]));
        }
    }
    if (!capture_out_dir.empty()) {
        return RunCapture(capture_out_dir, shadow_default, csm_v2, csm_v2_n, csm_v2_first);
    }

    JPOV::Config cfg = MakeConfig(/*headless=*/false, shadow_default);
    jpov_viewer::PreferGpuForInteractiveViewer(cfg);

    jpov_csm::CsmApp app(cfg);
    app.SetShowPanel(true);
    app.csm_v2_on_ = csm_v2;
    app.csm_v2_cascades_ = csm_v2_n;
    app.csm_v2_first_ = csm_v2_first;
    app.Init();
    app.InstallTextMeasure();
    app.InstallBaseScene();
    InstallModels(app);
    InstallPerson(app);

    // 默认视角：沿柱阵纵深方向（+Z 看向 -Z），整体全景。
    app.view_ = jpov_viewer::DefaultView();
    app.view_.R = 40.0;
    app.view_.phi = 20.0f * 3.14159265358979323846f / 180.0f;
    app.view_.theta = 0.0;
    app.view_target_y_ = 0.0f;

    LOG(INFO) << "[stage] 进入事件循环 Run()";
    app.Run();
    app.Finalize();
    return 0;
}
