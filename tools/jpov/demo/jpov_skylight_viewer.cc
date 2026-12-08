// JPOV 天光查看器（skylight viewer）— 主程序
//
// 用途：一个专门肉眼验收**标准天光（SkyCommand）**的最小交互工具。
// 场景固定为三个不同 PBR 材质的方块（低反 / 高光 / 金属）+ 灰色地面，
// 视角变换与 model viewer 相同。
//
// 交互面板有五个自由度（其余参数全走 SkyCommand 默认构造值）：
//   ① 浊度 turb [0,8]（默认 2）
//   ② 季节色温 日光 [−1,+1]（左=蓝偏 / 右=红偏 / 中=中性；只染太阳能通道）
//   ③ 天体方向（仰角 [−90,+90] + 方位角 [0,360)）
//   ④ 月色变红 [0,1]（0=常月，1=血月；只染月盘 + 月光）
//   ⑤ 夜空偏蓝 [0,1]（0=出厂夜色，1=梦幻蓝且更亮）
// 天光由 `CreateDefaultSkyCommand` 构造，**主平行光 + ambient 由它推导**。
// 月亮恒在反日点（moon_dir = −sun_dir）：仰角为正时主光是太阳、为负时主光是月亮
//（两者在地平线 0° 处交接），一条仰角轴即可验收日/月两种主光的强度与颜色。
//
// headless 拍摄（--capture <out_dir>）：无窗口批量出图（供交付验收/自动化核对）。
// 环境镜面 A/B（--capture-env <out_dir>）：固定机位只切“天光消费量”（0 / 0.5 / 1），
//   验收工件 = 第三方块（金属，metallic=1）—— 关时发黑，开时能看见天光渐变与地色。
// 镜面高光带宽（--capture-mirror-specular <out_dir>）：地面换成 roughness=0 的大镜面，
//   机位算死使太阳的像落在画面正中 —— 验收「δ 光源 × δ BRDF」的带宽（docs/jpov_specular_bandwidth.md）。
// 点光源镜面带宽（--capture-point-specular <out_dir>）：同场景换成“只有一盏球灯”，
//   灯放在原点处的反射方向上使它的像落在画面正中 —— 扫 physical_radius 看像变大变柔。
//
// 架构：与 model viewer 同构（主程序只做装配 + 事件循环；场景/天光装配在
// skylight_scene.h，渲染核心 + 面板在 skylight_viewer_app.h）。
//
// 编译运行（Linux，需 DISPLAY/WSLg）：
//   bazel run //tools/jpov:jpov_skylight_viewer
//   或 sh 脚本：
//   ./tools/jpov/build_jpov_skylight_viewer.sh
//   → output/jpov_skylight_viewer/jpov_skylight_viewer

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include <glog/logging.h>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/demo/skylight_scene.h"
#include "tools/jpov/demo/skylight_viewer_app.h"
#include "tools/jpov/interface/cloud_config.h"
#include "tools/jpov/demo/viewer_render_preference.h"
#include "tools/jpov/demo/view_config.h"
#include "tools/jpov/interface/skeleton_types.h"
#include "tools/jpov/src/gltf_loader.h"
#include "tools/common/utils.h"

#include "third_party/stb/stb_image.h"
#include "third_party/stb/stb_image_write.h"

namespace {

// stb_image_write 的内存回调：把编码后的 PNG 字节追加到 vector。
void AppendPngBytes(void* context, void* data, int size) {
    std::vector<unsigned char>* out = static_cast<std::vector<unsigned char>*>(context);
    const unsigned char* p = static_cast<const unsigned char*>(data);
    out->insert(out->end(), p, p + size);
}

// 贴图坏点验收（场景 6）的素材装配：一张真实照片 + 三档椒盐坏点。
//
// 为什么在 CPU 侧改像素、而不是在 shader 里加噪声：
//   坏点必须在**进入后处理链之前**就存在于图像里，LUT 才有东西可修；而且这样
//   密度/位置完全可控（固定种子）⇒ 同一档每次得到同一张图，A/B 与回归可复现。
//
// 密度档（千分比）：0=干净，1: 0.3%，2: 1%，3: 3%（面板滑条直接选档）。
void InstallPhotoTest(jpov_skylight::SkylightApp& app) {
    // 交付态：素材在 exe 旁 test_images/（build 脚本拷贝，与 fonts//models/ 同一套惯例）。
    constexpr const char* kPhotoPath = "test_images/outlier_photo.png";
    int w = 0;
    int h = 0;
    int comp = 0;
    unsigned char* px = stbi_load(kPhotoPath, &w, &h, &comp, 4);
    if (px == nullptr) {
        // **不 CHECK**：本素材只服务场景 6，而 InstallScene 是所有 capture 的公共入口
        // （--capture-smaa / --capture-ssr …）。素材缺失时把无关的拍摄一起打挂，
        // 比"场景 6 空着"糟糕得多（而空场景是**看得见**的，不存在静默错误）。
        LOG(WARNING) << "贴图素材缺失: " << kPhotoPath
                     << "（分发态需 build 脚本把 test_images/ 拷到 exe 旁）"
                        "；场景 6「贴图坏点」将画不出内容，其它场景不受影响";
        return;
    }
    std::vector<unsigned char> base(px, px + static_cast<size_t>(w) * h * 4);
    stbi_image_free(px);

    app.photo_quad_mesh_ = app.RegisterMesh(jpov_skylight::MakePhotoQuad());

    // 档 0：干净原图（按路径注册，纹理管理器自己解码）。
    app.photo_tex_[0] = app.RegisterTexture(kPhotoPath);
    app.photo_tex_height_ = h;   // 场景 6 用它把 quad 摆成 1 texel = 1 px

    const int kDensityPermille[4] = {0, 3, 10, 30};
    for (int step = 1; step <= 3; ++step) {
        std::vector<unsigned char> noisy = base;
        // 固定种子：同一档每次的坏点位置完全相同（gold / 前后对比的前提）。
        uint32_t seed = 20261130u;
        auto next = [&seed]() -> uint32_t {
            seed = seed * 1664525u + 1013904223u;
            return seed;
        };
        const long total = static_cast<long>(w) * h;
        const long count = total * kDensityPermille[step] / 1000;
        for (long i = 0; i < count; ++i) {
            const uint32_t r = next();
            const int x = static_cast<int>(r % static_cast<uint32_t>(w));
            const int y = static_cast<int>((r / static_cast<uint32_t>(w)) %
                                           static_cast<uint32_t>(h));
            const bool bright = ((r >> 20) & 1u) != 0;
            unsigned char* p = &noisy[(static_cast<size_t>(y) * w + x) * 4];
            const unsigned char v = bright ? 255 : 0;
            p[0] = v;
            p[1] = v;
            p[2] = v;
        }
        std::vector<unsigned char> png;
        stbi_write_png_to_func(&AppendPngBytes, &png, w, h, 4, noisy.data(), w * 4);
        CHECK(!png.empty()) << "PNG 编码失败（密度档 " << step << "）";
        app.photo_tex_[step] = app.RegisterTextureFromMemory(
            png, "outlier_photo_step" + std::to_string(step));
    }
    LOG(INFO) << "贴图坏点验收素材就绪: " << w << "x" << h << "（4 档密度）";
}

// 装配场景静态资源（交互与 headless 共用，避免两处各写一套而分叉）。
void InstallScene(jpov_skylight::SkylightApp& app) {
    // 基础场景的实现搬进了 SkylightApp::InstallBaseScene（gold 也要同一份装配）。
    app.InstallBaseScene();
    // 贴图坏点素材（场景 6）是本 demo 独有的验收件，仍在这里装配。
    InstallPhotoTest(app);
}

// 额外模型（桌子 / 高模橡树）的**相对路径**（相对 exe 所在目录）。
// build_jpov_skylight_viewer.sh 把两个 glb 拷到 output/<demo>/models/ 下；
// 分发态即“exe 旁 models/” —— 与字体同一套“拷贝法”惯例（SOUL：路径硬编码 + 脚本拷贝）。
inline constexpr const char* kTableModelPath = "models/table.glb";
inline constexpr const char* kOakModelPath   = "models/tripo_oak_4k.glb";

// 蓝人（T-pose 人形）模型：带骨架 + 蒙皮通道（JOINTS_0/WEIGHTS_0）。
// build 脚本把 mixamo_male.glb 拷到 exe 旁 models/（同其它模型一套“拷贝法”惯例）。
inline constexpr const char* kMaleModelPath  = "models/mixamo_male.glb";

// 装载额外模型并摆到三方块周囲（供标定夜色 ambient 时观察物体受光）。
// 位置/朝向由肉眼调：桌子放左侧（−X）、橡树放右侧（+X），都落在 40×40 地面内。
//
// 缩放：资产原始尺寸差异很大（橡树是 Tripo 生成的高模，原始尺寸未知），故按
// **目标世界高度** 自动归一：scale = 目标高 / 资产包围盒高（Y 向）。若 bounds 无效
// 则 scale=1（不静默乱缩，宁可看得出来不对）。
void InstallModels(jpov_skylight::SkylightApp& app) {
    auto load = [&app](const char* rel) {
        jpov::GltfObject o = app.LoadGltf(rel);
        CHECK(!o.empty()) << "LoadGltf failed: " << rel
                          << "（分发态需 build 脚本把模型拷到 exe 旁 models/）";
        return o;
    };
    // 按目标高度求缩放因子（bounds 无效时返回 1.0，不静默乱缩）。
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

    // 桌子（低矮家具）：放到左侧，目标高 ~0.75 m（现代餐桌面高）。
    jpov::GltfObject table = load(kTableModelPath);
    const float table_scale = scale_to_height(table, 0.75f);
    app.AddModel(std::move(table), /*center*/ {-2.6f, 0.0f, -0.4f},
                 /*up*/ {0, 1, 0}, /*front*/ {1, 0, 0}, table_scale);

    // 高模橡树：放到右侧，目标高 ~6 m（成熟橡树）。
    jpov::GltfObject oak = load(kOakModelPath);
    const float oak_scale = scale_to_height(oak, 6.0f);
    // 场景 5（水下）的 instanced pass 要复用这份网格：存下第一个 primitive 的句柄。
    // （GltfObject 的所有权随后交给 models_；mesh/material 句柄仍然有效。）
    if (!oak.primitives.empty()) {
        app.oak_mesh_ = oak.primitives[0].mesh_id;
        app.oak_material_ = oak.primitives[0].material;
        app.oak_scale_ = oak_scale;
    }
    app.AddModel(std::move(oak), /*center*/ {3.2f, 0.0f, -0.6f},
                 /*up*/ {0, 1, 0}, /*front*/ {-1, 0, 0}, oak_scale);
}

// 蓝人（mixamo_male）：一份蒙皮 mesh + 一份骨架（单 identity pose = T-pose），
// 每个方块顶面各摆一个实例 —— 三人共用同一份几何/骨架，只差摆放，**一次 instanced
// draw call** 画完（见 SkylightApp::OneIteration）。
//
// 高度/落地归一（不假设资产坐标系）：scale = 目标身高 / 资产包围盒 Y 高；脚点对齐方块
// 顶面（center.y = 顶面 − scale·资产 min.y），因此“脚贴在方块上”与资产原点在哪无关。
void InstallPerson(jpov_skylight::SkylightApp& app) {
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

    // 骨架：同一 glb 的 skin[0]；只烘培一帧 identity pose（= rest/T-pose）。
    //   ⚠️ LoadGltfSkeleton 是**纯 loader**，不解析相对路径（不认 exe 旁 / TEST_SRCDIR）；
    //   而上面的 app.LoadGltf 走 Renderer::LoadGltf 已经解析过。这里用同一套
    //   ResolveResourcePath 手动解析，否则分发态下会“文件找不到”（实测血泪）。
    const std::string skel_path = jpov::ResolveResourcePath(kMaleModelPath);
    std::vector<jpov::SkeletonType> skins;
    CHECK(jpov::LoadGltfSkeleton(skel_path, &skins) && !skins.empty())
        << "LoadGltfSkeleton 失败或无 skin: " << skel_path;
    jpov::SkeletonType type = skins[0];
    type.Validate();
    app.person_skeleton_id_ = app.RegisterSkeleton(
        type, {jpov::SkeletonPose::Identity(type.bone_count())});

    // 三个站位：每个方块顶面一个（同一份 mesh/骨架/pose，只差 transform）。
    app.person_instances_.clear();
    app.person_instances_.reserve(3);
    for (int i = 0; i < 3; ++i) {
        const jpov::Vec3f top = jpov_skylight::BoxTopCenter(i);
        jpov::SkinnedInstanceState inst;
        inst.transform.center = {top.x(), top.y() - scale * min_y, top.z()};
        inst.transform.up     = {0.0f, 1.0f, 0.0f};
        inst.transform.front  = {0.0f, 0.0f, 1.0f};
        inst.transform.scale  = scale;
        inst.pose_a = 0;   // 唯一一帧 = identity = T-pose
        inst.pose_b = 0;
        inst.ratio  = 0.0f;
        app.person_instances_.push_back(inst);
    }
    // 镜面皮肤的蓝人（曲面 SSR 反射体）：复用同一份缩放/脚点，随机摆 4 个。
    app.person_scale_ = scale;
    app.person_min_y_ = min_y;
    app.BuildMirrorPeople(/*count=*/4);

    app.person_gltf_ = std::move(obj);   // 资源保活（释放走 Finalize）

    LOG(INFO) << "blue-man assembled: mesh_id=" << app.person_mesh_
              << " skeleton_id=" << app.person_skeleton_id_
              << " bones=" << type.bone_count()
              << " asset_h=" << asset_h << " scale=" << scale;
}

// headless 拍摄：按硬编码的一组场景出图，写到 out_dir。
// 这是交付验收用的确定性通路——不入 UI、不依赖交互。
int RunCapture(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — 天光查看器（headless capture）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);    // 纯 3D 截图（无面板）
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    // 把相机的**方位**对准某个天体（用于单独看月盘）：
    //   ViewConfig pos=(R·cosφ·sinθ, R·sinφ, R·cosφ·cosθ)，视线 = −normalize(pos)，
    //   target 固定原点。视线方位 = dir(elev,azim) 的方位角 ⇒ θ = azim + 180°。
    //
    //   只对**方位**、不追**仰角**：视线仰角 = −φ，φ<0 会把相机压到地面以下
    //   （y = R·sinφ < 0），40×40 地面挡住天空；天体落进视野靠 FOV 60°
    //   （可见仰角约 ±30°）。
    //   φ 取小正值（相机略高于原点）：正水平视线（φ=0）会落在逆 VP 的奇异带
    //   （wp.w→0，dir 未归一），该带上的天体画不出来。
    auto aim_at_azimuth = [&](float azim_deg) {
        const float kDeg2Rad = 3.14159265358979323846f / 180.0f;
        app.view_.phi   = 0.05;  // 相机略高于原点（避开 φ=0 正水平视线的逆 VP 奇异带）
        app.view_.theta = static_cast<double>(azim_deg + 180.0f) * kDeg2Rad;
    };

    auto shoot = [&](const char* name) {
        const std::string path = out_dir + "/" + name + ".png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
        LOG(INFO) << "capture: " << path;
    };

    // 相机：三方块 + 桌子/橡树整体入画（拉远 + 抬高，整体宽 ~9m、橡树高 6m）。
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = 0.35;
    app.view_.theta = 3.14159265358979323846 / 4.0;
    app.view_.R     = 9.5;

    // ── A. 昼夜扫谱（天体仰角 +90° → −90°，固定其余自由度）──
    // 同一条仰角轴从正午扫到午夜：>0 段主光是太阳、<0 段主光是月亮（恒在 −sun_dir）。
    // 验证天色 / 主光（日↔月）/ 环境光在同一条时间轴上平滑过渡，且在 0° 处交接
    //（太阳与月亮都在地平线，两侧主光强度都趋零）。
    app.deg_.turbidity    = jpov_skylight::kTurbidityDef;
    app.deg_.daylight_season  = 0.0f;
    app.deg_.sun_azim_deg = 45.0f;
    for (int e : {90, 45, 30, 10, 4, 0, -4, -10, -30, -45, -60, -90}) {
        app.deg_.sun_elev_deg = static_cast<float>(e);
        shoot(("body_elev" + std::to_string(e)).c_str());
    }

    // ── B. 浊度扫谱（夜间月光 + 月盘，看霾化与月晕变宽 + 月光 turb 衰减）──
    // 仰角取 −30°（夜间，月亮升到 +30°）：一图同看天色霾化、月盘/月晕变宽、
    // 以及月光主光被 TurbSunLoss 衰减。
    app.deg_.sun_elev_deg = -30.0f;
    for (int t : {0, 2, 5, 8}) {
        app.deg_.turbidity = static_cast<float>(t);
        shoot(("turb" + std::to_string(t)).c_str());
    }
    app.deg_.turbidity = jpov_skylight::kTurbidityDef;

    // ── C. 日光季节色温扫谱（蓝偏 .. 红偏，看冷暖偏色；白天日光）──
    app.deg_.sun_elev_deg = 45.0f;
    for (int s : {-1, 0, 1}) {
        app.deg_.daylight_season = static_cast<float>(s);
        shoot(("season" + std::to_string(s + 1)).c_str());
    }
    app.deg_.daylight_season = 0.0f;

    // ── C2. 日光季节色温扫谱（夜间，月亮在 +30°）：验收它**只染太阳能通道**──
    // 预期：天色（夜色）与月盘**不变**，只有环境光的“暮色端”随白光程度变。
    app.deg_.sun_elev_deg = -30.0f;
    for (int s : {-1, 0, 1}) {
        app.deg_.daylight_season = static_cast<float>(s);
        shoot(("season_night" + std::to_string(s + 1)).c_str());
    }
    app.deg_.daylight_season = 0.0f;

    // ── C3. 谷色变红扫谱（夜景 + 全景，月亮在 +30°）——月盘与月光一起变红变暗 ──
    app.deg_.sun_elev_deg = -30.0f;
    for (float mr : {0.0f, 0.5f, 1.0f}) {
        app.deg_.moon_red = mr;
        shoot(("moon_red" + std::to_string(static_cast<int>(mr * 10))).c_str());
    }
    app.deg_.moon_red = 0.0f;

    // ── C4. 夜蓝扫谱（夜景，月亮在 +30°）——夜色两色整体偏蓝且变亮 ──
    for (float nb : {0.0f, 0.5f, 1.0f}) {
        app.deg_.night_blue = nb;
        shoot(("night_blue" + std::to_string(static_cast<int>(nb * 10))).c_str());
    }
    app.deg_.night_blue = 0.0f;

    // ── D. 月亮位置扫谱（月亮仰角 = −天体仰角；相机对准月亮方位）──
    // 月亮方位 = sun_azim + 180 = 90°（+X 侧）⇒ 取 sun_azim = 270°。
    // 天体仰角取负值 ⇒ 月亮升到 25°/10°/3°；相机对准月亮方位看月盘与月晕。
    app.deg_.sun_azim_deg = 270.0f;
    aim_at_azimuth(90.0f);

    // 对准月亮时扫“谷色变红” → 直接看月盘颜色（夜间）。
    // 日光季节色温**不该**改变月盘（daylight_season 不吃月亮），此处一并验证。
    app.deg_.sun_elev_deg = -25.0f;
    for (float mr : {0.0f, 0.5f, 1.0f}) {
        app.deg_.moon_red = mr;
        shoot(("moon_season" + std::to_string(static_cast<int>(mr * 10))).c_str());
    }
    app.deg_.moon_red = 0.0f;

    for (int e : {-25, -10, -3}) {
        app.deg_.sun_elev_deg = static_cast<float>(e);
        shoot(("moon_elev" + std::to_string(-e)).c_str());
    }
    // 月亮贴地平线（天体仰角 0°）→ 月盘被俯仰角重映射压进地平线，整盘淹没
    app.deg_.sun_elev_deg = 0.0f;
    shoot("moon_at_horizon");

    // ── E. 月亮藏匿验证：月亮真仰角 < 0（沉到地平线下）→ 月盘完全不可见 ──
    // 天体仰角 +20° ⇒ 月亮在 −20°（地平线下）；接口不限制负的 moon_dir.y。
    app.deg_.sun_elev_deg = 20.0f;
    shoot("moon_below_horizon");

    // 恢复默认视角（后续场景拍摄用）
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = 0.25;
    app.view_.theta = 3.14159265358979323846 / 4.0;
    app.view_.R     = 6.0;

    // ── F. 模型放置自检：正午（看桌子/橡树是否正常入画）──
    app.deg_.sun_elev_deg = 60.0f;
    app.deg_.sun_azim_deg = 45.0f;
    shoot("scene_noon_check");

    // ── G. 三色环境光对比：**同机位/同自由度**，只切 ambient 三色开关 ──
    // 正午（看“天顶冷蓝 vs 地平”梯度）、低斜阳（暖地平端）与夜间（看夜色量级是否与单色对齐）。
    for (int e : {60, 12, -30}) {
        app.deg_.sun_elev_deg = static_cast<float>(e);
        app.SetTricolorAmbient(false);
        shoot(("ambient_single_elev" + std::to_string(e)).c_str());
        app.SetTricolorAmbient(true);
        shoot(("ambient_tricolor_elev" + std::to_string(e)).c_str());
    }
    app.SetTricolorAmbient(false);

    app.Finalize();
    return 0;
}

