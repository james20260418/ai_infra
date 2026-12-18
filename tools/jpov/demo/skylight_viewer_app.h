// JPOV 天光查看器（skylight viewer）— 渲染核心 App（场景渲染体 + 交互面板宿主）
//
// 与 model viewer 的 viewer_app.h 同构（同一套 JPOV::OneIteration 渲染体 +
// 即时模式 UI 面板约定），差别只在**场景与光照来源**：
//   - 场景 = 三方块（低反/高光/金属）+ 灰色地面（skylight_scene.h），不加载 glTF；
//   - 天光 = `CreateDefaultSkyCommand`（其余参数走默认构造；月亮恒取 moon_dir = −sun_dir）；
//   - 光照 = 由该 SkyCommand **推导**（主平行光 + ambient 色/强），不手配。
//
// 交互面板：五个天光自由度（六个滑条）+ 三色环境光开关 + SMAA 开关/阈值 +
// 环境镜面开关/天光消费量：
//   ① 浊度 turb [0,8]
//   ② 季节色温 日光 [−1,+1]（左=蓝偏 / 右=红偏；只染太阳能通道）
//   ③ 天体方向：仰角 [−90,+90] + 方位角 [0,360)（两个滑条，属同一个自由度）
//      仰角正 = 太阳在地平线上（白天，太阳平行光）；负 = 太阳沉下、月亮升到反向
//      等高（夜间，月亮平行光）。月亮方向恒取 moon_dir = −sun_dir，不单独给滑条。
//   ④ 月色变红 [0,1]（0=常月，1=血月；只染月盘 + 月光）
//   ⑤ 夜空偏蓝 [0,1]（0=出厂夜色，1=梦幻蓝且更亮；夜色两色整体乘子）
//   ⑥（开关）三色环境光：开 = ambient 按法线仰角在 [天, 天际线, 地] 间插值（AmbientTricolor），
//      关 = 原单色 ambient（AmbientColor）。供肉眼对比两种环境光。
//   ⑦（开关 + 滑条）环境镜面（IBL specular）：开 = 所有材质从天空 cubemap 取镜面反射，
//      滑条 = 天光消费量 [0,1]（见 interface/render_command.h 的 EnvSpecular）。
//      验收工件 = 第三方块（金属，metallic=1）—— 关时是发黑的块，开时能看见天光/地色被映上去。
//
// 视角变换沿用 model viewer 的 ViewConfig（y-up 球面角相机 + 右键拖拽/滚轮缩放），
// 保证两个查看器手感一致；默认相机放在三方块斜前方，一眼看全三块。

#ifndef JPOV_DEMO_SKYLIGHT_VIEWER_APP_H_
#define JPOV_DEMO_SKYLIGHT_VIEWER_APP_H_

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/demo/skylight_scene.h"
#include "tools/jpov/interface/water_config.h"
#include "tools/jpov/src/water/water_underwater_shading.h"
#include "tools/jpov/demo/view_config.h"
#include "tools/jpov/demo/viewer_app.h"   // 复用 kViewerWidth/Height/Fps/FontAlias
#include "tools/jpov/interface/ui.h"
#include <glog/logging.h>

namespace jpov_skylight {

// 分辨率/帧率/字体别名沿用 model viewer 的单点定义（viewer_app.h），
// 避免两个查看器各写一套硬编码而分叉。
using jpov_viewer::kViewerWidth;
using jpov_viewer::kViewerHeight;
using jpov_viewer::kViewerFps;
using jpov_viewer::kViewerFontAlias;

// ── 远景荷兰帆船（场景 4「海面选型场」的水上反射源；2026-11-27）──
// 为什么需要它：选型场里露出水面的只有一根立柱，水面 SSR 的倒影没有可读形状，
// 也就没法验收"倒影到底对不对"。帆船 = 远、剪影明确、正好落在掠射倒影带里。
//
// 资产：Tripo 生成的 20k 三角 fluyt（`models/dutch_ship.glb`，build 脚本拷到 exe 旁）。
// 尺度按**桅顶高度**归一（资产原始尺寸未知，见 gen3d 的既定做法）；吃水用"包围盒最低点
// 压到水位以下 kShipDraftM"表达 —— 模型没有水位线，这是纯摆放约定，不是几何裁剪。
// 常量放在这里（而不是 demo 的 .cc）是为了让 gold 生成器/测试也能用同一份
// `SkylightApp::InstallShip()`，不必复制第二份摆放逻辑。
inline constexpr const char* kShipModelPath = "models/dutch_ship.glb";
inline constexpr float kShipMastHeightM = 24.0f;   // 龙骨 → 桅顶（fluyt 量级）
inline constexpr float kShipDraftM      = 1.6f;    // 水面以下的船体深度
// 船头朝向（模型局部 +Z 指向的世界方向）：斜对相机比纯侧影更有体积。
inline constexpr float kShipFrontX = -0.55f;
inline constexpr float kShipFrontZ =  0.835f;

// ── 远景帆船的摆放方位（**固定世界方向**，从场景原点出发）──
// 面板上的距离滑条沿这条线推远/拉近；机位怎么转都不会让船跟着跑。
// 方向取默认机位（25°、朝太阳侧）的视线方位 ⇒ 默认距离下船正好在画面上沿。
inline constexpr float kShipDirX = -0.5547f;   // = normalize(-40, -60)
inline constexpr float kShipDirZ = -0.8321f;
inline constexpr float kShipDistanceDefaultM = 72.0f;

// 面板滑条 → SSR 装置倍率的**唯一入口**：装置的约定是 1/N（N = 1..4），
// SliderFloat 会在拖动中途给出小数（decimals 只影响显示）⇒ 必须在这里四舍五入并夹住。
inline float SnapDownscaleTo1OverN(float n) {
    const int ni = std::clamp(static_cast<int>(std::lround(n)), 1, 4);
    return 1.0f / static_cast<float>(ni);
}

// 天光查看器渲染核心 App。
class SkylightApp : public JPOV {
public:
    using JPOV::JPOV;

    // ── 场景静态资源（Init() 后装配一次，不在 OneIteration 里重复构造/上传）──
    uint32_t box_mesh_ = 0;              // 1×1×1 方块（三块共用）
    // 方形立柱（1.2 × 12 × 1.2 m）：给水面投一条影，用来验收 CSM（2026-11-26）。
    uint32_t pillar_mesh_ = 0;
    uint32_t ground_mesh_ = 0;           // 40×40 地面 quad
    // 材质阶梯用的长条（20×200）：四段沿 X 并排，见 skylight_scene.h 的 kLadder*。
    uint32_t ground_strip_mesh_ = 0;
    jpov::PBRMaterial mat_low_;          // 低反（rough=1.0, metal=0）
    jpov::PBRMaterial mat_high_;         // 高光（rough=0.05, metal=0）
    jpov::PBRMaterial mat_metal_;        // 金属（metal=1, rough=0.15）
    jpov::PBRMaterial mat_ground_;       // 灰色地面
    jpov::PBRMaterial mat_clutter_;      // 镜子上方随机模型（粗糙灰）
    jpov::PBRMaterial mat_mirror_skin_;  // 镜面皮肤（曲面 SSR 反射体：人）

    // ── 蓝人（mixamo_male）：同一份蒙皮 mesh + 骨架，每个方块顶面各一个 T-pose 实例 ──
    // person_mesh_ / person_skeleton_id_ 为 0（未装配）时整段跳过 → 不带人场景零回归。
    // person_instances_ 只存 3 个**静态** SkinnedInstanceState（pose_a==pose_b=0 = 恒等 pose
    //   = 骨架 rest = T-pose），每帧拷一份交给 DrawMeshWithSkeleton（一次 instanced draw）。
    uint32_t person_mesh_ = 0;           // 蒙皮 mesh_id（glb 第一个 primitive）
    uint32_t person_skeleton_id_ = 0;    // RegisterSkeleton 返回的骨架 id
    jpov::PBRMaterial person_material_;  // 蒙皮网格的 PBR 材质
    jpov::GltfObject person_gltf_;       // 资源保活（同 models_ 的所有权约定）
    std::vector<jpov::SkinnedInstanceState> person_instances_;
    // 镜面皮肤的蓝人（2026-10-31）：4 个随机站在镜面地板上的实例，**ssr_reflector=true**
    // ⇒ 属性 pass 会给它们写视空间法线（曲面），用来测"曲面上的 SSR 贴不贴"。
    std::vector<jpov::SkinnedInstanceState> person_mirror_instances_;
    float person_scale_ = 1.0f;     // InstallPerson 算出的归一缩放（镜面人复用）
    float person_min_y_ = 0.0f;     // 资产包围盒 min.y（脚点对齐用）

    // 4 个随机摆放：极坐标 r∈[4,14]、随机朝向；固定种子 ⇒ 每次拍摄同一个场景。
    void BuildMirrorPeople(int count = 4, uint32_t seed = 20261031u) {
        person_mirror_instances_.clear();
        uint32_t st = seed;
        auto rnd = [&st]() {
            st ^= st << 13;
            st ^= st >> 17;
            st ^= st << 5;
            return static_cast<float>(st & 0xFFFFFFu) / static_cast<float>(0x1000000);
        };
        for (int i = 0; i < count; ++i) {
            const float ang = rnd() * 6.2831853f;
            const float r = 4.0f + rnd() * 10.0f;
            const float yaw = rnd() * 6.2831853f;
            jpov::SkinnedInstanceState inst;
            inst.transform.center = {r * std::cos(ang),
                                     -person_scale_ * person_min_y_,
                                     r * std::sin(ang)};
            inst.transform.up = {0.0f, 1.0f, 0.0f};
            inst.transform.front = {std::sin(yaw), 0.0f, std::cos(yaw)};
            inst.transform.scale = person_scale_;
            inst.pose_a = 0;
            inst.pose_b = 0;
            inst.ratio = 0.0f;
            person_mirror_instances_.push_back(inst);
        }
    }

    // ── 额外模型（桌子 / 高模橡树）：用来看“物体受光”，供标定夜色 ambient ──
    // 每个 Slot = 一个 glTF + 世界摆放（center/up/front/scale），由主程序装载后 AddModel。
    struct ModelSlot {
        jpov::GltfObject obj;
        jpov::Vec3f center;
        jpov::Vec3f up;
        jpov::Vec3f front;
        float scale = 1.0f;   // 整体缩放（资产原始尺寸差异很大，需按目标高度归一）
    };
    std::vector<ModelSlot> models_;

    // ── 远景荷兰帆船（场景 4 的「水上反射源」；2026-11-27）──
    // 为什么要有它：海面选型场里露出水面的只有一根立柱，水面 SSR 的倒影没有可读形状。
    // 帆船 = 远、剪影明确、正好落在掠射倒影带里，是这条链路的验收工件。
    // 它**只**在场景 4 画（不进 models_：那是场景 0/1 共用的）。
    ModelSlot ship_;
    bool ship_on_ = true;
    // GTAO：天光查看器默认关（标定/镜面/PCF 等 gold 复用 SkylightApp，不能无脑开）。
    // 需要 AO 的 gold（water / ssr）和后续的 viewer 批次显式置 true。
    bool ao_on_ = false;

    void AddModel(jpov::GltfObject obj, jpov::Vec3f center,
                  jpov::Vec3f up, jpov::Vec3f front, float scale = 1.0f) {
        models_.push_back({std::move(obj), center, up, front, scale});
    }

