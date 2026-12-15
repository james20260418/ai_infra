// JPOV dark_side viewer（dark side viewer）— 主程序
//
// 用途：在「一般光源照不到」的场景下肉眼对比三种屏幕空间 AO（SSAO / HBAO / GTAO）。
// 场景 = skylight viewer 标定场布局（三方块 + 灰地面 + 桌子/橡树 + 蓝人）+
//        巨大倒 L 遮挡体（顶盖 + 后墙）挡住太阳 ⇒ 只剩单色 ambient。
//
// 交互：右键 drag 转视角 / 滚轮 zoom / 方向键 5° 步进；底部面板切换 AO 算法并调
//       半径 / 强度 / 降噪 / AO 灰度调试图。
//
// headless 拍摄（--capture-ao <out_dir>）：固定机位，出两组对照（各带 _map）：
//   无模糊  ：ao_gtao_raw / ao_gtao_high（4×6 / 8×12 slices×steps）
//             ao_hbao_raw / ao_hbao_high（8×6 / 16×12 dirs×steps）
//   同面模糊：同上的 *_blur 版本（可分离 5-tap 双边，同面判定 + 硬拒）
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

    jpov::GltfObject table = load(kTableModelPath);
    const float table_scale = scale_to_height(table, 0.75f);
    app.AddModel(std::move(table), /*center*/ {-2.6f, 0.0f, -0.4f},
                 /*up*/ {0, 1, 0}, /*front*/ {1, 0, 0}, table_scale);

    jpov::GltfObject oak = load(kOakModelPath);
    const float oak_scale = scale_to_height(oak, 6.0f);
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
    app.person_skeleton_id_ = app.RegisterSkeleton(
        type, {jpov::SkeletonPose::Identity(type.bone_count())});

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
    v.phi   = 0.12;                              // ~7° 俯视（压低机位多看顶盖/墙）
    v.theta = -3.14159265358979323846 / 4.0;     // -45° 方位（−X/+Z 侧）
    v.R     = 10.0;
    return v;
}

// headless 拍摄：关 / SSAO / HBAO / GTAO + 三张 AO 灰度图。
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
    app.SetAoDebugView(0);
    shoot("ao_off");

    // 先拍「原始算法」（blur=false），再拍「同面双边模糊后」（blur=true）：
    //   ao_gtao_raw / ao_gtao_high / ao_hbao_raw / ao_hbao_high       （无模糊）
    //   ao_*_blur                                                    （可分离 5-tap 同面模糊）
    // 每个再跟一张 AO 系数灰度图（*_map）。
    auto shoot_algo = [&](const char* tag, jpov::AoAlgorithm algo,
                          int gtao_slices, int gtao_steps,
                          int hbao_dirs, int hbao_steps) {
        app.SetAoAlgorithm(algo);
        app.ao_.gtao_slices = gtao_slices;
        app.ao_.gtao_steps = gtao_steps;
        app.ao_.hbao_directions = hbao_dirs;
        app.ao_.hbao_steps = hbao_steps;
        app.SetAoDebugView(0);
        shoot(tag);
        app.SetAoDebugView(1);
        shoot((std::string(tag) + "_map").c_str());
    };

    app.SetAoBlur(false);
    shoot_algo("ao_gtao_raw",  jpov::AoAlgorithm::kGtao, 4, 6, 8, 6);
    shoot_algo("ao_gtao_high", jpov::AoAlgorithm::kGtao, 8, 12, 8, 6);
    shoot_algo("ao_hbao_raw",  jpov::AoAlgorithm::kHbao, 4, 6, 8, 6);
    shoot_algo("ao_hbao_high", jpov::AoAlgorithm::kHbao, 4, 6, 16, 12);

    app.SetAoBlur(true);
    shoot_algo("ao_gtao_raw_blur",  jpov::AoAlgorithm::kGtao, 4, 6, 8, 6);
    shoot_algo("ao_gtao_high_blur", jpov::AoAlgorithm::kGtao, 8, 12, 8, 6);
    shoot_algo("ao_hbao_raw_blur",  jpov::AoAlgorithm::kHbao, 4, 6, 8, 6);
    shoot_algo("ao_hbao_high_blur", jpov::AoAlgorithm::kHbao, 4, 6, 16, 12);

    app.Finalize();
    return 0;
}


// 成本对标（headless）：同一场景/分辨率下量各 AO 配置的 pass 耗时，并与 SSR 对比。
// 用法：--bench-ao <out_dir>
//   SSR 配置：地面标记 ssr_reflector + env_specular + SSR，分辨率 scale=0.5（N=2）
//   与 scale=1.0（N=1）各一组；AO 各组 blur on/off。
// 输出：每帧重新跑一次；每档跑 50 帧让 pass-timing 的 EMA(α=0.1) 收敛后打一行。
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

    app.SetAoBlur(true);
    app.SetAoAlgorithm(jpov::AoAlgorithm::kGtao);
    app.ao_.gtao_slices = 4;
    app.ao_.gtao_steps = 6;
    run(kFrames);
    report("gtao_raw_blur");

    app.ao_.gtao_slices = 8;
    app.ao_.gtao_steps = 12;
    run(kFrames);
    report("gtao_high_blur");

    app.SetAoBlur(false);
    run(kFrames);
    report("gtao_high_noblur");

    app.SetAoBlur(true);
    app.SetAoAlgorithm(jpov::AoAlgorithm::kHbao);
    app.ao_.hbao_directions = 8;
    app.ao_.hbao_steps = 6;
    run(kFrames);
    report("hbao_raw_blur");

    app.ao_.hbao_directions = 16;
    app.ao_.hbao_steps = 12;
    run(kFrames);
    report("hbao_high_blur");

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
    cfg.title  = "JPOV — dark_side viewer（AO: SSAO / HBAO / GTAO）";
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