// SMAA A/B 拍摄：固定机位/光照，只切 SMAA 开关，逐个出图供肉眼对比。
// 用法：jpov_skylight_viewer --capture-smaa <out_dir> [--smaa-threshold <t>]
// 出图：smaa_off.png / smaa_on.png（阈值默认 0.1，可由 --smaa-threshold 覆盖）。
int RunCaptureSmaa(const std::string& out_dir, float threshold) {
    JPOV::Config cfg;
    cfg.title = "JPOV — SMAA A/B（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    // 固定一组观感：正午侧光，中等距离——方块棱边 / 人形轮廓 / 树叶边缘都入画，
    // 是观察锯齿最有代表性的机位。
    app.deg_.turbidity    = jpov_skylight::kTurbidityDef;
    app.deg_.daylight_season = 0.0f;
    app.deg_.sun_elev_deg = 35.0f;
    app.deg_.sun_azim_deg = 60.0f;
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = 0.22;
    app.view_.theta = 3.14159265358979323846 / 4.0;
    app.view_.R     = 6.5;

    // 关 → 开：同一机位只切 SMAA。
    app.SetSmaa(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/smaa_off.png").c_str());
    app.SetSmaa(true, threshold);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/smaa_on.png").c_str());

    LOG(INFO) << "SMAA A/B captured to " << out_dir
              << " (threshold=" << threshold << ")";
    app.Finalize();
    return 0;
}

// 离群点（坏点）修复 LUT 的 A/B 拍摄。
// 用法：jpov_skylight_viewer --capture-outlier-lut <out_dir> [--outlier-k <k>]
//                                              [--outlier-floor <f>]
//                                              [--outlier-strength <s>]
// 场景固定为**镜面地板 + 随机模型 + SSR**（火花/梳齿的来源），机位同 --capture-ssr 的掠射角。
// 出图：
//   outlier_off.png        SSR 开、修复关（基线）
//   outlier_on.png         修复开（k 用命令行值，默认 3.0）
//   outlier_aggressive.png 修复开但 k=1.5（看"更激进"会误杀什么）
//   outlier_and_smaa.png   修复 + SMAA 同时开（验证两者不打架；顺序是修复在前）
int RunCaptureOutlierLut(const std::string& out_dir, float mad_k, float luma_floor,
                         float strength) {
    JPOV::Config cfg;
    cfg.title = "JPOV — 离群点 LUT A/B（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    // 场景 1 = 镜面地板（200×200 m）+ 随机方块；半分辨率 SSR 会放出更多火花/梳齿 ——
    // 这正是本 pass 要处理的东西，所以基线刻意用"有瑕疵"的配置。
    app.scene_index_ = 1;
    app.SetEnvSpecular(true, 1.0f);
    app.deg_.turbidity = jpov_skylight::kTurbidityDef;
    app.deg_.daylight_season = 0.0f;
    app.deg_.sun_elev_deg = 35.0f;
    app.deg_.sun_azim_deg = 60.0f;
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = 0.21;   // ≈12°：掠射最能暴露 SSR 的单点火花
    app.view_.theta = 0.6;
    app.view_.R     = 45.0;
    app.ssr_scale_  = 0.5f;
    app.ssr_debug_  = 0;
    app.SetSsr(true);

    app.SetOutlierLut(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/outlier_off.png").c_str());
    LOG(INFO) << "capture: " << out_dir << "/outlier_off.png";

    app.SetOutlierLut(true, mad_k, luma_floor, strength);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/outlier_on.png").c_str());
    LOG(INFO) << "capture: " << out_dir << "/outlier_on.png"
              << " (k=" << mad_k << ", strength=" << strength << ")";

    app.SetOutlierLut(true, 1.5f, luma_floor, strength);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/outlier_aggressive.png").c_str());
    LOG(INFO) << "capture: " << out_dir << "/outlier_aggressive.png (k=1.5)";

    // 两者同时开：顺序固定为「先修复、再 SMAA」（见 OutlierLutConfig 头注释）。
    app.SetOutlierLut(true, mad_k, luma_floor, strength);
    app.SetSmaa(true, 0.1f);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/outlier_and_smaa.png").c_str());
    LOG(INFO) << "capture: " << out_dir << "/outlier_and_smaa.png";

    app.Finalize();
    return 0;
}

// 环境镜面 A/B 拍摄：固定机位/光照，只切“天光消费量”。
// 用法：jpov_skylight_viewer --capture-env <out_dir>
// 出图：env_off.png（关闭）/ env_half.png（0.5）/ env_on.png（1.0）
//
// 为什么用这三个档：
//   off ↔ on  = 验收“这一块到底做了什么”（金属块从发黑 → 有天空反射）；
//   half      = 验收“乘子真的是连续可调”，且半量看起来应当位于两者之间。
int RunCaptureEnv(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — 环境镜面 A/B（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    // 固定观感：正午侧光（让金属块同时照到天空与太阳，反射方向不恰好垂直向下），
    // 机位拉近到三方块，金属块（右侧）占屏面积够大。
    app.deg_.turbidity    = jpov_skylight::kTurbidityDef;
    app.deg_.daylight_season = 0.0f;
    app.deg_.sun_elev_deg = 40.0f;
    app.deg_.sun_azim_deg = 30.0f;
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = 0.20;
    app.view_.theta = 3.14159265358979323846 / 4.0;
    app.view_.R     = 5.2;

    app.SetEnvSpecular(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/env_off.png").c_str());
    app.SetEnvSpecular(true, 0.5f);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/env_half.png").c_str());
    app.SetEnvSpecular(true, 1.0f);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/env_on.png").c_str());

    LOG(INFO) << "env specular A/B captured to " << out_dir
              << " (env_off / env_half / env_on)";
    app.Finalize();
    return 0;
}

}  // namespace

// 水体介质（水凝胶）A/B 拍摄：固定机位/光照，只切介质开关与岩板深度。
// 用法：jpov_skylight_viewer --capture-water <out_dir>
//
// 出图（同一机位；前五张是“凝胶对物体的遮挡”，后两张是“对天色的吸收”）：
//   water_off.png      介质关 —— 岩板/三件方块的原色（对照基线）
//   water_on_d2.png    介质开，岩板深度 2 m
//   water_on_d5.png    5 m
//   water_on_d10.png   10 m
//   water_on_d20.png   20 m（红通道应该基本没了，只剩蓝）
//   water_sky_off.png  无几何 + 介质关：天空下半球的原始地色
//   water_sky_on.png   无几何 + 介质开：整段水柱把天色吃掉 + 注入自身颜色
//
// 为什么这组就够：
//   · 遮挡 = **逐通道衰减**：岩板是中性灰材质，颜色只会在灰度线上变暗 + 向蓝偏；
//   · 天色吸收：射线向下穿过整段水体到远平面 ⇒ 背景 = 地平线以下天空色被 exp(−τ) 吞掉，
//     剩下的只能是介质自己的注入项（σs 越大越亮）。
int RunCaptureWater(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — 水体介质（水凝胶）A/B（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetWaterScene(true);
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);
    app.BuildWaterPeople();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    // 机位 A（俯视 35°）：看“凝胶对物体的遮挡”—— 岩板 + 三件方块。
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = 0.62;
    app.view_.theta = 0.6;
    app.view_.R     = 26.0;
    // 太阳：侧上方，能看出“逐通道吸收 + 相位方向性”的差别。
    app.deg_.turbidity       = jpov_skylight::kTurbidityDef;
    app.deg_.daylight_season = 0.0f;
    app.deg_.sun_elev_deg    = 45.0f;
    app.deg_.sun_azim_deg    = 40.0f;

    // 机位 B（近水平 9°）：看“凝胶对天色的吸收”—— 地平线以上是空气里的天，
    // 以下要穿过整段水体 ⇒ 天色被 exp(−τ) 吞掉，只剩介质自己的注入色。
    const auto setCameraB = [&app]() {
        app.view_.phi   = 0.16;
        app.view_.theta = 0.6;
        app.view_.R     = 30.0;
    };

    app.SetWaterMedium(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/water_off.png").c_str());

    app.SetWaterMedium(true);
    app.SetSlabDepth(2.0f);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/water_on_d2.png").c_str());
    app.SetSlabDepth(5.0f);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/water_on_d5.png").c_str());
    app.SetSlabDepth(10.0f);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/water_on_d10.png").c_str());
    app.SetSlabDepth(20.0f);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/water_on_d20.png").c_str());

    // ── 水下两张（M2 水皮验收）──
    // (a) 水下俯视：把**水位**抬到 +6 m（相机 4.2 m ⇒ 水下 1.8 m），目标仍是原点 ⇒ 看下去。
    //     岩板顶面 = 水位 − 5 m = +1 m（水面下 5 m）。
    app.SetShowScene(true);
    app.SetWaterLevel(6.0f);
    app.SetSlabDepth(5.0f);
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = 0.62f;
    app.view_.theta = 0.6f;
    app.view_.R     = 26.0f;
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/water_under_down.png").c_str());

    // (a2) 半浸方块：水位 +6、岩板深度 0.5 ⇒ 岩板顶面 +5.5 m（水面下 0.5 m），
    //      2.2 m 高的方块露出水面 —— 用来看「水线上下的物体」的地色/反射是否各归各位。
    app.SetWaterLevel(6.0f);
    app.SetSlabDepth(0.5f);
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = 0.55f;
    app.view_.theta = 0.6f;
    app.view_.R     = 16.0f;
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/water_halfbox.png").c_str());

    // (b) 水下抬头：水位回 0、相机在原点下方（phi<0）⇒ 直视上方的 Snell 窗与 TIR 环。
    app.SetWaterLevel(0.0f);
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = -0.60f;
    app.view_.theta = 0.70f + 3.14159265f;
    app.view_.R     = 8.0f;
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/water_under_up.png").c_str());

    // 天色吸收：不画任何几何 + 近水平机位 ⇒ 上半屏是空气里的天，下半屏是“被水柱吃掉的天色”。
    app.SetSlabDepth(jpov_skylight::kSlabTopDepthDefM);
    app.SetShowScene(false);
    setCameraB();
    app.SetWaterMedium(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/water_sky_off.png").c_str());
    app.SetWaterMedium(true);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/water_sky_on.png").c_str());

    LOG(INFO) << "water medium A/B captured to " << out_dir
              << " (water_off / on_d2,5,10,20 / sky_off,on)";
    app.Finalize();
    return 0;
}

// 地平线暗线复现：**不碰 deg_（用交互默认光照）**，波幅 0，只扫机位。
// 用法：jpov_skylight_viewer --capture-horizon-repro <out_dir>
//
// 为什么要单独一个入口：`--capture-water-waves` 会把太阳压到 18°/214°（为了拍日盘像），
// 而用户报障时用的是**默认光照** —— 地平线天空亮度和 env 探针内容都完全不同，
// 照搬那组参数是复现不出来的。
int RunCaptureHorizonRepro(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — 地平线暗线复现（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetWaterScene(true);
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);
    app.BuildWaterPeople();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    app.SetWaterMedium(true);
    app.SetSlabDepth(2.0f);
    app.SetWaterWaves(true);
    app.SetWaterWaveAmplitudeScale(0.0f);

    LOG(INFO) << "repro: default deg_ = elev " << app.deg_.sun_elev_deg
              << " azim " << app.deg_.sun_azim_deg
              << " turb " << app.deg_.turbidity;

    struct View { const char* name; float phi; float theta; float radius; };
    const View kViews[6] = {
        {"/repro_1_ww.png",   0.22f, 0.6f,           18.0f},   // --water-waves 机位
        {"/repro_2_default.png", 0.25f, 0.7853981634f, 9.5f},  // 交互启动默认
        {"/repro_3.png",      0.30f, 0.6f,           20.0f},
        {"/repro_4.png",      0.15f, 0.6f,           12.0f},
        {"/repro_5.png",      0.35f, 0.9f,           25.0f},
        {"/repro_6.png",      0.45f, 1.2f,           30.0f},
    };
    for (const View& v : kViews) {
        app.view_ = jpov_viewer::DefaultView();
        app.view_.phi = v.phi;
        app.view_.theta = v.theta;
        app.view_.R = v.radius;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + v.name).c_str());
    }

    // ── Danis 的实际机位（从他截图左上调试面板读出来）──
    //   CAM pos (15.4197826, 4.23410654, -8.26453876) -> (0,0,0), fov 60, near 0.05
    //   ⇒ phi = asin(4.2341/18) ≈ 0.23743, theta = atan2(x, z) ≈ 2.0629, R = 18.0
    // 他是在 --water-waves 基础上把相机横向拖了、然后在 UI 里把「水面波浪」关掉。
    {
        const float kPhi = 0.27236f;    // CAM pos (8.8565, 4.8421, 14.9035) -> 原点
        const float kTheta = 0.536186f;
        const float kR = 18.0f;
        app.view_ = jpov_viewer::DefaultView();
        app.view_.phi = kPhi;
        app.view_.theta = kTheta;
        app.view_.R = kR;
        app.SetWaterWaves(true);
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/repro_his_waves_on.png").c_str());
        app.SetWaterWaves(false);   // ← 他在 UI 里关掉了波浪
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/repro_his_waves_off.png").c_str());
        // debug：alpha / t（波幅 0 = 与关掉等价，但能让 debug 透传）
        app.SetWaterWaves(true);
        app.SetWaterWaveAmplitudeScale(0.0f);
        app.SetWaterWaveDebug(6);
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/repro_dbg_cover.png").c_str());
        // 二分：关掉**水体介质**（保留水皮）——暗线还在=反射/探针；消失=介质合成
        app.SetWaterMedium(false);
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/repro_no_medium.png").c_str());
        app.SetWaterMedium(true);
        app.SetWaterWaveDebug(4);
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/repro_dbg_alpha.png").c_str());
        app.SetWaterWaveDebug(5);
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/repro_dbg_t.png").c_str());
        app.SetWaterWaveDebug(0);
        app.SetWaterWaveAmplitudeScale(1.0f);
    }

    // 对照：同一机位、**把水整个关掉**（没有 WaterCommand）。
    // 地平线那几行的像素 = 天空在地平线以下填的 ground 色；用来判断「暗线」是不是
    // 「水面缺失、露出地色」。
    app.SetWaterScene(false);
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi = 0.27236f;
    app.view_.theta = 0.536186f;
    app.view_.R = 18.0f;
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/repro_skyonly.png").c_str());
    app.SetWaterScene(true);

    // ── 水下仰视：Snell 窗（天球折射消费波浪法线的验收）──
    // 水位抬到 +6 ⇒ 相机 y≈-3.13（水下 9.1 m），抬头看水面：窗内是压缩的天空，
    // 窗外是全内反射。关波浪时窗缘是死圆；开波浪时窗缘应该随法线起伏。
    app.SetWaterLevel(6.0f);
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi = -0.55f;
    app.view_.theta = 0.7f + 3.14159265f;
    app.view_.R = 6.0f;
    app.SetWaterWaves(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/under_snell_waves_off.png").c_str());
    app.SetWaterWaves(true);
    app.SetWaterWaveAmplitudeScale(2.0f);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/under_snell_waves_on.png").c_str());
    // （水下不能关介质：renderer 有 CHECK，"水下必须开 medium"否则环外 α=1 会盖成黑环）
    app.SetWaterWaveAmplitudeScale(1.0f);
    app.SetWaterLevel(0.0f);

    // ── Danis 报障机位：贴水面仰视（cam.y = -0.438，水面下 0.44 m），时间冻结 43.82 s ──
    app.SetWaterLevel(0.0f);
    app.SetWaterWaveTime(43.82f);
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi = -0.0244f;
    app.view_.theta = 3.9973f;
    app.view_.R = 18.0f;
    app.SetWaterWaves(true);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/bug_shallow_wave_on.png").c_str());
    // debug：alpha / wave_ok / cos_i（同一机位 + 同一冻结时间）
    for (int dbg : {7, 8, 9}) {
        app.SetWaterWaveDebug(dbg);
        char nm[64];
        std::snprintf(nm, sizeof(nm), "/bug_dbg_%d.png", dbg);
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + nm).c_str());
    }
    app.SetWaterWaveDebug(0);
    app.SetWaterWaves(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/bug_shallow_wave_off.png").c_str());
    app.SetWaterWaves(true);

    LOG(INFO) << "horizon repro captured to " << out_dir;
    app.Finalize();
    return 0;
}

// ─────────────────────────────────────────────────────────────────────────────
// 水面覆盖 / 合成验收（2026-11-19 三处修改的回归拍摄）
// 用法：jpov_skylight_viewer --capture-water-coverage <out_dir>
//
// 出图：
//   cov_1_default.png            他的机位（pos -181.7,141.3,-192.3 / 太阳 +4°）全开
//   cov_2_skin_off.png           同上，关水皮 —— 验证「介质铺到地平线、无地色带」
//   cov_3_medium_off.png         同上，关介质
//   cov_4_horizon_cam.png        他的另一个机位（pos -172.8,15.8,-219.4 / 太阳 2°）全开
//   cov_5_horizon_cam_sky.png    同上，完全没有水（天球自己的地平线对照）
//
// 历史背景（都写进 known_issue）：
//   · 关水皮时地平线以下曾露「天球地色」⇒ 介质积到无穷远（z_med = +inf）
//   · 低太阳远机位曾在 x≈383/895 出现竖直硬边 ⇒ 合成趟按「水皮包住水体」处理前缀
int RunCaptureWaterCoverage(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — 水面覆盖/合成验收（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };
    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetWaterScene(true);
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);
    app.BuildWaterPeople();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    app.deg_.turbidity       = jpov_skylight::kTurbidityDef;
    app.deg_.daylight_season = 0.0f;
    app.deg_.sun_elev_deg    = 4.0f;
    app.deg_.sun_azim_deg    = 45.0f;
    app.SetWaterMedium(true);
    app.SetWaterSkin(true);
    app.SetWaterWaves(true);
    app.SetWaterWaveAmplitudeScale(1.0f);
    app.SetWaterLevel(0.0f);

    // 机位 A：太阳贴地平线（+4°）、远机位 —— 合成硬边就出在这里
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = 0.4907;    // pos (-181.745285, 141.326981, -192.341721)
    app.view_.theta = -2.3844;
    app.view_.R     = 300.0;
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/cov_1_default.png").c_str());
    app.SetWaterSkin(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/cov_2_skin_off.png").c_str());
    app.SetWaterSkin(true);
    app.SetWaterMedium(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/cov_3_medium_off.png").c_str());
    app.SetWaterMedium(true);

    // 机位 B：贴水面（2° 太阳）—— 覆盖/地平线对齐
    app.deg_.sun_elev_deg = 2.0f;
    app.view_.phi   = 0.05658142;   // pos (-172.770751, 15.819922, -219.447536)
    app.view_.theta = -2.47464456;
    app.view_.R     = 279.744926;
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/cov_4_horizon_cam.png").c_str());
    app.SetWaterScene(false);       // 无水对照：天球自己的地平线
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/cov_5_horizon_cam_sky.png").c_str());
    app.SetWaterScene(true);

    LOG(INFO) << "water coverage captured to " << out_dir;
    app.Finalize();
    return 0;
}

// 地平线遮挡回归（Danis 2026-11-19 16:41 报的「box 被水皮锯」）：
// 近水面机位，箱子上沿被水面盖掉 3 行。根因是水皮对「地平线钳位」像素整条跳过深度测试。
// 用法：jpov_skylight_viewer --capture-box-cut <out_dir>
//
//   box_1_default.png   全开（箱子应当完整）
//   box_2_skin_off.png  关水皮（对照：箱子本来长这样）
//   box_3_waves_off.png 关波浪
int RunCaptureBoxCut(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — box 被水皮锯（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };
    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetWaterScene(true);
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);
    app.BuildWaterPeople();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    app.SetWaterMedium(true);
    app.SetWaterSkin(true);
    app.SetWaterWaves(true);
    app.SetWaterWaveAmplitudeScale(1.0f);
    app.SetWaterLevel(0.0f);

    // 他 16:41 截图：pos (-8.6907061, 0.40962684, -2.30289817) -> (0,0,0), fov 60
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = 0.04552;
    app.view_.theta = -1.8299;
    app.view_.R     = 9.0;

    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/box_1_default.png").c_str());
    app.SetWaterSkin(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/box_2_skin_off.png").c_str());
    app.SetWaterSkin(true);
    app.SetWaterWaves(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/box_3_waves_off.png").c_str());
    app.SetWaterWaves(true);

    LOG(INFO) << "box cut captured to " << out_dir;
    app.Finalize();
    return 0;
}

// 水面波浪（法线扰动/高度置换）A/B：同一机位/光照/介质，只切**波幅倍率**。
// 用法：jpov_skylight_viewer --capture-water-waves <out_dir>
//
// 出图（frame_count 恒为 0 ⇒ time_s = 0，所以四张只有波幅不同，是干净的 A/B）：
//   water_waves_off.png   波幅 0（求交仍走 Newton，但 h≡0 ⇒ 应等于纯平面）
//   water_waves_low.png   0.6×
//   water_waves_mid.png   1.0×（默认谱：4 波，长 24/13/7/3.5 m，振幅 0.28/0.14/0.07/0.03 m）
//   water_waves_high.png  1.8×
//
// 验收点：反射的天光被扰动成碎光、太阳的像被拉成随波起伏的亮带；远处（fade_end 700 m）
// 回到平面。水体介质在这组里不参与波浪（契约 §11.5），所以水下吸收仍是平面口径。
int RunCaptureWaterWaves(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — 水面波浪（法线扰动/高度置换）（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetWaterScene(true);
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);
    app.BuildWaterPeople();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    // 机位：低空俯视（phi 0.30 ≈ 17°），近处能看清波纹明暗、远处是掠射碎光。
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = 0.30f;
    app.view_.theta = 0.6f;
    app.view_.R     = 20.0f;
    app.deg_.turbidity       = jpov_skylight::kTurbidityDef;
    app.deg_.daylight_season = 0.0f;
    app.deg_.sun_elev_deg    = 18.0f;   // 低太阳 ⇒ 反射路径长，波浪更容易把日盘像切碎
    // ⚠️ 日盘像只出现在「相机水平朝向 ≈ 太阳方位」的一侧：theta=0.6 ⇒ 相机朝 214.4°。
    //    取 40° 时太阳在相机背后，水面根本收不到它的像（白拍一轮）。
    app.deg_.sun_azim_deg    = 214.0f;

    app.SetWaterMedium(true);
    app.SetSlabDepth(2.0f);

    // A/B：波浪**整个关掉**（命令里不带 waves）vs 开着但波幅 0。
    // 这两张应当逐字节相同；不同就说明「波浪路径在 amp=0 时不等价于平面」。
    app.SetWaterWaves(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/debug_wave_disabled.png").c_str());
    app.SetWaterWaves(true);

    // ── 地平线暗带复现（Danis：默认参数 + 波幅 0）──
    // 三个候选机位，逐个出图后用 2D 检测（逐像素，不信行均值）找 1px 暗线：
    //   A = 交互启动默认（phi 0.25 / theta 45° / R 9.5）
    //   B = --water-waves 的机位（0.22 / 0.6 / 18）
    //   C = capture 默认（0.30 / 0.6 / 20）
    app.SetWaterWaveAmplitudeScale(0.0f);
    {
        struct Repro { const char* name; float phi; float theta; float radius; };
        const Repro kReps[3] = {
            {"/debug_repro_a.png", 0.25f, 0.7853981634f, 9.5f},
            {"/debug_repro_b.png", 0.22f, 0.6f, 18.0f},
            {"/debug_repro_c.png", 0.30f, 0.6f, 20.0f},
        };
        for (const Repro& r : kReps) {
            app.view_.phi = r.phi;
            app.view_.theta = r.theta;
            app.view_.R = r.radius;
            app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + r.name).c_str());
        }
    }
    app.SetWaterWaveAmplitudeScale(1.0f);
    app.view_.phi = 0.30f;
    app.view_.R = 20.0f;

    // ── 二分 debug：法线 only vs 真位移（同一波幅、同一机位）──
    //   用来定位「浪坑里的法线噪点」：若 normal_only 干净、displaced 有噪 ⇒ 求交；
    //   两者都脏 ⇒ 法线/着色。
    app.SetWaterWaveAmplitudeScale(3.0f);
    app.SetWaterWaveDisplacement(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/debug_normal_only.png").c_str());
    app.SetWaterWaveDisplacement(true);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/debug_displaced.png").c_str());
    // 法线可视化：N*0.5+0.5。连续渐变 = 法线正常；彩色椒盐 = 法线场跳变。
    app.SetWaterWaveDebug(1);
    app.SetWaterWaveDisplacement(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/debug_normal_color.png").c_str());
    app.SetWaterWaveDisplacement(true);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/debug_displaced_color.png").c_str());
    app.SetWaterWaveDebug(2);
    app.SetWaterWaveDisplacement(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/debug_normalvar.png").c_str());
    app.SetWaterWaveDebug(0);

    // 四档波幅（0 / 1× / 3× / 6×）：3× 与 6× 是**夸张档**，专门让人一眼确认
    // 「求交真的被推动了」，不是只改了法线。
    const float kScales[4] = {0.0f, 1.0f, 3.0f, 6.0f};
    const char* kNames[4] = {
        "/water_waves_off.png",
        "/water_waves_low.png",
        "/water_waves_mid.png",
        "/water_waves_high.png",
    };
    for (int i = 0; i < 4; ++i) {
        app.SetWaterWaveAmplitudeScale(kScales[i]);
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + kNames[i]).c_str());
    }

    // 近水平掠射（phi 0.05 ≈ 2.9°）：水面几乎全反射，波纹会把天空打碎成碎银光带 ——
    // 这是「法线扰动真的在改变反射方向」最直观的一张。
    app.view_.phi   = 0.05f;
    app.view_.theta = 0.6f;
    app.view_.R     = 24.0f;
    app.SetWaterWaveAmplitudeScale(1.5f);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/water_waves_grazing.png").c_str());

    // 贴近水面（R=8）：波峰剪影遮住远处物体 —— 几何置换的直接证据（不是 bump）。
    app.view_.phi   = 0.16f;
    app.view_.theta = 0.6f;
    app.view_.R     = 8.0f;
    app.SetWaterWaveAmplitudeScale(2.0f);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/water_waves_close.png").c_str());

    LOG(INFO) << "water waves A/B captured to " << out_dir
              << " (water_waves_off / low / mid / high)";
    app.Finalize();
    return 0;
}

// ─────────────────────────────────────────────────────────────────────────────
// 水皮 V2 验收（2026-11-26）：同一机位 A/B —— V1 / V2(S=4,S=16) / 两个截断旋钮的组合。
//
// 用法：jpov_skylight_viewer --capture-skin-v2 <out_dir>
//
// 两组机位（近场俯视 / 掠射远场），每组同一帧拍下面 5 张：
//   1_v2_default.png   V2 默认样貌（V1 开关已移除）
//   2_hammer_s4.png    V2 + Hammersley 4 样本（不截断）
//   3_hammer_s16.png   V2 + Hammersley 16 样本（看 S 的趋势）
//   4..7_ trunc_*      截断的四组合（主波 T / 细节波 T × 开/关）
// 验收点：①② 的近场差别应该很小（远处才分家）；③ 四角覆盖 ⇒ 比 ② 更均匀；
//          ⑤ 应该明显变暗变平（能量缺口 = V2 没有 V1 的补偿，这是预期的）。
int RunCaptureWaterSkinV2(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — 水皮 V2 验收（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetWaterScene(true);
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);
    app.BuildWaterPeople();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    app.SetWaterMedium(true);
    app.SetSlabDepth(2.0f);
    app.SetWaterWaves(true);
    app.SetWaterLevel(0.0f);
    app.SetWaterWaveAmplitudeScale(1.0f);
    app.deg_.turbidity       = jpov_skylight::kTurbidityDef;
    app.deg_.daylight_season = 0.0f;
    app.deg_.sun_elev_deg    = 18.0f;
    app.deg_.sun_azim_deg    = 214.0f;   // 与相机朝向同侧 ⇒ 水面能收到日盘像

    struct Shot { const char* prefix; float phi; float theta; float radius; };
    const Shot kShots[3] = {
        {"near", 0.30f, 0.6f, 20.0f},   // ≈17° 俯视：近场波纹/碎光
        {"graze", 0.06f, 0.6f, 40.0f},  // ≈3.4° 掠射：足迹大 ⇒ 摩尔纹最先在这里出现
        {"high", 0.10f, 0.6f, 700.0f},  // 高空掠射（≈5.7°/700 m 远，高 70 m）：天际线 + 远场整体
    };
    for (const Shot& shot : kShots) {
        app.view_ = jpov_viewer::DefaultView();
        app.view_.phi   = shot.phi;
        app.view_.theta = shot.theta;
        app.view_.R     = shot.radius;

        const std::string base = out_dir + "/" + shot.prefix + "_";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (base + "1_v2_default.png").c_str());

        app.SetWaterSkinV2TruncateMain(0.0f);
        app.SetWaterSkinV2TruncateDetail(0.0f);
        app.SetWaterSkinV2Samples(4);
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (base + "2_hammer_s4.png").c_str());

        app.SetWaterSkinV2Samples(16);
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (base + "3_hammer_s16.png").c_str());

        app.SetWaterSkinV2Samples(4);
        // 截断归因扫：主波 T / 细节波 T 四个组合（谁是噪点的来源，一眼分开）。
        {
            struct TS { float main_t; float detail_t; const char* suffix; };
            const TS kTs[4] = {{1.0f, 1.0f, "5_trunc_main1_detail1.png"},
                               {1.0f, 0.0f, "6_trunc_main1_detail0.png"},
                               {0.0f, 1.0f, "7_trunc_main0_detail1.png"},
                               {0.0f, 0.0f, "8_trunc_off.png"}};
            for (const TS& ts : kTs) {
                app.SetWaterSkinV2TruncateMain(ts.main_t);
                app.SetWaterSkinV2TruncateDetail(ts.detail_t);
                app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (base + ts.suffix).c_str());
            }
            app.SetWaterSkinV2TruncateMain(0.0f);
            app.SetWaterSkinV2TruncateDetail(0.0f);
        }

    }
    LOG(INFO) << "water skin v2 A/B captured to " << out_dir;
    app.Finalize();
    return 0;
}