    // ── 基础场景装配（2026-11-30 从 demo 的 InstallScene 搬进来）──
    // 注册标定场/场景 3/4 要用的 mesh + 材质（盒子、方形立柱、地面、24 个散布方块）。
    // 搬进 app 的理由：gold 生成器/测试也要**同一份**装配，不能复制第二份（会漂）。
    // Pre-condition: Init() 已调用（RegisterMesh 需要 GL 上下文）。
    void InstallBaseScene() {
        box_mesh_ = RegisterMesh(
            jpov::MeshData::MakeBox(jpov_skylight::kBoxHalf, jpov_skylight::kBoxHalf,
                                    jpov_skylight::kBoxHalf));
        // 方形立柱（1.2 × 12 × 1.2 m）：给水面投一条影，验收 CSM 用。
        pillar_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.6f, 6.0f, 0.6f));
        ground_mesh_ = RegisterMesh(jpov_skylight::MakeGroundQuad());
        ground_strip_mesh_ = RegisterMesh(jpov_skylight::MakeGroundQuad(
            jpov_skylight::kLadderStripHalfWidth, jpov_skylight::kLadderStripHalfDepth));
        mat_low_ = jpov_skylight::MaterialLowGloss();
        mat_high_ = jpov_skylight::MaterialHighGloss();
        mat_metal_ = jpov_skylight::MaterialMetal();
        mat_ground_ = jpov_skylight::GroundMaterial();
        mat_clutter_ = jpov_skylight::MirrorClutterMaterial();
        mat_mirror_skin_ = jpov_skylight::MirrorSkinMaterial();
        BuildClutter(/*count=*/24);
    }

    // ── 视角：沿用 ViewConfig（y-up 球面角 + 右键拖拽/滚轮缩放）──
    jpov_viewer::ViewConfig view_;
    // 镜像对称场景的环绕中心 y（默认 0；场景 7 抬到水面以上镜像点）。
    float view_target_y_ = 0.0f;

    // ── 天光自由度（跨帧持有；天光与光照全由它们推导）──
    // 滑条值 → SkyCommand 字段的编码见 skylight_scene.h 的 SkyDegrees。
    SkyDegrees deg_;

    // 是否使用**三色环境光**（[天, 天际线, 地] 垂直梯度）替代单色 ambient。
    // 供肉眼对比：开=由 SkyCommand 推导的三色（AmbientTricolor），关=原来的单色（AmbientColor）。
    void SetTricolorAmbient(bool on) { tricolor_ambient_ = on; }

    // ── 调试用光照覆盖（仅拍摄验证，不提供 UI）──
    // 目的：固定 sky，只改 RenderCommandList 的光源，验证「水体/水皮消费的是光，不是 sky」。
    // 不设 = 用天际推导的默认值。
    void SetAmbientOverride(const jpov::AmbientLight& a) { ambient_override_ = a; }
    void ClearAmbientOverride() { ambient_override_.reset(); }
    void SetSunOverride(const jpov::DirectionalLight& d) { sun_override_ = d; }
    void ClearSunOverride() { sun_override_.reset(); }

    // 是否开启 SMAA 后处理抗锯齿（供肉眼 A/B 对比）。headless 拍摄可显式设。
    void SetSmaa(bool on, float threshold = 0.1f) {
        smaa_on_ = on;
        smaa_threshold_ = threshold;
    }

    // 是否开启离群点（坏点）修复 LUT（与 SMAA 同一张桌子，排在它之前）。
    // headless 拍摄可显式设；交互时走面板（左列 16..19）。
    //   mad_k      : MAD 倍数（越小越激进）
    //   luma_floor : tol 的绝对下限（LDR luma；防 MAD=0 误判）
    //   strength   : 全局修复强度 [0,1]
    void SetOutlierLut(bool on, float mad_k = 3.0f, float luma_floor = 0.04f,
                       float strength = 1.0f) {
        outlier_lut_on_ = on;
        outlier_mad_k_ = mad_k;
        outlier_luma_floor_ = luma_floor;
        outlier_strength_ = strength;
    }

    // 环境镜面（IBL specular）开关 + 天光消费量。headless A/B 拍摄显式设，
    // 交互时走面板（⑦）。默认开、消费量 1.0（即“所有镜面都消费天光”）。
    void SetEnvSpecular(bool on, float sky_scale = 1.0f) {
        env_specular_on_ = on;
        env_specular_scale_ = sky_scale;
    }

    void InstallTextMeasure() {
        ui_.SetTextMeasure(&SkylightApp::AppTextWidth, this);
    }

    // 交互窗口是否绘制光照面板（headless 拍摄=false，截图即纯 3D 场景）。
    void SetShowPanel(bool show) { show_panel_ = show; }

    // 档位 → 地面材质（0..3；四段拼接由调用方按 kLadderMaterial 逐段取）。
    static jpov::PBRMaterial FloorMaterialOf(int preset) {
        switch (preset) {
            case 0:
                return jpov_skylight::FloorMirrorMaterial();
            case 1:
                return jpov_skylight::FloorMetalMaterial();
            case 2:
                return jpov_skylight::FloorStoneMaterial();
            default:
                return jpov_skylight::FloorRockMaterial();
        }
    }

    // 是否绘制场景几何（三方块 + 地面）。headless 拍“天空本身”时置 false，
    // 排除方块遮挡与受光干扰，只留天光背景。
    void SetShowScene(bool show) { show_scene_ = show; }

    // ── 场景 6 的贴图资源（由 demo 侧 InstallPhotoTest 装配；全 0 = 未装配）──
    //   photo_quad_mesh_：单位 quad（MakePhotoQuad）
    //   photo_tex_[0..3]：同一张照片的 4 个坏点档（0=干净，1/2/3 依次更密）
    // 装配是**启动时一次性**的（InstallScene 里），素材缺失时只告警、保持全 0 ⇒
    // 本场景不画东西（其它场景与其它 capture 不受影响）。
    uint32_t photo_quad_mesh_ = 0;
    uint32_t photo_tex_[4] = {0, 0, 0, 0};
    // 贴图高度（像素）。场景 6 据此把 quad 摆成 **1 texel = 1 屏幕像素**：
    // 只有 1:1 时，注入的坏点才真的是「单像素坏点」；被放大 1.27× 后一个坏 texel
    // 会糊成 2×2 的块，正好落进表里「≥2 个邻居离群 ⇒ 是结构」的保护分支（实测
    // 修复率只有 19%）。详见 docs/jpov_outlier_lut_design.md §7.1。
    int photo_tex_height_ = 0;
    // 面板滑条值（float 因为 Ui 只有 SliderFloat）：0=干净，1/2/3=坏点密度档；
    // 使用时四舍五入取整并夹到 [0,3]（单一出处：见 OneIteration 的贴图场景分支）。
    float photo_density_step_ = 1.0f;

    // ── 场景下拉（见面板“场景”）────────────────────────────────────────────
    //   0 = 标定场：灰地面 + 三方块 + 桌子/橡树 + 蓝人（原有）
    //   1 = **镜面地板 + 随机模型**：SSR 的验收场景（地表大镜子，上方随机摆方块/模型）
    //   2 = 只天空：不画任何几何（headless 拍天光用）
    int scene_index_ = 0;

    // ── 水凝胶场景（M1 验收）：水体介质 + 水下岩板/三件物体 ──
    //
    // σ 默认值 = 纯水 20°C 的吸收谱（650nm 0.349 / 550nm 0.054 / 450nm 0.014 1/m，
    // Pope & Fry 1997 量级）—— 所以“10 m 后只剩蓝”不是调出来的，是参数自然结果。
    // 散射取 0.05（清澈偏浊）：既能看出介质注入，又不把水下东西糊掉。
    static constexpr int kSceneWater = 3;
    bool IsWaterScene() const { return scene_index_ == kSceneWater; }

    // ── 场景 4：海面选型场（Ocean Lab，2026-11-20）──
    // **面板只碰 WaterConfig**：风（速度/方向/风区）、涌（开关/波高/周期/方向）、
    // 介质（水色/浑浊/水深/曝光）。谱怎么离散、相位怎么随机、64 条细节怎么铺，
    // 全部由 BuildWater() 自动完成（interface/water_config.h）。
    static constexpr int kSceneOceanLab = 4;
    bool IsOceanLab() const { return scene_index_ == kSceneOceanLab; }

    // ── 场景 5：水下照明（衰减）—— 2026-11-26 ──
    // 海面**直接用场景 4 的默认海面**（同一份 WaterConfig / 谱 / 介质），只把水位抬到 3 m：
    // 这样 ViewConfig 的 target（恒为原点）落在水下、海底在 −0.5 m，物体落在画面中部；
    // 不必改 ViewConfig 的「target 恒为原点」约定。
    // 场景内容：三个实心 pass 各至少一件（object3d 方块 / instanced 橡树 / skinned 蓝人）+
    // 镜面材质 + 两条条带（折线 / 平滑各一条，都开天光 ⇒ 都会被衰减）。
    static constexpr int kSceneUnderwater = 5;
    bool IsUnderwater() const { return scene_index_ == kSceneUnderwater; }

    // ── 场景 7：水下场景镜像到水上（2026-12-15 临时对拍装置）──
    // 把场景 5 的全部几何/光源/相机关于水面 y = level_y 做镜像（几何上下翻转），
    // 用「水上 SSR 同款配方、去掉横向拉丝」看倒影噪声，与水下 MVP 对拍。
    static constexpr int kSceneUnderwaterMirror = 7;
    bool IsUnderwaterMirror() const { return scene_index_ == kSceneUnderwaterMirror; }

    // ── 场景 6：贴图坏点（离群点 LUT 的验收样板）──
    // 为什么需要它：JPOV 本身很干净，没有现成的坏点可以喂给 LUT；所以这里把一张
    // **真实照片**贴在正对相机的 quad 上，再按密度注入椒盐坏点 ⇒ 有 ground truth
    // （干净那张）可比对，也能直接看出"修掉了什么 / 有没有误杀结构"。
    // 素材与坏点变体由 demo 侧的 InstallPhotoTest 装配（那里才 include stb）。
    static constexpr int kScenePhotoTest = 6;
    bool IsPhotoTest() const { return scene_index_ == kScenePhotoTest; }
    // 场景 5 两条条带的逐点 alpha（面板滑条）：
    //   直条带默认 1（实心，只验照明侧衰减）；拱形默认 0.35（半透明，验合成趟）。
    //   两者都是**素材级**参数 —— 合成趟只负责「α 是多少就按多少衰减背景」。
    float underwater_strip_alpha_polyline_ = 1.0f;
    float underwater_strip_alpha_smooth_ = 0.35f;
    // 两个独立开关（面板）。只在本场景写进 WaterCommand，其它场景保持默认 false ⇒ 零回归。
    bool water_atten_ambient_ = true;
    bool water_atten_sun_ = true;
    // 水下平行光焦散（主波高度场，昂贵版）。场景 5 默认开；其它场景不写 WaterCommand。
    bool water_caustics_on_ = true;
    float water_caustic_eps_m_ = 0.05f;
    void SetWaterAttenuation(bool ambient, bool sun) {
        water_atten_ambient_ = ambient;
        water_atten_sun_ = sun;
    }
    void SetWaterCaustics(bool on, float eps_m = 0.05f) {
        water_caustics_on_ = on;
        if (eps_m > 0.0f) {
            water_caustic_eps_m_ = eps_m;
        }
    }

    // instanced pass 用的橡树（InstallModels 里顺手存下；asset 只加载一次）。
    uint32_t oak_mesh_ = 0;
    jpov::PBRMaterial oak_material_;
    float oak_scale_ = 1.0f;   // 已按「6 m 高」归一过的缩放

    jpov::water::WaterConfig water_cfg_;
    jpov::water::WaterQuality water_quality_;
    // 派生缓存：只有 WaterConfig 变化时才重算（每帧重算 80 条波是浪费，也会拖慢 UI）。
    jpov::WaterWaves lab_waves_;
    jpov::water::WaterReadout lab_readout_;
    bool lab_derived_dirty_ = true;
    void InvalidateLabWater() { lab_derived_dirty_ = true; }
    void EnsureLabWater() {
        if (!lab_derived_dirty_) {
            return;
        }
        jpov::water::BuildWater(water_cfg_, water_quality_, &lab_waves_, &lab_readout_);
        lab_derived_dirty_ = false;
    }

    // 选型场默认值 = 上轮实验的胜出者（B 谱结构：4~8 主波 + 64 条各向同性细节，无 warp）：
    // U=8 m/s、吹向 34°（= 方位 214° − 180°，即相机朝太阳那侧）、风区 250 km、
    // σa 0.50/0.054/0.014、σs 0.04、曝光 0.6、45° 俯视 5 m。
    // 海面默认值（场景 4 选型场 / 场景 5 水下共用同一份）：
    // U=8 m/s、吹向 34°、风区 250 km、无涌、σa/σs、曝光 0.6。
    void ApplyOceanLabWaterDefaults() {
        water_waves_on_ = true;
        water_skin_on_ = true;
        water_medium_on_ = true;
        deg_.sun_elev_deg = 35.0f;
        deg_.sun_azim_deg = 214.0f;
        deg_.turbidity = 2.0f;
        deg_.daylight_season = 0.0f;
        water_cfg_.SetWind(8.0f, 34.0f * 3.14159265358979323846f / 180.0f);
        water_cfg_.fetch_km = 250.0f;
        water_cfg_.duration_h = std::numeric_limits<float>::infinity();
        water_cfg_.swell.height_m = 0.0f;   // 默认无涌：与胜出者 B 对齐
        water_cfg_.swell.period_s = 9.5f;
        ocean_swell_on_ = false;            // 面板开关必须与 height_m=0 一致（否则勾着却没涌）
        water_cfg_.depth_m = 3.5f;
        water_cfg_.level_y = 0.0f;
        exposure_ = 0.6f;
        InvalidateLabWater();
    }

    // 水下场景：同一份默认海面，水位抬到 3 m；相机在水面下 ≈1.45 m（phi=18°，R=5）。
    void SetUnderwaterScene(bool on) {
        if (!on) {
            scene_index_ = 0;
            view_target_y_ = 0.0f;
            return;
        }
        scene_index_ = kSceneUnderwater;
        view_target_y_ = 0.0f;
        ApplyOceanLabWaterDefaults();
        // 水位 3 m：海底在 −0.5 m（target 原点附近），相机在水面下 ~1.5 m 平视 ——
        // 物体落在画面中部，而不是缩在底部；同时相机离波面足够远（波幅 ~0.5 m）。
        water_cfg_.level_y = 3.0f;
        water_cfg_.depth_m = 3.5f;   // 海底 y = −0.5
        SetUnderwaterView();
        SetUnderwaterLamp(true);
    }

    // 水下 SSR 验收视角：相机贴近海底、抬头看水面（R=0.8、phi=−30°、theta=40°）。
    // 视线越过场景中心指向 -x-z；正前方 10 m 处是 SSR 靶标（(-6.0, bed+0.8, -7.1)）。
    // 水面占上半屏，靶标的反射落在画面中部（仰角 ~27°，TIR 环内 F=1）。
    void SetUnderwaterViewLookUp() {
        constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
        view_ = jpov_viewer::DefaultView();
        view_.phi = -30.0 * kDegToRad;
        view_.theta = 40.0 * kDegToRad;
        view_.R = 0.8;
    }

    void SetUnderwaterView() {
        constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
        view_ = jpov_viewer::DefaultView();
        view_.phi = 18.0 * kDegToRad;                 // 相机 y = 5·sin18° ≈ 1.55（水面下 1.45 m）
        view_.theta = 34.0 * kDegToRad;               // 与海面默认风向/太阳同一侧
        view_.R = 5.0;
    }

    // 场景 7：把场景 5 的静态场景（几何 + 灯 + 相机 + 环绕中心）关于水面镜像到水上。
    // 相机姿态 = 场景 5 抬头视角的镜像（phi 反号、环绕中心 y = 2·level_y）。
    void SetUnderwaterMirrorView() {
        constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
        view_ = jpov_viewer::DefaultView();
        view_.phi = 30.0 * kDegToRad;
        view_.theta = 40.0 * kDegToRad;
        view_.R = 0.8;
        view_target_y_ = 2.0f * water_cfg_.level_y;
    }

    void SetUnderwaterMirrorScene(bool on) {
        if (!on) {
            scene_index_ = 0;
            view_target_y_ = 0.0f;
            return;
        }
        scene_index_ = kSceneUnderwaterMirror;
        ApplyOceanLabWaterDefaults();
        water_cfg_.level_y = 3.0f;
        water_cfg_.depth_m = 3.5f;
        SetUnderwaterMirrorView();
        // 对拍配方 = 水下 MVP：水上 SSR 同款但去掉横向拉丝。
        water_ssr_streak_ = false;
        SetUnderwaterLamp(true);
    }

    // 水皮 SSR 总闸（面板/A-B 拍摄用；参数整份独立于实心场景的 ssr_）。
    void SetWaterSsr(bool on) { water_ssr_.enabled = on; }

    void SetOceanLab(bool on) {
        if (!on) {
            scene_index_ = 0;
            view_target_y_ = 0.0f;
            return;
        }
        scene_index_ = kSceneOceanLab;
        view_target_y_ = 0.0f;
        ApplyOceanLabWaterDefaults();
        water_cfg_.level_y = 0.0f;
        SetOceanLabView();
    }

    // 选型场默认机位：25° 俯视、相机高 ≈10.6 m、朝太阳（R=25）。
    //
    // 2026-11-27 从「45° 俯视 5 m」改过来（Danis 报障"交互式看不到帆船"）：
    //   · 45° 俯视的视锥上沿在地平线**以下 15°** ⇒ 水面上的一切（船/岸/立柱顶）永远在画面外；
    //     而水皮 SSR 只反射**屏幕内**的东西 ⇒ 那个机位等于把倒影靶子全裁掉了。
    //   · 25° 仍能看清浪型/谱结构（掠射角下坡面明暗最敏感），同时地平线与远景帆船在画面上沿。
    //   · 想看纯水面细节仍可用 `--capture-ocean-lab` 的多机位表（里面保留 45°/5 m）。
    void SetOceanLabView() {
        constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
        view_ = jpov_viewer::DefaultView();
        view_.phi = 25.0 * kDegToRad;
        view_.theta = (static_cast<double>(deg_.sun_azim_deg) - 180.0) * kDegToRad;
        view_.R = 25.0;
    }

    // 选型场的动画时钟：直接用宿主授时（单调 elapsed，掉帧也不会变慢）。
    float OceanLabTime() const {
        return static_cast<float>(GetJPOVTime().elapsed_seconds);
    }
    // 方向键的按住计数（纯状态，语义见 view_config.h::ApplyArrowKeys）。
    jpov_viewer::ArrowKeyState key_turn_;

    float ocean_time_speed_ = 1.0f;   // 时间倍率（0 = 冻结）
    bool  ocean_swell_on_ = false;    // 涌开关（面板）
    // 两个正交开关（2026-11-19 Danis 要的「拆开看对齐」）：
    //   · water_skin_on_   = 界面层（水皮 WBO）：反射 / 透射 / 水面高光 / Snell 窗；
    //   · water_medium_on_ = 水体介质（体积）：水下吸收 + 单次散射注入。
    // 默认都开（旧行为逐字节不变）。
    // 水皮 SSR 的整份配置（**独立**于实心场景的 ssr_；默认开，见 DefaultWaterSsrConfig）。
    jpov::SsrConfig water_ssr_ = jpov::DefaultWaterSsrConfig();
    // 水下背景折射（法线扰动的一阶导数模型）。scale = 1 ⇒ 物理量。
    // 采样点的合法性由 warp 的逐纹素 DDA 保证（不会跨出水面）。
    bool water_refraction_on_ = false;
    float water_refraction_scale_ = 1.0f;
    float water_refraction_gauss_sigma_px_ = 2.0f;   // 位移场平滑 σ（像素，0 = 关）
    // 两个硬上限（定稿值）：光程 10 m、位移 32 px。单位分别是米 / 屏幕像素。
    float water_refraction_max_path_m_ = 10.0f;
    float water_refraction_max_offset_px_ = 32.0f;
    // query 法线钳位开关（与 WaterCommand::ssr_clamp_normal_above_horizon 同义）
    bool water_ssr_clamp_normal_ = true;
    // 降采样倍率**只存 N（1..4）**，`resolution_scale = 1/N` 在唯一的消费点算。
    // 为什么这样存：之前存倍率、面板里又 `1/Snap(1/倍率)` 取了一次倒数 ⇒ 算出 2 撞 CHECK
    //（2026-11-27 第二次崩，Danis 贴日志 `得到 2`）。存在 N 上从结构上不可能再翻。
    int water_ssr_downscale_n_ = 2;
    void SetWaterSsrDownscaleN(float n) {
        // NaN / Inf 直接忽略（面板不会给，但 CLI `strtof` 会给）：lround(NaN/Inf) 是未定义值，
        // 再 cast 到 int 属于 UB，不能让它流进 resolution_scale。
        if (!std::isfinite(n)) {
            return;
        }
        water_ssr_downscale_n_ =
            std::clamp(static_cast<int>(std::lround(n)), 1, 4);   // 拖拽中途的小数在这里消失
    }
    // 帆船：距离（米，沿固定世界方位）+ 吃水后的基准高度（由 InstallShip 填）
    float ship_distance_m_ = kShipDistanceDefaultM;
    float ship_distance_f_ = kShipDistanceDefaultM;   // 滑条绑定（SliderFloat 只收 float*）
    float ship_base_y_ = 0.0f;

    // 装配远景帆船（场景 4 的水上反射源）。**可选美术资源**：缺了只告警、不打崩。
    // Pre-condition: Init() 已调用（LoadGltf 需要资源目录已配好）。
    // model_path 默认是"exe 旁的相对路径"（交互式用）；gold/测试传资产目录里的绝对路径。
    void InstallShip(const std::string& model_path = kShipModelPath) {
        jpov::GltfObject ship = LoadGltf(model_path);
        if (ship.empty() || !ship.bounds_valid) {
            // 常见原因：直接跑 bazel-bin 里的 exe，而没有 build 脚本铺的 exe 旁 models/。
            LOG(WARNING) << "远景帆船加载失败（缺 " << model_path
                         << " 或资产无包围盒）—— 场景 4 将没有帆船；"
                            "跑过 build_jpov_skylight_viewer.sh 后 exe 旁才有 models/";
            return;
        }
        const float h = ship.bounds_max[1] - ship.bounds_min[1];
        CHECK_GT(h, 1.0e-6f) << "帆船资产 Y 向高度≈0: " << model_path;
        const float scale = kShipMastHeightM / h;
        const float level_y = water_cfg_.level_y;
        const float min_y = ship.bounds_min[1];

        ship_.obj = std::move(ship);
        ship_.up = {0.0f, 1.0f, 0.0f};
        ship_.front = {kShipFrontX, 0.0f, kShipFrontZ};
        ship_.scale = scale;
        ship_base_y_ = level_y - kShipDraftM - scale * min_y;
        SetShipDistance(ship_distance_m_);
        LOG(INFO) << "dutch ship assembled: asset_h=" << h << " scale=" << scale
                  << " center_y=" << ship_.center.y();
    }

    // 沿固定世界方位摆船（距离 = 离场景原点；船体最低点始终压在水位下 kShipDraftM）
    void SetShipDistance(float distance_m) {
        // 面板范围 0~1000 m；CLI 没有面板的夹取 ⇒ 在这里做唯一的合法化点。
        if (!std::isfinite(distance_m)) {
            return;
        }
        distance_m = std::clamp(distance_m, 0.0f, 1000.0f);
        ship_distance_m_ = distance_m;
        ship_distance_f_ = distance_m;
        ship_.center = {kShipDirX * distance_m, ship_base_y_, kShipDirZ * distance_m};
    }
    // query 法线的谱截断乘数（0 = 该族不截断）。主波 / 细节波**分开**：
    //   截细节波 = 只去噪（它只进法线）；截主波 = 会把水面反射"压平"（它还管几何/剪影）。
    // 海面选型场（场景 4）默认两族都 1（= 3~8 px 线）；被截掉的那部分由下面的
    // 「横向拉丝」补回横向位移。注意 `WaterCommand` 自己的默认仍是 0 / 1（gold 零回归）。
    float water_ssr_truncate_main_px_ = 1.0f;
    float water_ssr_truncate_detail_px_ = 1.0f;
    // 横向拉丝修补（2026-11-30）：把被谱截断丢掉的**主波**坡度补回横向的倒影位移。
    // 默认开（这一轮就是来感它的手感的）；关 = 逐字节退回「只截断、不补偿」。
    // 细节波不参与（实测定案：细节波残差在像素间不相关 ⇒ 只会把倒影撕成麻点）。
    bool water_ssr_streak_ = true;
    bool water_skin_on_ = true;
    bool water_medium_on_ = true;
    // 短波（毛细波/短重力波）：只进 MSS（不改 displacement / 法线 / 求交）。
    // 方向自动取 4 波谱的主方向；量由 Cox–Munk 风速给出（面板滑条）。
    float water_wind_ms_ = 8.0f;

    // ── 水面波浪（法线扰动 / 高度置换）──
    // 默认关（= 纯平面，零回归）。capture/UI 打开后按下面这份谱叠加。
    static jpov::WaterWaves MakeDefaultWaves() {
        jpov::WaterWaves w;
        w.num_waves = 4;
        w.waves[0] = jpov::WaterWave{1.0f, 0.0f, 24.0f, 0.28f, 0.0f};
        w.waves[1] = jpov::WaterWave{0.6f, 0.8f, 13.0f, 0.14f, 1.7f};
        w.waves[2] = jpov::WaterWave{-0.8f, 0.6f, 7.0f, 0.07f, 0.4f};
        w.waves[3] = jpov::WaterWave{0.3f, -0.95f, 3.5f, 0.03f, 2.6f};
        w.flow_align = 0.6f;
        w.flow_wind_gain = 0.6f;
        w.flow_uv_scale = 1.0f / 220.0f;
        return w;
    }
    jpov::WaterWaves water_waves_ = MakeDefaultWaves();
    bool water_waves_on_ = false;
    float water_wave_amp_scale_ = 1.0f;
    // 水下焦散调试：只放大主波振幅（细节波不动），用来观察主波曲率何时开始折叠。
    float water_main_wave_amp_scale_ = 1.0f;
    // true ⇒ 帧内直接用 water_waves_.num_waves（capture 用整份配置覆盖时打开）。
    bool water_use_config_count_ = false;
    void SetWaterWaves(bool on) { water_waves_on_ = on; }
    // 用一整份配置替换默认谱（海面报告 / 参数扫描用）。
    // 位置参数不可读时无法用指定初始化，直接整体赋值最清楚。
    void SetWaterWavesConfig(const jpov::WaterWaves& waves) {
        water_waves_ = waves;
        water_use_config_count_ = true;
    }
    void SetWaterWaveAmplitudeScale(float scale) { water_wave_amp_scale_ = scale; }
    void SetWaterMainWaveAmplitudeScale(float scale) {
        water_main_wave_amp_scale_ = scale;
    }
    void SetWaterFlowTexture(uint32_t id) { water_waves_.flow_texture_id = id; }
    void SetWaterWaveDisplacement(bool on) { water_waves_.displacement = on; }
    // 时间控制：开启冻结后 time_s 用它（否则按宿主授时的 elapsed 前进）。
    // 报障复现必须有这个 —— 波浪是时变的，光靠机位对不上。
    float water_wave_time_s_ = 0.0f;
    bool water_wave_time_freeze_ = false;
    void SetWaterWaveTime(float sec) { water_wave_time_s_ = sec; water_wave_time_freeze_ = true; }
    void SetWaterWaveTimeFrozen(bool on) { water_wave_time_freeze_ = on; }
    // 时间倍率（0 = 冻结）：调用方对 time 的缩放，不再是波谱里的字段。
    void SetWaterTimeSpeed(float s) { ocean_time_speed_ = s; }
    int water_wave_debug_ = 0;   // 0 正常 / 1 法线颜色（capture 用）
    // 曝光（tone map 之前的线性增益）。1.0 = 物理锚点（默认）。
    float exposure_ = 1.0f;
    void SetWaterWaveDebug(int mode) { water_wave_debug_ = mode; }
    // 面板：法线可视化开关 + 波数（SliderFloat 只能用 float）。
    bool water_wave_normal_view_ = false;
    float water_wave_count_f_ = 4.0f;
    float water_sigma_a_r_ = 0.35f;
    float water_sigma_a_g_ = 0.054f;
    float water_sigma_a_b_ = 0.014f;
    float water_sigma_s_ = 0.05f;
    float water_phase_g_ = 0.35f;
    float slab_top_depth_m_ = jpov_skylight::kSlabTopDepthDefM;
    // 水配置：水位 + 折射率。**天空折射也消费这一份**（没有独立的天球折射开关）。
    float water_level_y_ = jpov_skylight::kWaterLevelY;
    float water_ior_ = jpov_skylight::kWaterIor;
    void SetWaterLevel(float y) { water_level_y_ = y; }
    void SetWaterIor(float ior) { water_ior_ = ior; }

    // ── 水皮 V2（docs/jpov_water_skin_v2_design.md）──
    // V1 / V2 是**两份独立的 pass**；这里只给两个旋钮（选哪一版 + 每像素采样数 S），
    // 其余滑条（风/涌/介质/机位/时间）两版**共用**。
    // SliderFloat 只能收 float；写进 WaterCommand 时四舍五入成 int。
    // 非法值不在这里夹：交给 Renderer 的 CHECK（CLI 写错要看得到报错）。
    float water_v2_samples_f_ = 4.0f;
    // V2 的两个验收旋钮（见 interface/render_command.h 的注释）：
    //   主波 T / 细节波 T = 谱截断乘数（0 = 该族不截断，1 = 与 V1 同一条线 3~8 px）。
    // 两个截断乘数：主波 / 细节波分开（0 = 该族不截断，1 = 与 V1 同线）。
    float water_v2_truncate_main_ = 0.0f;     // 验收样貌：主波不截断
    float water_v2_truncate_detail_ = 1.0f;   // 细节波走 V1 那条 3~8 px 线
    // 亚像素补偿三条通道 + 探针模糊（调优用；F_eff 没有开关）。
    bool water_v2_env_lod_ = true;
    bool water_v2_m1_ = true;    // lobe 拉宽
    bool water_v2_m2_ = true;    // 多散射能量对账
    bool water_v2_m3_ = false;   // glints（各向异性 + 颗粒）
    void SetWaterSkinV2Samples(int sample_count) {
        water_v2_samples_f_ = static_cast<float>(sample_count);
    }
    void SetWaterSkinV2TruncateMain(float t) { water_v2_truncate_main_ = t; }
    void SetWaterSkinV2TruncateDetail(float t) { water_v2_truncate_detail_ = t; }
    void SetWaterSkinV2EnvLod(bool on) { water_v2_env_lod_ = on; }
    void SetWaterSkinV2M1(bool on) { water_v2_m1_ = on; }
    void SetWaterSkinV2M2(bool on) { water_v2_m2_ = on; }
    void SetWaterSkinV2M3(bool on) { water_v2_m3_ = on; }

    // ── 水下验收物体：蓝人（skinned）──
    // 用 InstancedInstanceState 的静态语义（pose_a = pose_b = 0 = 恒等 pose）：一次 instanced
    // draw 画出多个人；脚点对齐岩板顶面（-person_scale_*person_min_y_ 是 InstallPerson 的脚点偏移）。
    // Pre-condition: InstallPerson() 已调用（需要 person_scale_ / person_min_y_）。
    std::vector<jpov::SkinnedInstanceState> water_people_;
    // center.y 按“岩板顶面 = 0”算；真正出图时整组平移到岩板顶面（滑条可动）。
    void BuildWaterPeople(int count = 3) {
        CHECK_GE(count, 1);
        water_people_.clear();
        const float xs[3] = {-4.0f, 0.0f, 4.5f};
        const float zs[3] = {-2.0f, -4.0f, -1.0f};
        for (int i = 0; i < count; ++i) {
            jpov::SkinnedInstanceState inst;
            inst.transform.center = {xs[i % 3], -person_scale_ * person_min_y_,
                                     zs[i % 3]};
            inst.transform.up = {0.0f, 1.0f, 0.0f};
            inst.transform.front = {0.0f, 0.0f, 1.0f};
            inst.transform.scale = person_scale_;
            inst.pose_a = 0;
            inst.pose_b = 0;
            inst.ratio = 0.0f;
            water_people_.push_back(inst);
        }
    }
    // 场景 5 的两条竖直条带：折线 / 平滑各一条，都消费天光（sky_light）。
    // 为什么竖直：相机在水下平视，水平条带几乎侧看（看不见）；竖直片正好面向相机。
    // 两条带各自一个批（两个 type 的 program 不同）；点色近黑，颜色几乎全部来自天光注入。
    void EmitUnderwaterStrips(jpov::RenderCommandList* cmds, float bed_y,
                              const SkyLighting& lighting,
                              float mirror_sum = -1.0f) const {
        jpov::StripSkyLight sl;
        sl.tricolor = lighting.sky.AmbientTricolor();
        sl.ambient_scale = lighting.ambient.intensity;
        sl.sun_direction = lighting.sky.sun_dir;
        const jpov::Color sun_c = lighting.sky.SunDirectionalColor();
        sl.sun_color = {sun_c.r, sun_c.g, sun_c.b};
        sl.sun_intensity = lighting.sky.SunDirectionalIntensity();
        sl.injection = 0.35f;   // 1.0 会把条带打到饱和（255）⇒ 衰减看不出来

        // α 逐条带：两条带的验收角色不同 ——
        //   直条带 α=1（实心）：只验「照明侧衰减」（颜色几乎全来自天光注入）；
        //   拱形 α=0.35（半透明）：验**合成趟** —— 背景必须按 (1−α) 透上来，且条带自己的
        //   颜色只吃「相机 → 条带」那一段介质衰减（不是背景那一段）。
        //   2026-11-27：α=1 的实心条带在这两点上都看不出对错（以前它们看起来"半透明"
        //   其实是条带被按背景深度衰减到接近 0，背景才是「透上来」的那个）。
        auto fill = [&](bool arc, float x0, float z0, float half_w, float alpha,
                        jpov::Strip16* out) {
            out->point_count = jpov::kStripSampleCount;
            // 点色压到近黑：条带的颜色几乎全部来自「天光注入」⇒ 水下衰减才看得出来
            //（白色点色会盖过注入项，条带就变成不受光照的发光片）。
            for (jpov::Color& c : out->point_color) {
                c = {0.05f, 0.05f, 0.05f, alpha};
            }
            for (int i = 0; i < jpov::kStripSampleCount; ++i) {
                const float t = static_cast<float>(i) /
                                static_cast<float>(jpov::kStripSampleCount - 1);
                float x = x0;
                float y = bed_y + 0.15f + 2.2f * t;
                if (arc) {
                    // 竖直半圆拱：脚在海底，顶在 bed_y + 1.4 m。
                    const float th = (t - 0.5f) * 3.14159265358979323846f;
                    x = x0 + 1.25f * std::sin(th);
                    y = bed_y + 0.15f + 1.25f * std::cos(th);
                }
                const float y_out = (mirror_sum >= 0.0f) ? mirror_sum - y : y;
                out->left[i] = {x, y_out, z0 + half_w};
                out->right[i] = {x, y_out, z0 - half_w};
            }
        };

        jpov::TranslucentStrip16Batch polyline;
        polyline.geometry = jpov::StripInterpolation::kPolyline;
        polyline.sky_light = sl;
        jpov::Strip16 straight;
        fill(/*arc=*/false, -3.0f, 1.6f, 0.28f, underwater_strip_alpha_polyline_,
             &straight);
        polyline.strips.push_back(straight);

        jpov::TranslucentStrip16Batch smooth;
        smooth.geometry = jpov::StripInterpolation::kSmooth;
        smooth.sky_light = sl;
        jpov::Strip16 arch;
        fill(/*arc=*/true, 2.9f, 1.6f, 0.28f, underwater_strip_alpha_smooth_, &arch);
        smooth.strips.push_back(arch);

        cmds->DrawStrip16Batch(std::move(polyline));
        cmds->DrawStrip16Batch(std::move(smooth));
    }

    void SetWaterMedium(bool on) { water_medium_on_ = on; }
    void SetWaterSkin(bool on) { water_skin_on_ = on; }
    void SetSlabDepth(float m) { slab_top_depth_m_ = m; }
    void SetWaterScene(bool on) {
        scene_index_ = on ? kSceneWater : 0;
        view_target_y_ = 0.0f;
    }

    // ── 镜面高光带宽（光源角半径 θ）验收：场景与机位 ─────────────────────
    //
    // 地面 = 200×200 m 的大镜面（材质走 SetFloorMaterialOverride(MirrorFloorMaterial(r))），
    // 太阳是画面里唯一的强光。机位**算死**：原点处的反射方向 = 仰角 φ、方位 θ+180，
    // 故取 φ = 太阳仰角、θ = 太阳方位 − 180° ⇒ 太阳的像精确落在画面正中（原点）。
    // 为什么要它：完美镜面（roughness=0）+ 平行光 = 两个 δ 相乘，没有光源角半径（带宽）
    // 时逐像素采样只能拿到 ∞ 或 0 ⇒ 地面上**一个高光像素都没有**（docs/jpov_specular_bandwidth.md）。
    static constexpr float kMirrorSunElevDeg = 12.0f;   // 低斜阳：日盘与它的像同框
    static constexpr float kMirrorSunAzimDeg = 180.0f;
    static constexpr double kMirrorCameraRadiusM = 20.0;

    // 装配「镜面地板」场景所需的最小资源（地面 + 散布方块）。不装模型/蓝人：
    // 本验收不需要外部资产（拍摄与单测都能直接跑）。
    void InstallMirrorFloorScene() {
        if (pillar_mesh_ == 0) {
            pillar_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.6f, 6.0f, 0.6f));
        }
        if (box_mesh_ == 0) {
            box_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(
                jpov_skylight::kBoxHalf, jpov_skylight::kBoxHalf,
                jpov_skylight::kBoxHalf));
        }
        if (ground_mesh_ == 0) {
            ground_mesh_ = RegisterMesh(jpov_skylight::MakeGroundQuad());
        }
        mat_clutter_ = jpov_skylight::MirrorClutterMaterial();
        BuildClutter(/*count=*/24);   // 固定 24 个散布方块：给镜子一点"有内容"的倒影
        scene_index_ = 1;   // 镜面地板场景（地板 = ssr_reflector）
    }

    // 把相机与太阳摆到「太阳的像落在画面正中」的那一套几何上。
    void SetMirrorSpecularView() {
        constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
        deg_.turbidity       = jpov_skylight::kTurbidityDef;
        deg_.daylight_season = 0.0f;
        deg_.sun_elev_deg    = kMirrorSunElevDeg;
        deg_.sun_azim_deg    = kMirrorSunAzimDeg;
        view_ = jpov_viewer::DefaultView();
        view_.phi   = static_cast<double>(kMirrorSunElevDeg) * kDegToRad;
        view_.theta = static_cast<double>(kMirrorSunAzimDeg - 180.0f) * kDegToRad;
        view_.R     = kMirrorCameraRadiusM;
    }

    // ── 点光源镜面验收：灯的像落在画面正中 ──────────────────────────────
    //
    // 与太阳那套同一个思路，但点光源没有「方向」可拿来对齐，所以反过来算：
    //   相机 C 看向原点 P ⇒ 原点处的视线 v = −C，关于地面 y=0 镜像得 r；
    //   把灯放在 P + d·r ⇒ 原点处 H = normalize(r − v) = +Y = 地面法线 ⇒ 高光正中。
    // 灯的**角半径**逐像素为 asin(R/dist)（R = physical_radius），所以 R 越大，
    // 地面上那块「灯的像」越大越糊 —— 这就是点光源角半径验收要看的量。
    static constexpr float kPointLampDistanceM = 3.5f;  // 灯到原点（=反射点）的距离
    static constexpr float kPointLampIntensity = 1.0f;
    static constexpr float kPointLampRangeM = 40.0f;    // linear_radius（衰减范围）

    // 相机：俯视 30°（不像 12° 那样把像拉成细条，灯的圆盘读得清）。
    void SetPointSpecularView() {
        constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
        deg_.turbidity       = jpov_skylight::kTurbidityDef;
        deg_.daylight_season = 0.0f;
        deg_.sun_elev_deg    = 30.0f;
        deg_.sun_azim_deg    = 180.0f;
        view_ = jpov_viewer::DefaultView();
        view_.phi   = 30.0 * kDegToRad;
        view_.theta = 0.0;
        view_.R     = 12.0;
    }

    // 把一盏球灯（半径 physical_radius）放到「它的像正好落在画面正中」的位置。
    // Pre-condition: 已调用过 SetPointSpecularView()（灯的位置依赖当前相机）。
    void PlacePointLampAtScreenCenter(float physical_radius) {
        const jpov::Vec3f c = view_.Position();
        const float len = std::sqrt(c.x() * c.x() + c.y() * c.y() + c.z() * c.z());
        CHECK_GT(len, 1.0e-6f);
        // v = P − C = −C（P = 原点）⇒ r = 关于 y=0 的镜像 = (−Cx, +Cy, −Cz)/|C|
        jpov::PointLight lamp;
        lamp.position = {-c.x() / len * kPointLampDistanceM,
                         c.y() / len * kPointLampDistanceM,
                         -c.z() / len * kPointLampDistanceM};
        lamp.color = {1.0f, 0.96f, 0.90f, 1.0f};
        lamp.linear_radius = kPointLampRangeM;
        lamp.physical_radius = physical_radius;
        lamp.intensity = kPointLampIntensity;
        point_lamp_ = lamp;
    }

    // 点光源覆盖（headless 拍摄 / 单测用）。不设 = 场景里没有点光源。
    std::optional<jpov::PointLight> point_lamp_;
    void ClearPointLamp() { point_lamp_.reset(); }

    // 场景 5 的验收点光源（2026-12-14，水下 SSR）：照亮 SSR 靶标方块（(-6, bed+0.8, -7.1)），
    // 让水皮反射里有一个高对比、可读的目标（否则水下只有被衰减过的太阳光，反射几乎不可见）。
    // 位置固定在世界坐标；它不进水下照明衰减（点光源不衰减是既有口径）。
    std::optional<jpov::PointLight> underwater_lamp_;
    void SetUnderwaterLamp(bool on) {
        if (!on) {
            underwater_lamp_.reset();
            return;
        }
        jpov::PointLight lamp;
        // 放在 SSR 验收靶标（(-6.0, bed+0.8, -7.1) 的方块）的相机一侧：照亮朝向相机的
        // 面，让它成为水面反射里的高对比目标（仰角 ~27° ⇒ 落在 TIR 环内，F=1）。
        lamp.position = {-4.9f, 0.9f, -5.9f};
        lamp.color = {1.0f, 0.72f, 0.40f, 1.0f};
        lamp.linear_radius = 20.0f;
        lamp.physical_radius = 0.08f;
        lamp.intensity = 12.0f;
        underwater_lamp_ = lamp;
    }

    // 镜面地板这一场景里随机摆放的方块（固定种子，装配一次；不逐帧随机）。
    struct Clutter {
        jpov::Vec3f center;
        jpov::Vec3f front;
        float scale = 1.0f;
    };
    std::vector<Clutter> clutter_;

    // 固定种子生成 N 个"散布在镜子上方"的方块：极坐标 r∈[5,30]、随机朝向/大小。
    // 用固定种子是刻意的：SSR 的验收图要能重拍对比，场景不能每帧变。
    void BuildClutter(int count, uint32_t seed = 20261030u) {
        clutter_.clear();
        uint32_t s = seed;
        auto rnd = [&s]() {   // xorshift32：不引 <random>，且跨平台逐位一致
            s ^= s << 13;
            s ^= s >> 17;
            s ^= s << 5;
            return static_cast<float>(s & 0xFFFFFFu) / static_cast<float>(0x1000000);
        };
        for (int i = 0; i < count; ++i) {
            const float ang = rnd() * 6.2831853f;
            const float r = 5.0f + rnd() * 25.0f;
            const float sc = 0.5f + rnd() * 3.0f;
            const float yaw = rnd() * 6.2831853f;
            Clutter c;
            c.center = {r * std::cos(ang), 0.5f * sc, r * std::sin(ang)};
            c.front = {std::sin(yaw), 0.0f, std::cos(yaw)};
            c.scale = sc;
            clutter_.push_back(c);
        }
    }

    // ── SSR（屏幕空间反射）──────────────────────────────────────────────
    // 只对 ssr_reflector 的物体生效（镜面地板）；**必须同时开环境镜面**（合成要重算并替换
    // 那一项，没有 env 就没有可替换的对象）。关掉时整条链路零开销。
    bool  ssr_on_ = false;
    int   ssr_version_ = 1;        // 1 = V1 链；3 = V3 纯 DDA（全分辨率，无降采样）
    // 地面材质档位（镜面 / 金属 / 石砖 / 岩石 / 四段拼接）。见 skylight_scene.h 的预设。
    int   floor_preset_ = 0;
    // 地面材质覆盖（headless 拍摄专用；不设 = 用 floor_preset_ 的预设）。
    // 为什么要这个口子：镜面高光的带宽要拿**roughness=0 的大镜面地面**验收，而面板的
    // 四个预设都是有实际用途的档位（r=0 的纯镜面没有 SSR/IBL 之外的内容，不适合当预设）。
    // 与 sun_override_ 同一套用法：只在拍摄路径里设，交互与其它拍摄不受影响。
    std::optional<jpov::PBRMaterial> floor_material_override_;
    void SetFloorMaterialOverride(const jpov::PBRMaterial& material) {
        floor_material_override_ = material;
    }
    void ClearFloorMaterialOverride() { floor_material_override_.reset(); }
    float ssr_scale_ = 0.5f;        // = 1/N，N = 1..4（面板滑条给的是 N）
    int   ssr_downscale_n_ = 2;     // 面板滑条：降采样倍率 N（1 = 不降采样）
    float ssr_thickness_px_ = 6.0f; // N_px（SSR 像素）
    int   ssr_max_ray_px_ = 220;    // 屏幕空间射线预算（SSR 像素）
    float ssr_rough_to_lod_ = 8.0f;   // roughness → mip LOD 的斜率（"磨砂"强度）
    float ssr_rough_cutoff_ = 0.60f;  // 超过它就不发射线（直接走 env）
    int   ssr_debug_ = 0;
    // 掠射淡出（2026-11-13）：kappa = cos(θ镜像)/cos(θ主视)，越大越该淡出。
    // 只有两个阈值；把 end 调到 <= start 即等于关闭。
    float ssr_grazing_start_ = 2.0f;
    float ssr_grazing_end_ = 10.0f;
    // A 的三个淡出（2026-11-13，遮丑用）。单位 = **全分辨率屏幕像素**；0 = 关闭。
    // 默认全 0 ⇒ 与"没有这三条"逐字节相同（gold 不动）。
    float ssr_fade_budget_px_ = 0.0f;      // ① 命中点离射线预算还剩多少
    float ssr_fade_edge_px_ = 0.0f;        // ② 反射体像素 P 贴边
    float ssr_fade_hit_edge_px_ = 0.0f;    // ③ 命中点 Q 贴边
    // 遮丑滤波器（2026-11-13）：三个 toggle 各自独立。2026-11-27 起补洞/离群默认开。
    bool  ssr_filter_hole_ = true;         // ① 形态学补洞（1px 梳齿缝）—— 2026-11-27 默认开
    bool  ssr_filter_clamp_ = true;        // ② 方差引导离群抑制（毛刺）—— 2026-11-27 默认开
    bool  ssr_filter_atrous_ = false;      // ③ 边缘保持 à-trous（多尺度）
    float ssr_filter_atrous_iters_ = 1.0f; // ③ 趟数 1..3（步长 1/2/4）
    float ssr_filter_clamp_k_ = 2.0f;      // ② 允许偏离几倍标准差（面板暂未暴露，拍摄用 env）
    // SSR hint 细化（"喷雾"，2026-12-01）：升采样那一趟里的全分辨率重求交。
    // 只改 L，不动 A / backface；r 的单位是 SSR texel（全分辨率半径 = r·N）。
    bool  ssr_hint_on_ = false;
    int   ssr_hint_debug_sel_ = 0;      // 0=关 1=命中率四色 2=替换率 alpha 3=橙色像素抽样
    int   ssr_hint_debug_ratio_ = 50;   // 抽样比例 1/N（只影响显示：调试档 3）
    // 背面命中的两个正交 flag（2026-11-13）：模块照常给颜色，处置在这里。
    // 默认 (false, 1.0) = 交回 env = 与旧行为逐字节相同（gold 不动）；交互时再打开。
    bool  ssr_backface_use_ssr_ = true;    // true = 用 SSR 颜色（2026-11-27 默认开）
    float ssr_backface_dim_ = 1.0f;        // 该像素最终采用那份颜色的亮度因子
    void SetSsr(bool on) { ssr_on_ = on; }

    // ⭐ 唯一渲染体：交互 Run 循环 与 headless 拍摄共用（zero 分叉）。
    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;

        cmds->camera.fbo_3d_width_  = kViewerWidth;
        cmds->camera.fbo_3d_height_ = kViewerHeight;

        // 交互输入 → 改视角（同 model viewer 的 ApplyInput）；headless 不消费输入。
        if (show_panel_) {
            float dx = 0.0f, dy = 0.0f, scroll = 0.0f;
            if (input.right.IsDrag()) {
                dx = input.mouse_dx;
                dy = input.mouse_dy;
            }
            if (input.scroll_delta != 0.0f) scroll = input.scroll_delta;
            jpov_viewer::ApplyInput(&view_, dx, dy, scroll,
                                    static_cast<int>(winfo.width),
                                    static_cast<int>(winfo.height));

            // ── 方向键调视角（2026-11-20）：与右键拖拽同一套符号，每次 5° ──
            // 纯函数在 view_config.h::ApplyArrowKeys（可单测），这里只提供步长。
            constexpr double kKeyStep = 5.0 * 3.14159265358979323846 / 180.0;
            jpov_viewer::ApplyArrowKeys(input, kKeyStep, &key_turn_, &view_);
        }

        // 相机由 view_ 推导（同 model viewer；target=原点）。
        {
            const jpov::Vec3f rel = view_.Position();
            cmds->camera.position = {rel.x(), rel.y() + view_target_y_, rel.z()};
            cmds->camera.target   = {0.0f, view_target_y_, 0.0f};
        }
        cmds->camera.up       = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov      = 60.0f;
        cmds->camera.near     = 0.05f;
        cmds->camera.far      = 3000.0f;   // R 最大 900（2026-11-26 ×3）

        // 天光 + 光照：全由五个自由度推导——sky 走 CreateDefaultSkyCommand，
        // 主平行光（白天太阳/夜间月亮）与 ambient 全由该 sky 推导（含夜色项）；
        // moon_season 与夜空蓝覆盖默认值。
        const SkyLighting nl = MakeSkyLighting(deg_, tricolor_ambient_);
        const bool water_scene = IsWaterScene();
        const bool ocean_lab = IsOceanLab();
        const bool underwater = IsUnderwater();
        const bool underwater_mirror = IsUnderwaterMirror();
        const bool photo_test = IsPhotoTest();
        jpov::SkyCommand sky = nl.sky;
        // 地平线以下的填充色与探针下半球**不在这里配**：Renderer 在有水面时统一按
        // 「深海渐近色 + 水面 Fresnel」自动填（单一出处，见 renderer.cc 的天空段）。
        cmds->sky     = sky;
        // 天球折射不再由场景配置：Renderer 在「有水面 + 相机在水下」时自动填
        // （折射率取 WaterCommand::ior，与水体/水皮同一份配置）。
        cmds->sun     = nl.dir_light;
        cmds->ambient = nl.ambient;
        // 调试用覆盖（仅 headless 拍摄「水到底在消费谁」的 A/B）：放在推导之后，
        // 保证「sky 不变、只换光」——旧实现里水的照明只认 sky，这种 A/B 根本做不出来。
        if (ambient_override_.has_value()) {
            cmds->ambient = *ambient_override_;
        }
        if (sun_override_.has_value()) {
            cmds->sun = *sun_override_;
        }
        // 点光源镜面验收（交互/其它拍摄不用）：灯的位置由 PlacePointLampAtScreenCenter()
        // 算好，保证它的像落在画面正中（推导见那个函数的注释）。
        if (point_lamp_.has_value()) {
            cmds->point_lights.push_back(*point_lamp_);
        }
        if ((underwater || underwater_mirror) && underwater_lamp_.has_value()) {
            jpov::PointLight lamp = *underwater_lamp_;
            if (underwater_mirror) {
                lamp.position = {lamp.position.x(),
                                 2.0f * water_cfg_.level_y - lamp.position.y(),
                                 lamp.position.z()};
                // 水上反射的 Fresnel（air→water ~6%）远小于水下 TIR（F=1）；
                // 把灯提亮以补偿反射信号量级，方便肉眼对拍倒影噪声（几何仍对称）。
                lamp.intensity *= 8.0f;
            }
            cmds->point_lights.push_back(lamp);
        }
        cmds->tone_mapping = true;
        if (ao_on_) {
            cmds->ao = jpov::AoConfig{/*enabled=*/true};
        }
        // 曝光（EV=0 基准）。海面报告用它把「物理锚点」下的亮度对齐到照片观感；
        // 默认 1.0 ⇒ 旧行为逐字节不变。
        cmds->exposure = exposure_;

        // 环境镜面（IBL specular）：让 metallic 材质从天空 cubemap 取反射。
        // 贴图验收场景（6）**本帧不挂**：那里的 quad 只该输出贴图本身，任何环境反射都会
        // 给照片叠一层天空色，破坏"与 ground truth 逐像素比"的前提。
        // ⚠️ 只影响本帧的指令，**不改**面板上的 env_specular_on_（否则切回别的场景
        //    会静默保持关闭 —— 用户会以为是画面坏了）。
        const bool env_specular_active = env_specular_on_ && !photo_test;
        // 没这一项时，金属块只有太阳/点光源的直射高光，其余全黑——
        // 三块方块的 index 2（metallic=1, “无漫反射，纯环境反射”）是验收工件。
        // ⚠️ 水场景**必须**有环境镜面：水面唯一的反射源是天光探针，Renderer 对
        //    「有水面却没 env_specular / sky_scale=0 / 探针没建」直接 CHECK（宁可崩也不静默
        //    退化成黑水面）。所以这里在水场景强制打开并把消费量抬到 (0,1]，避免用户在面板上
        //    一勾就把进程打挂。
        if (env_specular_active || water_scene || ocean_lab || underwater || underwater_mirror) {
            jpov::EnvSpecular es;
            es.sky_scale = (water_scene || ocean_lab || underwater || underwater_mirror)
                               ? std::max(env_specular_scale_, 0.05f)
                               : env_specular_scale_;
            cmds->env_specular = es;
        }

        // SMAA 后处理抗锯齿（可选）：tone map 之后、2D 之前的最后一站。
        if (smaa_on_) {
            jpov::SmaaConfig sc;
            sc.enabled = true;
            sc.threshold = smaa_threshold_;
            cmds->smaa = sc;
        }

        // 离群点（坏点）修复（可选）：与 SMAA 同一张桌子，但排在它**之前**
        // （先修坏点再抗锯齿；反过来 AA 会把单点坏点摊成灰斑，判据失效）。
        if (outlier_lut_on_) {
            jpov::OutlierLutConfig oc;
            oc.enabled = true;
            oc.mad_k = outlier_mad_k_;
            oc.luma_floor = outlier_luma_floor_;
            oc.strength = outlier_strength_;
            cmds->outlier_lut = oc;
        }

        // 场景（下拉）：
        //   0 标定场：灰地面 + 三方块（低反/高光/金属）+ 桌子/橡树 + 蓝人
        //   1 镜面地板 + 随机模型：SSR 的验收场景（地板是 ssr_reflector）
        //   2 只天空：不画几何（headless 拍天光）
        const bool draw_scene = show_scene_ && scene_index_ != 2;
        // ── 场景 4：海面选型场 —— 只画**一整块**海底底板（120×120 m）。──
        // 不叠任何礁斑/棋盘格：共面薄垫在 70 m 外必 z-fight，硬边深色块在水下又被读成"黑洞"
        // （2026-11-20 Danis 实拍确认，见 known_issue.md §10.18）。
        if (draw_scene && ocean_lab) {
            const float bed_y = water_cfg_.level_y - water_cfg_.depth_m;
            // 海底只画这一块。浅海靠"水深滑条 + 沙底本身的明暗"表达，不再加装饰几何。
            // 方形立柱：立在海底、露出水面 ⇒ 水面（以及水下）应当被它切出阴影。
            // 位置在相机与太阳的连线上（相机 +x+z、太阳在 −x−z）⇒ 影子朝相机方向拉。
            if (pillar_mesh_ != 0) {
                cmds->DrawObject3D(pillar_mesh_, jpov_skylight::SlabMaterial(),
                                   {-6.0f, bed_y + 6.0f, -6.0f},
                                   /*up*/ {0.0f, 1.0f, 0.0f}, /*front*/ {0.0f, 0.0f, 1.0f},
                                   /*scale*/ 1.0f);
            }
            cmds->DrawObject3D(ground_mesh_, jpov_skylight::SeabedMaterial(1.0f),
                               {0.0f, bed_y, 0.0f},
                               /*up*/ {0.0f, 1.0f, 0.0f},
                               /*front*/ {0.0f, 0.0f, 1.0f}, /*scale*/ 5.0f);
            // 远景帆船：水面上唯一的"可读形状"，水面 SSR 的倒影靠它验收。
            if (ship_on_ && !ship_.obj.empty()) {
                cmds->DrawGltfObject(ship_.obj, ship_.center, ship_.up, ship_.front,
                                     ship_.scale);
            }
        } else if (draw_scene && (underwater || underwater_mirror)) {
            const float bed_y = water_cfg_.level_y - water_cfg_.depth_m;   // −0.5 m
            // 场景 7：关于水面镜像（y' = 2·level − y，几何上下翻转 180°，保持右手系）。
            const float mirror_sum = underwater_mirror ? 2.0f * water_cfg_.level_y : -1.0f;
            const auto y_m = [mirror_sum](float y) {
                return mirror_sum >= 0.0f ? mirror_sum - y : y;
            };
            const auto p_m = [&](jpov::Vec3f p) {
                return jpov::Vec3f{p.x(), y_m(p.y()), p.z()};
            };
            const jpov::Vec3f up_m =
                underwater_mirror ? jpov::Vec3f{0.0f, -1.0f, 0.0f}
                                  : jpov::Vec3f{0.0f, 1.0f, 0.0f};
            const jpov::Vec3f front_m =
                underwater_mirror ? jpov::Vec3f{0.0f, 0.0f, -1.0f}
                                  : jpov::Vec3f{0.0f, 0.0f, 1.0f};
            // 海底（object3d）：40×40 m 中性沙色。颜色的任何变化只能来自光/水。
            cmds->DrawObject3D(ground_mesh_, jpov_skylight::SeabedMaterial(1.0f),
                               /*center*/ {0.0f, y_m(bed_y), 0.0f},
                               /*up*/     up_m,
                               /*front*/  front_m,
                               /*scale*/  1.0f);
            // 实心 pass ①：object3d。三件同规格方块 —— 低反 / **镜面金属** / 高光。
            // 镜面材质是必件的验收工件：水下它仍会反射**未折射**的天光探针（本轮已知缺口）。
            cmds->DrawObject3D(box_mesh_, mat_low_,
                               {-1.9f, y_m(bed_y + 0.7f), 1.0f},
                               /*up*/ up_m, /*front*/ front_m,
                               /*scale*/ 1.4f);
            cmds->DrawObject3D(box_mesh_, mat_metal_,
                               {0.0f, y_m(bed_y + 0.7f), 1.4f},
                               /*up*/ up_m, /*front*/ front_m,
                               /*scale*/ 1.4f);
            cmds->DrawObject3D(box_mesh_, mat_high_,
                               {1.9f, y_m(bed_y + 0.7f), 1.0f},
                               /*up*/ up_m, /*front*/ front_m,
                               /*scale*/ 1.4f);
            // SSR 验收靶标：画面底部远处的一个浅灰方块（点光源照亮）。它对应的水面
            // 反射落在抬头视角的中部（仰角 ~27°，TIR 环内），开/关 SSR 的差异最直观。
            {
                const jpov::PBRMaterial target_mat = jpov::PBRMaterial::SolidColorMR(
                    /*color*/ {0.96f, 0.94f, 0.90f, 1.0f},
                    /*metallic*/ 0.0f,
                    /*roughness*/ 0.45f);
                cmds->DrawObject3D(box_mesh_, target_mat,
                                   /*center*/ {-6.0f, y_m(bed_y + 0.8f), -7.1f},
                                   /*up*/ up_m,
                                   /*front*/ front_m,
                                   /*scale*/ 1.6f);
            }
            // 点光源的可见工件（小发光方块，直径 = 2×physical_radius）：灯本身不是几何，
            // 但有它才看得出「亮的是哪盏灯」，也让它自己成为反射里的高对比目标。
            if (underwater_lamp_.has_value() && underwater_lamp_->physical_radius > 0.0f) {
                jpov::PBRMaterial lamp_mat;
                lamp_mat.base_color = {0.0f, 0.0f, 0.0f, 1.0f};
                lamp_mat.emissive = underwater_lamp_->color;
                cmds->DrawObject3D(box_mesh_, lamp_mat,
                                   p_m(underwater_lamp_->position),
                                   /*up*/ up_m,
                                   /*front*/ front_m,
                                   /*scale*/ 2.0f * underwater_lamp_->physical_radius);
            }
            // 实心 pass ②：instanced（同一棵橡树 ×3 === 一次 instanced draw）。
            // 目标高 2.6 m：海底只有 3.5 m 深，6 m 的树会穿出水面。
            if (oak_mesh_ != 0) {
                const float tree_scale = oak_scale_ * (2.6f / 6.0f);
                const float tx[3] = {-5.2f, 0.0f, 5.2f};
                const float tz[3] = {-3.2f, -4.6f, -3.4f};
                std::vector<jpov::InstanceState> trees;
                trees.reserve(3);
                for (int i = 0; i < 3; ++i) {
                    jpov::InstanceState inst;
                    inst.transform.center = {tx[i], y_m(bed_y), tz[i]};
                    inst.transform.up = up_m;
                    inst.transform.front = front_m;
                    inst.transform.scale = tree_scale;
                    trees.push_back(inst);
                }
                cmds->DrawInstancedObject(oak_mesh_, oak_material_, std::move(trees));
            }
            // 实心 pass ③：skinned（蓝人，三个人 **一次** instanced draw）。
            if (person_mesh_ != 0 && !water_people_.empty()) {
                std::vector<jpov::SkinnedInstanceState> people = water_people_;
                const float px[3] = {-3.0f, 3.1f, -0.5f};
                const float pz[3] = {0.0f, 0.2f, -2.2f};
                for (size_t i = 0; i < people.size(); ++i) {
                    const size_t k = i % 3;
                    people[i].transform.center = {px[k],
                                                  y_m(bed_y - person_scale_ * person_min_y_),
                                                  pz[k]};
                    people[i].transform.up = up_m;
                    people[i].transform.front = front_m;
                }
                cmds->DrawMeshWithSkeleton(person_mesh_, person_skeleton_id_,
                                           person_material_, people);
            }
            // 条带：折线 / 平滑各一条（两个 type 都开天光 ⇒ 都会被水下衰减）。
            EmitUnderwaterStrips(cmds, bed_y, nl, mirror_sum);
        } else if (draw_scene && water_scene) {
            // 水下岩板（30×30 m）：顶面在「水位 − 深度」，随两条滑条升降。
            // 材质中性（无彩灰）⇒ 颜色的任何变化都只能来自水体。
            const float top = water_level_y_ - slab_top_depth_m_;
            cmds->DrawObject3D(ground_mesh_, jpov_skylight::SlabMaterial(),
                               /*center*/ {0.0f, top, 0.0f},
                               /*up*/     {0.0f, 1.0f, 0.0f},
                               /*front*/  {0.0f, 0.0f, 1.0f},
                               /*scale*/  jpov_skylight::kSlabSizeM /
                                          jpov_skylight::kSlabGroundMeshSizeM);
            // 三件物体坐在岩板上：低反 / 高光 / 金属。
            // 验收“凝胶对物体的遮挡”：随滑条下沉，三件的颜色应整组变暗、逐渐只剩蓝。
            cmds->DrawObject3D(box_mesh_, mat_low_,   {6.0f, top + 1.0f, 5.0f},
                               /*up*/ {0.0f, 1.0f, 0.0f}, /*front*/ {0.0f, 0.0f, 1.0f},
                               /*scale*/ 2.4f);
            cmds->DrawObject3D(box_mesh_, mat_high_,  {-5.5f, top + 1.0f, 6.0f},
                               /*up*/ {0.0f, 1.0f, 0.0f}, /*front*/ {0.0f, 0.0f, 1.0f},
                               /*scale*/ 2.4f);
            cmds->DrawObject3D(box_mesh_, mat_metal_, {1.0f, top + 1.4f, -6.0f},
                               /*up*/ {0.0f, 1.0f, 0.0f}, /*front*/ {0.0f, 0.0f, 1.0f},
                               /*scale*/ 2.2f);
            // 方形立柱（露出水面）：水面应当被它切出一道阴影（CSM 验收）。
            if (pillar_mesh_ != 0) {
                cmds->DrawObject3D(pillar_mesh_, mat_low_, {-8.0f, top + 6.0f, -8.0f},
                                   /*up*/ {0.0f, 1.0f, 0.0f}, /*front*/ {0.0f, 0.0f, 1.0f},
                                   /*scale*/ 1.0f);
            }
            // 蓝人（skinned pass）：三个人站在岩板上 —— 水下看人的轮廓/颜色最能暴露
            // 「水的消光是否作用在正确的地方」。
            if (person_mesh_ != 0 && !water_people_.empty()) {
                std::vector<jpov::SkinnedInstanceState> people = water_people_;
                for (jpov::SkinnedInstanceState& inst : people) {
                    inst.transform.center = {inst.transform.center.x(),
                                              inst.transform.center.y() + top,
                                              inst.transform.center.z()};
                }
                cmds->DrawMeshWithSkeleton(person_mesh_, person_skeleton_id_,
                                           person_material_, people);
            }
            // 树：复用标定场已装载的 glTF 模型，整体平移到岩板顶上（不额外加资源）。
            for (const ModelSlot& m : models_) {
                cmds->DrawGltfObject(m.obj, {m.center.x(), top + m.center.y(), m.center.z()},
                                     m.up, m.front, m.scale);
            }
        } else if (draw_scene && photo_test) {
            // 广告牌：quad 正面恒朝相机。尺寸取 1:1（texel ≈ 屏幕像素，见下方注释），
            // 所以缩放/转动相机时照片始终"怼在相机面前"，且坏点始终是单像素。
            const int step = std::min(
                std::max(static_cast<int>(std::lround(photo_density_step_)), 0), 3);
            if (photo_quad_mesh_ != 0 && photo_tex_[step] != 0) {
                const jpov::Vec3f cam = view_.Position();
                const float len = std::sqrt(cam.x() * cam.x() + cam.y() * cam.y() +
                                            cam.z() * cam.z());
                CHECK_GT(len, 0.0f) << "贴图验收场景要求相机不在原点（R > 0）";
                const jpov::Vec3f front{cam.x() / len, cam.y() / len, cam.z() / len};
                // 相机正上方/正下方时 (0,1,0) 与 front 平行 ⇒ 换一个不与 front 平行的 up。
                const jpov::Vec3f up = (std::fabs(front.y()) > 0.99f)
                                           ? jpov::Vec3f{0.0f, 0.0f, 1.0f}
                                           : jpov::Vec3f{0.0f, 1.0f, 0.0f};
                // 半高 = R·tan(fov/2) × (贴图像素高 / 视口高) ⇒ 贴图恰好 1:1 落在屏幕上
                // （texel ≈ 1 px）。photo_tex_height_ 未装配（0）时退回「竖直填 90%」。
                const float kTanHalfFov = 0.57735026919f;   // tan(60°/2)
                const float height_ratio =
                    (photo_tex_height_ > 0)
                        ? static_cast<float>(photo_tex_height_) /
                              static_cast<float>(kViewerHeight)
                        : 0.90f;
                const float half_h =
                    static_cast<float>(view_.R) * kTanHalfFov * height_ratio;
                cmds->DrawObject3D(photo_quad_mesh_,
                                   jpov_skylight::PhotoTestMaterial(photo_tex_[step]),
                                   /*center*/ {0.0f, 0.0f, 0.0f},
                                   up, front,
                                   /*scale*/ half_h);
            }
        } else if (draw_scene && scene_index_ == 1) {
            // 地面：按档位选材质。四段拼接时每段各画一遍（材质不同 ⇒ 必须是不同命令；
            // 属性 pass 会逐物体上传该段的 F0/roughness，合成层逐像素取 —— 这正是
            // 2026-11-02 那两条修正要验证的东西）。
            if (floor_preset_ == jpov_skylight::kFloorLadder) {
                for (int i = 0; i < jpov_skylight::kLadderSegments; ++i) {
                    const jpov::PBRMaterial mat = FloorMaterialOf(
                        jpov_skylight::kLadderMaterial[i]);
                    const float x = jpov_skylight::kLadderCenterX(i);
                    cmds->DrawObject3D(ground_strip_mesh_, mat,
                                       /*center*/ {x, 0.0f, 0.0f},
                                       /*up*/     {0.0f, 1.0f, 0.0f},
                                       /*front*/  {0.0f, 0.0f, 1.0f},
                                       /*scale*/  1.0f, /*highlight*/ false, /*picking_id*/ 0,
                                       /*wind*/ std::nullopt, /*ssr_reflector*/ true);
                }
            } else {
                // 整块地面：ground_mesh_ 是 40×40 的 quad（顶点 y=0），scale=5 ⇒ 200×200 m。
                const jpov::PBRMaterial ground_mat = floor_material_override_.has_value()
                    ? *floor_material_override_
                    : FloorMaterialOf(floor_preset_);
                cmds->DrawObject3D(ground_mesh_, ground_mat,
                                   /*center*/ {0.0f, 0.0f, 0.0f},
                                   /*up*/     {0.0f, 1.0f, 0.0f},
                                   /*front*/  {0.0f, 0.0f, 1.0f},
                                   /*scale*/ 5.0f, /*highlight*/ false, /*picking_id*/ 0,
                                   /*wind*/ std::nullopt, /*ssr_reflector*/ true);
            }
            for (const Clutter& c : clutter_) {
                cmds->DrawObject3D(box_mesh_, mat_clutter_, c.center,
                                   {0.0f, 1.0f, 0.0f}, c.front, c.scale);
            }
            // 点光源参照物：自发光小球（直径 = 2×physical_radius）。
            // 灯本身不是几何 —— 没有它，这张图就只剩「地上一块亮斑」，看不出亮斑是灯、
            // 更看不出「灯越大，像越大」。R=0（等效 δ）时不画（本来就没有尺寸）。
            if (point_lamp_.has_value() && point_lamp_->physical_radius > 0.0f) {
                jpov::PBRMaterial lamp_mat;
                lamp_mat.base_color = {0.0f, 0.0f, 0.0f, 1.0f};
                lamp_mat.emissive = point_lamp_->color;
                // box_mesh_ 是 1×1×1（半宽 0.5）⇒ scale = 直径 = 2R
                cmds->DrawObject3D(box_mesh_, lamp_mat, point_lamp_->position,
                                   /*up*/ {0.0f, 1.0f, 0.0f},
                                   /*front*/ {0.0f, 0.0f, 1.0f},
                                   /*scale*/ 2.0f * point_lamp_->physical_radius);
            }
            // 镜面皮肤的蓝人（**曲面**反射体）：单独一条命令（材质不同），带 ssr_reflector。
            // 4 个随机站位，固定种子；属性 pass 会为它们写逐顶点（曲面）视空间法线。
            if (person_mesh_ != 0 && !person_mirror_instances_.empty()) {
                cmds->DrawMeshWithSkeleton(person_mesh_, person_skeleton_id_, mat_mirror_skin_,
                                           person_mirror_instances_, /*highlight=*/false,
                                           /*ssr_reflector=*/true);
            }
            // 桌子/橡树也放上来：它们在镜面里的倒影比方块更"有内容"。
            for (const ModelSlot& m : models_) {
                cmds->DrawGltfObject(m.obj, m.center, m.up, m.front, m.scale);
            }
        } else if (draw_scene) {
            cmds->DrawObject3D(ground_mesh_, mat_ground_,
                               /*center*/ {0.0f, 0.0f, 0.0f},
                               /*up*/     {0.0f, 1.0f, 0.0f},
                               /*front*/  {0.0f, 0.0f, 1.0f});
            cmds->DrawObject3D(box_mesh_, mat_low_,   BoxCenter(0),
                               {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
            cmds->DrawObject3D(box_mesh_, mat_high_,  BoxCenter(1),
                               {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
            cmds->DrawObject3D(box_mesh_, mat_metal_, BoxCenter(2),
                               {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
            // 额外模型（桌子 / 橡树）：用来看“物体受光”，供夜色标定。
            for (const ModelSlot& m : models_) {
                cmds->DrawGltfObject(m.obj, m.center, m.up, m.front, m.scale);
            }
            // 蓝人：三份 T-pose 实例**一次** instanced draw（person_instances_ 拷贝传入，
            //   DrawMeshWithSkeleton 按值收 vector）。未装配时 person_mesh_==0 → 跳过。
            if (person_mesh_ != 0 && !person_instances_.empty()) {
                cmds->DrawMeshWithSkeleton(person_mesh_, person_skeleton_id_,
                                           person_material_, person_instances_);
            }
        }

        // 水体：世界属性，与“画不画场景”无关。
        //   · **界面层**（水皮）只要在水场景就有（它是世界的一部分）；
        //   · **介质**才受 `水体介质` 开关控制。
        // 两者分开 ⇒ A/B 的语义是「界面不变、只切介质」，不会把界面一起关掉。
        if (water_scene || ocean_lab || underwater || underwater_mirror) {
            // 场景 5/7 与选型场共用同一份 WaterConfig（默认海面）；只有场景 3 用手配滑条。
            const bool lab_water = ocean_lab || underwater || underwater_mirror;
            jpov::WaterCommand w;
            w.level_y = lab_water ? water_cfg_.level_y : water_level_y_;
            // 水面时钟：**唯一出处**（WaterWaves 里已经没有 time_s）。
            // 选型场走真实时钟（"动态的海"）；冻结时用滑条秒数（可复现对帧）。
            {
                // 时间倍率对「冻结 / 实时」**都生效**：冻结时它只是把同一个时刻按倍率缩放
                //（= 慢动作/快进到同一相位），否则 --capture-ocean-report 的 speed 配置
                // 会变成空操作（曾经就是这样：冻结时直接走 water_wave_time_s_）。
                const float base_t = lab_water
                                         ? (water_wave_time_freeze_ ? water_wave_time_s_
                                                                    : OceanLabTime())
                                         : (water_wave_time_freeze_
                                                ? water_wave_time_s_
                                                : static_cast<float>(
                                                      GetJPOVTime().elapsed_seconds));
                w.time_s = static_cast<double>(base_t * ocean_time_speed_);
            }
            w.depth_m = lab_water ? water_cfg_.depth_m : jpov::water::kOceanDeepDepthM;
            w.ior = lab_water ? water_cfg_.ior : water_ior_;
            w.skin = water_skin_on_;
            w.refraction = water_refraction_on_;
            w.refraction_scale = water_refraction_scale_;
            w.refraction_gauss_sigma_px = water_refraction_gauss_sigma_px_;
            // 两个硬上限（定稿）：光程 10 m + 位移 32 px，同时生效。
            // 面板/调用方可调；单位分别是米 / 屏幕像素。
            w.refraction_max_path_m = water_refraction_max_path_m_;
            w.refraction_max_offset_px = water_refraction_max_offset_px_;
            // 面板允许把 σ 全拖到 0；那等价于「没有介质」，不能让它撞 renderer 的 CHECK
            //（CHECK 是给 API 误用准备的，UI 不该能触发）。全 0 ⇒ 按关闭处理。
            const jpov::Vec3f sa = lab_water ? water_cfg_.sigma_a
                                             : jpov::Vec3f{water_sigma_a_r_, water_sigma_a_g_,
                                                           water_sigma_a_b_};
            const float ss = lab_water ? water_cfg_.sigma_s : water_sigma_s_;
            const bool sigma_nonzero =
                sa.x() > 0.0f || sa.y() > 0.0f || sa.z() > 0.0f || ss > 0.0f;
            w.medium.enabled = water_medium_on_ && sigma_nonzero;
            // 水下照明衰减（照明侧）：只在本场景打开（其它场景默认 false ⇒ 零回归）。
            // ⚠️ 同样要 `&& sigma_nonzero`：Renderer 对「attenuate=true 但 σ 全 0」是 CHECK
            //（它防的是 API 误用，UI 不该能触发）。面板把四个 σ 滑条全拖到 0 是合法操作 ——
            // 不夹这一下就会 abort（2026-11-27 review 发现）。
            w.attenuate_ambient = underwater && water_atten_ambient_ && sigma_nonzero;
            w.attenuate_sun = underwater && water_atten_sun_ && sigma_nonzero;
            w.caustics = underwater && water_atten_sun_ && water_caustics_on_ && sigma_nonzero;
            w.caustic_eps_m = water_caustic_eps_m_;
            w.medium.sigma_a = sa;
            w.medium.sigma_s = {ss, ss, ss};
            w.medium.phase_g = lab_water ? water_cfg_.phase_g : water_phase_g_;
            // 波浪：只改界面几何（求交/法线）；介质仍按 level_y 半空间。
            if (lab_water) {
                // 选型场 / 水下：谱整份由 WaterConfig 推出来（缓存，不每帧重算）。
                EnsureLabWater();
                jpov::WaterWaves wv = lab_waves_;
                for (int i = 0; i < wv.num_waves; ++i) {
                    wv.waves[i].amplitude_m *=
                        water_wave_amp_scale_ * water_main_wave_amp_scale_;
                }
                for (int i = 0; i < wv.num_detail_waves; ++i) {
                    wv.detail_waves[i].amplitude_m *= water_wave_amp_scale_;
                }
                wv.debug = (water_wave_debug_ != 0)
                               ? water_wave_debug_
                               : (water_wave_normal_view_ ? 1 : 0);
                w.waves = wv;
            } else if (water_waves_on_) {
                jpov::WaterWaves wv = water_waves_;
                wv.enabled = true;
                int n = water_use_config_count_
                            ? water_waves_.num_waves
                            : static_cast<int>(water_wave_count_f_ + 0.5f);
                // 只有滑条路径才抬到 1（滑条最小 1 条）。配置给 0 条 = 只要细节波/平面：
                // 强行抬成 1 会凭空多一条 waves[0] 的默认波（10 m / 0.1 m），静默改画面。
                if (!water_use_config_count_ && n < 1) {
                    n = 1;
                }
                n = std::clamp(n, 0, jpov::WaterWaves::kMaxWaves);
                wv.num_waves = n;
                for (int i = 0; i < n; ++i) {
                    wv.waves[i].amplitude_m *= water_wave_amp_scale_;
                }
                for (int i = 0; i < wv.num_detail_waves; ++i) {
                    wv.detail_waves[i].amplitude_m *= water_wave_amp_scale_;
                }
                wv.debug = (water_wave_debug_ != 0)
                               ? water_wave_debug_
                               : (water_wave_normal_view_ ? 1 : 0);
                // 短波：方向 = 4 波方向的矢量和（波谱主方向），斜率 RMS 由滑条给。
                float sx = 0.0f;
                float sz = 0.0f;
                for (int i = 0; i < n; ++i) {
                    sx += wv.waves[i].dir_x;
                    sz += wv.waves[i].dir_z;
                }
                const float sl = std::sqrt(sx * sx + sz * sz);
                wv.short_wave.dir_x = (sl > 1.0e-6f) ? sx / sl : 1.0f;
                wv.short_wave.dir_z = (sl > 1.0e-6f) ? sz / sl : 0.0f;
                wv.short_wave.wind_speed_ms = water_wind_ms_;
                w.waves = wv;
            }
            // 水皮版本（V1 / V2 二选一）+ V2 采样数：**两版共用同一个开关**，所以放在
            // 分支之后统一写（波浪关着时也照写：开关就是开关，不因“反正平面一样”而失效）。
            // 滑条是 float ⇒ 四舍五入成 int；范围不在这里夹（Renderer 的 CHECK 会拦住）。
            w.waves.v2 = true;   // 2026-11-26：V1 开关已移除，水皮固定走 V2
            w.waves.v2_sample_count = static_cast<int>(std::lround(water_v2_samples_f_));
            w.waves.v2_truncate_px_main = water_v2_truncate_main_;
            w.waves.v2_truncate_px_detail = water_v2_truncate_detail_;
            w.waves.v2_env_lod = water_v2_env_lod_;
            w.waves.v2_m1 = water_v2_m1_;
            w.waves.v2_m2 = water_v2_m2_;
            w.waves.v2_m3 = water_v2_m3_;
            // 水皮自己的 SSR 配置（默认开；与 cmds.ssr 是两个独立实例）。
            w.ssr = water_ssr_;
            w.ssr.resolution_scale = 1.0f / static_cast<float>(water_ssr_downscale_n_);
            w.ssr_normal_truncate_main_px = water_ssr_truncate_main_px_;
            w.ssr_normal_truncate_detail_px = water_ssr_truncate_detail_px_;
            w.ssr_clamp_normal_above_horizon = water_ssr_clamp_normal_;
            w.ssr_streak = water_ssr_streak_;
            cmds->water = w;
        }

        // SSR：把配置交给 Renderer（属性 pass / 降采样 / 模块 / 合成都在那边）。
        // 必须同时开环境镜面 —— 没有 env 就没有"可替换的那一项"（Renderer 会 FATAL）。
        if (ssr_on_ && env_specular_on_) {
            jpov::SsrConfig sc;
            sc.enabled = true;
            sc.ssr_version = ssr_version_;
            sc.resolution_scale = ssr_scale_;
            sc.thickness_pixels = ssr_thickness_px_;
            sc.max_ray_pixels = ssr_max_ray_px_;
            sc.roughness_to_lod = ssr_rough_to_lod_;
            sc.roughness_cutoff = ssr_rough_cutoff_;
            sc.debug_coverage = ssr_debug_;
            sc.grazing_fade_start = ssr_grazing_start_;
            sc.grazing_fade_end = ssr_grazing_end_;
            sc.fade_budget_pixels = ssr_fade_budget_px_;
            sc.fade_edge_pixels = ssr_fade_edge_px_;
            sc.fade_hit_edge_pixels = ssr_fade_hit_edge_px_;
            sc.filter_hole_fill = ssr_filter_hole_;
            sc.filter_outlier_clamp = ssr_filter_clamp_;
            sc.filter_atrous = ssr_filter_atrous_;
            sc.filter_atrous_iterations =
                static_cast<int>(std::lround(ssr_filter_atrous_iters_));
            sc.filter_clamp_sigma = ssr_filter_clamp_k_;
            sc.backface_use_ssr = ssr_backface_use_ssr_;
            sc.backface_dim = ssr_backface_dim_;
            sc.hint_enabled = ssr_hint_on_;
            // 面板选择 → hint_debug：2（替换率 alpha）= 着色器档 4；3（抽样叠加）= 5。
            sc.hint_debug = (ssr_hint_debug_sel_ == 2) ? 4
                          : (ssr_hint_debug_sel_ == 3) ? 5
                                                       : ssr_hint_debug_sel_;
            sc.hint_debug_ratio = ssr_hint_debug_ratio_;
            sc.hint_debug_state = 5;   // 只抽"橙"（窗口外命中）：Q 核力所不能及的那些像素
            cmds->ssr = sc;
        }

        // 光照面板（仅交互窗口；headless 拍摄是纯 3D 截图）。
        if (show_panel_) {
            DrawLightPanel(input);
            ui_.End();
            ui_.Emit(cmds);
        }
    }

private:
    static float AppTextWidth(const char* text, float font_size,
                              const char* /*font_alias*/, void* userdata) {
        SkylightApp* app = static_cast<SkylightApp*>(userdata);
        return app->MeasureTextWidth(/*alias=*/std::string(),
                                     /*text=*/text ? text : "", font_size);
    }

    // 光照面板（两列）：左列 = 五个天光自由度 + 三色 ambient 开关；右列 = 远景仰角雾
    // （开关 + 几何滑条 + 雾色色块）。雾色由天光推导，色块可目视核对“天光 → 雾色”的推理链。
    void DrawLightPanel(const jpov::InputSnapshot& input) {
        const float w = static_cast<float>(kViewerWidth);
        const float h = static_cast<float>(kViewerHeight);
        jpov::UiTheme theme = jpov::UiTheme::Default(kSliderFontSize);
        theme.font_alias = kViewerFontAlias;
        const float frame_dt_ms = 1000.0f / kViewerFps;
        ui_.Begin(input, theme, w, h, frame_dt_ms);

        const float kColW    = 0.45f * w;
        const float kColX[2] = {0.025f * w, 0.515f * w};
        const float kRowH    = 24.0f;
        const float kSpacing = 5.0f;
        const float kBottom  = 16.0f;
        // 行数**由面板自己声明**，不再手维护（2026-11-24 第二次踩坑：加控件忘了加行数，
        // 水面/水位那两格直接画到屏幕外）。面板底对齐 ⇒ 行数必须 =「该面板最大行号 + 1」，
        // 多给的行变成顶部一片空白。
        // ⚠️ 改某个面板的 row 索引时，只需改对应的那个常量。
        constexpr int kOceanLabPanelRows = 23;   // 场景4：两列各 0..22（最底两行是折射参数）
        constexpr int kWaterPanelRows    = 17;   // 场景3：两列各 0..16（row(0,16) 短波风速）
        constexpr int kUnderwaterRows    = 13;   // 场景5：row(0,0..10)、row(1,0..12)
        // 场景0/1/2/6：row(0,0..19) + row(1,0..15)；row(1,15) 是场景6 专用的坏点密度档
        constexpr int kDefaultPanelRows  = 20;
        const int kRows = IsOceanLab()   ? kOceanLabPanelRows
                        : (IsUnderwater() || IsUnderwaterMirror()) ? kUnderwaterRows
                        : IsWaterScene() ? kWaterPanelRows
                                         : kDefaultPanelRows;
        const float top      = h - kBottom
                             - (static_cast<float>(kRows) * kRowH
                                + static_cast<float>(kRows - 1) * kSpacing);

        auto row = [&](int col, int i) {
            return jpov::UiRect{{kColX[col], top + static_cast<float>(i) * (kRowH + kSpacing)},
                                {kColW, kRowH}};
        };

        // ── 左列 0..2：场景下拉 + SSR 总闸 / 调试视图 ──
        // 放在列首（2026-10-30 Danis：「下拉菜单不要放下面，一旦下拉会出屏幕」）：
        // Ui::Combo 的下拉列表恒朝下展开（框底 = 列表顶），贴底的行一展开就出屏；
        // 列首下方空间充足，两个下拉都能完整展开。
        {
            const std::vector<const char*> scenes = {"场景0 标定场（方块+人）",
                                                     "场景1 镜面地板+随机模型",
                                                     "场景2 只天空",
                                                     "场景3 水凝胶（水体介质）",
                                                     "场景4 海面选型（WaterConfig）",
                                                     "场景5 水下照明（衰减 A/B）",
                                                     "场景6 贴图坏点（LUT 验收）",
                                                     "场景7 水下镜像到水上（SSR 对拍）"};
            int sel = scene_index_;
            if (ui_.Combo("场景", &sel, scenes, row(0, 0))) {
                scene_index_ = sel;
                if (sel != kSceneUnderwaterMirror) {
                    view_target_y_ = 0.0f;
                }
                if (sel == 1) {
                    // 切到镜面场景给一台低角度相机：掠射最能暴露自交/厚度问题。
                    view_.phi = 0.21;   // ≈12° 仰角
                    view_.theta = 0.0;
                    view_.R = 45.0;
                } else if (sel == kSceneOceanLab) {
                    // 选型场：恢复默认海面（否则从场景 5 切回来会留着抬高的水位）。
                    SetOceanLab(true);
                } else if (sel == kSceneUnderwater) {
                    // 水下：同一份默认海面 + 抬水位 + 水下机位（见 SetUnderwaterScene）。
                    // BuildWaterPeople：交互切场景时 blue-man 的站位也要补（否则 skinned pass 是空的）。
                    SetUnderwaterScene(true);
                    BuildWaterPeople();
                } else if (sel == kSceneUnderwaterMirror) {
                    SetUnderwaterMirrorScene(true);
                    BuildWaterPeople();
                } else if (sel == kSceneWater) {
                    // 水场景：俯视看岩板（深度 × 颜色的梯度最好看），太阳偏侧。
                    view_.phi = 0.62;   // ≈35° 仰角
                    view_.theta = 0.6;
                    view_.R = 26.0;
                } else if (sel == kScenePhotoTest) {
                    // 贴图验收：正对相机的机位（phi/theta 归零），距离按 quad 自适应的规则给。
                    view_.phi = 0.0;
                    view_.theta = 0.0;
                    view_.R = 4.0;
                }
            }

            // 水场景：面板只留「水体介质 + 天体光照」（验收物理口径，不是调参手感）。
            // ── 场景 4：海面选型场（只碰 WaterConfig）──
            // 想告诉美术的一句话：「风多大、吹哪边、风区多大、有没有涌」。
            // 谱怎么离散、相位怎么随机、细节多少条，全自动。
            if (IsOceanLab()) {
                // 风速 / 风向（面板用度数，写回 WaterConfig 的向量；方向 = 吹向）
                constexpr float kDeg = 3.14159265358979323846f / 180.0f;
                float wind_speed = water_cfg_.WindSpeedMs();
                float wind_dir_deg = water_cfg_.WindDirRad() / kDeg;
                if (ui_.SliderFloat("风 风速 m/s", &wind_speed, row(0, 1), 0.0f, 25.0f, 1)) {
                    water_cfg_.SetWind(wind_speed, wind_dir_deg * kDeg);
                    InvalidateLabWater();
                }
                if (ui_.SliderFloat("风 吹向 °", &wind_dir_deg, row(0, 2), 0.0f, 360.0f, 0)) {
                    water_cfg_.SetWind(wind_speed, wind_dir_deg * kDeg);
                    InvalidateLabWater();
                }
                // 风区：0 = 关闭限制（充分成长）。面板上用 0 表示 ∞，写回时转成 infinity。
                float fetch_km = std::isfinite(water_cfg_.fetch_km) ? water_cfg_.fetch_km : 0.0f;
                if (ui_.SliderFloat("风 风区 km (0=充分成长)", &fetch_km, row(0, 3),
                                    0.0f, 1000.0f, 0)) {
                    water_cfg_.fetch_km = (fetch_km < 0.5f)
                                              ? std::numeric_limits<float>::infinity()
                                              : fetch_km;
                    InvalidateLabWater();
                }
                // 涌
                if (ui_.Checkbox("涌 开启", &ocean_swell_on_, row(0, 4)) && ocean_swell_on_ &&
                    !(water_cfg_.swell.height_m > 0.0f)) {
                    // 打开涌时给一组能肉眼看出"交叉"的默认值：1.5 m / 11 s，与风偏 70°。
                    constexpr float kDeg = 3.14159265358979323846f / 180.0f;
                    water_cfg_.SetSwell(1.5f, 11.0f,
                                        water_cfg_.WindDirRad() * kDeg + 70.0f * kDeg);
                    InvalidateLabWater();
                }
                float swell_hs = water_cfg_.swell.height_m;
                if (ui_.SliderFloat("涌 波高 m", &swell_hs, row(0, 5), 0.0f, 5.0f, 2)) {
                    water_cfg_.swell.height_m = ocean_swell_on_ ? swell_hs : 0.0f;
                    InvalidateLabWater();
                }
                float swell_tp = water_cfg_.swell.period_s;
                if (ui_.SliderFloat("涌 周期 s", &swell_tp, row(0, 6), 4.0f, 20.0f, 1)) {
                    water_cfg_.swell.period_s = swell_tp;
                    InvalidateLabWater();
                }
                float swell_dir = water_cfg_.SwellDirRad() / kDeg;
                if (ui_.SliderFloat("涌 传向 °", &swell_dir, row(0, 7), 0.0f, 360.0f, 0)) {
                    water_cfg_.SetSwell(water_cfg_.swell.height_m, water_cfg_.swell.period_s,
                                        swell_dir * kDeg);
                    InvalidateLabWater();
                }
                // 介质（水色 = 逐通道吸收；浑浊 = 散射）
                if (ui_.SliderFloat("水 吸收 R 1/m (水色 蓝↔绿)", &water_cfg_.sigma_a.x(),
                                    row(0, 8), 0.0f, 1.5f, 3)) {
                    InvalidateLabWater();
                }
                ui_.SliderFloat("水 吸收 G 1/m", &water_cfg_.sigma_a.y(), row(0, 9),
                                0.0f, 0.3f, 3);
                ui_.SliderFloat("水 吸收 B 1/m", &water_cfg_.sigma_a.z(), row(0, 10),
                                0.0f, 0.1f, 3);
                ui_.SliderFloat("水 散射 1/m (浑浊)", &water_cfg_.sigma_s, row(0, 11),
                                0.0f, 0.5f, 3);
                ui_.SliderFloat("水 水深 m (浅海)", &water_cfg_.depth_m, row(0, 12),
                                0.3f, 40.0f, 1);
                // 机位读数（2026-11-26 Danis：要能看见"到底拉到了多远"）
                {
                    char buf[160];
                    const double r = view_.R;
                    const double cam_h = r * std::sin(view_.phi);
                    const double ground = r * std::cos(view_.phi);
                    std::snprintf(buf, sizeof(buf), "机位 R %.0f m  高 %.0f m  水平 %.0f m",
                                  r, cam_h, ground);
                    ui_.Text(buf, row(0, 13));
                }

                // 右列：环境/时间/开关 + 只读派生量
                ui_.SliderFloat("天体仰角 ° (负=月光/正=日光)", &deg_.sun_elev_deg, row(1, 0),
                                -90.0f, 90.0f, 0);
                ui_.SliderFloat("天体方位角 °", &deg_.sun_azim_deg, row(1, 1), 0.0f, 360.0f, 0);
                ui_.SliderFloat("浊度 turb", &deg_.turbidity, row(1, 2), kTurbidityMin,
                                kTurbidityMax, 1);
                ui_.Checkbox("水皮界面层 (WBO)", &water_skin_on_, row(1, 3));
                // 水皮固定走 V2（V1 开关已于 2026-11-26 移除）。S = 每像素法线采样数。
                ui_.SliderFloat("水皮 S 采样数", &water_v2_samples_f_, row(1, 4),
                                1.0f, 16.0f, 0);
                // 谱截断：**主波 / 细节波分开**。0 = 该族不截断，1 = 与 V1 同一条线（3~8 px）。
                // 主波管几何/剪影，细节波只进法线 —— 噪点来自哪一族，用这两根分开归因。
                ui_.SliderFloat("水皮 着色截断 T 主波（×3~8px，0=关）", &water_v2_truncate_main_,
                                row(1, 5), 0.0f, 4.0f, 2);
                ui_.SliderFloat("水皮 着色截断 T 细节波（×3~8px，0=关）", &water_v2_truncate_detail_,
                                row(1, 6), 0.0f, 4.0f, 2);
                // 谱的离散条数（WaterQuality）：主波贵（每条都要参与求交二分），细节波便宜。
                // 改了就重建谱（BuildWater 有范围 CHECK，面板这里先夹到合法区间）。
                {
                    float main_n = static_cast<float>(water_quality_.main_waves);
                    if (ui_.SliderFloat("谱 主波条数 (1~8)", &main_n, row(1, 7), 1.0f, 8.0f, 0)) {
                        water_quality_.main_waves =
                            std::clamp(static_cast<int>(std::lround(main_n)), 1,
                                       jpov::WaterWaves::kMaxWaves);
                        InvalidateLabWater();
                    }
                    float detail_n = static_cast<float>(water_quality_.detail_waves);
                    if (ui_.SliderFloat("谱 细节波条数 (0~64)", &detail_n, row(1, 8), 0.0f,
                                        64.0f, 0)) {
                        water_quality_.detail_waves =
                            std::clamp(static_cast<int>(std::lround(detail_n)), 0,
                                       jpov::WaterWaves::kMaxDetailWaves);
                        InvalidateLabWater();
                    }
                }
                ui_.Checkbox("水体介质 (吸收+注入)", &water_medium_on_, row(1, 9));
                ui_.SliderFloat("主波波幅倍率（调试）", &water_wave_amp_scale_, row(1, 10),
                                0.0f, 3.0f, 2);
                ui_.SliderFloat("时间速度 (0=冻结)", &ocean_time_speed_, row(1, 11), 0.0f, 3.0f, 2);
                ui_.SliderFloat("时间 s（冻结时）", &water_wave_time_s_, row(1, 12), 0.0f, 120.0f,
                                2);
                if (ui_.Checkbox("冻结时间", &water_wave_time_freeze_, row(1, 13))) {
                    // 不额外做事：time_s 的取值在渲染体里按开关分叉
                }
                // 亚像素补偿三条通道（σ² 本身按谱截断自动推导，没有开关）
                // 2026-11-27 Danis：V2 探针模糊 / M1 / M2 **默认常开**，UI 撤掉
                //（它们是正确性的一部分，不是调参手感；关掉只会看到假象）。
                // 代码里仍可经 WaterWaves::v2_env_lod / v2_m1 / v2_m2 关掉（A/B 用 CLI 场景）。
                ui_.Checkbox("V2 M3 glints (各向异性+颗粒)", &water_v2_m3_, row(1, 19));
                ui_.Checkbox("SMAA 抗锯齿", &smaa_on_, row(1, 20));
                // 遮丑三件套里的小波（à-trous）：补洞/离群默认开，这一根留成开关。
                ui_.Checkbox("水皮 SSR 小波遮丑 (à-trous)", &water_ssr_.filter_atrous,
                             row(1, 16));

                // ── 水皮 SSR（2026-11-27）：倒影 = SSR + 探针兜底 ──
                // 关掉 = 逐字节回到纯探针；这是验收"单调改进"的 A/B 基线。
                ui_.Checkbox("水皮 SSR 倒影", &water_ssr_.enabled, row(0, 14));
                {
                    // 降采样倍率 1/N。装置的约定是**只支持 1/N（N = 1..4）**。
                    // ⚠️ SliderFloat 即使 decimals=0 也会在拖动中途给出 1.1473 这种值
                    //   ⇒ 必须四舍五入 + 夹，否则 1/1.1473 = 0.871489 撞装置 CHECK 直接 abort
                    //   （2026-11-27 Danis 实拍：拖这根滑条把查看器拖崩了）。
                    float ssr_n = static_cast<float>(water_ssr_downscale_n_);
                    if (ui_.SliderFloat("水皮 SSR 降采样 1/N", &ssr_n, row(0, 15), 1.0f, 4.0f,
                                        0)) {
                        SetWaterSsrDownscaleN(ssr_n);
                    }
                }
                // ── 面板上共有 **4 根**谱截断旋钮，分两组，别混 ──
                // ① 右列「水皮 着色截断 T 主波/细节波」（= WaterWaves::v2_truncate_px_*）：
                //    只作用于**着色趟的法线**（S 个样本各自的法线），决定亚像素波的能量
                //    进不进 F/α/lobe。**天球折射（Snell 窗缘）必须同口径**，所以它住在
                //    WaterWaves 里而不是 WaterCommand 里。
                // ② 左列「水皮 SSR截断 T 主波/细节波」（= WaterCommand::ssr_normal_truncate_*_px）：
                //    只作用于 **SSR 的 query 法线**（装置 marched 的那一条射线）。截得越多，
                //    倒影越稳（不逐像素乱跳），但被截掉的主波坡度会走下面的「横向拉丝」补回。
                //    推荐：着色 0/1（主波不截、细节波按 3~8px 线）、SSR 1/1。
                // 两组独立：改动其中一组不会自动同步另一组（这是刻意的，方便归因）。
                ui_.SliderFloat("水皮 SSR截断 T 主波", &water_ssr_truncate_main_px_,
                                row(0, 20), 0.0f, 8.0f, 1);
                ui_.SliderFloat("水皮 SSR截断 T 细节波", &water_ssr_truncate_detail_px_,
                                row(0, 21), 0.0f, 8.0f, 1);
                // 法线钳位：把"反射方向指到水下"的像素魔改到 R.y ≥ sin1°（与 env 同口径）
                ui_.Checkbox("水皮 SSR 法线钳到地平线", &water_ssr_clamp_normal_, row(0, 18));
                // 横向拉丝（2026-11-30）：把被谱截断丢掉的**主波**坡度补回横向的倒影位移
                //（只补切向分量：径向那半会让倒影上下滑 = 幽灵倒影，图像域做不了）。
                ui_.Checkbox("水皮 SSR 横向拉丝", &water_ssr_streak_, row(1, 17));
                // 水皮 SSR 的 V3 供应商（与实心 pass 同一个装置，开关各自独立）。
                {
                    bool water_ssr_v3 = (water_ssr_.ssr_version == 3);
                    if (ui_.Checkbox("水皮 SSR V3（纯 DDA）", &water_ssr_v3, row(1, 18))) {
                        water_ssr_.ssr_version = water_ssr_v3 ? 3 : 1;
                    }
                }
                // 远景帆船的远近（沿固定世界方位推远/拉近；改机位不会让它跟着跑）
                if (ui_.SliderFloat("帆船 距离 m (0~1000)", &ship_distance_f_, row(0, 19),
                                    0.0f, 1000.0f, 0)) {
                    SetShipDistance(ship_distance_f_);
                }
                {
                    float ssr_budget_px = static_cast<float>(water_ssr_.max_ray_pixels);
                    if (ui_.SliderFloat("水皮 SSR 射线预算 px", &ssr_budget_px, row(0, 16),
                                        32.0f, 512.0f, 0)) {
                        water_ssr_.max_ray_pixels =
                            static_cast<int>(std::lround(ssr_budget_px));
                    }
                }

                // 只读派生量（把"自动推出来的东西"亮出来，否则用户不知道自己调出了什么海）
                EnsureLabWater();
                {
                    char buf[160];
                    std::snprintf(buf, sizeof(buf), "Hs %.2f + %.2f = %.2f m",
                                  static_cast<double>(lab_readout_.hs_wind_m),
                                  static_cast<double>(lab_readout_.hs_swell_m),
                                  static_cast<double>(lab_readout_.hs_total_m));
                    ui_.Text(buf, row(1, 14));
                    std::snprintf(buf, sizeof(buf), "Tp %.1f s   λp %.0f m  坡度 %.0f°",
                                  static_cast<double>(lab_readout_.period_s),
                                  static_cast<double>(lab_readout_.lambda_peak_m),
                                  static_cast<double>(
                                      std::atan(lab_readout_.rms_slope) * 57.29577951308232));
                    ui_.Text(buf, row(1, 15));
                }
                // ── 背景折射扭曲（开关 + 强度 + 两个硬上限）──
                // 语义见 interface/render_command.h 的 WaterCommand：
                //   光程上限 10 m（水皮→背景点）；位移像素上限 32 px（兜住 far 离群值）。
                ui_.Checkbox("水下折射扭曲", &water_refraction_on_, row(0, 17));
                ui_.SliderFloat("折射强度（1=物理量）", &water_refraction_scale_,
                                row(1, 21), 0.0f, 4.0f, 2);
                ui_.SliderFloat("折射 光程上限 m（推荐 10）", &water_refraction_max_path_m_,
                                row(0, 22), 2.0f, 40.0f, 1);
                ui_.SliderFloat("折射 位移上限 px（推荐 32）",
                                &water_refraction_max_offset_px_, row(1, 22), 4.0f, 128.0f, 0);
                // 场景 4 的面板到这里就结束：**必须早退**，否则会继续画下面那套
                // 「SSR / 天光自由度」通用面板，它们用的也是 row(0,1..15) / row(1,0..)，
                // 两套控件叠在同一批行上 ⇒ 文字互相重叠、完全不可读
                //（2026-11-24 Danis 报障：「场景4 UI 重叠，字都混在一起」）。
                return;
            }

            if (IsUnderwater() || IsUnderwaterMirror()) {
                // 水下场景的面板只留：天体光照 + 两个衰减开关 + 介质/水皮 + 时间。
                // 海面参数直接用场景 4 的默认值（Danis：这样海水相关滑条都省了）。
                ui_.SliderFloat("天体仰角 ° (负=月光/正=日光)", &deg_.sun_elev_deg,
                                row(0, 1), -90.0f, 90.0f, 0);
                ui_.SliderFloat("天体方位角 °", &deg_.sun_azim_deg, row(0, 2), 0.0f, 360.0f, 0);
                ui_.SliderFloat("浊度 turb", &deg_.turbidity, row(0, 3),
                                kTurbidityMin, kTurbidityMax, 1);
                ui_.Checkbox("ambient 衰减（水下）", &water_atten_ambient_, row(0, 4));
                ui_.Checkbox("平行光衰减（水下）", &water_atten_sun_, row(0, 5));
                // 右列 11/12 是空位；row(0,9) 已被下方只读 gain 文本占用，不能写左列。
                ui_.Checkbox("平行光焦散（水下）", &water_caustics_on_, row(1, 11));
                ui_.SliderFloat("焦散 ε m", &water_caustic_eps_m_, row(1, 12), 0.01f, 0.5f, 3);
                // 水体介质开关：水下关掉 = **支持的调试组合**（2026-11-27 Danis）——
                // 水皮在水下把 TIR 环改成不覆盖（露出场景），不会崩也不会黑环。
                // 关掉介质时仍保留照明侧衰减（σ 照旧来自 medium 配置），
                // 所以可以单独看「视线侧吸收」与「照明侧衰减」各自的贡献。
                ui_.Checkbox("水体介质 (吸收+注入)", &water_medium_on_, row(0, 6));
                ui_.SliderFloat("时间速度 (0=冻结)", &ocean_time_speed_, row(0, 7), 0.0f, 3.0f, 2);
                ui_.SliderFloat("时间 s（冻结时）", &water_wave_time_s_, row(0, 8), 0.0f, 120.0f,
                                2);
                {
                    // SSR 降采样倍率 N（1..4）：与场景 4 同一入口，小数在 Snap 里收敛。
                    float ssr_n = static_cast<float>(water_ssr_downscale_n_);
                    if (ui_.SliderFloat("水皮 SSR 降采样 1/N", &ssr_n, row(0, 10), 1.0f, 4.0f,
                                        0)) {
                        SetWaterSsrDownscaleN(ssr_n);
                    }
                }
                // ── 右列：条带透明度 + 水体参数（2026-11-27 Danis 要"看更多场景"）──
                //   两条带各自一个 α：它是**素材**参数（逐点颜色里的 alpha），
                //   合成趟只保证「α 是多少就按多少衰减背景、且各吃自己的介质前缀」。
                ui_.SliderFloat("条带 α 直(折线)", &underwater_strip_alpha_polyline_,
                                row(1, 0), 0.0f, 1.0f, 2);
                ui_.SliderFloat("条带 α 拱(平滑)", &underwater_strip_alpha_smooth_,
                                row(1, 1), 0.0f, 1.0f, 2);
                // 水体吸收 = 水色：视线侧（介质）与照明侧（衰减）用的是同一组 σ
                //（attenuate_* 的 σ 就是从这份配置派生的）⇒ 拖它两边一起变。
                if (ui_.SliderFloat("水 吸收 R 1/m (水色 蓝↔绿)", &water_cfg_.sigma_a.x(),
                                    row(1, 2), 0.0f, 1.5f, 3)) {
                    InvalidateLabWater();
                }
                if (ui_.SliderFloat("水 吸收 G 1/m", &water_cfg_.sigma_a.y(), row(1, 3),
                                    0.0f, 0.3f, 3)) {
                    InvalidateLabWater();
                }
                if (ui_.SliderFloat("水 吸收 B 1/m", &water_cfg_.sigma_a.z(), row(1, 4),
                                    0.0f, 0.1f, 3)) {
                    InvalidateLabWater();
                }
                // 水深：海底、方块、树、蓝人、两条带**整组**跟着上下（全部按 bed_y 摆放），
                // 所以拖它改的是「水下有多深」而不是「东西浮起来」。
                if (ui_.SliderFloat("水 水深 m (0.5~12)", &water_cfg_.depth_m, row(1, 5),
                                    0.5f, 12.0f, 2)) {
                    InvalidateLabWater();   // 有限水深会改色散 ⇒ 波谱要重算
                }
                ui_.SliderFloat("水 散射 1/m (浑浊)", &water_cfg_.sigma_s, row(1, 6),
                                0.0f, 0.5f, 3);
                // 水下 SSR 的开关与验收机位（2026-12-14）：水皮的「反射项」现在从
                // 深海积分换成 A·SSR + (1−A)·S_P(∞)；关掉 = 逐字节回到旧的深海积分。
                ui_.Checkbox("水皮 SSR 倒影（水下）", &water_ssr_.enabled, row(1, 7));
                // 水皮 SSR 的 V3 供应商（水下与海面共用 water_ssr_，同一个开关）。
                {
                    bool water_ssr_v3 = (water_ssr_.ssr_version == 3);
                    if (ui_.Checkbox("水皮 SSR V3（纯 DDA）", &water_ssr_v3, row(1, 10))) {
                        water_ssr_.ssr_version = water_ssr_v3 ? 3 : 1;
                    }
                }
                if (ui_.Button("SSR 抬头视角", row(1, 8))) {
                    if (IsUnderwaterMirror()) {
                        SetUnderwaterMirrorView();
                    } else {
                        SetUnderwaterViewLookUp();
                    }
                }
                // 主波幅度倍率：1 = 默认海况；放大后主波曲率/折叠深度下降，可观察焦散。
                // 只改主波，detail waves 不参与焦散。
                ui_.SliderFloat("主波幅度 ×（焦散调试）", &water_main_wave_amp_scale_,
                                row(1, 9), 0.0f, 10.0f, 2);
                // 只读：海底深度处的两个逐通道增益（让「开关改了什么」可核对，
                // 观感上的差异大部分被水体的注入色吃掉了，数字不会骗人）。
                {
                    const float water_depth_m = water_cfg_.depth_m;
                    const float bed_y = water_cfg_.level_y - water_depth_m;
                    const SkyLighting lighting = MakeSkyLighting(deg_, tricolor_ambient_);
                    jpov::water::WaterMediumSample ms;
                    ms.level_y = water_cfg_.level_y;
                    ms.ior = water_cfg_.ior;
                    ms.sigma_a = water_cfg_.sigma_a;
                    ms.sigma_s = {water_cfg_.sigma_s, water_cfg_.sigma_s, water_cfg_.sigma_s};
                    ms.phase_g = water_cfg_.phase_g;
                    ms.has_sun = true;
                    ms.sun_toward = lighting.sky.sun_dir.Unit();
                    const jpov::water::UnderwaterAttenuation att =
                        jpov::water::BuildUnderwaterAttenuation(
                            ms, water_atten_ambient_, water_atten_sun_);
                    jpov::Vec3f amb_gain;
                    jpov::Vec3f sun_gain;
                    jpov::water::UnderwaterGains(att, {0.0f, bed_y, 0.0f}, &amb_gain, &sun_gain);
                    char buf[200];
                    std::snprintf(buf, sizeof(buf),
                                  "海底 %.1fm gain 直射 %.2f/%.2f/%.2f 环境 %.2f/%.2f/%.2f",
                                  static_cast<double>(water_depth_m),
                                  static_cast<double>(sun_gain.x()),
                                  static_cast<double>(sun_gain.y()),
                                  static_cast<double>(sun_gain.z()),
                                  static_cast<double>(amb_gain.x()),
                                  static_cast<double>(amb_gain.y()),
                                  static_cast<double>(amb_gain.z()));
                    ui_.Text(buf, row(0, 9));
                }
                return;
            }

            if (IsWaterScene()) {
                ui_.Checkbox("水体介质 (吸收+注入)", &water_medium_on_, row(0, 1));
                ui_.SliderFloat("吸收 R 1/m", &water_sigma_a_r_, row(0, 2), 0.0f, 1.0f, 3);
                ui_.SliderFloat("吸收 G 1/m", &water_sigma_a_g_, row(0, 3), 0.0f, 1.0f, 3);
                ui_.SliderFloat("吸收 B 1/m", &water_sigma_a_b_, row(0, 4), 0.0f, 1.0f, 3);
                ui_.SliderFloat("散射 1/m (灰)", &water_sigma_s_, row(0, 5), 0.0f, 1.0f, 3);
                ui_.SliderFloat("相位 g (前向散射)", &water_phase_g_, row(0, 6), 0.0f, 0.9f, 2);
                ui_.SliderFloat("岩板顶面深度 m", &slab_top_depth_m_, row(0, 7), 0.5f, 20.0f, 2);
                ui_.SliderFloat("天体仰角 ° (负=月光/正=日光)", &deg_.sun_elev_deg,
                                row(1, 0), -90.0f, 90.0f, 0);
                ui_.SliderFloat("天体方位角 °", &deg_.sun_azim_deg, row(1, 1), 0.0f, 360.0f, 0);
                ui_.SliderFloat("季节色温 日光", &deg_.daylight_season, row(1, 2),
                                -1.0f, 1.0f, 2);
                ui_.SliderFloat("浊度 turb", &deg_.turbidity, row(1, 3),
                                kTurbidityMin, kTurbidityMax, 1);
                ui_.SliderFloat("水折射率 ior", &water_ior_, row(1, 4), 1.0f, 2.0f, 3);
                ui_.SliderFloat("水位 y (m)", &water_level_y_, row(1, 5), -6.0f, 6.0f, 2);

                // ── 水面波浪（part 1：解析谱 + 水皮真位移；本版不含 flow map）──
                ui_.Checkbox("水面波浪", &water_waves_on_, row(0, 8));
                ui_.SliderFloat("波浪 波幅倍率", &water_wave_amp_scale_, row(0, 9),
                                0.0f, 6.0f, 2);
                // 时间倍率改成"调用方对 time 的缩放"，不再是波谱里的字段。
                ui_.SliderFloat("波浪 时间速度 (0=冻结)", &ocean_time_speed_,
                                row(0, 10), 0.0f, 3.0f, 2);
                ui_.Checkbox("波浪 真位移 (关=只改法线)", &water_waves_.displacement,
                             row(0, 13));
                // 水下背景折射（水面法线扰动的一阶导数模型，只用**水皮法线**，
                // 背景按水平面）。
                ui_.Checkbox("水下折射（法线导数）", &water_refraction_on_, row(0, 11));
                ui_.SliderFloat("折射强度（1=物理量）", &water_refraction_scale_,
                                row(0, 12), 0.0f, 4.0f, 2);
                ui_.SliderFloat("折射 σ px（0=不平滑）",
                                &water_refraction_gauss_sigma_px_, row(1, 8), 0.0f, 6.0f, 2);
                // 两个硬上限（同时生效）：光程（米）/ 位移（屏幕像素）。
                ui_.SliderFloat("折射 光程上限 m（推荐 10）", &water_refraction_max_path_m_,
                                row(1, 6), 2.0f, 40.0f, 1);
                ui_.SliderFloat("折射 位移上限 px（推荐 32）",
                                &water_refraction_max_offset_px_, row(1, 7), 4.0f, 128.0f, 0);
                // 左列最后一格：水皮开关（与 row(0,1) 的「水体介质」正交）。
                //   水皮 = 界面层 WBO（反射 / 透射 / 水面高光 / Snell 窗）；
                //   介质 = 水下体积（吸收 + 单次散射注入）。
                ui_.Checkbox("水皮界面层 (WBO)", &water_skin_on_, row(0, 15));
                // 短波：只进 MSS（反射率/透射率重分配）。F_eff 本身没有开关 —— 永远开。
                ui_.SliderFloat("风速 m/s (短波方差)", &water_wind_ms_, row(0, 16), 0.0f, 20.0f, 1);


                // 时间：冻结 + 精确秒数（报障复现用）
                ui_.Checkbox("波浪 冻结时间", &water_wave_time_freeze_, row(1, 13));
                ui_.SliderFloat("波浪 时间 s", &water_wave_time_s_, row(1, 14), 0.0f, 120.0f, 2);
                return;
            }
            ui_.Checkbox("SSR 屏幕空间反射", &ssr_on_, row(0, 1));
            // 5 档与 SsrConfig::debug_coverage 一一对应（3/4 以前只能在拍摄脚本里用）。
            const std::vector<const char*> dbg = {"SSR 调试：关",
                                                  "SSR 调试：A 覆盖率",
                                                  "SSR 调试：直通（无 SSR）",
                                                  "SSR 调试：SSR 辐亮度",
                                                  "SSR 调试：A 置信度（含掠射淡出）",
                                                  "SSR 调试：背面命中掩码"};
            int dsel = ssr_debug_;
            if (ui_.Combo("SSR 调试", &dsel, dbg, row(0, 2))) {
                ssr_debug_ = dsel;
            }
            // V3 供应商切换（2026-12-18）：开 = 实心 pass 的 SSR 走 V3（全分辨率纯 DDA，
            // 水皮共用同一实现）；关 = V1 链。V3 无降采样 ⇒ 降采样滑条/ hint 对它无效。
            {
                bool ssr_v3 = (ssr_version_ == 3);
                if (ui_.Checkbox("SSR V3（纯 DDA）", &ssr_v3, row(1, 18))) {
                    ssr_version_ = ssr_v3 ? 3 : 1;
                }
            }

        }

        // ── 左列 3..13：天光自由度 ──
        ui_.SliderFloat("浊度 turb", &deg_.turbidity, row(0, 3),
                        kTurbidityMin, kTurbidityMax, 1);
        ui_.SliderFloat("季节色温 日光 (左蓝偏..右红偏)", &deg_.daylight_season,
                        row(0, 4), -1.0f, 1.0f, 2);
        ui_.SliderFloat("天体仰角 ° (负=月光/正=日光)", &deg_.sun_elev_deg,
                        row(0, 5), -90.0f, 90.0f, 0);
        ui_.SliderFloat("天体方位角 °", &deg_.sun_azim_deg, row(0, 6), 0.0f, 360.0f, 0);
        ui_.SliderFloat("月色变红 (血月)", &deg_.moon_red, row(0, 7), 0.0f, 1.0f, 2);
        ui_.SliderFloat("夜空偏蓝 (梦幻夜)", &deg_.night_blue, row(0, 8), 0.0f, 1.0f, 2);
        ui_.Checkbox("三色环境光 (天/天际线/地)", &tricolor_ambient_, row(0, 9));
        // SMAA 后处理抗锯齿：与右侧“远景仰角雾”并列，单独对比开关 + 阈值（敏感度）。
        ui_.Checkbox("SMAA 抗锯齿", &smaa_on_, row(0, 10));
        ui_.SliderFloat("SMAA 阈值 (小=更敏感)", &smaa_threshold_, row(0, 11),
                        0.02f, 0.5f, 2);
        // 环境镜面（IBL specular）：验收工件是金属块（index 2）。
        // 关 = 只有直射高光（发黑）；开 = 能看见天光渐变与地色被映上去。
        ui_.Checkbox("环境镜面 (天光反射)", &env_specular_on_, row(0, 12));
        ui_.SliderFloat("天光消费量 [0,1]", &env_specular_scale_, row(0, 13),
                        0.0f, 1.0f, 2);

        // ── 左列 14..15：遮丑滤波器 ①②（2026-11-13）──
        // 三个 toggle 完全独立，可以逐条对比；③ 的趟数放在右列 8。
        ui_.Checkbox("遮丑① 补洞 (1px 缝)", &ssr_filter_hole_, row(0, 14));
        ui_.Checkbox("遮丑② 离群抑制 (方差)", &ssr_filter_clamp_, row(0, 15));

        // ── 左列 16..19：离群点（坏点）修复 LUT（2026-11-30）──
        // 与 SMAA 同一张桌子（tone map 之后、输出分辨率），但排在 SMAA **之前**。
        // 交互验收：勾上后坏点（镜面地板的 SSR 火花、条带端点）应当被邻域均值取代，
        // 而平坦区/纹理/细线像素逐字节不变 —— 判据全在 src/outlier_lut/outlier_lut_table.h。
        // 注：**只在本面板（场景 0/1/2）暴露**；水/海面/水下三个面板各自的行预算已满，
        // 且它们的几何不是本功能的主战场（坏点主要来自 SSR 与条带）。
        ui_.Checkbox("离群点 LUT (坏点修复)", &outlier_lut_on_, row(0, 16));
        ui_.SliderFloat("离群 k (MAD 倍数，小=激进)", &outlier_mad_k_, row(0, 17),
                        1.0f, 8.0f, 1);
        ui_.SliderFloat("离群地板 (luma，防 MAD=0)", &outlier_luma_floor_, row(0, 18),
                        0.0f, 0.10f, 3);
        ui_.SliderFloat("离群修复强度", &outlier_strength_, row(0, 19), 0.0f, 1.0f, 2);
        // 场景 6 专用：照片的坏点密度档（0=干净，1/2/3 依次更密）。
        // 只在贴图验收场景显示 —— 其它场景没有这张贴图，滑条会是死的。
        if (IsPhotoTest()) {
            ui_.SliderFloat("贴图坏点密度档 (0=干净)", &photo_density_step_, row(1, 15),
                            0.0f, 3.0f, 0);
        }

        // 远景雾：整条功能已删除（2026-11-23 Danis：不值得为这点收益多一层心智负担，
        // 尤其是还要牵涉透明物体的各类合成）。需要地平线发白时，摆一个大薄板 PointFog；
        // 见 render_command.h 的 PointFog 头注释（注意它吃光照、占每 tile 预算）。

        // ── 右列 0..2：掠射淡出（2026-11-13）──
        // 放在列首：不受 SSR 总闸影响也能看见（关掉 SSR 时它不生效，但不会"找不到"）。
        // 掠射淡出：只有两个阈值（end <= start 即关闭）。
        ui_.SliderFloat("掠射淡出起点 kappa", &ssr_grazing_start_, row(1, 0), 1.0f, 60.0f, 1);
        ui_.SliderFloat("掠射淡出终点 kappa", &ssr_grazing_end_, row(1, 1), 1.0f, 60.0f, 1);

        // ── 右列 4..6：A 的三个淡出（2026-11-13，遮丑）──
        // 单位 = 全分辨率屏幕像素；0 = 关闭该条。三条相乘（与上面两个 kappa 也是相乘）。
        // ① 预算：光靠"快走到预算上限"就压 A —— 擦边命中不再是一根刺。
        // ② / ③ 贴边：P（倒影显示位置）和 Q（反射源）各自一条缓冲带。
        ui_.SliderFloat("A 淡出·预算带 px", &ssr_fade_budget_px_, row(1, 4), 0.0f, 120.0f, 0);
        ui_.SliderFloat("A 淡出·反射体贴边 px", &ssr_fade_edge_px_, row(1, 5), 0.0f, 240.0f, 0);
        ui_.SliderFloat("A 淡出·命中点贴边 px", &ssr_fade_hit_edge_px_, row(1, 5), 0.0f, 240.0f, 0);

        // ── 右列 7..8：遮丑滤波器 ③（2026-11-13）──
        ui_.Checkbox("遮丑③ 边缘保持小波", &ssr_filter_atrous_, row(1, 6));
        ui_.SliderFloat("小波趟数 (1..3)", &ssr_filter_atrous_iters_, row(1, 7), 1.0f, 3.0f, 0);

        // ── 右列 2..3：背面命中的两个正交 flag（2026-11-13）──
        // ① 来源：关 = 交回 env（旧行为）；开 = 用 SSR 给出的那份颜色。
        // ② 亮度因子：只看"最终采用的那份颜色"，1 = 不压暗。
        //    与①正交：(关,0.2) = 环境项只保留 20%；(开,0.25) = 背面颜色整体压暗。
        ui_.Checkbox("背面命中用 SSR 颜色（关=用 env）", &ssr_backface_use_ssr_, row(1, 2));
        ui_.SliderFloat("背面命中压暗比 (1=不压暗)", &ssr_backface_dim_, row(1, 3),
                        0.0f, 1.0f, 2);

        // ── 右列 9..15：地面材质（下拉）+ SSR 的分辨率 / 厚度 / 预算 / 磨砂 ──
        {
            // 地面材质下拉（2026-11-02）：镜面 / 金属 / 光滑石砖 / 粗糙岩石 / 四段拼接。
            // 材质**逐物体**进属性纹理 ⇒ 四段拼接里每一段各用各的 F0/roughness，
            // 这是"同屏多反射材质"这条通路的唯一验收手段。
            std::vector<const char*> floors(jpov_skylight::kFloorPresetNames,
                                            jpov_skylight::kFloorPresetNames
                                                + jpov_skylight::kFloorPresetCount);
            int fp = floor_preset_;
            if (ui_.Combo("地面材质", &fp, floors, row(1, 8))) {
                floor_preset_ = fp;
            }
            // 降采样倍率滑条 N（1..4）：分辨率 = 1/N。N=3 也能跑（整数格 + 加权，不要求 2 的幂）。
            float n_f = static_cast<float>(ssr_downscale_n_);
            if (ui_.SliderFloat("SSR 降采样倍率 1:N", &n_f, row(1, 9), 1.0f, 4.0f, 0)) {
                ssr_scale_ = SnapDownscaleTo1OverN(n_f);   // 与水面共用同一个入口
                ssr_downscale_n_ = static_cast<int>(std::lround(1.0f / ssr_scale_));
            }
            ui_.SliderFloat("SSR 厚度 N_px", &ssr_thickness_px_, row(1, 11), 1.0f, 24.0f, 1);
            float mrp = static_cast<float>(ssr_max_ray_px_);
            if (ui_.SliderFloat("SSR 射线预算 px", &mrp, row(1, 12), 40.0f, 800.0f, 0)) {
                ssr_max_ray_px_ = static_cast<int>(mrp);
            }
            // 磨砂强度：roughness² × 该值 = 采样的 mip 级。0 = 永远锐利（旧行为）。
            ui_.SliderFloat("SSR 磨砂强度 (模糊斜率)", &ssr_rough_to_lod_, row(1, 13),
                            0.0f, 8.0f, 2);
            // 发射线门槛：超过它的粗糙度直接用 env（省射线，且本来也糊得看不出形状）。
            ui_.SliderFloat("SSR 发射线门槛 roughness", &ssr_rough_cutoff_, row(1, 14),
                            0.2f, 1.0f, 2);
            // SSR hint 细化（"喷雾"，2026-12-01）：把低分辨率 SSR 的命中位置当提示，
            // 在升采样趟里做全分辨率重求交并覆盖 L。关掉 = 旧行为（逐字节）。
            // 算法参数已固定（r=2.0 SSR texel、4 邻并集、低分最近邻法线），面板只留总闸。
            ui_.Checkbox("SSR hint 喷雾 (清晰化)", &ssr_hint_on_, row(1, 10));
            // 调试层（只影响显示）：
            //   命中四色：绿=窗口内命中 / 蓝=有窗口未命中 / 红=无窗口 / 橙=窗口外命中；
            //   替换率：  hint 自己的 alpha 灰度（未命中=黑）
            // 注：row(1,15) 被场景 6 的"贴图坏点密度档"占用，所以 hint 这两行从 16 起。
            {
                std::vector<const char*> hdbg = {"SSR hint 调试：关",
                                                 "SSR hint 调试：命中率四色",
                                                 "SSR hint 调试：替换率 alpha",
                                                 "SSR hint 调试：橙色抽样（射线/命中/Q核）"};
                int hd = ssr_hint_debug_sel_;
                if (ui_.Combo("SSR hint 调试", &hd, hdbg, row(1, 17))) {
                    ssr_hint_debug_sel_ = hd;
                }
            }
            // 抽样比例：只对"橙色抽样"档有意义。同一对象共用一种紫色系颜色（5 色循环）。
            float hratio = static_cast<float>(ssr_hint_debug_ratio_);
            if (ui_.SliderFloat("SSR hint 抽样 1/N", &hratio, row(1, 19), 5.0f, 200.0f, 0)) {
                ssr_hint_debug_ratio_ = static_cast<int>(std::lround(hratio));
            }
            // 算法参数已固定（r=2.0 / 4 邻并集 / 低分最近邻），不再暴露这些旋钮。
        }
    }

    bool show_panel_ = true;
    bool show_scene_ = true;
    bool tricolor_ambient_ = false;   // 三色环境光开关（默认关=原单色，零回归）
    // 调试用光照覆盖（仅拍摄；见 SetAmbientOverride 的注释）。未设 = 用天际推导的默认值。
    std::optional<jpov::AmbientLight> ambient_override_;
    std::optional<jpov::DirectionalLight> sun_override_;
    bool env_specular_on_ = true;     // 环境镜面开关（默认开：本 PR 的主交付）
    float env_specular_scale_ = 1.0f; // 天光消费量 [0,1]（1 = 全部消费天光）
    bool smaa_on_ = false;            // SMAA 抗锯齿开关（默认关=零回归；交互面板可开）
    float smaa_threshold_ = 0.1f;     // SMAA luma 边缘阈值（越小越敏感）
    // 离群点（坏点）修复 LUT。默认关=零回归；与 SMAA 同一条后处理链，排在它之前。
    bool outlier_lut_on_ = false;
    float outlier_mad_k_ = 3.0f;       // MAD 倍数（越小越激进）
    float outlier_luma_floor_ = 0.04f; // tol 的绝对下限（LDR luma，≈10/255）
    float outlier_strength_ = 1.0f;    // 全局修复强度 [0,1]
    jpov::Ui ui_;

    static constexpr float kSliderFontSize = 15.0f;
};

}  // namespace jpov_skylight

#endif  // JPOV_DEMO_SKYLIGHT_VIEWER_APP_H_
