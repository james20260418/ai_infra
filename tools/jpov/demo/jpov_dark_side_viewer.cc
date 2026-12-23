// JPOV dark_side viewer（dark side viewer）— 主程序
//
// 用途：在「一般光源照不到」的场景下检验屏幕空间 AO（固定 GTAO 高精度 +
//        同面双边降噪）。
// 场景 = skylight viewer 标定场布局（三方块 + 灰地面 + 桌子/橡树 + 蓝人）+
//        巨大倒 L 遮挡体（顶盖 + 后墙）挡住太阳 ⇒ 只剩单色 ambient。
//
// 交互：右键 drag 转视角 / 滚轮 zoom / 方向键 5° 步进；底部面板三个开关：
//       AO 总开关、同面双边降噪开关、半分辨率开关。
//
// headless 拍摄（--capture-ao <out_dir>）：固定机位，出四张：
//   ao_off
//   ao_gtao_halfres          半分辨率 + 降噪（默认配置）
//   ao_gtao_halfres_noblur   半分辨率，降噪关
//   ao_gtao_fullres          全分辨率 + 降噪（对照）
//
// 编译运行：
//   bazel run //tools/jpov:jpov_dark_side_viewer
//   或 ./tools/jpov/build_jpov_dark_side_viewer.sh
//   → output/jpov_dark_side_viewer/jpov_dark_side_viewer

#include <cstring>
#include <string>
#include <vector>

#include <glog/logging.h>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/demo/dark_side_scene.h"
#include "tools/jpov/demo/dark_side_viewer_app.h"
#include "tools/jpov/demo/skylight_scene.h"
#include "tools/jpov/demo/viewer_render_preference.h"
#include "tools/jpov/demo/view_config.h"
#include "tools/jpov/interface/skeleton_types.h"
#include "tools/jpov/src/gltf_loader.h"
#include "tools/common/utils.h"

namespace {

inline constexpr const char* kTableModelPath = "models/table.glb";
inline constexpr const char* kOakModelPath   = "models/tripo_oak_4k.glb";
inline constexpr const char* kMaleModelPath  = "models/mixamo_male.glb";

// 桌子 / 橡树：与 skylight viewer 同摆放（中心/朝向/目标高度都一致）。
void InstallModels(jpov_dark_side::DarkSideApp& app) {
    auto load = [&app](const char* rel) {
        jpov::GltfObject o = app.LoadGltf(rel);
        CHECK(!o.empty()) << "LoadGltf failed: " << rel
                          << "（分发态需 build 脚本把模型拷到 exe 旁 models/）";
        return o;
    };
    auto scale_to_height = [](const jpov::GltfObject& o, float target_h) {
        if (!o.bounds_valid) {
            LOG(WARNING) << "模型无 bounds，scale 置 1（不自动归一）";
            return 1.0f;
        }
        const float h = o.bounds_max[1] - o.bounds_min[1];
        if (h <= 1.0e-6f) {
            LOG(WARNING) << "模型 Y 向高度≈0，scale 置 1（不自动归一）";
            return 1.0f;
        }
        return target_h / h;
    };

    constexpr float kTableHeight = 0.75f;
    constexpr float kOakHeight = 6.0f;
    jpov::GltfObject table = load(kTableModelPath);
    const float table_scale = scale_to_height(table, kTableHeight);
    app.AddModel(std::move(table), /*center*/ {-2.6f, 0.0f, -0.4f},
                 /*up*/ {0, 1, 0}, /*front*/ {1, 0, 0}, table_scale);

    jpov::GltfObject oak = load(kOakModelPath);
    const float oak_scale = scale_to_height(oak, kOakHeight);
    app.AddModel(std::move(oak), /*center*/ {3.2f, 0.0f, -0.6f},
                 /*up*/ {0, 1, 0}, /*front*/ {-1, 0, 0}, oak_scale);
}

// 蓝人：与 skylight viewer 同一套归一（目标身高 / 脚点对齐方块顶面 / T-pose）。
void InstallPerson(jpov_dark_side::DarkSideApp& app) {
    jpov::GltfObject obj = app.LoadGltf(kMaleModelPath);
    CHECK(!obj.empty()) << "LoadGltf failed: " << kMaleModelPath
                        << "（分发态需 build 脚本把模型拷到 exe 旁 models/）";
    CHECK(!obj.primitives.empty());
    CHECK(obj.bounds_valid) << "蓝人资产无包围盒，无法归一高度: " << kMaleModelPath;
    const float asset_h = obj.bounds_max[1] - obj.bounds_min[1];
    CHECK_GT(asset_h, 1.0e-6f) << "蓝人资产 Y 向高度≈0: " << kMaleModelPath;
    const float scale = jpov_skylight::kPersonTargetHeight / asset_h;
    const float min_y = obj.bounds_min[1];

    app.person_mesh_     = obj.primitives[0].mesh_id;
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
        inst.transform.up     = {0.0f, 1.0f, 0.0f};
        inst.transform.front  = {0.0f, 0.0f, 1.0f};
        inst.transform.scale  = scale;
        inst.pose_a = 0;
        inst.pose_b = 0;
        inst.ratio  = 0.0f;
        app.person_instances_.push_back(inst);
    }
    app.person_gltf_ = std::move(obj);   // 资源保活