// ─────────────────────────────────────────────────────────────────────────────
// 海面报告（4 合 1）：同一套配置拍 4 个固定机位，用于「像不像大海」的横向比较。
//
// 用法：jpov_skylight_viewer --capture-ocean-report <out_dir> [--ocean-config <file>]
//
// 配置是纯文本、每行一条（# 后面是注释，缺省项用内置默认）：
//   sun     <elev_deg> <azim_deg>          # 太阳方向
//   sigma_a <r> <g> <b>                     # 水体吸收 1/m
//   sigma_s <s>                             # 水体散射 1/m（demo 侧 σs 是标量）
//   wind    <m/s>                           # 短波 MSS（Cox–Munk）
//   exposure <倍率>                         # tone map 之前的线性增益
//   turbidity <值>                          # 大气浊度（2 清澈…8 霾）
//   debug   <0|1|...>                       # 水皮 debug 档（0 = 正常）
//   speed   <倍率>                          # 色散时间倍率
//   stokes  <0|1>                           # 二阶 Stokes 谐波
//   warp    <amp_m> <lam0> <dx0> <dz0> <lam1> <dx1> <dz1>   # 域扭曲
//   wave    <dx> <dz> <lambda_m> <amp_m> <phase_rad>
//   detail  <dx> <dz> <lambda_m> <amp_m> <phase_rad>         # 只进法线
//
// 四个机位（固定，不可配）：
//   1) 45° 俯角 + 5 m 高（近场波纹/碎光）
//   2) 45° 俯角 + 40 m 高（中景图案/周期性）
//   3) 10° 掠射、朝向太阳（glitter 路径）
//   4) 10° 掠射、背向太阳（逆光碎光）
namespace {

struct OceanConfig {
    float sun_elev_deg = 25.0f;
    float sun_azim_deg = 214.0f;
    float sigma_a[3] = {0.35f, 0.054f, 0.014f};
    float sigma_s[3] = {0.02f, 0.02f, 0.02f};
    float wind_ms = 8.0f;
    float turbidity = 2.0f;
    float exposure = 1.0f;
    int debug = 0;   // 1 = 法线颜色可视化（诊断用）
    float time_speed = 1.0f;   // 时间倍率（WaterWaves 里已经没有 speed_scale）
    jpov::WaterWaves waves;
};

bool LoadOceanConfig(const std::string& path, OceanConfig* out) {
    CHECK(out != nullptr);
    std::ifstream in(path);
    if (!in) {
        LOG(ERROR) << "打不开海面配置: " << path;
        return false;
    }
    std::string line;
    while (std::getline(in, line)) {
        const size_t hash = line.find('#');
        if (hash != std::string::npos) {
            line.resize(hash);
        }
        std::istringstream ss(line);
        std::string tag;
        if (!(ss >> tag)) {
            continue;
        }
        if (tag == "sun") {
            ss >> out->sun_elev_deg >> out->sun_azim_deg;
        } else if (tag == "sigma_a") {
            ss >> out->sigma_a[0] >> out->sigma_a[1] >> out->sigma_a[2];
        } else if (tag == "sigma_s") {
            // demo 侧 σs 是标量（逐通道同值）：多写的 g/b 会被忽略，所以只读第一个。
            ss >> out->sigma_s[0];
            out->sigma_s[1] = out->sigma_s[0];
            out->sigma_s[2] = out->sigma_s[0];
        } else if (tag == "wind") {
            ss >> out->wind_ms;
        } else if (tag == "exposure") {
            ss >> out->exposure;
        } else if (tag == "turbidity") {
            ss >> out->turbidity;
        } else if (tag == "debug") {
            ss >> out->debug;
        } else if (tag == "speed") {
            ss >> out->time_speed;
        } else if (tag == "stokes") {
            int v = 0;
            ss >> v;
            out->waves.stokes_second_order = (v != 0);
        } else if (tag == "warp") {
            ss >> out->waves.warp_amplitude_m;
            // 没写满 4 条载波时，剩下的保持默认值（37/112/197 m 等）——**会继续参与位移**。
            // 这不是"补零"，所以显式警告，别让调用方以为"只写了 1 条就只掰一层"。
            int carriers_read = 0;
            for (int j = 0; j < jpov::WaterWaves::kWarpCarriers; ++j) {
                float lam = 0.0f;
                float dx = 0.0f;
                float dz = 0.0f;
                if (!(ss >> lam >> dx >> dz)) {
                    if (j == 0) {
                        LOG(FATAL) << "warp 行至少需要 1 条载波: " << line;
                    }
                    break;
                }
                out->waves.warp_wavelength_m[j] = lam;
                out->waves.warp_dir_x[j] = dx;
                out->waves.warp_dir_z[j] = dz;
                ++carriers_read;
            }
            if (carriers_read > 0 && carriers_read < jpov::WaterWaves::kWarpCarriers) {
                LOG(WARNING) << "warp 只给了 " << carriers_read << "/"
                             << jpov::WaterWaves::kWarpCarriers
                             << " 条载波：其余沿用默认值（不是补零）";
            }
        } else if (tag == "wave" || tag == "detail") {
            jpov::WaterWave w;
            if (!(ss >> w.dir_x >> w.dir_z >> w.wavelength_m >> w.amplitude_m >>
                  w.phase_rad)) {
                LOG(FATAL) << tag << " 行格式错: " << line;
            }
            if (tag == "wave") {
                CHECK_LT(out->waves.num_waves, jpov::WaterWaves::kMaxWaves)
                    << "wave 行超过 kMaxWaves";
                out->waves.waves[out->waves.num_waves++] = w;
            } else {
                CHECK_LT(out->waves.num_detail_waves, jpov::WaterWaves::kMaxDetailWaves)
                    << "detail 行超过 kMaxDetailWaves";
                out->waves.detail_waves[out->waves.num_detail_waves++] = w;
            }
        } else {
            LOG(WARNING) << "未知海面配置项: " << tag;
        }
    }
    out->waves.enabled = true;
    return true;
}

}  // namespace

// 海面选型场的验证拍摄：只换 WaterConfig 里的风/涌，机位固定 3 个。
// 交互版走同一条渲染路径 + 面板；这里只是把参数拍下来存档/做回归。
int RunCaptureOceanLab(const std::string& out_dir, bool show_ui, float wave_time_s,
                       int water_debug) {
    const float kPi = 3.14159265358979323846f;
    JPOV::Config cfg;
    cfg.title = "JPOV — 海面选型（WaterConfig，headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(show_ui);   // true = 连面板一起拍（验收 UI 布局）
    app.SetShowScene(true);
    app.Init();
    InstallScene(app);
    app.InstallShip();   // 场景 4 的反射源（UI/无 UI 两种拍摄都要）
    if (show_ui) {
        InstallModels(app);
    }
    app.InstallTextMeasure();
    app.SetOceanLab(true);
    // 冻结时刻：同一时刻下差异只来自配置（报障复现用 --ocean-time 对齐）。
    app.SetWaterWaveTime(wave_time_s);
    app.SetWaterWaveDebug(water_debug);   // 1=法线 2=像素内法线方差 11=探针 LOD

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    if (show_ui) {
        app.SetOceanLabView();
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/oceanlab_ui.png").c_str());
        LOG(INFO) << "ocean lab UI captured to " << out_dir;
        app.Finalize();
        return 0;
    }

    // 四个配置：① 默认（风海）② 涌 ③ 大风 + 小风区（年轻海）④ 平静
    struct Preset {
        const char* name;
        float wind_ms;
        float wind_dir_deg;
        float fetch_km;
        float swell_hs;
        float swell_tp;
        float swell_dir_deg;
    };
    const Preset kPresets[5] = {
        {"a_windsea",   8.0f,  34.0f, 250.0f, 0.0f, 9.5f,  0.0f},
        {"b_wind_swell", 8.0f,  34.0f, 250.0f, 1.3f, 9.5f, 104.0f},
        {"c_young_sea", 12.0f,  34.0f,  40.0f, 0.0f, 9.5f,  0.0f},
        {"d_calm",      4.0f,  34.0f, 250.0f, 0.0f, 9.5f,  0.0f},
        // 报障配置（2026-11-23 Danis 截图）：面板风速被拖到 0.7（几乎无风），
        // 其余 = 选型场默认值。这个档位下海面只剩细节短波，用来复现「硬边」。
        {"e_light_air", 0.7f,  34.0f, 250.0f, 0.0f, 9.5f,  0.0f},
    };
    const float theta_toward = (app.deg_.sun_azim_deg - 180.0f) * kPi / 180.0f;
    struct Shot { const char* suffix; float phi; float R; float theta; };
    const Shot kShots[6] = {
        {"45deg_5m",      45.0f * kPi / 180.0f, 5.0f / std::sin(45.0f * kPi / 180.0f),
         theta_toward},
        {"45deg_40m",     45.0f * kPi / 180.0f, 40.0f / std::sin(45.0f * kPi / 180.0f),
         theta_toward},
        {"10deg_grazing", 10.0f * kPi / 180.0f, 18.0f, theta_toward},
        // 远景：涌（λ≈140 m）在这种尺度上才读得出"两套方向交叉"
        {"wide_250m",     25.0f * kPi / 180.0f, 250.0f, theta_toward},
        // Danis 报障机位：pos(4.68, 53.50, 1.99) ⇒ R≈53.74、phi≈84.6°（近俯视）
        {"topdown_53m",   84.6f * kPi / 180.0f, 53.74f, theta_toward},
        // Danis 报障机位（2026-11-23 截图 HUD 的 CAM pos）
        //   pos(53.0605698, 34.0492859, 40.6229286) → target(0,0,0)
        //   ⇒ R=75.0、phi=27.0°、theta=52.5625°（ViewConfig 的球坐标口径）
        {"report_cam_75m", 27.0f * kPi / 180.0f, 75.0f, 52.5625f * kPi / 180.0f},
    };

    for (const Preset& p : kPresets) {
        app.water_cfg_.SetWind(p.wind_ms, p.wind_dir_deg * kPi / 180.0f);
        app.water_cfg_.fetch_km = (p.fetch_km <= 0.0f)
                                      ? std::numeric_limits<float>::infinity()
                                      : p.fetch_km;
        app.water_cfg_.SetSwell(p.swell_hs, p.swell_tp, p.swell_dir_deg * kPi / 180.0f);
        app.InvalidateLabWater();
        for (const Shot& s : kShots) {
            app.view_ = jpov_viewer::DefaultView();
            app.view_.phi = s.phi;
            app.view_.theta = s.theta;
            app.view_.R = s.R;
            const std::string path = out_dir + "/oceanlab_" + p.name + "_" + s.suffix + ".png";
            app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
        }
        const jpov::water::WaterReadout& r = app.lab_readout_;
        LOG(INFO) << p.name << ": Hs_wind=" << r.hs_wind_m << " Hs_swell=" << r.hs_swell_m
                  << " Tp=" << r.period_s << " lam_p=" << r.lambda_peak_m
                  << " rms_slope=" << r.rms_slope;
    }
    LOG(INFO) << "ocean lab captured to " << out_dir;
    app.Finalize();
    return 0;
}

// 用法：jpov_skylight_viewer --capture-water-ssr <out_dir>
//
// 水皮 SSR 的 A/B 验收（2026-11-27）。同一机位、同一时刻，**只切** `water.ssr.enabled`：
//   <shot>_ssr_on.png / <shot>_ssr_off.png
// 判据：
//   · off 必须与改动前**逐字节**一致（纯探针 = 旧行为）；
//   · on 时帆船/立柱的倒影应该出现在水面倒影带里，A（覆盖率）随掠射/距离连续淡出。
// --capture-water-ssr 的全部旋钮（<0 / -1 = 用默认）。
struct WaterSsrCaptureOpts {
    float truncate_px = -1.0f;
    float truncate_main_px = -1.0f;
    float truncate_detail_px = -1.0f;
    int clamp = -1;
    int water_debug = 0;
    float ship_distance_m = -1.0f;
    float downscale_n = -1.0f;
    int streak = -1;              // 横向拉丝：-1 = 用 app 默认（开）
};

int RunCaptureWaterSsr(const std::string& out_dir, const WaterSsrCaptureOpts& opt) {
    const float ssr_truncate_px = opt.truncate_px;
    const float ssr_truncate_main_px = opt.truncate_main_px;
    const float ssr_truncate_detail_px = opt.truncate_detail_px;
    const int ssr_clamp = opt.clamp;
    const int ssr_streak = opt.streak;
    const int water_debug = opt.water_debug;
    const float ship_distance_m = opt.ship_distance_m;
    const float ssr_downscale_n = opt.downscale_n;
    const float kPi = 3.14159265358979323846f;
    JPOV::Config cfg;
    cfg.title = "JPOV — 水皮 SSR A/B（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetShowScene(true);
    app.Init();
    InstallScene(app);
    app.InstallShip();
    app.InstallTextMeasure();
    app.SetOceanLab(true);
    if (ssr_truncate_px >= 0.0f) {
        app.water_ssr_truncate_main_px_ = ssr_truncate_px;
        app.water_ssr_truncate_detail_px_ = ssr_truncate_px;
    }
    if (ssr_truncate_main_px >= 0.0f) {
        app.water_ssr_truncate_main_px_ = ssr_truncate_main_px;
    }
    if (ssr_truncate_detail_px >= 0.0f) {
        app.water_ssr_truncate_detail_px_ = ssr_truncate_detail_px;
    }
    if (ssr_clamp >= 0) {
        app.water_ssr_clamp_normal_ = (ssr_clamp != 0);
    }
    if (ssr_streak >= 0) {
        app.water_ssr_streak_ = (ssr_streak != 0);
    }
    if (ssr_downscale_n > 0.0f) {
        // 与面板同一个入口：小数在这里被 round 成 1..4，倍率在消费点算（不会再翻）。
        // 日志读**存下来的 N**：原始 float 可能是 NaN/Inf（strtof 会给），对它 lround 是 UB。
        app.SetWaterSsrDownscaleN(ssr_downscale_n);
        LOG(INFO) << "water ssr downscale: N=" << app.water_ssr_downscale_n_
                  << " → resolution_scale="
                  << 1.0f / static_cast<float>(app.water_ssr_downscale_n_);
    }
    app.SetWaterWaveDebug(water_debug);
    if (ship_distance_m >= 0.0f) {
        app.SetShipDistance(ship_distance_m);
    }
    app.SetWaterWaveTime(/*wave_time_s=*/6.0f);   // 冻结时刻：差异只来自 SSR

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    struct Shot { const char* name; float phi_deg; float R; float theta_deg; };
    const float theta_toward = app.deg_.sun_azim_deg - 180.0f;
    const Shot kShots[5] = {
        {"cam45_5m",   45.0f, 5.0f / std::sin(45.0f * kPi / 180.0f), theta_toward},
        {"cam25_20m",  25.0f, 20.0f, theta_toward},
        {"cam10_graze", 10.0f, 18.0f, theta_toward},
        {"cam60_40m",  60.0f, 40.0f, theta_toward},
        // 20°/25 m：船（桅顶 24 m、离相机约 100 m）刚好落在画面上沿里；
        // 45° 俯视的机位拍到的是水面本身，水上的东西一律在画面之外（SSR 的屏幕空间前提）。
        {"cam20_25m",  20.0f, 25.0f, theta_toward},
    };
    for (const Shot& s : kShots) {
        app.view_ = jpov_viewer::DefaultView();
        app.view_.phi = s.phi_deg * kPi / 180.0f;
        app.view_.theta = s.theta_deg * kPi / 180.0f;
        app.view_.R = s.R;
        app.SetWaterSsr(true);
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/" + s.name + "_ssr_on.png").c_str());
        app.SetWaterSsr(false);
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/" + s.name + "_ssr_off.png").c_str());
        LOG(INFO) << "capture: " << out_dir << "/" << s.name << "_{ssr_on,ssr_off}.png";
    }
    app.SetWaterSsr(true);
    app.Finalize();
    return 0;
}

int RunCaptureOceanReport(const std::string& out_dir, const std::string& config_path) {
    const float kPi = 3.14159265358979323846f;
    OceanConfig oc;
    if (!config_path.empty()) {
        if (!LoadOceanConfig(config_path, &oc)) {
            return 1;
        }
    }
    LOG(INFO) << "ocean report: " << oc.waves.num_waves << " waves, "
              << oc.waves.num_detail_waves << " detail, warp="
              << oc.waves.warp_amplitude_m << " m, stokes="
              << (oc.waves.stokes_second_order ? 1 : 0);

    JPOV::Config cfg;
    cfg.title = "JPOV — 海面报告（4 合 1，headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetShowScene(false);   // 纯海面：不画岩板/方块/人（只留天空 + 水）
    app.SetWaterScene(true);
    app.Init();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    app.deg_.daylight_season = 0.0f;
    app.deg_.sun_elev_deg    = oc.sun_elev_deg;
    app.deg_.sun_azim_deg    = oc.sun_azim_deg;
    app.deg_.turbidity       = oc.turbidity;

    app.SetWaterLevel(0.0f);
    app.SetWaterSkin(true);
    app.SetWaterMedium(true);
    app.water_sigma_a_r_ = oc.sigma_a[0];
    app.water_sigma_a_g_ = oc.sigma_a[1];
    app.water_sigma_a_b_ = oc.sigma_a[2];
    app.water_sigma_s_   = oc.sigma_s[0];   // demo 侧 σs 是标量（逐通道同值）
    app.water_wind_ms_   = oc.wind_ms;
    app.SetWaterWavesConfig(oc.waves);
    app.SetWaterTimeSpeed(oc.time_speed);
    app.SetWaterWaves(true);
    app.SetWaterWaveAmplitudeScale(1.0f);
    app.SetWaterWaveTime(7.0f);   // 冻结时间：4 张图的波场相位一致，可直接对比
    app.SetWaterWaveDebug(oc.debug);
    app.exposure_ = oc.exposure;

    // 朝向太阳 = 相机在太阳方位的对面（theta = azim − 180°）。
    const float theta_toward = (oc.sun_azim_deg - 180.0f) * kPi / 180.0f;
    const float kGrazing = 10.0f * kPi / 180.0f;
    struct OceanShot {
        const char* name;
        float phi;
        float radius;
        float theta;
    };
    const OceanShot kShots[4] = {
        {"ocean_1_45deg_5m.png",       45.0f * kPi / 180.0f,
         5.0f / std::sin(45.0f * kPi / 180.0f), theta_toward},
        {"ocean_2_down_40m.png",       45.0f * kPi / 180.0f,
         40.0f / std::sin(45.0f * kPi / 180.0f), theta_toward},
        {"ocean_3_grazing_sun.png",    kGrazing, 18.0f, theta_toward},
        {"ocean_4_grazing_away.png",   kGrazing, 18.0f, theta_toward + kPi},
    };
    for (const OceanShot& shot : kShots) {
        app.view_ = jpov_viewer::DefaultView();
        app.view_.phi   = shot.phi;
        app.view_.theta = shot.theta;
        app.view_.R     = shot.radius;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/" + shot.name).c_str());
    }

    LOG(INFO) << "ocean report captured to " << out_dir;
    app.Finalize();
    return 0;
}

// 三色环境光 → 水体照明的 A/B：证明「三色 ambient 塌成纯色后确实进了水体」。
// 用法：jpov_skylight_viewer --capture-water-tricolor <out_dir>
//
// 出图（同机位、同光照、介质开，只切三色 ambient 开关）：
//   tricolor_off.png  单色 ambient（= AmbientColor()，旧行为）
//   tricolor_on.png   三色 ambient（天/天际线/地 按 1:2:1 塔成纯色后供介质使用）
//
// 判据：两图必须**不同**（旧实现里三色开关对水完全无效）；差别应集中在
//   水体被照亮的地方（岩板/方块周围的水而不是天空）。
int RunCaptureWaterTricolor(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — 三色 ambient → 水体 A/B（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetWaterScene(true);
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);
    app.BuildWaterPeople();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    // 机位与水介质 A/B 的机位 A 一致（俯视 35°），岩板深度取默认可见档。
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = 0.62f;
    app.view_.theta = 0.6f;
    app.view_.R     = 26.0f;
    app.deg_.turbidity       = jpov_skylight::kTurbidityDef;
    app.deg_.daylight_season = 0.0f;
    app.deg_.sun_elev_deg    = 45.0f;
    app.deg_.sun_azim_deg    = 40.0f;
    app.SetSlabDepth(jpov_skylight::kSlabTopDepthDefM);
    app.SetWaterMedium(true);

    app.SetTricolorAmbient(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/tricolor_off.png").c_str());
    app.SetTricolorAmbient(true);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/tricolor_on.png").c_str());

    LOG(INFO) << "water tricolor A/B captured to " << out_dir
              << " (tricolor_off / tricolor_on)";
    app.Finalize();
    return 0;
}

// 水面上的「太阳的像」（解析 GGX，盘状光源）—— 三张不同太阳方位的 A/B。
// 用法：jpov_skylight_viewer --capture-water-sun <out_dir>
//
// 出图：sun_azim{34,214,219,224}.png —— 同机位、同介质，只转太阳方位。
//   34° 是**对照**：太阳在相机背后 ⇒ 日盘像落在画外，水面**不该**有亮斑；
//   214/219/224° 是相机朝向一侧 ⇒ 亮斑应随方位平移。
// 判据：水面上那个 **≈6 px 的亮斑**跟着太阳方位**横向移动**，且峰值远超环境反射
//       （峰值是 HDR 值，tone map 后应该是纯白）；没有它说明带宽/遮罩哪一步失效了。
int RunCaptureWaterSun(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — 水面太阳的像（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetWaterScene(true);
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);
    app.BuildWaterPeople();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    // 俯视 35°，看得到大片水面 —— 日盘像要落在水体上才有意义。
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = 0.62f;
    app.view_.theta = 0.6f;
    app.view_.R     = 26.0f;
    app.deg_.turbidity       = jpov_skylight::kTurbidityDef;
    app.deg_.daylight_season = 0.0f;
    app.deg_.sun_elev_deg    = 28.0f;   // 低太阳 ⇒ 掠射反射，日盘像离相机近、更好找
    app.SetSlabDepth(jpov_skylight::kSlabTopDepthDefM);
    app.SetWaterMedium(true);

    // ⚠️ 方位要取**相机自己的朝向上**才看得到镜像：水面把视线水平方向原样反射回去 ⇒
    //   日盘像只出现在「相机水平朝向 ≈ 太阳方位」的那一侧。本机位 theta=0.6 ⇒ 相机在
    //   方位 34.4°、朝 214.4° 看 ⇒ 太阳方位要取 214° 附近（之前取 25°/45° 时像在画外，
    //   白拍了一轮）。
    for (float azim : {34.0f, 214.0f, 219.0f, 224.0f}) {
        app.deg_.sun_azim_deg = azim;
        char name[64];
        std::snprintf(name, sizeof(name), "/sun_azim%03d.png", static_cast<int>(azim));
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + name).c_str());
    }

    // 诊断用：关掉**水体介质**（保留水皮与太阳）—— 用来分清亮点是「水皮的镜面项」
    // 还是「水体体积的太阳内散射」。介质关掉后体积项消失；若亮点还在 ⇒ 它是水皮。
    {
        app.deg_.sun_azim_deg = 214.0f;
        app.SetWaterMedium(false);
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/sun_medium_off.png").c_str());
        app.SetWaterMedium(true);
    }

    // 诊断用：保持 sky / ambient 不变，只把**太阳强度**置零。
    // 用来分辨「水面那个亮点」是太阳的解析镜面项（会消失），
    // 还是天空里绘出的日盘透过水面 / 水体自身的散射（不会消失）。
    {
        jpov::DirectionalLight no_sun{};
        no_sun.direction = {-0.5f, -0.7f, -0.5f};
        no_sun.intensity = 0.0f;
        app.SetSunOverride(no_sun);
        app.deg_.sun_azim_deg = 214.0f;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/sun_off.png").c_str());
        app.ClearSunOverride();
    }

    LOG(INFO) << "water sun-image captured to " << out_dir
              << " (34 对照 / 214 / 219 / 224 / sun_off / sun_medium_off)";
    app.Finalize();
    return 0;
}

// 用法：jpov_skylight_viewer --capture-mirror-specular <out_dir>
//
// **镜面高光的带宽（光源角半径 θ）** 的人类可读验收拍摄。
//
// 要验的一件事：`metallic=1, roughness=0` 的大镜面地面 + 平行光（太阳）⇒ 地面上必须
//   出现**太阳的像**（一个 ≈6 px 的亮盘，与天上那颗日盘同尺寸）。
//   完美镜面 + 平行光 = 两个 δ 相乘，逐像素采样只能拿到 ∞ 或 0 ⇒ 修之前整块地面是死的
//   （纯黑，一个比底色亮的像素都没有，见 docs/jpov_specular_bandwidth.md）；把太阳的角半径 θ 并进
//   GGX 的带宽（`a2 += (θ/2)²`）后 D 才有有限峰值 ⇒ 亮盘出现。
//
// 机位是**算死**的，不靠肉眼对齐：地面 y=0，相机 = (R cosφ sinθ, R sinφ, R cosφ cosθ)
//   看向原点；原点处的反射方向 = 仰角 φ、方位 θ+180。取 θ+180 = 太阳方位、φ = 太阳仰角
//   ⇒ 太阳的像精确落在画面正中（原点）。太阳本身也在画面上方 ⇒ 一张图里能直接比较
//   「天上的日盘」与「地上的像」的大小与亮度。
//
// 出图（同一机位/同一太阳，只切地面 roughness；全部是**正常观感**）：
//   mirror_r0.000.png   r=0 的完美镜面：地面映天空与方块，日盘的像落在正中
//   mirror_r0.020.png   θ 主导（a2 只多 3%）⇒ 应与 r=0 几乎同图
//   mirror_r0.300.png   粗糙端：roughness 主导，仍该有光
// ⚠️ 刻意**不**出"关掉天光与环境光、只剩太阳镜面项"的诊断照：那种图地面几乎全黑，
//    检查时容易被误读成"材质/渲染坏了"（Danis 2026-11-18 定）。
int RunCaptureMirrorSpecular(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — 镜面高光带宽（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.Init();
    app.InstallMirrorFloorScene();   // 地面 + 散布方块（不装模型/蓝人，无需外部资产）
    app.SetMirrorSpecularView();     // 相机/太阳：太阳的像落在画面正中

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    auto shoot = [&](const char* name) {
        const std::string path = out_dir + "/" + name + ".png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
        LOG(INFO) << "capture: " << path;
    };

    // 天光消费量取 0.35（不是 1.0）：镜面在「太阳的像」那个方向映的正是日盘周围最亮
    // 的天光，全天光 + 暗银镜会把两者一起过曝成白，日盘的像就淹在白里了。
    // 0.35 既能看出"这是镜子（映天、映方块）"，又给日盘留出对比度。
    app.SetEnvSpecular(true, 0.35f);
    app.SetSsr(true);

    // ① 钱图（r=0 完美镜面）：地面映天空与散布方块，日盘的像叠在正中。
    //    低太阳掠过地面时 lobe 沿视线方向被投影拉长，是正确行为。
    app.SetFloorMaterialOverride(jpov_skylight::MirrorFloorMaterial(/*roughness*/ 0.0f));
    shoot("mirror_r0.000");

    // ② roughness=0.02（JPOV 镜面地板预设）：修之前被 `max(denom,1e-7)` 护栏钳成一块
    //    暗糊团（越光滑反而越暗）；现在与 r=0 几乎同一颗盘（θ 主导）。
    app.SetFloorMaterialOverride(jpov_skylight::MirrorFloorMaterial(/*roughness*/ 0.02f));
    shoot("mirror_r0.020");

    // ③ 粗糙端（roughness 主导）：仍该有光。
    app.SetFloorMaterialOverride(jpov_skylight::MirrorFloorMaterial(/*roughness*/ 0.30f));
    shoot("mirror_r0.300");

    app.ClearSunOverride();
    app.ClearAmbientOverride();
    app.ClearFloorMaterialOverride();
    app.Finalize();
    LOG(INFO) << "mirror specular captured to " << out_dir;
    return 0;
}

// 用法：jpov_skylight_viewer --capture-point-specular <out_dir>
//
// **点光源的镜面带宽（逐像素角半径 θ = asin(R/dist)）** 的人类可读验收拍摄。
//
// 与 `--capture-mirror-specular`（平行光）同一个问题，只是 θ 逐像素、由灯泡尺寸决定：
//   · 修之前 `physical_radius` 只用来挪 `spec_dir`（代表点），**a2 一点没变** ⇒
//     r=0 的镜面地面上完全没有灯的高光；有光泽的地面上也只是一个「点」（与灯多大无关）。
//   · 接上 θ 后 a2 += (θ/2)² ⇒ 灯越大，地上那块「灯的像」越大越柔（能量守恒）。
//
// 机位与灯位是**算死**的（推导见 SkylightApp::PlacePointLampAtScreenCenter）：
//   灯放在「原点处的反射方向」上 3.5 m 处 ⇒ 灯的像精确落在画面正中。
//   另画一个自发光小球（直径 = 2R）当灯的参照物，一眼能对上「天上的灯 / 地上的像」。
//
// 出图（同一机位，只改灯的物理半径；全部是正常镜子观感 —— 太阳关掉、天光反射开着）：
//   point_r0.020.png   小球灯
//   point_r0.100.png   中等（≈人手一个灯笼）
//   point_r0.500.png   大球灯 ⇒ 像最大最柔
// ⚠️ 刻意**不**出"关掉天光、只剩这盏灯"的诊断照（地面几乎全黑，容易被误读成渲染坏了）。
int RunCapturePointSpecular(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — 点光源镜面带宽（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.Init();
    app.InstallMirrorFloorScene();
    app.SetPointSpecularView();

    // 地面：纯镜面（roughness=0）。这样地面上的高光**只能**来自灯的角半径 ——
    // 如果带宽没接上，D ≡ 0，画面里就一块灯的像都没有。
    app.SetFloorMaterialOverride(jpov_skylight::MirrorFloorMaterial(/*roughness*/ 0.0f));

    // 太阳与环境光全关：否则太阳的高光（比灯亮几个量级）会盖住要看的东西。
    jpov::DirectionalLight no_sun{};
    no_sun.direction = {0.0f, -1.0f, 0.0f};
    no_sun.intensity = 0.0f;
    app.SetSunOverride(no_sun);

    app.SetEnvSpecular(true, 0.35f);
    app.SetSsr(true);

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    auto shoot = [&](const char* name) {
        const std::string path = out_dir + "/" + name + ".png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
        LOG(INFO) << "capture: " << path;
    };

    // ① 灯越来越大 ⇒ 地上的像越来越大越柔（带宽 = (θ/2)²，θ = asin(R/3.5m)）。
    struct LampShot {
        float radius;
        const char* name;
    };
    const LampShot lamp_shots[] = {
        {0.02f, "point_r0.020"},
        {0.10f, "point_r0.100"},
        {0.50f, "point_r0.500"},
    };
    for (const LampShot& s : lamp_shots) {
        app.PlacePointLampAtScreenCenter(s.radius);
        shoot(s.name);
    }

    app.ClearPointLamp();
    app.ClearSunOverride();
    app.ClearAmbientOverride();
    app.ClearFloorMaterialOverride();
    app.Finalize();
    LOG(INFO) << "point specular captured to " << out_dir;
    return 0;
}

// 「水体消费的是光，不是 sky」的验证拍摄。
// 用法：jpov_skylight_viewer --capture-water-light <out_dir>
//
// 三张图**sky 完全相同**，只改 RenderCommandList 的光源：
//   light_sky.png    光源 = 由 sky 推导的默认 ambient/sun（= 改动前也能出的图）
//   light_warm.png   ambient 覆盖成暖橙、sun 不变（sky 不动）
//                  ⇒ 水体/物体应变暖；旧实现里水只认 sky，这张图不可能变
//   light_dark.png   ambient = 0 且 sun intensity = 0
//                  ⇒ 注入为 0，水体只剩吸收（背景被吞、“没光就暗”）
int RunCaptureWaterLight(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — 水体照明来源 A/B（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetWaterScene(true);
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);
    app.BuildWaterPeople();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    // 与水介质 A/B 的机位 A 一致：俯视 35°，能看到岩板、三件方块与它们周围的水体。
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = 0.62f;
    app.view_.theta = 0.6f;
    app.view_.R     = 26.0f;
    app.deg_.turbidity       = jpov_skylight::kTurbidityDef;
    app.deg_.daylight_season = 0.0f;
    app.deg_.sun_elev_deg    = 45.0f;
    app.deg_.sun_azim_deg    = 40.0f;
    app.SetSlabDepth(jpov_skylight::kSlabTopDepthDefM);
    app.SetWaterMedium(true);

    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/light_sky.png").c_str());

    // 只关太阳强度（sky 不动、ambient 不动）：用来分辨「水面上的亮点」到底来自
    // 太阳的解析项，还是天空里绘出的日盘透过水面（透射）。
    // 前者会消失，后者会留下。
    {
        jpov::DirectionalLight no_sun{};
        no_sun.direction = {-0.5f, -0.7f, -0.5f};
        no_sun.intensity = 0.0f;
        app.SetSunOverride(no_sun);
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/light_sunoff.png").c_str());
        app.ClearSunOverride();
    }

    // 只换 ambient（sky / sun 不动）：暖橙、强度略高，便于测像素。
    jpov::AmbientLight warm;
    warm.color = {0.90f, 0.35f, 0.12f, 1.0f};
    warm.intensity = 1.6f;
    app.SetAmbientOverride(warm);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/light_warm.png").c_str());
    app.ClearAmbientOverride();

    // 完全无光：ambient = 0、sun 强度 = 0。水只剩吸收，注入应为零。
    jpov::AmbientLight none_ambient;
    none_ambient.color = {0.0f, 0.0f, 0.0f, 1.0f};
    none_ambient.intensity = 0.0f;
    app.SetAmbientOverride(none_ambient);
    jpov::DirectionalLight none_sun{};
    none_sun.intensity = 0.0f;
    app.SetSunOverride(none_sun);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/light_dark.png").c_str());

    LOG(INFO) << "water lighting A/B captured to " << out_dir
              << " (light_sky / light_sunoff / light_warm / light_dark)";
    app.Finalize();
    return 0;
}

// 水体连续性扫描（诊断用）：固定相机/光照，沿岩板深度做细步扫描。
// 用法：jpov_skylight_viewer --capture-water-sweep <out_dir>
// 出图：sweep_d000.png … sweep_d600.png（0.00 ~ 6.00 m，步长 0.25）
//
// 为什么需要：掠射角下物体“入水/出水”的过渡是不是**连续**的，胉眼看容易被帧率+
// 屏幕位移骗过去（红通道半衰 ~0.2 m，而屏幕只动十几像素）。把中间帧存下来逐帧量像素，
// 就能区分“物理上本来就陡”与“积分真断了”。
int RunCaptureWaterSweep(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — 水体连续性扫描（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetWaterScene(true);
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);
    app.BuildWaterPeople();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    // 用户报告问题时的机位（CAM pos (−60.4857, 4.1991, −41.6154) -> (0,0,0)）：
    // R = 73.54、仰角 3.27°、方位 4.1095 rad。掠射 5.8°，正好是“看着像瞬间”的角度。
    app.view_ = jpov_viewer::DefaultView();
    app.view_.R     = 73.54f;
    app.view_.phi   = 0.05715f;
    app.view_.theta = 4.1095f;
    app.deg_.turbidity       = jpov_skylight::kTurbidityDef;
    app.deg_.daylight_season = 0.0f;
    app.deg_.sun_elev_deg    = 45.0f;
    app.deg_.sun_azim_deg    = 40.0f;
    app.SetWaterMedium(true);

    for (int i = 0; i <= 24; ++i) {
        const float depth = 0.25f * static_cast<float>(i);
        app.SetSlabDepth(depth);
        char name[64];
        std::snprintf(name, sizeof(name), "%s/sweep_d%03d.png", out_dir.c_str(),
                      static_cast<int>(depth * 100.0f + 0.5f));
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, name);
    }

    LOG(INFO) << "water continuity sweep captured to " << out_dir
              << " (0.00 .. 6.00 m / step 0.25)";
    app.Finalize();
    return 0;
}

// 相机跨越水面的连续性扫描（诊断用）：相机高度从水上 → 水面 → 水下，其他参数不变。
// 用法：jpov_skylight_viewer --capture-camera-cross <out_dir>
// 出图：cross_p+100.png … cross_p-100.png（view_.phi = +0.10 … −0.10 rad，步长 0.01）
//
// 为什么单独一个：岩板深度扫描检的是“物体入水”，这里检的是**介质分支本身**
// 在 ro.y = level 两侧是不是连续的（水上要走“先穿水面”，水下从 t=0 开始）。
int RunCaptureCameraCross(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — 相机跨越水面（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetWaterScene(true);
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);
    app.BuildWaterPeople();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    // 固定 theta / R，只动 phi：R=20 ⇒ phi=0.10 时相机高度 +2.00 m，−0.10 时 −2.00 m。
    app.view_ = jpov_viewer::DefaultView();
    app.view_.R     = 20.0f;
    app.view_.theta = 0.6f;
    app.deg_.turbidity       = jpov_skylight::kTurbidityDef;
    app.deg_.daylight_season = 0.0f;
    app.deg_.sun_elev_deg    = 45.0f;
    app.deg_.sun_azim_deg    = 40.0f;
    app.SetWaterMedium(true);
    app.SetSlabDepth(5.0f);

    for (int i = 10; i >= -10; --i) {
        app.view_.phi = 0.01f * static_cast<float>(i);
        char name[64];
        std::snprintf(name, sizeof(name), "%s/cross_p%+03d.png", out_dir.c_str(), i);
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, name);
    }

    LOG(INFO) << "camera-cross captured to " << out_dir
              << " (phi +0.10 .. −0.10 rad, step 0.01)";
    app.Finalize();
    return 0;
}

// 天球折射鉴定（水下抬头看天）：同一机位/光照，只切折射开关。
// 用法：jpov_skylight_viewer --capture-sky-refract <out_dir>
// 出图：refract_off.png / refract_on.png
//
// 机位在水下 4.5 m（R=8、phi=−0.6），视线向上 34° —— 正好把 Snell 窗（半角 48.6°）
// 与太阳（气侧 45° → 水内应出现在 58° 仰角）都装进画面。
int RunCaptureSkyRefract(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — 天球折射鉴定（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetWaterScene(true);
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);
    app.BuildWaterPeople();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    app.view_ = jpov_viewer::DefaultView();
    app.view_.R     = 8.0f;
    app.view_.phi   = -0.87f;   // 相机在水下 ≈6.1 m，视线向上 ≈50°（窗与太阳都在画面内）
    app.view_.theta = 0.70f + 3.14159265f;   // 相机在太阳的对侧看回去（否则太阳在身后）
    app.deg_.turbidity       = jpov_skylight::kTurbidityDef;
    app.deg_.daylight_season = 0.0f;
    app.deg_.sun_elev_deg    = 45.0f;
    app.deg_.sun_azim_deg    = 40.0f;
    app.SetWaterMedium(true);
    app.SetSlabDepth(5.0f);

    // 没有独立开关：折射由「有水面 + 相机在水下」自动开，折射率取水配置。
    // ior = 1.0 ⇒ 折射恒等、n² = 1 ⇒ 等价于“不折射”，作为 A/B 的基线。
    app.SetWaterIor(1.0f);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/refract_off.png").c_str());
    app.SetWaterIor(jpov_skylight::kWaterIor);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/refract_on.png").c_str());

    LOG(INFO) << "sky refraction A/B captured to " << out_dir;
    app.Finalize();
    return 0;
}

// SSR A/B 拍摄：固定机位/光照，同一个"地表大镜子 + 上方随机模型"场景，出四张图：
//   ssr_off.png        (a) 只有环境镜面（今天的样子）——SSR 不能比它差
//   ssr_on_1x.png      (b) SSR 全分辨率 1:1 ——**质量基准**
//   ssr_on_half.png    (c) SSR 半分辨率 1:2 + A 预乘双边升采样 —— 本次方案
//   ssr_coverage.png   (d) A 覆盖率灰度（看洞/漏在哪）
// 用法：jpov_skylight_viewer --capture-ssr <out_dir>
// 地面材质阶梯（2026-11-02）：SSR 粗糙度那条链的验收拍摄。
//
// 为什么要这组图：roughness 的正确性**只能靠材质对比**判断 ——
//   镜面要锐利、金属要糊但仍是有形状的反射、石砖近处几乎没有倒影而远处掠射发亮、
//   岩石基本只剩一层淡淡的天光。单看一张图无法判断"这糊得对不对"。
//
// 出图（全部同一机位/光照，只在坐标或材质上不同）：
//   floor0_mirror.png  镜面（metal=1, r=0.02）—— 锐利倒影的基准
//   floor1_metal.png   金属（metal=1, r=0.30）—— 磨砂的基准
//   floor2_stone.png   光滑石砖（metal=0, r=0.20）
//   floor3_rock.png    粗糙岩石（metal=0, r=0.85）—— 应几乎只看到漫反射
//   ladder_ssr_on.png  四段拼接（近→远：镜面/金属/石砖/岩石）
//   ladder_ssr_off.png 同场景、关 SSR —— 纯 env 的对照（"单调改进"的基线）
int RunCaptureMaterials(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — SSR 地面材质阶梯（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    app.scene_index_ = 1;
    app.SetEnvSpecular(true, 1.0f);
    app.deg_.turbidity = jpov_skylight::kTurbidityDef;
    app.deg_.daylight_season = 0.0f;
    app.deg_.sun_elev_deg = 35.0f;
    app.deg_.sun_azim_deg = 60.0f;
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = 0.21;   // ≈12°：掠射最能看出菲涅尔与模糊量的差别
    app.view_.theta = 0.15;
    app.view_.R     = 45.0;
    app.ssr_scale_ = 0.5f;
    app.ssr_debug_ = 0;

    // 单材质：四个档位各一张（SSR 开）。
    app.SetSsr(true);
    const char* names[4] = {"floor0_mirror", "floor1_metal", "floor2_stone", "floor3_rock"};
    for (int i = 0; i < 4; ++i) {
        app.floor_preset_ = i;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/" + names[i] + ".png").c_str());
        LOG(INFO) << "capture: " << out_dir << "/" << names[i] << ".png";
    }

    // 模糊量的 A/B：同一块金属（r=0.30）在"磨砂强度=0"（等价旧行为，永远锐利）
    // 与"磨砂强度=8"（本次新行为）下的对照图 —— 这是"逐渐磨砂"是否真的生效的直接证据。
    app.floor_preset_ = 1;
    const float saved_lod_slope = app.ssr_rough_to_lod_;
    app.ssr_rough_to_lod_ = 0.0f;
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/metal_lod0_sharp.png").c_str());
    app.ssr_rough_to_lod_ = saved_lod_slope;

    // 镜面 + SMAA：回答"最终帧的 SMAA 能不能救倒影的锯齿"（因为倒影是在 1:2 分辨率上
    // 追踪、再双边升采样回全分辨率，锯齿的步长是 2 屏幕像素）。
    app.floor_preset_ = 0;
    app.SetSmaa(true, 0.1f);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/mirror_smaa_on.png").c_str());
    app.SetSmaa(false, 0.1f);

    // 四段拼接：开 / 关 SSR 两张（关 SSR = 纯 env 基线）。
    // 相机拉远一点：四段沿 X 并排（±40 m），要让四条都完整入画。
    app.view_.phi   = 0.26;
    app.view_.theta = 0.0;
    app.view_.R     = 52.0;
    app.floor_preset_ = jpov_skylight::kFloorLadder;
    app.SetSsr(true);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ladder_ssr_on.png").c_str());
    app.SetSsr(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ladder_ssr_off.png").c_str());
    // 覆盖率（调试档 1）：看哪些像素真的发了射线并命中（粗糙段应当整段为黑 = 已截止）。
    app.SetSsr(true);
    app.ssr_debug_ = 1;
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ladder_coverage.png").c_str());
    app.ssr_debug_ = 0;

    LOG(INFO) << "SSR 材质阶梯 captured to " << out_dir;
    app.Finalize();
    return 0;
}

int RunCaptureSsr(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — SSR A/B（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    // 场景 1 = 镜面地板（200×200 m）+ 24 个随机方块 + 桌子/橡树。
    app.scene_index_ = 1;
    app.SetEnvSpecular(true, 1.0f);
    app.deg_.turbidity = jpov_skylight::kTurbidityDef;
    app.deg_.daylight_season = 0.0f;
    app.deg_.sun_elev_deg = 35.0f;
    app.deg_.sun_azim_deg = 60.0f;
    // 低角度相机：掠射最能暴露自交/厚度/漏光。目标点固定在原点（镜面中心）。
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = 0.21;   // ≈12°
    app.view_.theta = 0.6;
    app.view_.R     = 45.0;
    // SSR_CAM="px,py,pz"：按 HUD 的相机位置反解 phi/theta/R（目标恒为原点）。
    if (std::getenv("SSR_CAM") != nullptr) {
        float px = 0.0f;
        float py = 0.0f;
        float pz = 0.0f;
        std::sscanf(std::getenv("SSR_CAM"), "%f,%f,%f", &px, &py, &pz);
        const double R = std::sqrt(double(px) * px + double(py) * py + double(pz) * pz);
        app.view_.R = R;
        app.view_.phi = std::asin(py / R);
        app.view_.theta = std::atan2(px, pz);
    }

    // (a) 关 SSR
    app.SetSsr(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_off.png").c_str());

    // (b) 1:1（质量基准）
    app.SetSsr(true);
    app.ssr_scale_ = 1.0f;
    app.ssr_debug_ = 0;
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_on_1x.png").c_str());

    // (b3) 掠射淡出 A/B（2026-11-13）
    if (std::getenv("SSR_GRAZING") != nullptr) {
        if (const char* v = std::getenv("SSR_GRAZING_START")) {
            app.ssr_grazing_start_ = std::strtof(v, nullptr);
        }
        if (const char* v = std::getenv("SSR_GRAZING_END")) {
            app.ssr_grazing_end_ = std::strtof(v, nullptr);
        }
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_grazing_on_1x.png").c_str());
        app.ssr_grazing_start_ = 1.0e9f;   // 关闭 = end <= start
        app.ssr_grazing_end_ = 1.0e9f;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_grazing_off_1x.png").c_str());
    }

    // (b7) A 的三个淡出（2026-11-13）：SSR_FADE=1 ⇒ 五张图。
    //   全关 / 全开 / 只预算 / 只 P 贴边 / 只 Q 贴边。
    //   带宽单位是**全分辨率屏幕像素**（面板同口径）；三个 env 可单独覆盖。
    if (std::getenv("SSR_FADE") != nullptr) {
        float budget = 60.0f;
        float edge_p = 40.0f;
        float edge_q = 40.0f;
        if (const char* v = std::getenv("SSR_FADE_BUDGET")) {
            budget = std::strtof(v, nullptr);
        }
        if (const char* v = std::getenv("SSR_FADE_EDGE")) {
            edge_p = std::strtof(v, nullptr);
        }
        if (const char* v = std::getenv("SSR_FADE_HIT_EDGE")) {
            edge_q = std::strtof(v, nullptr);
        }
        app.ssr_fade_budget_px_ = 0.0f;
        app.ssr_fade_edge_px_ = 0.0f;
        app.ssr_fade_hit_edge_px_ = 0.0f;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_fade_off_1x.png").c_str());

        app.ssr_fade_budget_px_ = budget;
        app.ssr_fade_edge_px_ = edge_p;
        app.ssr_fade_hit_edge_px_ = edge_q;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_fade_on_1x.png").c_str());

        app.ssr_fade_edge_px_ = 0.0f;
        app.ssr_fade_hit_edge_px_ = 0.0f;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_fade_budget_1x.png").c_str());

        app.ssr_fade_budget_px_ = 0.0f;
        app.ssr_fade_edge_px_ = edge_p;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_fade_edgep_1x.png").c_str());

        app.ssr_fade_edge_px_ = 0.0f;
        app.ssr_fade_hit_edge_px_ = edge_q;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_fade_edgeq_1x.png").c_str());

        app.ssr_fade_budget_px_ = 0.0f;
        app.ssr_fade_edge_px_ = 0.0f;
        app.ssr_fade_hit_edge_px_ = 0.0f;
    }

    // (b8) 遮丑滤波器（2026-11-13）：SSR_FILTER=1 ⇒ 五张图，**逐条独立**对比。
    //   off / hole（补洞）/ clamp（离群）/ atrous（小波）/ all（三条全开）。
    //   SSR_FILTER_ITERS 改小波趟数（默认 2）；SSR_FILTER_K 改离群抑制的 k·σ（默认 2）。
    if (std::getenv("SSR_FILTER") != nullptr) {
        if (const char* v = std::getenv("SSR_FILTER_ITERS")) {
            app.ssr_filter_atrous_iters_ = std::strtof(v, nullptr);
        }
        if (const char* v = std::getenv("SSR_FILTER_K")) {
            app.ssr_filter_clamp_k_ = std::strtof(v, nullptr);
        }
        app.ssr_filter_hole_ = false;
        app.ssr_filter_clamp_ = false;
        app.ssr_filter_atrous_ = false;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_filter_off_1x.png").c_str());

        app.ssr_filter_hole_ = true;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_filter_hole_1x.png").c_str());
        app.ssr_filter_hole_ = false;

        app.ssr_filter_clamp_ = true;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_filter_clamp_1x.png").c_str());
        app.ssr_filter_clamp_ = false;

        app.ssr_filter_atrous_ = true;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_filter_atrous_1x.png").c_str());

        app.ssr_filter_hole_ = true;
        app.ssr_filter_clamp_ = true;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_filter_all_1x.png").c_str());

        app.ssr_filter_hole_ = false;
        app.ssr_filter_clamp_ = false;
        app.ssr_filter_atrous_ = false;
    }

    // (b2) 柱体已经是"三源取最厚"（无开关），不再产出 slab0/slab1 对照图。

    // (b6) 背面命中：两个正交 flag 的 A/B（2026-11-13）
    //   SSR_BACKFACE=1 ⇒ 出四张：掩码 / 交回 env 且压暗 env / 用 SSR 颜色且压暗 / 用 SSR 颜色不压暗。
    //   SSR_BACKFACE_DIM 可改压暗比（默认 0.25）。
    if (std::getenv("SSR_BACKFACE") != nullptr) {
        float dim = 0.25f;
        if (const char* v = std::getenv("SSR_BACKFACE_DIM")) {
            dim = std::strtof(v, nullptr);
        }
        app.ssr_backface_use_ssr_ = false;
        app.ssr_backface_dim_ = 1.0f;
        app.ssr_debug_ = 5;   // 背面命中掩码（先看范围）
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_backface_mask.png").c_str());
        app.ssr_debug_ = 0;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_backface_off.png").c_str());

        app.ssr_backface_use_ssr_ = false;      // 用 env，且把 env 压到 dim
        app.ssr_backface_dim_ = dim;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_backface_envdim.png").c_str());

        app.ssr_backface_use_ssr_ = true;       // 用 SSR 颜色 × dim
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_backface_ssr.png").c_str());

        app.ssr_backface_dim_ = 1.0f;           // 用 SSR 颜色但不压暗
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_backface_ssr_full.png").c_str());

        app.ssr_backface_use_ssr_ = false;      // 回默认
        app.ssr_backface_dim_ = 1.0f;
    }

    // (c) 1:2 + 升采样
    app.ssr_scale_ = 0.5f;
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_on_half.png").c_str());

    // (c2) hint 细化（"喷雾"，2026-12-01）：SSR_HINT=1 ⇒ 同机位 A/B。
    //   off 必须与 ssr_on_half.png **逐字节相同**（默认关 ⇒ 旧行为）。参数已固定
    //   （r=2.0、4 邻并集、低分最近邻），所以只有 on/off 两张。
    //   N=1 的质量参考已由 ssr_on_1x.png 提供。
    if (std::getenv("SSR_HINT") != nullptr) {
        app.ssr_hint_on_ = false;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo,
                    (out_dir + "/ssr_hint_off.png").c_str());
        app.ssr_hint_on_ = true;
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo,
                    (out_dir + "/ssr_hint_r2.png").c_str());
        app.ssr_hint_on_ = false;
    }

    // (c3) hint 抽样叠加（调试档 5）：SSR_HINT_SAMPLE=<N> ⇒ 在状态 5（橙 / 窗口外命中）
    //   的像素里按 1/N 抽样，把每条射线的 [起点 → 实际命中点]、命中点、4 个 Q 核
    //   画到叠加图上（同一对象一种紫色系颜色）。判据图：Q 核为什么够不到真实命中点。
    if (const char* s = std::getenv("SSR_HINT_SAMPLE")) {
        app.ssr_hint_debug_sel_ = 3;                    // 面板第 3 档 = 橙色抽样
        app.ssr_hint_debug_ratio_ = std::max(2, std::atoi(s));
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo,
                    (out_dir + "/ssr_hint_sample.png").c_str());
        app.ssr_hint_debug_sel_ = 0;
        app.ssr_hint_debug_ratio_ = 50;
    }

    // (d) A 覆盖率（1:2）
    app.ssr_debug_ = 1;
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_coverage.png").c_str());

    // (d2) ray_ratio 视图（预算占用率）：验证新输出通道的口径
    app.ssr_debug_ = 4;
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_ratio.png").c_str());
    app.ssr_debug_ = 0;

    // (d3) 1:3（N=3 不是 2 的幂，验证这条通路也成立）
    app.ssr_debug_ = 0;
    app.ssr_scale_ = 1.0f / 3.0f;
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_on_third.png").c_str());
    app.ssr_scale_ = 0.5f;

    // (e) 升采样的深度判据只有一套（联合软权，2026-11-02 删掉 Unity 对照档）。
    app.ssr_debug_ = 0;
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_half.png").c_str());

    // (f) **掠射**机位（R=45 m、离地 0.042 m）：横向条纹就是在这里暴露的。
    app.view_.R = 45.0;
    app.view_.phi = std::asin(0.042 / 45.0);
    app.view_.theta = 0.0;
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/ssr_graze.png").c_str());


    LOG(INFO) << "SSR A/B captured to " << out_dir;
    app.Finalize();
    return 0;
}