    LOG(INFO) << "blue-man assembled: mesh_id=" << app.person_mesh_
              << " skeleton_id=" << app.person_skeleton_id_
              << " bones=" << type.bone_count()
              << " asset_h=" << asset_h << " scale=" << scale;
}

// 默认机位：从标定场左前方斜看（避开创开右侧的橡树遮挡方块）；略俯视。
jpov_viewer::ViewConfig DefaultDarkSideView() {
    jpov_viewer::ViewConfig v = jpov_viewer::DefaultView();
    constexpr double kPi = 3.14159265358979323846;
    constexpr float kPhi = 0.12f;          // ~7° 俯视（压低机位多看顶盖/墙）
    constexpr double kTheta = -kPi / 4.0;  // -45° 方位（−X/+Z 侧）
    constexpr float kRadius = 10.0f;
    v.phi   = kPhi;
    v.theta = kTheta;
    v.R     = kRadius;
    return v;
}

// headless 拍摄：AO 关 / 半分辨率（降噪开、关）/ 全分辨率（降噪开）。
int RunCaptureAo(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — dark_side viewer（headless capture）";
    cfg.width  = jpov_dark_side::kViewerWidth;
    cfg.height = jpov_dark_side::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_dark_side::DarkSideApp app(cfg);
    app.SetShowPanel(false);    // 纯 3D 截图（无面板）
    app.Init();
    app.InstallBaseScene();
    InstallModels(app);
    InstallPerson(app);

    jpov::WindowInfo winfo;
    winfo.width  = jpov_dark_side::kViewerWidth;
    winfo.height = jpov_dark_side::kViewerHeight;
    jpov::InputSnapshot input{};

    app.view_ = DefaultDarkSideView();
    app.deg_ = jpov_skylight::SkyDegrees{};   // 默认：仰角 45°/方位 45°/turb 2

    auto shoot = [&](const char* name) {
        const std::string path = out_dir + "/" + name + ".png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
        LOG(INFO) << "capture: " << path;
    };

    // 基线：AO 关。
    app.SetAoEnabled(false);
    shoot("ao_off");

    // 默认配置：半分辨率 + 降噪；再拍降噪关、全分辨率+降噪作对照。
    app.SetAoEnabled(true);
    app.SetAoHalfRes(true);
    app.SetAoBlur(true);
    shoot("ao_gtao_halfres");
    app.SetAoBlur(false);
    shoot("ao_gtao_halfres_noblur");
    app.SetAoHalfRes(false);
    app.SetAoBlur(true);
    shoot("ao_gtao_fullres");

    app.Finalize();
    return 0;
}