// 用法：jpov_skylight_viewer --capture-underwater <out_dir>
//
// 场景 5（水下照明衰减）的四张 A/B：两个开关的全排列。
// 判据：四张图只有两个开关不同（时间已冻结）；每一项单独打开时只改它自己那一份，
// 打开后按水柱深度变暗、红通道先掉（水色）。
int RunCaptureUnderwater(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title = "JPOV — 水下照明衰减（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetUnderwaterScene(true);
    app.Init();
    InstallScene(app);
    InstallModels(app);
    InstallPerson(app);
    app.BuildWaterPeople();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    // 冻结时间：四张图只有两个开关不同（否则每张的海面波相位都在走，A/B 不可比）。
    app.SetWaterWaveTime(7.0f);

    struct Shot {
        const char* name;
        bool ambient;
        bool sun;
    };
    const Shot shots[4] = {
        {"underwater_atten_off", false, false},
        {"underwater_atten_ambient", true, false},
        {"underwater_atten_sun", false, true},
        {"underwater_atten_both", true, true},
    };
    for (const Shot& shot : shots) {
        app.SetWaterAttenuation(shot.ambient, shot.sun);
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/" + shot.name + ".png").c_str());
    }

    // 第五张：medium 关闭（Danis 2026-11-27 的调试组合）—— 水皮不能把 TIR 环盖成黑环。
    app.SetWaterMedium(false);
    app.SetWaterAttenuation(false, false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/underwater_medium_off.png").c_str());
    app.SetWaterMedium(true);

    LOG(INFO) << "underwater attenuation A/B captured to " << out_dir;
    app.Finalize();
    return 0;
}

// 贴图坏点 A/B 拍摄（场景 6）：把一张真实照片贴在正对相机的 quad 上，注入椒盐坏点，
// 同一张坏点图分别「关 / 开」LUT ⇒ 能直接看出修掉了什么、以及有没有误杀结构。
//
// 用法：jpov_skylight_viewer --capture-outlier-lut-photo <out_dir>
//                            [--outlier-k <k>] [--outlier-floor <f>] [--outlier-strength <s>]
// 出图（密度档 2 = 1% 坏点）：
//   photo_clean.png               干净原图（LUT 关）= 视觉上的 ground truth
//   photo_noisy_off.png           1% 坏点，LUT 关
//   photo_noisy_on.png            同一张坏点图，LUT 开
//   photo_noisy_on_aggressive.png 同图，k=1.5（更激进）
//   photo_dense_on.png            3% 坏点，LUT 开（压力档）
int RunCaptureOutlierLutPhoto(const std::string& out_dir, float mad_k, float luma_floor,
                              float strength) {
    JPOV::Config cfg;
    cfg.title = "JPOV — 贴图坏点 LUT A/B（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.Init();
    InstallScene(app);   // 含贴图素材（InstallPhotoTest）；不需要 glb 模型/蓝人

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    app.scene_index_ = jpov_skylight::SkylightApp::kScenePhotoTest;
    app.view_.phi   = 0.0;    // 正对相机
    app.view_.theta = 0.0;
    app.view_.R     = 4.0;
    // 环境镜面必须关：quad 只该输出贴图本身（见 PhotoTestMaterial 的头注释）。
    app.SetEnvSpecular(false, 0.0f);

    // 档 2 = 1% 坏点（每 100 个像素 1 个）。
    constexpr float kNoisyStep = 2.0f;

    app.photo_density_step_ = 0.0f;
    app.SetOutlierLut(false);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/photo_clean.png").c_str());

    app.photo_density_step_ = kNoisyStep;
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/photo_noisy_off.png").c_str());

    app.SetOutlierLut(true, mad_k, luma_floor, strength);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/photo_noisy_on.png").c_str());

    app.SetOutlierLut(true, 1.5f, luma_floor, strength);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/photo_noisy_on_aggressive.png").c_str());

    app.photo_density_step_ = 3.0f;   // 3% 压力档
    app.SetOutlierLut(true, mad_k, luma_floor, strength);
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, (out_dir + "/photo_dense_on.png").c_str());

    LOG(INFO) << "贴图坏点 A/B captured to " << out_dir
              << " (k=" << mad_k << ", floor=" << luma_floor
              << ", strength=" << strength << ")";
    app.Finalize();
    return 0;
}

// ── 云体积粒子预实验（Yusov 路线）────────────────────────────────────────
//
// 用法：jpov_skylight_viewer --capture-particle-clouds <out_dir>
//
// 出图（每种剖面 4 张，共 5×4=20 张）：
//   pc_<shape>_row           5 个**分离**粒子排一行：只看单个粒子的形状/边缘
//   pc_<shape>_single        一个大粒子近景：看内部光照与细节
//   pc_<shape>_cluster       14 个粒子组成一朵积云（正午侧逆光）
//   pc_<shape>_cluster_sunset 同一朵云，太阳 9°（火烧云光感）
//
// 同时打印每档的耗时（同进程 baseline 相减，去掉 PNG 写盘固定开销），
// 供「形状 / 成本」二维对比。
namespace {

struct CloudRng {
    uint32_t state = 1;
    float Next() {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return static_cast<float>(state & 0xFFFFFFu) / static_cast<float>(0x1000000);
    }
    float Range(float lo, float hi) { return lo + (hi - lo) * Next(); }
};

const char* ShapeName(jpov::CloudParticleShape shape) {
    switch (shape) {
        case jpov::CloudParticleShape::kSoft:        return "soft";
        case jpov::CloudParticleShape::kDenseCore:   return "dense";
        case jpov::CloudParticleShape::kFlatBottom:  return "flat";
        case jpov::CloudParticleShape::kCauliflower: return "cauli";
        case jpov::CloudParticleShape::kEroded:      return "eroded";
        case jpov::CloudParticleShape::kLobedEroded: return "hero";
        case jpov::CloudParticleShape::kRealistic:   return "real";
    }
    return "unknown";
}

// layout: 0 = row（5 个分离）、1 = single（一个大粒子）、2 = cluster（14 个成云）
jpov::ParticleCloudCommand BuildParticleCloud(jpov::CloudParticleShape shape,
                                              int layout, uint32_t seed) {
    jpov::ParticleCloudCommand cmd;
    cmd.shape = shape;
    // row/single 用较薄的消光（能看进粒子内部的结构）；cluster 用较实的消光（成云）。
    cmd.sigma = (layout == 2) ? 0.030f : 0.012f;
    // 细节档（eroded/hero）沿弦 12 拍；单粒子近景 16 拍（只有一个粒子，便宜）。
    int steps = (shape == jpov::CloudParticleShape::kEroded ||
                 shape == jpov::CloudParticleShape::kLobedEroded) ? 12 : 8;
    if (layout == 1) { steps = 16; }
    cmd.view_steps = steps;
    // 旧的隐式规则是 (shape>=4)?10:4；现在 sun_taps 是显式契约，这里保持一致。
    cmd.sun_taps = (shape == jpov::CloudParticleShape::kEroded ||
                    shape == jpov::CloudParticleShape::kLobedEroded) ? 10 : 4;
    cmd.noise_amp = 0.60f;    // 仅 eroded 用
    cmd.noise_scale = 0.9f;
    cmd.brightness = 1.0f;

    CloudRng rng{seed};
    if (layout == 0) {
        for (int i = 0; i < 5; ++i) {
            jpov::CloudParticle p;
            p.center = {-2400.0f + 1200.0f * static_cast<float>(i),
                        2200.0f, -5200.0f};
            p.radii = {430.0f, 430.0f, 430.0f};
            p.yaw = rng.Range(0.0f, 6.2831853f);
            p.tilt = rng.Range(-0.25f, 0.25f);
            p.density = 1.0f;
            p.seed = rng.Next() * 97.0f;
            cmd.particles.push_back(p);
        }
    } else if (layout == 1) {
        jpov::CloudParticle p;
        p.center = {0.0f, 2300.0f, -6000.0f};
        p.radii = {900.0f, 760.0f, 900.0f};
        p.yaw = 0.6f;
        p.tilt = 0.10f;
        p.density = 1.0f;
        p.seed = 11.0f;
        cmd.particles.push_back(p);
    } else {
        // 14 个主团 + 6 个小团（桥接缝隙）。小团是"不要一串独立球"的关键：
        // 它们填在大团之间，把轮廓从"球串"读成连续体。
        for (int i = 0; i < 20; ++i) {
            jpov::CloudParticle p;
            const bool small = (i >= 14);
            const float a = rng.Range(0.0f, 6.2831853f);
            const float r = std::sqrt(rng.Next()) * (small ? 560.0f : 480.0f);
            p.center = {std::cos(a) * r,
                        2350.0f + rng.Range(-240.0f, 420.0f),
                        -6200.0f + std::sin(a) * r * 0.7f};
            const float rad = small ? rng.Range(120.0f, 210.0f)
                                    : rng.Range(320.0f, 480.0f);
            p.radii = {rad, rad * rng.Range(0.62f, 0.85f), rad};
            p.yaw = rng.Range(0.0f, 6.2831853f);
            p.tilt = rng.Range(-0.40f, 0.40f);
            p.density = rng.Range(0.75f, 1.15f);
            p.seed = rng.Next() * 97.0f;
            cmd.particles.push_back(p);
        }
    }
    return cmd;
}

// ── 粒子间的太阳遮挡（CPU 预计算；静态布局，O(N^2)）──
//
// 每个粒子沿太阳方向对其它粒子做 ray-sphere 求交，按 chord × density × sigma
// 累加光学厚度 ⇒ visibility = exp(-od)。这是"一堆球"与"一朵云"的最大差别：
// 云的下半部/背光面会被上面的粒子压暗，而单个球只会自己渐变。
void ApplySunVisibility(jpov::ParticleCloudCommand* cmd,
                        const jpov::Vec3f& sun_dir,
                        float sigma) {
    const size_t n = cmd->particles.size();
    for (size_t i = 0; i < n; ++i) {
        const jpov::Vec3f p = cmd->particles[i].center;
        float od = 0.0f;
        for (size_t j = 0; j < n; ++j) {
            if (i == j) { continue; }
            const jpov::CloudParticle& q = cmd->particles[j];
            const jpov::Vec3f oc = q.center - p;
            const float t = oc.x() * sun_dir.x() + oc.y() * sun_dir.y() +
                            oc.z() * sun_dir.z();
            if (t <= 0.0f) { continue; }
            const float oc2 = oc.x() * oc.x() + oc.y() * oc.y() + oc.z() * oc.z();
            const float b2 = oc2 - t * t;
            // 用三个半轴的均值当等效球半径（椭球近似；偏保守但便宜）。
            const float r = (q.radii.x() + q.radii.y() + q.radii.z()) / 3.0f;
            if (b2 >= r * r) { continue; }
            const float chord = 2.0f * std::sqrt(r * r - b2);
            od += sigma * q.density * chord;
        }
        cmd->particles[i].sun_visibility = std::exp(-od);
    }
}

// 真实档场景：0 = 单朵积云（近），1 = 云场（5 朵不同距离），2 = 云海（12 朵）
jpov::ParticleCloudCommand BuildRealScene(int scene, uint32_t seed) {
    jpov::ParticleCloudCommand cmd;
    cmd.shape = jpov::CloudParticleShape::kRealistic;
    cmd.sigma = 0.026f;      // 云量；配合下面的密度剖面
    cmd.view_steps = 16;
    cmd.noise_amp = 0.70f;
    cmd.noise_scale = 2.0f;  // shape 6 不用这个字段（保留给其它档）
    cmd.brightness = 1.45f;

    CloudRng rng{seed};
    auto add_puff = [&](const jpov::Vec3f& c, float r, float dens,
                        float yaw, float tilt) {
        jpov::CloudParticle p;
        p.center = c;
        // 垂直略压扁（积云横向更宽），再加随机扰动
        p.radii = {r * rng.Range(0.92f, 1.15f),
                   r * rng.Range(0.62f, 0.86f),
                   r * rng.Range(0.92f, 1.15f)};
        p.yaw = yaw;
        p.tilt = tilt;
        p.density = dens;
        p.seed = rng.Next() * 97.0f;
        cmd.particles.push_back(p);
    };

    if (scene == 0) {
        // 单朵积云：宽底（y≈1900）+ 塔顶（到 y≈3400），轮廓随高度收缩。
        const jpov::Vec3f c0 = {0.0f, 0.0f, -4300.0f};
        const float kBaseY = 1900.0f;
        const float kTopY = 3450.0f;
        for (int i = 0; i < 78; ++i) {
            const float h = std::pow(rng.Next(), 0.85f);   // 底部更密
            const float y = kBaseY + h * (kTopY - kBaseY);
            const float rmax = 720.0f * (1.0f - h) + 300.0f;
            const float a = rng.Range(0.0f, 6.2831853f);
            const float rr = std::sqrt(rng.Next()) * rmax * 0.78f;
            const jpov::Vec3f c = {c0.x() + std::cos(a) * rr,
                                   y + rng.Range(-70.0f, 70.0f),
                                   c0.z() + std::sin(a) * rr * 0.78f};
            const float rad = (1.0f - 0.45f * h) * rng.Range(180.0f, 330.0f);
            add_puff(c, rad, rng.Range(0.72f, 1.05f),
                     rng.Range(0.0f, 6.2831853f), rng.Range(-0.35f, 0.35f));
        }
        // 边缘小团：把轮廓从"球串"打碎成花椰菜边。
        for (int i = 0; i < 46; ++i) {
            const float h = std::pow(rng.Next(), 0.9f);
            const float y = kBaseY + h * (kTopY - kBaseY);
            const float rmax = 720.0f * (1.0f - h) + 300.0f;
            const float a = rng.Range(0.0f, 6.2831853f);
            const float rr = rmax * rng.Range(0.74f, 0.94f);
            const jpov::Vec3f c = {c0.x() + std::cos(a) * rr,
                                   y + rng.Range(-40.0f, 90.0f),
                                   c0.z() + std::sin(a) * rr * 0.78f};
            add_puff(c, rng.Range(55.0f, 135.0f), rng.Range(0.55f, 0.95f),
                     rng.Range(0.0f, 6.2831853f), rng.Range(-0.5f, 0.5f));
        }
    } else if (scene == 1) {
        // 云场：5 朵不同距离/尺度，制造纵深与空气透视。
        struct Mass { float x, z, y, scale; };
        const Mass masses[] = {
            {-2600.0f, -4200.0f, 2300.0f, 1.00f},
            { 2200.0f, -5600.0f, 2500.0f, 1.15f},
            { -500.0f, -8600.0f, 2700.0f, 1.45f},
            { 5200.0f, -9800.0f, 2650.0f, 1.70f},
            {-6200.0f, -11000.0f, 2850.0f, 1.95f},
        };
        for (const Mass& m : masses) {
            const int kCount = 26;
            for (int i = 0; i < kCount; ++i) {
                const float h = std::pow(rng.Next(), 0.9f);
                const float rmax = (420.0f * (1.0f - h) + 170.0f) * m.scale;
                const float a = rng.Range(0.0f, 6.2831853f);
                const float rr = std::sqrt(rng.Next()) * rmax;
                const jpov::Vec3f c = {m.x + std::cos(a) * rr,
                                       m.y + h * 900.0f * m.scale +
                                           rng.Range(-50.0f, 50.0f),
                                       m.z + std::sin(a) * rr * 0.8f};
                add_puff(c, (110.0f + 130.0f * (1.0f - h)) * m.scale *
                                rng.Range(0.75f, 1.25f),
                         rng.Range(0.7f, 1.0f), rng.Range(0.0f, 6.2831853f),
                         rng.Range(-0.3f, 0.3f));
            }
        }
    } else {
        // 云海：12 朵铺满天空，远的一层更低更扁（+ 空气透视会把它洗淡）。
        for (int k = 0; k < 12; ++k) {
            const float x = rng.Range(-9000.0f, 9000.0f);
            const float z = rng.Range(-15000.0f, -4200.0f);
            const float dist_scale = std::clamp(-z / 8000.0f, 0.8f, 2.2f);
            const float y = rng.Range(2100.0f, 3000.0f);
            const int kCount = 14 + static_cast<int>(rng.Next() * 10.0f);
            for (int i = 0; i < kCount; ++i) {
                const float h = std::pow(rng.Next(), 0.9f);
                const float rmax = (360.0f * (1.0f - h) + 150.0f) * dist_scale;
                const float a = rng.Range(0.0f, 6.2831853f);
                const float rr = std::sqrt(rng.Next()) * rmax;
                const jpov::Vec3f c = {x + std::cos(a) * rr,
                                       y + h * 700.0f * dist_scale,
                                       z + std::sin(a) * rr * 0.8f};
                add_puff(c, (90.0f + 120.0f * (1.0f - h)) * dist_scale *
                                rng.Range(0.8f, 1.3f),
                         rng.Range(0.65f, 1.0f), rng.Range(0.0f, 6.2831853f),
                         rng.Range(-0.3f, 0.3f));
            }
        }
    }
    return cmd;
}

// 体积档场景：一个 ParticleCloud = 一**朵**云的包围盒（连续场，不是一堆球）。
jpov::ParticleCloudCommand BuildVolumeScene(int scene, uint32_t seed) {
    jpov::ParticleCloudCommand cmd;
    cmd.shape = jpov::CloudParticleShape::kVolumeBox;
    // 消光压低：内部仍然很快饱和，但**边缘**能保持半透明（塑料感的根因是 sigma 太大，
    // 云在到达轮廓前就已经 alpha=1）。
    cmd.sigma = 0.014f;
    cmd.view_steps = 56;   // 步长 ~1/56 盒厚：够看到 50 m 级的边缘细节
    cmd.noise_amp = 0.75f;
    cmd.feature_m = 750.0f;
    cmd.brightness = 1.75f;

    CloudRng rng{seed};
    auto add_box = [&](float x, float y, float z, float rx, float ry, float rz,
                       float dens, float feature) {
        jpov::CloudParticle p;
        p.center = {x, y, z};
        p.radii = {rx, ry, rz};
        p.density = dens;
        p.seed = rng.Next() * 97.0f;
        cmd.particles.push_back(p);
        (void)feature;
    };

    if (scene == 0) {
        // 单朵积云：宽底、圆顶。
        cmd.feature_m = 110.0f;
        add_box(0.0f, 2450.0f, -4300.0f, 900.0f, 780.0f, 760.0f, 1.0f, 620.0f);
    } else if (scene == 1) {
        // 三朵不同距离/尺度：看纵深与空气透视。
        cmd.feature_m = 150.0f;
        add_box(-2500.0f, 2250.0f, -3800.0f, 620.0f, 520.0f, 560.0f, 0.95f, 700.0f);
        add_box( 2300.0f, 2450.0f, -6200.0f, 820.0f, 640.0f, 720.0f, 1.0f, 850.0f);
        add_box( -600.0f, 2650.0f, -9800.0f, 1150.0f, 820.0f, 980.0f, 1.0f, 1100.0f);
    } else {
        // 云海：6 朵铺开，远的更大更淡（air perspective 负责淡）。
        cmd.feature_m = 180.0f;
        const float xs[] = {-6200.0f, -2100.0f, 2400.0f, 6800.0f, -4200.0f, 4600.0f};
        const float zs[] = {-4600.0f, -6200.0f, -5200.0f, -7600.0f, -11000.0f, -13000.0f};
        const float ys[] = {2250.0f, 2400.0f, 2350.0f, 2550.0f, 2750.0f, 2900.0f};
        const float ss[] = {0.85f, 1.00f, 0.95f, 1.25f, 1.55f, 1.80f};
        for (int i = 0; i < 6; ++i) {
            add_box(xs[i], ys[i], zs[i], 700.0f * ss[i], 520.0f * ss[i],
                    620.0f * ss[i], 0.95f + 0.05f * static_cast<float>(i),
                    cmd.feature_m * ss[i]);
        }
    }
    return cmd;
}

// 数两张图有多少像素不同（用于测"云覆盖了多少屏幕像素"）。
int CountDifferentPixels(const std::string& a, const std::string& b, int threshold) {
    int wa = 0, ha = 0, na = 0;
    int wb = 0, hb = 0, nb = 0;
    unsigned char* pa = stbi_load(a.c_str(), &wa, &ha, &na, 4);
    unsigned char* pb = stbi_load(b.c_str(), &wb, &hb, &nb, 4);
    int count = 0;
    if (pa != nullptr && pb != nullptr && wa == wb && ha == hb) {
        for (int i = 0; i < wa * ha; ++i) {
            const unsigned char* x = pa + i * 4;
            const unsigned char* y = pb + i * 4;
            if (std::abs(static_cast<int>(x[0]) - static_cast<int>(y[0])) > threshold ||
                std::abs(static_cast<int>(x[1]) - static_cast<int>(y[1])) > threshold ||
                std::abs(static_cast<int>(x[2]) - static_cast<int>(y[2])) > threshold) {
                ++count;
            }
        }
    }
    if (pa != nullptr) { stbi_image_free(pa); }
    if (pb != nullptr) { stbi_image_free(pb); }
    return count;
}

// 成本实验：分辨率 × 步数 × 场景 的扫谱 + 覆盖率 / 每像素成本。
int RunBenchVolumeClouds(const std::string& out_dir) {
    struct Res { int w; int h; };
    const Res kRes[] = {{1280, 720}, {640, 360}};
    const int kSteps[] = {16, 28, 56};

    for (const Res& res : kRes) {
        JPOV::Config cfg;
        cfg.title  = "JPOV — 体积云成本实验（headless）";
        cfg.width  = res.w;
        cfg.height = res.h;
        cfg.headless = true;
        cfg.fonts = {
            {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
            {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
        };
        jpov_skylight::SkylightApp app(cfg);
        app.SetShowPanel(false);
        app.SetShowScene(false);
        app.SetSmaa(false);          // 成本只测云本身
        app.Init();

        jpov::WindowInfo winfo;
        winfo.width  = res.w;
        winfo.height = res.h;
        jpov::InputSnapshot input{};
        app.view_ = jpov_viewer::DefaultView();
        app.view_.phi   = -0.55;
        app.view_.theta = 0.0;
        app.view_.R     = 9.5;
        app.deg_.turbidity = 2.6f;
        app.deg_.sun_elev_deg = 44.0f;
        app.deg_.sun_azim_deg = 68.0f;
        const jpov::Vec3f sun_dir = jpov_skylight::DirFromAngles(44.0f, 68.0f);

        auto shoot = [&](const std::string& name) {
            app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo,
                        (out_dir + "/" + name + ".png").c_str());
        };
        auto time_three = [&](const std::string& name) {
            double best = 1e9;
            for (int i = 0; i < 3; ++i) {
                const auto t0 = std::chrono::steady_clock::now();
                shoot(name);
                const auto t1 = std::chrono::steady_clock::now();
                best = std::min(best, std::chrono::duration<double, std::milli>(t1 - t0).count());
            }
            return best;
        };

        app.ClearParticleCloud();
        const double baseline_ms = time_three("bench_base");
        LOG(INFO) << "volume bench: res=" << res.w << "x" << res.h
                  << " baseline=" << baseline_ms << " ms";

        for (int scene : {0, 2}) {
            for (int steps : kSteps) {
                jpov::ParticleCloudCommand cmd = BuildVolumeScene(scene, 20261207u);
                cmd.view_steps = steps;
                ApplySunVisibility(&cmd, sun_dir, cmd.sigma);
                // 交替测（无云/有云）5 对取各自 min：抵消 llvmpipe 的时漂。
                double best_base = 1e9;
                double best_with = 1e9;
                for (int k = 0; k < 5; ++k) {
                    app.ClearParticleCloud();
                    {
                        const auto t0 = std::chrono::steady_clock::now();
                        shoot("bench_ping");
                        const auto t1 = std::chrono::steady_clock::now();
                        best_base = std::min(best_base,
                            std::chrono::duration<double, std::milli>(t1 - t0).count());
                    }
                    app.SetParticleCloud(cmd);
                    {
                        const auto t0 = std::chrono::steady_clock::now();
                        shoot("bench_pong");
                        const auto t1 = std::chrono::steady_clock::now();
                        best_with = std::min(best_with,
                            std::chrono::duration<double, std::milli>(t1 - t0).count());
                    }
                }
                const double cloud_ms = best_with - best_base;

                shoot("bench_with_final");
                app.ClearParticleCloud();
                shoot("bench_without_final");

                const std::string with_png = out_dir + "/bench_with_final.png";
                const std::string without_png = out_dir + "/bench_without_final.png";
                const int covered = CountDifferentPixels(with_png, without_png, /*threshold=*/4);
                const double coverage = 100.0 * static_cast<double>(covered) /
                                        static_cast<double>(res.w * res.h);
                const double nsamples = static_cast<double>(covered) *
                                        static_cast<double>(steps);
                LOG(INFO) << "volume bench: scene" << scene << " steps=" << steps
                          << " base=" << best_base << " with=" << best_with
                          << " cloud=" << cloud_ms << " ms, covered=" << covered
                          << " px (" << coverage << "%), samples~" << nsamples
                          << " (density evals ~" << nsamples * 11.0
                          << "), cost/covered-px="
                          << (cloud_ms / std::max(covered, 1)) << " ms";

                app.SetParticleCloud(cmd);   // 下一轮继续用它计时
            }
        }
        app.ClearParticleCloud();
        app.Finalize();
    }
    LOG(INFO) << "volume cloud bench done: " << out_dir;
    return 0;
}

// 多朵小团：专门用来单独验证 BSM（形状沿用之前的体积档小云）。
// 刻意摆一朵**更高、在太阳上游**的小云，让它的影子落在下游的大云上 ——
// 这样 OFF/ON 的唯一差别就是 BSM。
jpov::ParticleCloudCommand BuildPuffFieldScene(uint32_t seed) {
    jpov::ParticleCloudCommand cmd;
    cmd.shape = jpov::CloudParticleShape::kVolumeBox;
    cmd.sigma = 0.026f;
    cmd.view_steps = 56;
    cmd.noise_amp = 0.75f;
    cmd.feature_m = 180.0f;
    cmd.brightness = 1.45f;

    CloudRng rng{seed};
    struct Puff { float x, y, z, rx, ry, rz, density; };
    const Puff puffs[] = {
        // 下游的大云（接收者）
        {0.0f, 2300.0f, -6000.0f, 900.0f, 700.0f, 820.0f, 1.00f},
        // 上游更高的小云（投射者）：太阳从 +X 来，影子朝 −X 落在上面那朵
        {1300.0f, 2950.0f, -6000.0f, 420.0f, 360.0f, 400.0f, 0.95f},
        // 另外三朵，拉开距离，只验证"不影响不该影响的地方"
        {-3600.0f, 2450.0f, -5200.0f, 560.0f, 440.0f, 520.0f, 1.00f},
        {3600.0f, 2550.0f, -8200.0f, 720.0f, 560.0f, 660.0f, 1.00f},
        {-2200.0f, 2650.0f, -9200.0f, 820.0f, 620.0f, 760.0f, 1.00f},
    };
    for (const Puff& p : puffs) {
        jpov::CloudParticle c;
        c.center = {p.x, p.y, p.z};
        c.radii = {p.rx, p.ry, p.rz};
        c.density = p.density;
        c.seed = rng.Next() * 97.0f;
        cmd.particles.push_back(c);
    }
    return cmd;
}


// ── 云场景长廊：形状 / 层叠 / 光照的发散试验 ─────────────────────────────────
// 一个 ParticleCloudCommand = 一整帧的云；同帧内所有云共享 sigma/noise_amp/
// feature_m（**每实例只有 center/radii/密度/朝向/种子**），所以「薄卷云」靠
// density 低 + 极扁 radii 来伪造，而不是另开一套参数。
struct GalleryShot {
    const char* name;
    float sun_elev_deg;
    float sun_azim_deg;
    float turbidity;
    double view_phi;
    double view_theta;
    double view_r;
    jpov::ParticleCloudCommand cmd;
};

struct CloudSpec {
    float x, y, z;
    float rx, ry, rz;
    float density;
};

void AddClouds(jpov::ParticleCloudCommand* cmd, CloudRng* rng,
               const CloudSpec* specs, int n) {
    for (int i = 0; i < n; ++i) {
        const CloudSpec& s = specs[i];
        jpov::CloudParticle c;
        c.center = {s.x, s.y, s.z};
        c.radii = {s.rx, s.ry, s.rz};
        c.density = s.density;
        c.seed = rng->Next() * 97.0f;
        c.yaw = rng->Range(0.0f, 6.2831853f);
        c.tilt = rng->Range(-0.15f, 0.15f);
        cmd->particles.push_back(c);
    }
}

jpov::ParticleCloudCommand MakeGalleryClouds(int id, uint32_t seed) {
    jpov::ParticleCloudCommand cmd;
    cmd.shape = jpov::CloudParticleShape::kVolumeBox;
    cmd.sigma = 0.026f;
    cmd.view_steps = 56;
    cmd.noise_amp = 0.75f;
    cmd.feature_m = 180.0f;
    cmd.brightness = 1.45f;
    CloudRng rng{seed};

    if (id == 1) {   // 积云场：远近/大小/高度都拉开
        cmd.sigma = 0.025f;
        cmd.feature_m = 140.0f;
        cmd.noise_amp = 0.82f;
        const CloudSpec c[] = {
            {-3800, 2250,  -9000,  700, 520,  620, 0.95f},
            {-1800, 2400,  -6200,  620, 500,  580, 1.00f},
            {  900, 2550,  -7200,  780, 620,  700, 1.00f},
            { 3200, 2350,  -8600,  660, 480,  600, 0.95f},
            { 5200, 2500, -11500,  900, 640,  820, 1.00f},
            {-6200, 2600, -12000, 1000, 700,  900, 1.00f},
            { 1800, 2100, -12000,  560, 420,  520, 0.90f},
            { -800, 2800, -14000, 1200, 760, 1000, 1.00f},
            { 5600, 2400,  -7000,  520, 400,  480, 0.90f},
        };
        AddClouds(&cmd, &rng, c, 9);
    } else if (id == 2) {   // 层积云：几乎连成一片的扁盘，留缝
        cmd.sigma = 0.031f;
        cmd.noise_amp = 0.70f;
        cmd.feature_m = 380.0f;
        cmd.brightness = 1.35f;
        cmd.view_steps = 192;   // 掠视时盒内光程 10+ km：步长必须 ≤ 云顶淡出宽度
        // 不规则重叠：读成"一片"而不是"一盘盘"。扁盒之间相互穿插，
        // 只有上表面与缝隙可见 —— 这是层积云的典型外观。
        // 一整块：相交的多个半透明盒会产生**硬接缝**（混合顺序无解），
        // 云海必须是**一个**体积。
        {
            CloudSpec c;
            c.x = 0.0f;
            c.y = 1950.0f;
            c.z = -11000.0f;
            c.rx = 8000.0f;
            c.ry = 240.0f;
            c.rz = 6000.0f;
            c.density = 0.58f;   // 半透明：侵蚀出的薄处才看得见
            AddClouds(&cmd, &rng, &c, 1);
        }
    } else if (id == 3) {   // 积雨云：塔身 + 砧状顶
        cmd.sigma = 0.028f;
        cmd.noise_amp = 0.78f;
        cmd.feature_m = 170.0f;
        cmd.view_steps = 72;
        cmd.feature_m = 135.0f;
        cmd.noise_amp = 0.86f;
        const CloudSpec c[] = {
            // 一根**连续**的塔身：单盒拉高，锥度由 taper 提供。
            {   0, 2900, -7000,  820, 1700,  760, 1.00f},
            // 底部铺开（入流区）
            {   0, 1450, -7000, 1150,  360, 1000, 0.95f},
            // 砧：三块错开叠放，避免单个"圆盘"的硬边
            {-280, 4400, -7120, 1120,  400,  920, 1.00f},
            { 340, 4550, -6880,  900,  340,  760, 1.00f},
            {  60, 4200, -7000,  520,  260,  480, 1.00f},
        };
        AddClouds(&cmd, &rng, c, 5);
    } else if (id == 4) {   // 云街：一列，影子沿街传递
        cmd.sigma = 0.026f;
        cmd.feature_m = 180.0f;
        // 沿 −Z 排成一列：相机 θ=0 正对街道，近大远小。
        for (int i = 0; i < 6; ++i) {
            CloudSpec c;
            c.x = (i % 2 == 0 ? -1.0f : 1.0f) * rng.Range(240.0f, 620.0f);
            c.y = 2350.0f + rng.Range(-110.0f, 110.0f);
            c.z = -4200.0f - static_cast<float>(i) * 1500.0f;
            c.rx = 430.0f + rng.Range(-50.0f, 60.0f);
            c.ry = 360.0f + rng.Range(-40.0f, 50.0f);
            c.rz = 420.0f + rng.Range(-40.0f, 50.0f);
            c.density = 0.95f;
            AddClouds(&cmd, &rng, &c, 1);
        }
    } else if (id == 5) {   // 低太阳逆光：同一批积云，看银边与长影
        cmd.sigma = 0.026f;
        cmd.brightness = 1.70f;
        const CloudSpec c[] = {
            {-2200, 2300,  -5200,  820, 620,  740, 1.05f},
            {  -100, 2500,  -4600,  760, 600,  700, 1.05f},
            { 2200, 2400,  -6200,  880, 680,  800, 1.05f},
            {-4000, 2700,  -8000, 1000, 760,  900, 1.00f},
            { 3400, 2600,  -9000, 1100, 780,  980, 1.00f},
        };
        AddClouds(&cmd, &rng, c, 5);
    } else if (id == 6) {   // 卷云：极扁、低密度、大特征尺度
        cmd.sigma = 0.020f;
        cmd.noise_amp = 0.45f;
        cmd.feature_m = 520.0f;
        cmd.brightness = 1.30f;
        const CloudSpec c[] = {
            {-2600, 4300, -7500, 2100, 150,  620, 0.42f},
            {   500, 4500, -6800, 2400, 130,  520, 0.38f},
            {  3000, 4250, -9000, 1900, 170,  700, 0.40f},
            {-4600, 4650, -10000, 2600, 140,  800, 0.35f},
            {  1200, 4800, -10500, 2200, 120,  600, 0.33f},
        };
        AddClouds(&cmd, &rng, c, 5);
    } else if (id == 7) {   // 三层叠置：低太阳把上层影子投到下层
        cmd.sigma = 0.026f;
        cmd.feature_m = 200.0f;
        const CloudSpec c[] = {
            {-2600, 1700, -5200, 760, 480, 680, 1.00f},
            {    0, 1750, -5400, 800, 510, 700, 1.00f},
            { 2600, 1700, -5200, 740, 470, 660, 1.00f},
            {-1400, 3200, -7600, 680, 450, 600, 1.00f},
            { 1500, 3250, -7800, 660, 440, 590, 1.00f},
            {    0, 4300, -9800, 950, 380, 760, 1.00f},
        };
        AddClouds(&cmd, &rng, c, 6);
    } else if (id == 8 || id == 9) {   // 主角 + 卫星云
        cmd.sigma = 0.025f;
        cmd.view_steps = 64;
        const CloudSpec c[] = {
            {    0, 2700,  -7200, 1500, 1050, 1350, 1.05f},
            {-2600, 2300,  -6000,  420,  330,  380, 0.95f},
            { 2800, 2500,  -8500,  520,  400,  470, 1.00f},
            {-1200, 3100, -10500,  380,  300,  340, 0.90f},
            { 3600, 2200,  -6000,  340,  270,  300, 0.90f},
        };
        AddClouds(&cmd, &rng, c, 5);
    }
    return cmd;
}

int RunCaptureCloudGallery(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title  = "JPOV — 云场景长廊（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };
    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetShowScene(false);
    app.SetSmaa(true, 0.08f);
    app.Init();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    struct Setup {
        const char* name;
        float elev, azim, turb;
        double phi, theta, r;
    };
    const Setup setups[] = {
        {"g1_cumulus_field",   26.0f,  90.0f, 3.0f, -0.22, 0.00, 12.0},
        {"g2_stratocumulus",   32.0f,  70.0f, 3.0f, -0.10, 0.00, 14.0},
        {"g3_cumulonimbus",    24.0f, 100.0f, 2.8f, -0.28, 0.25, 13.0},
        {"g4_cloud_street",    20.0f,  88.0f, 3.0f, -0.16, 0.30, 12.0},
        {"g5_backlit_low",      7.0f, 168.0f, 6.0f, -0.20, 0.00, 12.0},
        {"g6_cirrus",          36.0f, 130.0f, 2.4f, -0.46, 0.15, 12.0},
        {"g7_three_layers",    15.0f,  82.0f, 3.2f, -0.12, 0.00, 14.0},
        {"g8_hero",            22.0f,  70.0f, 3.0f, -0.16, 0.10, 12.0},
        {"g9_sunset",           8.0f, 172.0f, 6.0f, -0.14, 0.05, 12.0},
    };

    for (int i = 0; i < static_cast<int>(sizeof(setups) / sizeof(setups[0])); ++i) {
        const Setup& st = setups[i];
        app.deg_.turbidity = st.turb;
        app.deg_.daylight_season = 0.0f;
        app.deg_.sun_elev_deg = st.elev;
        app.deg_.sun_azim_deg = st.azim;
        app.view_.phi = st.phi;
        app.view_.theta = st.theta;
        app.view_.R = st.r;

        jpov::ParticleCloudCommand cmd = MakeGalleryClouds(i + 1, 20261207u + static_cast<uint32_t>(i) * 131u);
        cmd.use_bsm = true;
        ApplySunVisibility(&cmd,
                           jpov_skylight::DirFromAngles(st.elev, st.azim),
                           cmd.sigma);
        app.SetParticleCloud(cmd);

        const std::string path = out_dir + "/" + st.name + ".png";
        const auto t0 = std::chrono::steady_clock::now();
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
        const auto t1 = std::chrono::steady_clock::now();
        LOG(INFO) << "gallery " << st.name << ": "
                  << std::chrono::duration<double, std::milli>(t1 - t0).count()
                  << " ms, clouds=" << cmd.particles.size();
    }
    LOG(INFO) << "gallery done: " << out_dir;
    return 0;
}

int RunCaptureBsm(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title  = "JPOV — 云 BSM before/after（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };
    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetShowScene(false);
    app.SetSmaa(true, 0.08f);
    app.Init();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = -0.30;   // 仰视 ~17°：多朵小团全部入画，不出现地平线
    app.view_.theta = 0.0;
    app.view_.R     = 9.5;

    auto shoot = [&](const std::string& name) {
        const std::string path = out_dir + "/" + name + ".png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
    };
    auto set_light = [&](float elev, float azim, float turb) {
        app.deg_.turbidity = turb;
        app.deg_.daylight_season = 0.0f;
        app.deg_.sun_elev_deg = elev;
        app.deg_.sun_azim_deg = azim;
    };
    auto shoot_pair = [&](const std::string& base_name) {
        // **唯一变量**：use_bsm。其余命令逐字段相同。
        jpov::ParticleCloudCommand cmd = BuildPuffFieldScene(20261207u);
        ApplySunVisibility(&cmd,
                           jpov_skylight::DirFromAngles(app.deg_.sun_elev_deg,
                                                        app.deg_.sun_azim_deg),
                           cmd.sigma);
        cmd.use_bsm = false;
        app.SetParticleCloud(cmd);
        shoot(base_name + "_off");
        cmd.use_bsm = true;
        app.SetParticleCloud(cmd);
        shoot(base_name + "_on");
    };

    // ① 多朵小团，25° 侧光（上游小云的影子应落在下游大云上）
    set_light(25.0f, 90.0f, 3.0f);
    shoot_pair("bsm_puffs25");
    // ② 40°（影子短，主要验证不误伤）
    set_light(40.0f, 75.0f, 2.6f);
    shoot_pair("bsm_puffs40");
    // ③ 单朵积云（验证 BSM 只影响自阴影）
    set_light(30.0f, 70.0f, 2.6f);
    {
        jpov::ParticleCloudCommand cmd = BuildVolumeScene(0, 20261207u);
        ApplySunVisibility(&cmd,
                           jpov_skylight::DirFromAngles(app.deg_.sun_elev_deg,
                                                        app.deg_.sun_azim_deg),
                           cmd.sigma);
        cmd.use_bsm = false;
        app.SetParticleCloud(cmd);
        shoot("bsm_cumulus_off");
        cmd.use_bsm = true;
        app.SetParticleCloud(cmd);
        shoot("bsm_cumulus_on");
    }

    auto diff = [&](const std::string& a, const std::string& b) {
        return CountDifferentPixels(out_dir + "/" + a + ".png",
                                    out_dir + "/" + b + ".png", /*threshold=*/4);
    };
    LOG(INFO) << "bsm diff puffs25: " << diff("bsm_puffs25_off", "bsm_puffs25_on")
              << " px";
    LOG(INFO) << "bsm diff puffs40: " << diff("bsm_puffs40_off", "bsm_puffs40_on")
              << " px";
    LOG(INFO) << "bsm diff cumulus: " << diff("bsm_cumulus_off", "bsm_cumulus_on")
              << " px";

    // ④ 成本（同一场景，只切 use_bsm）
    auto time_three = [&](const std::string& name) {
        double best = 1e9;
        for (int i = 0; i < 3; ++i) {
            const auto t0 = std::chrono::steady_clock::now();
            shoot(name);
            const auto t1 = std::chrono::steady_clock::now();
            best = std::min(best, std::chrono::duration<double, std::milli>(t1 - t0).count());
        }
        return best;
    };
    set_light(25.0f, 90.0f, 3.0f);
    app.ClearParticleCloud();
    const double base = time_three("bsm_bench_base");
    jpov::ParticleCloudCommand bench_cmd = BuildPuffFieldScene(20261207u);
    bench_cmd.use_bsm = false;
    app.SetParticleCloud(bench_cmd);
    const double off = time_three("bsm_bench_off");
    bench_cmd.use_bsm = true;
    app.SetParticleCloud(bench_cmd);
    const double on = time_three("bsm_bench_on");
    LOG(INFO) << "bsm bench: base=" << base << " ms, off=" << off
              << " (cloud " << (off - base) << "), on=" << on
              << " (cloud+bsm " << (on - base) << ")";
    app.ClearParticleCloud();

    LOG(INFO) << "bsm capture done: " << out_dir;
    app.Finalize();
    return 0;
}

int RunCaptureVolumeClouds(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title  = "JPOV — 体积云 · 盒内连续场（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetShowScene(false);
    app.SetSmaa(true, 0.08f);
    app.Init();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    app.view_ = jpov_viewer::DefaultView();
    // 仰视 ~31.5°：画幅底边在地平线之上，不出现"灰板"地平线。
    app.view_.phi   = -0.55;
    app.view_.theta = 0.0;
    app.view_.R     = 9.5;

    auto shoot = [&](const std::string& name) {
        const std::string path = out_dir + "/" + name + ".png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
    };
    auto set_light = [&](float elev, float azim, float turb) {
        app.deg_.turbidity = turb;
        app.deg_.daylight_season = 0.0f;
        app.deg_.sun_elev_deg = elev;
        app.deg_.sun_azim_deg = azim;
    };
    auto sun_dir_now = [&]() {
        return jpov_skylight::DirFromAngles(app.deg_.sun_elev_deg,
                                            app.deg_.sun_azim_deg);
    };

    struct Shot { int scene; float elev; float azim; float turb; const char* name; };
    const Shot shots[] = {
        {0, 44.0f, 68.0f, 2.6f, "volume_single_noon"},
        {0,  9.0f, 108.0f, 4.2f, "volume_single_sunset"},
        {1, 40.0f, 72.0f, 2.8f, "volume_three_noon"},
        {1, 10.0f, 112.0f, 4.0f, "volume_three_sunset"},
        {2, 36.0f, 76.0f, 3.0f, "volume_sea_noon"},
        {2, 11.0f, 116.0f, 4.2f, "volume_sea_sunset"},
    };
    for (const Shot& sh : shots) {
        set_light(sh.elev, sh.azim, sh.turb);
        jpov::ParticleCloudCommand cmd = BuildVolumeScene(sh.scene, 20261207u);
        ApplySunVisibility(&cmd, sun_dir_now(), cmd.sigma);
        LOG(INFO) << "volume cloud: " << sh.name
                  << " boxes=" << cmd.particles.size();
        app.SetParticleCloud(cmd);
        shoot(sh.name);
    }
    app.ClearParticleCloud();

    // 耗时
    auto time_three = [&]() {
        double best_ms = 1e9;
        for (int i = 0; i < 3; ++i) {
            const std::chrono::steady_clock::time_point t0 =
                std::chrono::steady_clock::now();
            shoot("volume_bench");
            const std::chrono::steady_clock::time_point t1 =
                std::chrono::steady_clock::now();
            const double ms =
                std::chrono::duration<double, std::milli>(t1 - t0).count();
            best_ms = std::min(best_ms, ms);
        }
        return best_ms;
    };
    set_light(44.0f, 68.0f, 2.6f);
    app.ClearParticleCloud();
    const double baseline_ms = time_three();
    LOG(INFO) << "volume cloud bench: baseline = " << baseline_ms << " ms";
    for (int scene = 0; scene < 3; ++scene) {
        jpov::ParticleCloudCommand cmd = BuildVolumeScene(scene, 20261207u);
        ApplySunVisibility(&cmd, sun_dir_now(), cmd.sigma);
        app.SetParticleCloud(cmd);
        const double ms = time_three();
        LOG(INFO) << "volume cloud bench: scene" << scene
                  << " boxes=" << cmd.particles.size() << " = " << ms
                  << " ms, cloud cost = " << (ms - baseline_ms) << " ms";
    }
    app.ClearParticleCloud();

    LOG(INFO) << "volume cloud capture done: " << out_dir;
    app.Finalize();
    return 0;
}

int RunCaptureCloudscape(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title  = "JPOV — 体积云 · 真实档（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetShowScene(false);
    app.SetSmaa(true, 0.08f);   // 云的软边最怕锯齿；开 SMAA 直接去掉"卡通描边"感
    app.Init();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    app.view_ = jpov_viewer::DefaultView();
    // 仰视 ~18°：画面里不出现地平线/地面（"灰板"是卡通感的一大来源）。
    app.view_.phi   = -0.32;
    app.view_.theta = 0.0;
    app.view_.R     = 9.5;

    auto shoot = [&](const std::string& name) {
        const std::string path = out_dir + "/" + name + ".png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
    };
    auto set_light = [&](float elev, float azim, float turb) {
        app.deg_.turbidity = turb;
        app.deg_.daylight_season = 0.0f;
        app.deg_.sun_elev_deg = elev;
        app.deg_.sun_azim_deg = azim;
    };
    auto sun_dir_now = [&]() {
        return jpov_skylight::DirFromAngles(app.deg_.sun_elev_deg,
                                            app.deg_.sun_azim_deg);
    };

    // 三组场景 × 两种光 = 6 张。
    struct Shot { int scene; float elev; float azim; float turb; const char* name; };
    const Shot shots[] = {
        {0, 46.0f, 68.0f, 2.6f, "cloud_tower_noon"},
        {0,  9.0f, 108.0f, 4.2f, "cloud_tower_sunset"},
        {1, 38.0f, 72.0f, 2.8f, "cloud_field_noon"},
        {1, 10.0f, 112.0f, 4.0f, "cloud_field_sunset"},
        {2, 34.0f, 76.0f, 3.0f, "cloud_sea_noon"},
        {2, 11.0f, 116.0f, 4.2f, "cloud_sea_sunset"},
    };

    for (const Shot& sh : shots) {
        set_light(sh.elev, sh.azim, sh.turb);
        jpov::ParticleCloudCommand cmd = BuildRealScene(sh.scene, 20261207u);
        ApplySunVisibility(&cmd, sun_dir_now(), cmd.sigma);
        float vmin = 1.0f, vmax = 0.0f, vsum = 0.0f;
        for (const jpov::CloudParticle& pc : cmd.particles) {
            vmin = std::min(vmin, pc.sun_visibility);
            vmax = std::max(vmax, pc.sun_visibility);
            vsum += pc.sun_visibility;
        }
        LOG(INFO) << "cloudscape: " << sh.name << " particles=" << cmd.particles.size()
                  << " visibility[min/avg/max]=" << vmin << "/"
                  << (vsum / static_cast<float>(cmd.particles.size())) << "/" << vmax;
        app.SetParticleCloud(cmd);
        shoot(sh.name);
    }
    app.ClearParticleCloud();

    // 耗时（同进程 baseline 相减，3 次取 min）。
    auto time_three = [&]() {
        double best_ms = 1e9;
        for (int i = 0; i < 3; ++i) {
            const std::chrono::steady_clock::time_point t0 =
                std::chrono::steady_clock::now();
            shoot("cloud_bench");
            const std::chrono::steady_clock::time_point t1 =
                std::chrono::steady_clock::now();
            const double ms =
                std::chrono::duration<double, std::milli>(t1 - t0).count();
            best_ms = std::min(best_ms, ms);
        }
        return best_ms;
    };
    set_light(46.0f, 68.0f, 2.6f);
    app.ClearParticleCloud();
    const double baseline_ms = time_three();
    LOG(INFO) << "cloudscape bench: baseline = " << baseline_ms << " ms";
    for (int scene = 0; scene < 3; ++scene) {
        jpov::ParticleCloudCommand cmd = BuildRealScene(scene, 20261207u);
        ApplySunVisibility(&cmd, sun_dir_now(), cmd.sigma);
        app.SetParticleCloud(cmd);
        const double ms = time_three();
        LOG(INFO) << "cloudscape bench: scene" << scene
                  << " particles=" << cmd.particles.size() << " = " << ms
                  << " ms, cloud cost = " << (ms - baseline_ms) << " ms";
    }
    app.ClearParticleCloud();

    LOG(INFO) << "cloudscape capture done: " << out_dir;
    app.Finalize();
    return 0;
}

// ── 随机云海（2026-12-08）：一圈扁盒拼成连续云海 + 几座塔，随机光/随机机位 ──
//
// 目的不是"验收某个参数"，而是**看整体像不像云**：每次换一套随机种子，
// 云量/高度/厚度/光照/视向全变。用法：
//   --capture-cloud-sea <out_dir> [--cloud-sea-count N] [--cloud-sea-seed S]
//
// 布局约定：所有盒子绕相机一圈（方位等分 + 抖动），保证任意 theta 都在云里；
// 海面层统一压在同一条高度带（1700~2100 m），塔从海面长出来。
jpov::ParticleCloudCommand BuildRandomCloudSea(uint32_t seed, double view_theta) {
    jpov::ParticleCloudCommand cmd;
    cmd.shape = jpov::CloudParticleShape::kVolumeBox;
    cmd.view_steps = 96;
    cmd.use_bsm = false;   // 云海尺度下 BSM 的光空间图太粗（见 --cloud-sea-bsm）
    CloudRng rng{seed};

    cmd.sigma      = rng.Range(0.026f, 0.036f);
    cmd.noise_amp  = rng.Range(0.75f, 0.92f);
    // 特征尺度按云体比例走（~0.25~0.4 × 半宽）——太大就成"光滑馒头"，没有花椰菜细节。
    cmd.feature_m  = rng.Range(130.0f, 240.0f);
    cmd.brightness = rng.Range(1.30f, 1.55f);

    // ⚠️ 云必须放在**相机视野内**：相机绕原点、看向原点，水平前方 = (−sinθ, 0, −cosθ)。
    // 之前按 360° 均匀撒，60° 画幅只看到 1/6，画面当然是"零星几朵"。
    const float st = static_cast<float>(std::sin(view_theta));
    const float ct = static_cast<float>(std::cos(view_theta));
    const jpov::Vec3f fwd   = {-st, 0.0f, -ct};
    const jpov::Vec3f right = { ct, 0.0f, -st};

    // 云场：距离对数均匀（近大远小）、横向铺开 ±45% 距离、视角 4°~18°。
    const int n = 22 + static_cast<int>(rng.Next() * 5.0f);   // 22~26 朵（铺满）
    for (int i = 0; i < n; ++i) {
        const float dist = std::exp(rng.Range(std::log(6500.0f),
                                              std::log(26000.0f)));
        const float lateral = rng.Range(-0.45f, 0.45f) * dist;
        const float elev = rng.Range(0.07f, 0.31f);          // 4°~18°
        const float half_w = dist * rng.Range(0.045f, 0.085f);
        jpov::CloudParticle p;
        p.center = {fwd.x() * dist + right.x() * lateral,
                    dist * std::tan(elev) + rng.Range(-50.0f, 50.0f),
                    fwd.z() * dist + right.z() * lateral};
        // 垂直别压太扁：0.5 以下会读成"飞碟/扁盘"（顶被削平）。
        p.radii = {half_w,
                   half_w * rng.Range(0.66f, 0.95f),
                   half_w * rng.Range(0.85f, 1.15f)};
        p.density = rng.Range(0.82f, 1.05f);
        p.seed = rng.Next() * 97.0f;
        cmd.particles.push_back(p);
    }

    // 2~3 朵"主角"：更近更大，给画面一个视觉锚点。
    const int n_hero = 2 + static_cast<int>(rng.Next() * 2.0f);
    for (int i = 0; i < n_hero; ++i) {
        const float dist = rng.Range(5200.0f, 8200.0f);
        const float lateral = rng.Range(-0.35f, 0.35f) * dist;
        const float elev = rng.Range(0.10f, 0.22f);
        const float half_w = dist * rng.Range(0.075f, 0.105f);
        jpov::CloudParticle p;
        p.center = {fwd.x() * dist + right.x() * lateral,
                    dist * std::tan(elev),
                    fwd.z() * dist + right.z() * lateral};
        p.radii = {half_w, half_w * rng.Range(0.70f, 0.95f),
                   half_w * rng.Range(0.90f, 1.20f)};
        p.density = rng.Range(0.90f, 1.08f);
        p.seed = rng.Next() * 97.0f;
        cmd.particles.push_back(p);
    }
    return cmd;
}

// ── 云型风格长廊：按 Danis 给的 4 张参考（团状/片状/稀疏/晚霞）配置 ──────────
// 用的是**人类可读配置**（interface/cloud_config.h），不是手摆盒子。
// ── 近距/穿云测试：相机离云面 1500 / 400 / 100 / 40 / 20 m，以及钻进云里 ──
// 目的：第三人称跟拍飞机穿云时，"云在 20~100 m 还能不能看"。
int RunCaptureCloudCloseup(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title  = "JPOV — 云近距/穿云";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };
    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetShowScene(false);
    app.SetSmaa(true, 0.08f);
    app.Init();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    app.deg_.turbidity = 2.8f;
    app.deg_.daylight_season = 0.0f;
    app.deg_.sun_elev_deg = 42.0f;
    app.deg_.sun_azim_deg = 60.0f;

    // 一朵云放在原点（相机轨道半径 = 到云心距离），半轴 300 m。
    const float kR = 300.0f;
    jpov::ParticleCloudCommand cmd;
    cmd.shape = jpov::CloudParticleShape::kVolumeBox;
    cmd.integrator = jpov::CloudIntegrator::kAnalyticCore;
    cmd.sigma = 0.030f;
    cmd.view_steps = 96;
    cmd.noise_amp = 0.80f;
    cmd.feature_m = 110.0f;
    cmd.brightness = 1.40f;
    {
        jpov::CloudParticle p;
        p.center = {0.0f, 0.0f, 0.0f};
        p.radii = {kR, kR * 0.8f, kR * 0.9f};
        p.density = 1.0f;
        p.seed = 7.0f;
        p.yaw = 1.0f;
        p.tilt = 0.2f;
        p.sun_visibility = 1.0f;
        cmd.particles.push_back(p);
    }
    app.SetParticleCloud(cmd);

    // 到**云面**的距离（负 = 已经钻进去）。
    const float kSurface[] = {1500.0f, 400.0f, 100.0f, 40.0f, 20.0f, -80.0f};
    for (float d : kSurface) {
        app.view_ = jpov_viewer::DefaultView();
        app.view_.phi = 0.0;
        app.view_.theta = 0.0;
        app.view_.R = kR + d;
        char name[64];
        std::snprintf(name, sizeof(name), "close_%+05.0fm", static_cast<double>(d));
        const std::string path = out_dir + "/" + name + ".png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
        LOG(INFO) << "closeup at " << d << " m from surface (R=" << app.view_.R << ")";
    }
    app.ClearParticleCloud();
    LOG(INFO) << "cloud closeup done: " << out_dir;
    app.Finalize();
    return 0;
}

int RunCaptureCloudStyles(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title  = "JPOV — 云海风格（配置驱动）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };
    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetShowScene(false);
    app.SetSmaa(true, 0.08f);
    app.Init();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    struct Style {
        const char* name;
        jpov::cloud::CloudSeaConfig cloud;
        float sun_elev_deg;
        float sun_azim_deg;
        float turbidity;
        float season;
        double view_phi;
        double view_theta;
    };
    auto mk = [](jpov::cloud::CloudType t) {
        jpov::cloud::CloudSeaConfig c;
        c.type = t;
        return c;
    };
    std::vector<Style> styles;

    {   // ① 团状：积云场（平底 + 圆顶 + 花椰菜边）
        Style s{"a_cumulus", mk(jpov::cloud::CloudType::kCumulus),
                46.0f, 62.0f, 2.6f, 0.0f, -0.52, 0.35};
        s.cloud.altitude_m = 1750.0f;
        s.cloud.thickness_m = 1400.0f;
        s.cloud.coverage = 0.55f;
        s.cloud.feature_scale_m = 760.0f;
        s.cloud.verticality = 0.70f;
        s.cloud.erosion = 0.80f;
        s.cloud.extinction_1pm = 0.030f;
        s.cloud.brightness = 1.35f;
        s.cloud.field_radius_m = 11000.0f;
        s.cloud.max_puffs = 40;
        s.cloud.layer_count = 2;
        s.cloud.layer_spread = 0.30f;
        s.cloud.layer_altitude_step_m = 1500.0f;
        styles.push_back(s);
    }
    {   // ② 片状：层积云云海（扁、成片、顶部起伏）
        Style s{"b_sheet", mk(jpov::cloud::CloudType::kStratocumulus),
                14.0f, 118.0f, 4.2f, -0.1f, -0.610, 0.0};
        s.cloud.altitude_m = 2000.0f;
        s.cloud.thickness_m = 420.0f;
        s.cloud.coverage = 0.88f;
        s.cloud.feature_scale_m = 1500.0f;
        s.cloud.verticality = 0.16f;
        s.cloud.erosion = 0.45f;
        s.cloud.extinction_1pm = 0.026f;
        s.cloud.brightness = 1.30f;
        s.cloud.field_radius_m = 20000.0f;
        s.cloud.max_puffs = 40;
        s.cloud.layer_count = 2;
        s.cloud.layer_spread = 0.22f;
        s.cloud.layer_altitude_step_m = 2600.0f;
        styles.push_back(s);
    }
    {   // ③ 稀疏：高空卷云 + 稀疏云块
        Style s{"c_sparse", mk(jpov::cloud::CloudType::kCirrus),
                6.0f, 96.0f, 5.0f, 0.15f, -0.620, 0.15};
        s.cloud.altitude_m = 3600.0f;
        s.cloud.thickness_m = 220.0f;
        s.cloud.coverage = 0.42f;
        s.cloud.feature_scale_m = 3000.0f;
        s.cloud.verticality = 0.09f;
        s.cloud.erosion = 0.60f;
        s.cloud.extinction_1pm = 0.014f;
        s.cloud.density = 0.9f;
        s.cloud.brightness = 1.25f;
        s.cloud.field_radius_m = 20000.0f;
        s.cloud.max_puffs = 30;
        s.cloud.layer_count = 2;
        s.cloud.layer_spread = 0.35f;
        s.cloud.layer_altitude_step_m = 1400.0f;
        s.cloud.aniso = 4.0f;
        styles.push_back(s);
    }
    {   // ④ 晚霞：高积云带（薄、横向、暖光透边）
        Style s{"d_sunset", mk(jpov::cloud::CloudType::kAltocumulus),
                5.0f, 168.0f, 5.0f, 0.25f, -0.590, 0.9};
        s.cloud.altitude_m = 3000.0f;
        s.cloud.thickness_m = 380.0f;
        s.cloud.coverage = 0.62f;
        s.cloud.feature_scale_m = 1500.0f;
        s.cloud.verticality = 0.18f;
        s.cloud.erosion = 0.55f;
        s.cloud.extinction_1pm = 0.018f;
        s.cloud.brightness = 1.50f;
        s.cloud.field_radius_m = 16000.0f;
        s.cloud.max_puffs = 34;
        s.cloud.layer_count = 2;
        s.cloud.layer_spread = 0.30f;
        s.cloud.layer_altitude_step_m = 1900.0f;
        styles.push_back(s);
    }

    for (size_t i = 0; i < styles.size(); ++i) {
        Style st = styles[i];
        st.cloud.seed = 20261208u + static_cast<uint32_t>(i) * 977u;
        app.deg_.turbidity = st.turbidity;
        app.deg_.daylight_season = st.season;
        app.deg_.sun_elev_deg = st.sun_elev_deg;
        app.deg_.sun_azim_deg = st.sun_azim_deg;
        app.view_ = jpov_viewer::DefaultView();
        app.view_.phi = st.view_phi;
        app.view_.theta = st.view_theta;
        app.view_.R = 12.0;

        // 云场放在镜头正前方 ±55°（作者通常只关心"画得到的那一片"）。
        // 相机在 (sinθ,·,cosθ)，看向原点 ⇒ 视线方位 = atan2(−cosθ, −sinθ)。
        // （这里曾经写成 θ+180°，差了 90°：云全跑到画面左边去了。）
        const double kRad2Deg = 180.0 / 3.14159265358979323846;
        st.cloud.field_center_az_deg = static_cast<float>(
            std::atan2(-std::cos(st.view_theta), -std::sin(st.view_theta)) * kRad2Deg);
        st.cloud.field_spread_deg = 110.0f;

        jpov::cloud::CloudQuality q;
        q.view_steps = 96;
        q.bsm = false;
        jpov::ParticleCloudCommand cmd;
        jpov::cloud::CloudReadout ro;
        jpov::cloud::BuildCloudSea(st.cloud, q, /*time_s=*/0.0, &cmd, &ro);
        ApplySunVisibility(&cmd, jpov_skylight::DirFromAngles(st.sun_elev_deg,
                                                              st.sun_azim_deg),
                           cmd.sigma);
        app.SetParticleCloud(cmd);

        LOG(INFO) << "style " << st.name << ": puffs=" << ro.puffs
                  << " coverage_actual=" << ro.coverage_actual
                  << " top=" << ro.layer_top_m << "m bsm=" << ro.bsm_active;
        const std::string path = out_dir + "/" + st.name + ".png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
    }
    app.ClearParticleCloud();
    LOG(INFO) << "cloud styles done: " << out_dir;
    app.Finalize();
    return 0;
}

int RunCaptureCloudSea(const std::string& out_dir, int count, uint32_t seed,
                       bool use_bsm, int view_steps, bool tag_name, bool analytic) {
    JPOV::Config cfg;
    cfg.title  = "JPOV — 随机云海";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };
    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetShowScene(false);
    app.SetSmaa(true, 0.08f);
    app.Init();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    for (int i = 0; i < count; ++i) {
        const uint32_t shot_seed = seed + static_cast<uint32_t>(i) * 7919u;
        CloudRng rng{shot_seed ^ 0x5bd1e995u};

        // 相机：以仰视为主（云海铺在远处、画幅底部不露出地面）。
        // 仰视 24°~36°：画幅底边始终在地平线之上 ⇒ 不出现 demo 的"灰色地板"
        //（那是天空在地平线以下的填充色，与云无关，但会毁掉整张图）。
        app.view_ = jpov_viewer::DefaultView();
        // |φ| ≥ 30° ⇒ 画幅底边在地平线之上（不然底部会出现 demo 的"灰色地板"）。
        // 下限 -0.54 rad（31°）：fov 60° ⇒ 画幅底边在 +1° 以上，不会露出地平线以下
        // 的"地面填充色"（那会是一条 16 px 的暗横条，实测过一次）。
        app.view_.phi   = static_cast<double>(rng.Range(-0.63f, -0.54f));
        app.view_.theta = static_cast<double>(rng.Range(0.0f, 6.2831853f));
        app.view_.R     = 12.0;

        const float elev = rng.Range(7.0f, 38.0f);
        const float azim = rng.Range(0.0f, 360.0f);
        app.deg_.turbidity       = rng.Range(2.4f, 5.2f);
        app.deg_.daylight_season = rng.Range(-0.35f, 0.35f);
        app.deg_.sun_elev_deg    = elev;
        app.deg_.sun_azim_deg    = azim;

        jpov::ParticleCloudCommand cmd =
            BuildRandomCloudSea(shot_seed, app.view_.theta);
        cmd.use_bsm = use_bsm;
        cmd.integrator = analytic ? jpov::CloudIntegrator::kAnalyticCore
                                  : jpov::CloudIntegrator::kMarch;
        if (view_steps > 0) {
            cmd.view_steps = view_steps;
        }
        ApplySunVisibility(&cmd, jpov_skylight::DirFromAngles(elev, azim),
                           cmd.sigma);
        app.SetParticleCloud(cmd);

        char name[96];
        const char* tag = tag_name ? (analytic ? "_analytic" : "_march") : "";
        std::snprintf(name, sizeof(name), "sea_%02d_e%02.0f_a%03.0f%s", i,
                      static_cast<double>(elev), static_cast<double>(azim), tag);
        const std::string path = out_dir + "/" + name + ".png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
        LOG(INFO) << "cloud sea " << i << ": " << name
                  << " boxes=" << cmd.particles.size()
                  << " sigma=" << cmd.sigma << " feature=" << cmd.feature_m;
    }
    app.ClearParticleCloud();
    LOG(INFO) << "cloud sea capture done: " << out_dir;
    app.Finalize();
    return 0;
}