// 成本对标（headless）：同一场景/分辨率下量各 AO 配置的 pass 耗时，并与 SSR 对比。
// 用法：--bench-ao <out_dir>
//   AO 档：半分辨率（降噪开/关）、全分辨率（降噪开）。
//   SSR 档：地面标记 ssr_reflector + env_specular + SSR，分辨率 scale=0.5（N=2）
//           与 scale=1.0（N=1）；注意 kSsrOpaque 只含 SSR 自身 pass，env cubemap
//           探针在 sky 桶里（完整装置 = 两者之和）。
// 输出：每帧重新跑一次；每档跑 kFrames 帧让 pass-timing 的 EMA(α=0.1) 收敛后打一行。
int RunBenchAo(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — dark_side viewer（bench）";
    cfg.width  = jpov_dark_side::kViewerWidth;
    cfg.height = jpov_dark_side::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };
    jpov_dark_side::DarkSideApp app(cfg);
    app.SetShowPanel(false);
    app.Init();
    app.InstallBaseScene();
    InstallModels(app);
    InstallPerson(app);

    jpov::WindowInfo winfo;
    winfo.width  = jpov_dark_side::kViewerWidth;
    winfo.height = jpov_dark_side::kViewerHeight;
    jpov::InputSnapshot input{};
    app.view_ = DefaultDarkSideView();
    app.deg_ = jpov_skylight::SkyDegrees{};

    const std::string shot = out_dir + "/bench_frame.png";
    auto run = [&](int n) {
        for (int i = 0; i < n; ++i) {
            app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, shot.c_str());
        }
    };
    auto report = [&](const char* tag) {
        const jpov::FrameTiming& t = app.debug().timing;
        const jpov::PassTiming& ao = t.pass[static_cast<int>(jpov::PassId::kAo)];
        const jpov::PassTiming& ssr = t.pass[static_cast<int>(jpov::PassId::kSsrOpaque)];
        LOG(INFO) << "[bench] " << tag
                  << " total_ms=" << t.total_ms
                  << " | ao active=" << ao.active
                  << " cpu_ms=" << ao.cpu_ms << " gpu_ms=" << ao.gpu_ms
                  << " | ssr active=" << ssr.active
                  << " cpu_ms=" << ssr.cpu_ms << " gpu_ms=" << ssr.gpu_ms;
    };
    constexpr int kFrames = 50;

    app.SetAoEnabled(false);
    run(kFrames);
    report("ao_off");

    app.SetAoEnabled(true);
    app.SetAoHalfRes(true);
    app.SetAoBlur(true);
    run(kFrames);
    report("gtao_halfres_blur");

    app.SetAoBlur(false);
    run(kFrames);
    report("gtao_halfres_noblur");

    app.SetAoHalfRes(false);
    app.SetAoBlur(true);
    run(kFrames);
    report("gtao_fullres_blur");

    app.SetAoEnabled(false);
    app.bench_ssr_enabled_ = true;
    app.bench_ssr_scale_ = 0.5f;
    run(kFrames);
    report("ssr_N2_scale0.5");

    app.bench_ssr_scale_ = 1.0f;
    run(kFrames);
    report("ssr_N1_scale1.0");

    app.Finalize();
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::string capture_ao_out_dir;
    std::string bench_ao_out_dir;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--capture-ao") == 0 && i + 1 < argc) {
            capture_ao_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--bench-ao") == 0 && i + 1 < argc) {
            bench_ao_out_dir = argv[i + 1];
        }
    }
    if (!capture_ao_out_dir.empty()) {
        return RunCaptureAo(capture_ao_out_dir);
    }
    if (!bench_ao_out_dir.empty()) {
        return RunBenchAo(bench_ao_out_dir);
    }

    // ── 交互模式 ──
    JPOV::Config cfg;
    cfg.title  = "JPOV — dark_side viewer（AO: GTAO 高精度）";
    cfg.width  = jpov_dark_side::kViewerWidth;
    cfg.height = jpov_dark_side::kViewerHeight;
    cfg.resizable  = false;
    cfg.target_fps = static_cast<int>(jpov_dark_side::kViewerFps);
    cfg.headless   = false;
    jpov_viewer::PreferGpuForInteractiveViewer(cfg);
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_dark_side::DarkSideApp app(cfg);
    app.SetShowPanel(true);
    app.Init();
    app.InstallTextMeasure();
    LOG(INFO) << "[stage] InstallBaseScene";
    app.InstallBaseScene();
    LOG(INFO) << "[stage] InstallModels";
    InstallModels(app);
    LOG(INFO) << "[stage] InstallPerson";
    InstallPerson(app);

    app.view_ = DefaultDarkSideView();
    app.deg_ = jpov_skylight::SkyDegrees{};

    LOG(INFO) << "[stage] 进入事件循环 Run()";
    app.Run();
    app.Finalize();
    return 0;
}