int RunCaptureParticleClouds(const std::string& out_dir) {
    JPOV::Config cfg;
    cfg.title  = "JPOV — 云体积粒子预实验（headless）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.headless = true;
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(false);
    app.SetShowScene(false);   // 只留天空 + 云（同上次解析云实验的机位约定）
    app.Init();

    jpov::WindowInfo winfo;
    winfo.width  = jpov_skylight::kViewerWidth;
    winfo.height = jpov_skylight::kViewerHeight;
    jpov::InputSnapshot input{};

    // 仰视 9°：云在 2.3 km 高、6 km 远 ⇒ 视线中心附近偏上，整朵云在画面里。
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi   = -0.16;
    app.view_.theta = 0.0;
    app.view_.R     = 9.5;

    auto shoot = [&](const std::string& name) {
        const std::string path = out_dir + "/" + name + ".png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
    };
    // 侧前光（azim 65° = 相机右前方）：能同时看到受光面/明暗交界/背光面，
    // 这是判断「有没有体积」最有效的机位。200° 的逆光只适合看银边。
    auto set_noon = [&]() {
        app.deg_.turbidity = 3.0f;
        app.deg_.daylight_season = 0.0f;
        app.deg_.sun_elev_deg = 38.0f;
        app.deg_.sun_azim_deg = 65.0f;
    };
    auto set_sunset = [&]() {
        app.deg_.turbidity = 4.5f;
        app.deg_.daylight_season = 0.0f;
        app.deg_.sun_elev_deg = 8.0f;
        app.deg_.sun_azim_deg = 105.0f;
    };

    const jpov::CloudParticleShape kShapes[] = {
        jpov::CloudParticleShape::kSoft,
        jpov::CloudParticleShape::kDenseCore,
        jpov::CloudParticleShape::kFlatBottom,
        jpov::CloudParticleShape::kCauliflower,
        jpov::CloudParticleShape::kEroded,
        jpov::CloudParticleShape::kLobedEroded,
    };

    for (jpov::CloudParticleShape shape : kShapes) {
        const std::string sn = ShapeName(shape);
        set_noon();

        app.SetParticleCloud(BuildParticleCloud(shape, /*layout=*/0, /*seed=*/1234u));
        shoot("pc_" + sn + "_row");

        app.SetParticleCloud(BuildParticleCloud(shape, /*layout=*/1, /*seed=*/1234u));
        shoot("pc_" + sn + "_single");

        app.SetParticleCloud(BuildParticleCloud(shape, /*layout=*/2, /*seed=*/1234u));
        shoot("pc_" + sn + "_cluster");

        set_sunset();
        shoot("pc_" + sn + "_cluster_sunset");
        LOG(INFO) << "particle cloud captured: " << sn;
    }
    app.ClearParticleCloud();

    // ── 耗时（同进程 baseline 相减；llvmpipe 抖动大，取多次最小值）──
    auto time_three = [&]() {
        double best_ms = 1e9;
        for (int i = 0; i < 3; ++i) {
            const std::chrono::steady_clock::time_point t0 =
                std::chrono::steady_clock::now();
            shoot("pc_bench");
            const std::chrono::steady_clock::time_point t1 =
                std::chrono::steady_clock::now();
            const double ms =
                std::chrono::duration<double, std::milli>(t1 - t0).count();
            best_ms = std::min(best_ms, ms);
        }
        return best_ms;
    };

    set_noon();
    app.ClearParticleCloud();
    const double baseline_ms = time_three();
    LOG(INFO) << "particle cloud bench: baseline(no cloud) = " << baseline_ms << " ms";
    for (jpov::CloudParticleShape shape : kShapes) {
        app.SetParticleCloud(BuildParticleCloud(shape, /*layout=*/2, /*seed=*/1234u));
        const double ms = time_three();
        LOG(INFO) << "particle cloud bench: " << ShapeName(shape)
                  << " cluster(20 particles) = " << ms << " ms, cloud cost = "
                  << (ms - baseline_ms) << " ms";
    }
    app.ClearParticleCloud();

    LOG(INFO) << "particle cloud capture done: " << out_dir
              << " (6 shapes × row/single/cluster/cluster_sunset)";
    app.Finalize();
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    // ── headless 拍摄分支：--capture <out_dir> ──
    // 用法：jpov_skylight_viewer --capture /tmp/sky_out
    std::string out_dir;
    std::string smaa_out_dir;
    std::string env_out_dir;
    std::string ssr_out_dir;
    std::string mat_out_dir;
    std::string water_out_dir;
    std::string water_waves_out_dir;
    std::string water_skin_v2_out_dir;   // --capture-skin-v2：水皮 V2 验收（V1/V2/截断组合）
    std::string water_underwater_out_dir;   // --capture-underwater：场景 5 的四张 A/B
    bool start_underwater = false;    // --underwater：直接进场景 5（水下照明）
    bool start_water_waves = false;   // --water-waves：直接进水场景并打开波浪
    float wave_time_s = -1.0f;        // --wave-time：冻结到这个秒数（<0 = 不冻结）
    int water_samples = -1;           // --water-samples N：V2 每像素采样数（<0 = 用默认 4）
    int water_env_lod = -1;               // --water-env-lod 0|1：V2 探针模糊（σ²⇒env LOD）
    int water_m1 = -1;                    // --water-m1 0|1：V2 lobe 拉宽
    int water_m2 = -1;                    // --water-m2 0|1：V2 多散射能量对账
    int water_m3 = -1;                    // --water-m3 0|1：V2 glints（各向异性+颗粒）
    float water_truncate_main = -1.0f;    // --water-truncate-main T：主波截断乘数（<0 = 不动）
    float water_truncate_detail = -1.0f;  // --water-truncate-detail T：细节波截断乘数
    std::string horizon_repro_out_dir;
    std::string water_coverage_out_dir;
    std::string box_cut_out_dir;
    std::string water_sweep_out_dir;
    std::string water_tricolor_out_dir;
    std::string water_light_out_dir;
    std::string water_sun_out_dir;
    std::string mirror_spec_out_dir;
    std::string point_spec_out_dir;
    std::string camera_cross_out_dir;
    std::string sky_refract_out_dir;
    std::string water_ssr_out_dir;   // --capture-water-ssr：水皮 SSR 的 A/B（场景 4）
    std::string ocean_lab_out_dir;
    std::string ocean_lab_ui_out_dir;
    bool start_ocean_lab = false;   // --ocean-lab：直接进海面选型场（交互）
    float water_ssr_truncate_px = -1.0f;        // --water-ssr-truncate：两族同值（<0 = 用默认）
    float water_ssr_truncate_main_px = -1.0f;   // --water-ssr-truncate-main：只主波
    float water_ssr_truncate_detail_px = -1.0f; // --water-ssr-truncate-detail：只细节波
    int water_ssr_clamp = -1;              // --water-ssr-clamp 0|1：query 法线是否钳到地平线
    int water_ssr_streak = -1;             // --water-ssr-streak 0|1：横向拉丝修补开关
    float ship_distance_m = -1.0f;         // --ship-distance：帆船离场景原点的距离（<0 = 默认）
    float water_ssr_downscale_n = -1.0f;   // --water-ssr-downscale：N（会被 snap 到 1..4 的整数）
    std::string ocean_report_out_dir;
    std::string ocean_config_path;
    float ocean_time_s = 7.0f;   // 海面选型场拍摄用哪个时刻（秒；冻结）
    int water_debug = 0;         // 水皮 debug 档（1=法线 2=法线方差 11=探针 LOD）
    float smaa_threshold = 0.1f;
    std::string outlier_out_dir;
    std::string particle_cloud_out_dir;   // --capture-particle-clouds：云体积粒子预实验
    std::string cloudscape_out_dir;       // --capture-cloudscape：真实档 3 组场景
    std::string volume_cloud_out_dir;     // --capture-volume-clouds：盒内连续场
    std::string volume_bench_out_dir;     // --bench-volume-clouds：成本扫谱
    std::string bsm_out_dir;              // --capture-bsm：层叠层云 before/after
    std::string cloud_gallery_out_dir;    // --capture-cloud-gallery：形状/层叠长廊
    std::string cloud_sea_out_dir;        // --capture-cloud-sea：随机云海
    std::string cloud_style_out_dir;      // --capture-cloud-styles：4 种云型
    std::string cloud_close_out_dir;      // --capture-cloud-closeup：近距/穿云
    int cloud_sea_count = 8;              // --cloud-sea-count
    uint32_t cloud_sea_seed = 20261208u;  // --cloud-sea-seed
    // 云海默认关 BSM：256²/48 步的光空间图在 30~50 km 尺度下 texel ≈ 200 m、
    // 深度量化 ≈ 800 m，比云层厚度还粗 ⇒ 云内出现平行暗带（A/B 实测）。
    // 要对比时用 --cloud-sea-bsm 1。
    bool cloud_sea_bsm = false;           // --cloud-sea-bsm 0|1
    bool cloud_sea_analytic = false;      // --cloud-sea-integrator analytic|march
    int cloud_sea_steps = 0;              // --cloud-sea-steps（0 = 用生成器的默认）
    std::string outlier_photo_out_dir;
    float outlier_k = 3.0f;          // --outlier-k：MAD 倍数（小=激进）
    float outlier_floor = 0.04f;     // --outlier-floor：tol 的绝对下限（LDR luma）
    float outlier_strength = 1.0f;   // --outlier-strength：全局修复强度 [0,1]
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--capture") == 0 && i + 1 < argc) {
            out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-smaa") == 0 && i + 1 < argc) {
            smaa_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-env") == 0 && i + 1 < argc) {
            env_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-ssr") == 0 && i + 1 < argc) {
            ssr_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-materials") == 0 && i + 1 < argc) {
            mat_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-water") == 0 && i + 1 < argc) {
            water_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-water-waves") == 0 && i + 1 < argc) {
            water_waves_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-skin-v2") == 0 && i + 1 < argc) {
            water_skin_v2_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-underwater") == 0 && i + 1 < argc) {
            water_underwater_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--underwater") == 0) {
            start_underwater = true;
        } else if (std::strcmp(argv[i], "--water-waves") == 0) {
            start_water_waves = true;
        } else if (std::strcmp(argv[i], "--wave-time") == 0 && i + 1 < argc) {
            wave_time_s = std::strtof(argv[i + 1], nullptr);
        } else if (std::strcmp(argv[i], "--water-samples") == 0 && i + 1 < argc) {
            water_samples = std::atoi(argv[i + 1]);
        } else if (std::strcmp(argv[i], "--water-env-lod") == 0 && i + 1 < argc) {
            water_env_lod = std::atoi(argv[i + 1]);
        } else if (std::strcmp(argv[i], "--water-m1") == 0 && i + 1 < argc) {
            water_m1 = std::atoi(argv[i + 1]);
        } else if (std::strcmp(argv[i], "--water-m2") == 0 && i + 1 < argc) {
            water_m2 = std::atoi(argv[i + 1]);
        } else if (std::strcmp(argv[i], "--water-m3") == 0 && i + 1 < argc) {
            water_m3 = std::atoi(argv[i + 1]);
        } else if (std::strcmp(argv[i], "--water-truncate-main") == 0 && i + 1 < argc) {
            water_truncate_main = std::strtof(argv[i + 1], nullptr);
        } else if (std::strcmp(argv[i], "--water-truncate-detail") == 0 && i + 1 < argc) {
            water_truncate_detail = std::strtof(argv[i + 1], nullptr);
        } else if (std::strcmp(argv[i], "--capture-horizon-repro") == 0 && i + 1 < argc) {
            horizon_repro_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-water-coverage") == 0 && i + 1 < argc) {
            water_coverage_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-box-cut") == 0 && i + 1 < argc) {
            box_cut_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-water-sweep") == 0 && i + 1 < argc) {
            water_sweep_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-water-tricolor") == 0 && i + 1 < argc) {
            water_tricolor_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-water-light") == 0 && i + 1 < argc) {
            water_light_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-water-sun") == 0 && i + 1 < argc) {
            water_sun_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-mirror-specular") == 0 && i + 1 < argc) {
            mirror_spec_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-point-specular") == 0 && i + 1 < argc) {
            point_spec_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-camera-cross") == 0 && i + 1 < argc) {
            camera_cross_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-sky-refract") == 0 && i + 1 < argc) {
            sky_refract_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-ocean-report") == 0 && i + 1 < argc) {
            ocean_report_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--ocean-lab") == 0) {
            start_ocean_lab = true;
        } else if (std::strcmp(argv[i], "--capture-ocean-lab") == 0 && i + 1 < argc) {
            ocean_lab_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-water-ssr") == 0 && i + 1 < argc) {
            water_ssr_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-ocean-lab-ui") == 0 && i + 1 < argc) {
            ocean_lab_ui_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--ocean-config") == 0 && i + 1 < argc) {
            ocean_config_path = argv[i + 1];
        } else if (std::strcmp(argv[i], "--ocean-time") == 0 && i + 1 < argc) {
            ocean_time_s = std::strtof(argv[i + 1], nullptr);
        } else if (std::strcmp(argv[i], "--water-debug") == 0 && i + 1 < argc) {
            water_debug = std::atoi(argv[i + 1]);
        } else if (std::strcmp(argv[i], "--water-ssr-truncate") == 0 && i + 1 < argc) {
            water_ssr_truncate_px = std::strtof(argv[i + 1], nullptr);
        } else if (std::strcmp(argv[i], "--water-ssr-truncate-main") == 0 && i + 1 < argc) {
            water_ssr_truncate_main_px = std::strtof(argv[i + 1], nullptr);
        } else if (std::strcmp(argv[i], "--water-ssr-truncate-detail") == 0 && i + 1 < argc) {
            water_ssr_truncate_detail_px = std::strtof(argv[i + 1], nullptr);
        } else if (std::strcmp(argv[i], "--water-ssr-clamp") == 0 && i + 1 < argc) {
            water_ssr_clamp = std::atoi(argv[i + 1]);
        } else if (std::strcmp(argv[i], "--water-ssr-streak") == 0 && i + 1 < argc) {
            water_ssr_streak = std::atoi(argv[i + 1]);
        } else if (std::strcmp(argv[i], "--ship-distance") == 0 && i + 1 < argc) {
            ship_distance_m = std::strtof(argv[i + 1], nullptr);
        } else if (std::strcmp(argv[i], "--water-ssr-downscale") == 0 && i + 1 < argc) {
            water_ssr_downscale_n = std::strtof(argv[i + 1], nullptr);
        } else if (std::strcmp(argv[i], "--smaa-threshold") == 0 && i + 1 < argc) {
            smaa_threshold = std::strtof(argv[i + 1], nullptr);
        } else if (std::strcmp(argv[i], "--capture-bsm") == 0 && i + 1 < argc) {
            bsm_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-cloud-gallery") == 0 && i + 1 < argc) {
            cloud_gallery_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-cloud-closeup") == 0 && i + 1 < argc) {
            cloud_close_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-cloud-styles") == 0 && i + 1 < argc) {
            cloud_style_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-cloud-sea") == 0 && i + 1 < argc) {
            cloud_sea_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--cloud-sea-count") == 0 && i + 1 < argc) {
            cloud_sea_count = std::atoi(argv[i + 1]);
        } else if (std::strcmp(argv[i], "--cloud-sea-integrator") == 0 && i + 1 < argc) {
            cloud_sea_analytic = std::strcmp(argv[i + 1], "analytic") == 0;
        } else if (std::strcmp(argv[i], "--cloud-sea-bsm") == 0 && i + 1 < argc) {
            cloud_sea_bsm = std::atoi(argv[i + 1]) != 0;
        } else if (std::strcmp(argv[i], "--cloud-sea-steps") == 0 && i + 1 < argc) {
            cloud_sea_steps = std::atoi(argv[i + 1]);
        } else if (std::strcmp(argv[i], "--cloud-sea-seed") == 0 && i + 1 < argc) {
            cloud_sea_seed = static_cast<uint32_t>(
                std::strtoul(argv[i + 1], nullptr, 10));
        } else if (std::strcmp(argv[i], "--bench-volume-clouds") == 0 && i + 1 < argc) {
            volume_bench_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-volume-clouds") == 0 && i + 1 < argc) {
            volume_cloud_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-cloudscape") == 0 && i + 1 < argc) {
            cloudscape_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-particle-clouds") == 0 && i + 1 < argc) {
            particle_cloud_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-outlier-lut") == 0 && i + 1 < argc) {
            outlier_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--capture-outlier-lut-photo") == 0 && i + 1 < argc) {
            outlier_photo_out_dir = argv[i + 1];
        } else if (std::strcmp(argv[i], "--outlier-k") == 0 && i + 1 < argc) {
            outlier_k = std::strtof(argv[i + 1], nullptr);
        } else if (std::strcmp(argv[i], "--outlier-floor") == 0 && i + 1 < argc) {
            outlier_floor = std::strtof(argv[i + 1], nullptr);
        } else if (std::strcmp(argv[i], "--outlier-strength") == 0 && i + 1 < argc) {
            outlier_strength = std::strtof(argv[i + 1], nullptr);
        }
    }
    if (!cloud_close_out_dir.empty()) {
        return RunCaptureCloudCloseup(cloud_close_out_dir);
    }
    if (!cloud_style_out_dir.empty()) {
        return RunCaptureCloudStyles(cloud_style_out_dir);
    }
    if (!cloud_sea_out_dir.empty()) {
        return RunCaptureCloudSea(cloud_sea_out_dir, cloud_sea_count, cloud_sea_seed,
                                  cloud_sea_bsm, cloud_sea_steps, /*tag_name=*/true,
                                  cloud_sea_analytic);
    }
    if (!cloud_gallery_out_dir.empty()) {
        return RunCaptureCloudGallery(cloud_gallery_out_dir);
    }
    if (!bsm_out_dir.empty()) {
        return RunCaptureBsm(bsm_out_dir);
    }
    if (!volume_bench_out_dir.empty()) {
        return RunBenchVolumeClouds(volume_bench_out_dir);
    }
    if (!volume_cloud_out_dir.empty()) {
        return RunCaptureVolumeClouds(volume_cloud_out_dir);
    }
    if (!cloudscape_out_dir.empty()) {
        return RunCaptureCloudscape(cloudscape_out_dir);
    }
    if (!particle_cloud_out_dir.empty()) {
        return RunCaptureParticleClouds(particle_cloud_out_dir);
    }
    if (!env_out_dir.empty()) {
        return RunCaptureEnv(env_out_dir);
    }
    if (!water_ssr_out_dir.empty()) {
        WaterSsrCaptureOpts opt;
        opt.truncate_px = water_ssr_truncate_px;
        opt.truncate_main_px = water_ssr_truncate_main_px;
        opt.truncate_detail_px = water_ssr_truncate_detail_px;
        opt.clamp = water_ssr_clamp;
        opt.streak = water_ssr_streak;
        opt.water_debug = water_debug;
        opt.ship_distance_m = ship_distance_m;
        opt.downscale_n = water_ssr_downscale_n;
        return RunCaptureWaterSsr(water_ssr_out_dir, opt);
    }
    if (!ocean_lab_ui_out_dir.empty()) {
        return RunCaptureOceanLab(ocean_lab_ui_out_dir, /*show_ui=*/true, ocean_time_s,
                                  water_debug);
    }
    if (!ocean_lab_out_dir.empty()) {
        return RunCaptureOceanLab(ocean_lab_out_dir, /*show_ui=*/false, ocean_time_s,
                                  water_debug);
    }
    if (!ocean_report_out_dir.empty()) {
        return RunCaptureOceanReport(ocean_report_out_dir, ocean_config_path);
    }
    if (!box_cut_out_dir.empty()) {
        return RunCaptureBoxCut(box_cut_out_dir);
    }
    if (!water_coverage_out_dir.empty()) {
        return RunCaptureWaterCoverage(water_coverage_out_dir);
    }
    if (!horizon_repro_out_dir.empty()) {
        return RunCaptureHorizonRepro(horizon_repro_out_dir);
    }
    if (!water_waves_out_dir.empty()) {
        return RunCaptureWaterWaves(water_waves_out_dir);
    }
    if (!water_underwater_out_dir.empty()) {
        return RunCaptureUnderwater(water_underwater_out_dir);
    }
    if (!water_skin_v2_out_dir.empty()) {
        return RunCaptureWaterSkinV2(water_skin_v2_out_dir);
    }
    if (!water_out_dir.empty()) {
        return RunCaptureWater(water_out_dir);
    }
    if (!water_sweep_out_dir.empty()) {
        return RunCaptureWaterSweep(water_sweep_out_dir);
    }
    if (!water_tricolor_out_dir.empty()) {
        return RunCaptureWaterTricolor(water_tricolor_out_dir);
    }
    if (!water_light_out_dir.empty()) {
        return RunCaptureWaterLight(water_light_out_dir);
    }
    if (!water_sun_out_dir.empty()) {
        return RunCaptureWaterSun(water_sun_out_dir);
    }
    if (!mirror_spec_out_dir.empty()) {
        return RunCaptureMirrorSpecular(mirror_spec_out_dir);
    }
    if (!point_spec_out_dir.empty()) {
        return RunCapturePointSpecular(point_spec_out_dir);
    }
    if (!camera_cross_out_dir.empty()) {
        return RunCaptureCameraCross(camera_cross_out_dir);
    }
    if (!sky_refract_out_dir.empty()) {
        return RunCaptureSkyRefract(sky_refract_out_dir);
    }
    if (!mat_out_dir.empty()) {
        return RunCaptureMaterials(mat_out_dir);
    }
    if (!ssr_out_dir.empty()) {
        return RunCaptureSsr(ssr_out_dir);
    }
    if (!smaa_out_dir.empty()) {
        return RunCaptureSmaa(smaa_out_dir, smaa_threshold);
    }
    if (!outlier_out_dir.empty()) {
        return RunCaptureOutlierLut(outlier_out_dir, outlier_k, outlier_floor,
                                    outlier_strength);
    }
    if (!outlier_photo_out_dir.empty()) {
        return RunCaptureOutlierLutPhoto(outlier_photo_out_dir, outlier_k, outlier_floor,
                                         outlier_strength);
    }
    if (!out_dir.empty()) {
        return RunCapture(out_dir);
    }

    // ── 交互模式 ──
    JPOV::Config cfg;
    cfg.title  = "JPOV — 天光查看器（skylight viewer）";
    cfg.width  = jpov_skylight::kViewerWidth;
    cfg.height = jpov_skylight::kViewerHeight;
    cfg.resizable  = false;
    cfg.target_fps = static_cast<int>(jpov_skylight::kViewerFps);
    cfg.headless   = false;
    // 交互模式声明「想要硬件光栅」：这是个看效果的工具，落到软件光栅（llvmpipe /
    // WARP）上只能看幻灯片。JPOV 不能选设备，所以这里能做的只有两件事 ——
    // Windows 导出表里请求高性能 GPU（见 jpov.cc 顶部注释）+ Init 后核对并告警。
    // headless 拍摄**不设**（保持 kAny）：CI / 黄金图本来就跑在 llvmpipe 上，
    // 每次拍摄都刷一条「偏好落空」告警没有意义。
    jpov_viewer::PreferGpuForInteractiveViewer(cfg);
    // 显式声明字体：CJK 显中文滑条标签，Latin 做拉丁回退（路径相对 exe 的 fonts/，
    // build_jpov_skylight_viewer.sh 同构拷贝）。
    cfg.fonts = {
        {"fonts/NotoSansCJK-Regular.ttc", 0, jpov::kFontBuiltinCJK},
        {"fonts/DejaVuSans.ttf",            0, jpov::kFontBuiltinLatin},
    };

    jpov_skylight::SkylightApp app(cfg);
    app.SetShowPanel(true);
    app.Init();                       // 内部：GL context + 全部 shader + 字体
    LOG(INFO) << "[stage] Init 完成";
    app.InstallTextMeasure();

    // ── 场景静态资源（只建一次，不在 OneIteration 里重复构造/上传）──
    // 每个阶段前后各打一行：真卡上崩在资源加载/首帧时，日志最后一行就是崩在哪一步。
    LOG(INFO) << "[stage] InstallScene 开始";
    InstallScene(app);
    LOG(INFO) << "[stage] InstallScene 完成";
    LOG(INFO) << "[stage] InstallModels 开始（加载 glb + 贴图）";
    InstallModels(app);
    LOG(INFO) << "[stage] InstallModels 完成";
    LOG(INFO) << "[stage] InstallPerson 开始（骨骼/实例）";
    InstallPerson(app);
    LOG(INFO) << "[stage] InstallPerson 完成";
    LOG(INFO) << "[stage] InstallShip 开始（场景 4 的远景帆船，可选）";
    app.InstallShip();
    LOG(INFO) << "[stage] InstallShip 完成";

    // --water-waves：直接进水体场景 + 打开波浪（省掉下拉/勾选两步，验收用）。
    if (start_ocean_lab) {
        app.SetOceanLab(true);
    }
    if (start_underwater) {
        app.SetUnderwaterScene(true);
        app.BuildWaterPeople();
    }
    if (start_water_waves) {
        app.SetWaterScene(true);
        app.BuildWaterPeople();
        app.SetWaterWaves(true);
    }
    if (wave_time_s >= 0.0f) {
        app.SetWaterWaveTime(wave_time_s);
    }
    // 水皮版本：V2 是独立的一整份 pass（见 docs/jpov_water_skin_v2_design.md）。
    if (water_samples >= 0) {
        // 不夹范围：非法值交给 Renderer 的 CHECK（CLI 手误要看得到报错）。
        app.SetWaterSkinV2Samples(water_samples);
    }
    // V2 的两个验收旋钮（谱截断：主波 T / 细节波 T）。
    if (water_env_lod >= 0) {
        app.SetWaterSkinV2EnvLod(water_env_lod != 0);
    }
    if (water_m1 >= 0) {
        app.SetWaterSkinV2M1(water_m1 != 0);
    }
    if (water_m2 >= 0) {
        app.SetWaterSkinV2M2(water_m2 != 0);
    }
    if (water_m3 >= 0) {
        app.SetWaterSkinV2M3(water_m3 != 0);
    }
    if (water_truncate_main >= 0.0f) {
        app.SetWaterSkinV2TruncateMain(water_truncate_main);
    }
    if (water_truncate_detail >= 0.0f) {
        app.SetWaterSkinV2TruncateDetail(water_truncate_detail);
    }
    if (water_ssr_truncate_px >= 0.0f) {
        app.water_ssr_truncate_main_px_ = water_ssr_truncate_px;
        app.water_ssr_truncate_detail_px_ = water_ssr_truncate_px;
    }
    if (water_ssr_truncate_main_px >= 0.0f) {
        app.water_ssr_truncate_main_px_ = water_ssr_truncate_main_px;
    }
    if (water_ssr_truncate_detail_px >= 0.0f) {
        app.water_ssr_truncate_detail_px_ = water_ssr_truncate_detail_px;
    }

    // ── 初始视角：三方块斜前方，R=6 使三块（总宽 ~4.2m）完整入画。──
    // 海面选型场自己已经摆好机位（SetOceanLab→SetOceanLabView）：不要被这里的
    // 通用默认机位覆盖（否则 --ocean-lab 进去看到的是 phi=0.25/theta=45°/R=9.5，
    // 与场景 4 下拉里的那台机位不一致）。
    if (!start_ocean_lab && !start_underwater) {
        app.view_ = jpov_viewer::DefaultView();
        app.view_.phi   = 0.25;                       // 略俯视（~14°）
        app.view_.theta = 3.14159265358979323846 / 4.0;  // 45° 方位
        app.view_.R     = 9.5;
    }
    if (start_water_waves) {
        // 贴近水面、低空掠过：能同时看近处的波纹明暗与远处的碎光。
        app.view_.phi   = 0.22;
        app.view_.theta = 0.6;
        app.view_.R     = 18.0;
    }

    // 交互事件循环（阻塞）。
    LOG(INFO) << "[stage] 进入事件循环 Run()";
    app.Run();

    app.Finalize();
    return 0;
}
