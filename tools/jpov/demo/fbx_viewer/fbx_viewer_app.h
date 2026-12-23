// JPOV FBX 观察器 — 渲染核心 App（FbxViewerApp）
//
// 用途：把一段 FBX 动画（外部动作素材）以**火柴人**形式播放出来，肉眼验证
// "从 FBX 的 Lcl Rotation 构造出的 skeleton pose 合不合法" —— 动作看起来是不是
// 一个能辨认的人形在动（详见 docs/jpov_fbx_viewer_design.md）。
//
// 与模型查看器（ViewerApp）的关系：同为"标准晴天布景 + 右键环绕相机"的姊妹工具，
// 但被观察对象与面板都不同 —— viewer 看静态 glTF + 光照滑条，本工具看 FBX 动作 +
// 播放控制。真正共享的是【场景构造/相机交互】（view_config.h）与【火柴人几何】
// （interface/skeleton_mesh.h）、【时间采样】（interface/animation_sampler.h），
// 外壳各自独立（同 editor_app.h 的判断：不共享的面板/输入不要硬塞进一个类）。
//
// 渲染链路（每帧）：
//   anim_time_seconds_ --(SampleClipPose, 逐骨 Slerp)--> SkeletonPose（源骨架语义）
//     --(BuildBoneMeshInBoneSpace)--> MeshData --(UpdateMesh)--> DrawObject3D
// 即"位姿 → 几何"直通，不引入 GPU 蒙皮中间层：本工具要验的是**位姿本身**对不对，
// 链路上每步都可见（骨杆朝向直接反映每骨位姿），出问题好定位。骨数少（Mixamo 全身
// 65 骨 × 每骨 24 顶点），每帧重建 mesh 的开销可忽略；且只在"位姿真的变了"时重建
// （暂停 / rest 模式下零重建）。
//
// ── 可选「对照/重定向」：指定一个 glb 后，同时能看 glb rest 骨架被同一段动作驱动 ──
// Danis 2026-09-14 需求：验证"不加重定向把 fbx 的 lcl rotation 直接搬到 glb rest 骨架上
// 会不对"这一个判断。之后 2026-09-15 追加：把**正式重定向**也做成可切换的一种驱动，
// 以便同屏对比"直搬 vs 重定向"。做法：
//   · 源（红）= fbx rest 骨架 + fbx 自己的动画  → 正确答案的参照；
//   · 目标（蓝）= glb rest 骨架 + 按 ViewMode 的驱动方式：
//       NoRetarget —— **对照组**：pose 数值**原样直搬**（骨名匹配，见
//                     skeleton_pose_transfer.h，函数名即警示：NoRetarget）
//                     → 预期"四肢绕错轴"；
//       BodyRetarget —— **★ 正式重定向**：搬「关节相对自己 bind 的额外旋转」在
//                      人体随动系下不变的量（见 interface/skeleton_retarget.h 的
//                      BodyRetarget 一节）→ 预期"与红骨同步"，且几何一致时零误差。
//   · 面板：**一个** combo「显示/驱动」（ViewMode）同时选"看谁（红/蓝/并列）"
//           与"蓝骨怎么驱动（BodyRetarget / 无重定向对照）"。
//     ⚠️ 为何合并成一个：`Ui::Combo` 的展开态是**单例**（combo_open_ 只有一份），
//        同屏放两个 combo 时点第一个会展开，紧接着第二个 combo 走“已展开且点框外
//        ⇒ 关闭”分支把它立即关掉 → 表现为“下拉一闪即收”。UI 侧真修（per-box 状态）
//        **下个 PR 做**；本 PR 先合并成一个 combo 绕开。
// 蓝骨与红骨是**两套骨架各自的 rest 形状**，都只被 pose（旋转）驱动：于是"动作对不对"
// 与"mesh 蒙皮对不对"解耦，正是 retarget 设计文档 §6.4「先上骨人」的用法。
//
// ⚠️ BodyRetarget 下"整体朝向差仍在"是**正确行为**，不是 bug：重定向传递的不变量是
//   "相对于自己 bind 的额外旋转（在人体随动系下）"，基线是**目标自己的 rest** ⇒
//   蓝骨保持自己的 bind 朝向（实测 glb 与 fbx 差 ~90°，即面板报的 Q_body）。
//   要让两侧"面朝同一边"，得**另外**把 Q_body 用在放置层 —— 那是资产对齐参数的事，
//   不烘进 pose（同 fbx_loader.h 的朝向约定）。
//
// ⚠️ 骨架与动画**分两个 loader 入口取**（都是既有能力，本 PR 不新增读取路径）：
//   - skeleton_ 走 jpov::LoadFbxSkeleton —— rest_offset 为**米**（供渲染 / 跨源对比）；
//   - clip_     走 jpov::LoadFbxAnimation —— 给 帧频 + 全帧；帧里存的是**相对 bind 的
//     增量旋转**（纯旋转量，与单位无关）+ **相对 bind 的根位移 root_offset**（长度量）。
//   两者骨序同源（都按 node 树 DFS 收 bone 节点），LoadFbx 里 CHECK 住骨数一致，
//   防止未来某侧改了收集顺序而静默错位。
//   ✅ **两个入口的长度量都是米**（loader 在边界换算，见 fbx_loader.h「单位铁律」）⇒
//     本观察器下游全是米制（skeleton_ / glb / 地面），**任何地方都不需要再做单位换算**。
//     （历史坑：曾限定"clip 原样透传源单位"，于是 cm 被当米用，位移放大 100 倍、
//      蓝骨人飞走 63 米。现在该隐式契约已被 loader 自身消除。）

#ifndef JPOV_DEMO_FBX_VIEWER_FBX_VIEWER_APP_H_
#define JPOV_DEMO_FBX_VIEWER_FBX_VIEWER_APP_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

#include <glog/logging.h>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/demo/fbx_viewer/skeleton_pose_transfer.h"
#include "tools/jpov/demo/view_config.h"
#include "tools/jpov/interface/animation_sampler.h"
#include "tools/jpov/interface/mesh.h"
#include "tools/jpov/interface/mixamo23_skeleton.h"
#include "tools/jpov/interface/skeleton_mannequin.h"
#include "tools/jpov/interface/skeleton_mesh.h"
#include "tools/jpov/interface/skeleton_retarget.h"
#include "tools/jpov/interface/skeleton_types.h"
#include "tools/jpov/interface/ui.h"
#include "tools/jpov/src/fbx_loader.h"
#include "tools/jpov/src/gltf_loader.h"
#include "tools/jpov/interface/geom.h"

namespace jpov_fbx_viewer {

// 渲染/窗口分辨率（与查看器/编辑器同规格：1280×720，不可 resize）。
inline constexpr int kViewerWidth  = 1280;
inline constexpr int kViewerHeight = 720;

// 交互帧率（Hz）。也是动画时间的推进步长（每帧推进 1/kViewerFps 秒；见 AdvancePlayback）。
inline constexpr float kViewerFps = 60.0f;

// UI 文本字体别名 = CJK（面板显中文；拉丁由渲染层自动回退）。
// 与 viewer_app/editor_app 同值不同名：三个工具各自单点定义，互不牵连。
inline constexpr const char* kViewerFontAlias = jpov::kFontBuiltinCJK;

// 光照固定为 sunny day 同款（与查看器 MakeLighting 的晴天正午配置同参数）：
// 太阳仰角 90°（天顶正午）、浊度 2（大晴）、中性色温。
inline constexpr float kSunElevDeg = 90.0f;
inline constexpr float kTurbidity  = 2.0f;
inline constexpr float kDaylightSeasonR    = 1.0f;

// 地面板：浅灰实心板，中心在 y = -kGroundHalfThickness、顶面精确落在 y = 0，
// 于是骨架空间原点（脚底）正好踩在板上（同火柴人 gold 的布景约定）。
inline constexpr float kGroundHalfSize      = 30.0f;
inline constexpr float kGroundHalfThickness = 0.05f;

// 骨杆半宽（米）：直径 ≈ 4cm，1.75m 身高下肉眼可辨（与火柴人 gold 同款取值）。
inline constexpr float kBoneRadius = 0.02f;

// 面板字号（px）。
inline constexpr float kPanelFontSize = 16.0f;

// 顶点包围盒（逐分量 min/max）：初始机位适配 + 「两者并列」摆放用。
struct Bounds {
    jpov::Vec3f min;
    jpov::Vec3f max;

    float SizeX() const { return max.x() - min.x(); }
    float CenterX() const { return 0.5f * (min.x() + max.x()); }
};

// 由 mesh 顶点算包围盒。
// Pre-condition: mesh.positions 非空（空 → LOG(FATAL)；火柴人 mesh 为空的骨架无意义）。
inline Bounds ComputeMeshBounds(const jpov::MeshData& mesh) {
    CHECK(!mesh.positions.empty()) << "ComputeMeshBounds: mesh 顶点为空";
    Bounds b{mesh.positions[0], mesh.positions[0]};
    for (const jpov::Vec3f& p : mesh.positions) {
        b.min = jpov::Vec3f(std::min(b.min.x(), p.x()), std::min(b.min.y(), p.y()),
                            std::min(b.min.z(), p.z()));
        b.max = jpov::Vec3f(std::max(b.max.x(), p.x()), std::max(b.max.y(), p.y()),
                            std::max(b.max.z(), p.z()));
    }
    return b;
}

// 「显示/驱动」选项（**合并成一个 combo**）—— 见 ViewMode 注释。
//   （原 MeshSource 枚举已并入 ViewMode：以前是两个 combo，因 Ui::Combo 展开态是单例
//     会“一闪即收”，故合并成一个。UI 侧真修见下个 PR。）

// 「蓝骨驱动」选项：glb 骨架（蓝）的位姿从源（红）怎么来。
//   kNoRetarget  —— **对照组**：局部旋转数值**原样搬**（不校正局部帧朝向）。
//                  两侧 rig 的局部帧差很大 ⇒ 预期四肢绕错轴。
//   kBodyRetarget —— **★ 正式重定向**（2026-09-15 Danis 定）：搬
//                  “关节相对自己 bind 的额外旋转”在**人体随动系**下不变的量，
//                  即 Δ_t = Q_body·Δ_s·Q_body⁻¹（Q_body = M_t·M_s⁻¹）。
//                  ⇒ 几何一致的两骨人零误差；几何真不同也能正确对应。
enum class BlueDrive : int {
    kNoRetarget   = 0,
    kBodyRetarget = 1,
};

// 一件挂在「蓝侧骨架」上的已蒙皮衣服：一个 primitive 的 GPU mesh + 材质。
//   ⚠️ 不另建 SkeletonManager：直接绑到蓝人那份 glb_skin_skel_id_，并复用同一份
//   SkinnedInstanceState（pose/摆放）⇒ 与蓝人逐帧天然同步（本工具的最简实现）。
struct ClothDrawMesh {
    uint32_t mesh_id = 0;
    jpov::PBRMaterial material;
};

// 「显示/驱动」选项（**合并成一个 combo**）——看哪个骨架 + 蓝骨由什么驱动。
//
// ⚠️ 为什么合并（2026-09-15 Danis 定）：`Ui::Combo` 的展开态是**单例**
//   （`combo_open_`/`combo_open_box_` 只有一份），同屏放**两个** combo 时，
//   点第一个框内会把它展开，紧接着第二个 combo 走“已展开且点框外 ⇒ 关闭”
//   分支，把刚展开的那个**立即关掉** → 表现为“下拉一闪即收”。
//   → UI 侧的真缺陷（应改成 per-box 状态）**下个 PR 修**；本 PR 先合并成一个 combo 绕开。
//
// 语义：kFbxOnly 只看红、kGlbRetarget/kGlbNoRetarget 只看蓝、其余三项两者并列；
//   蓝骨驱动只在“看得到蓝”时有意义（kBothSkinned 另走带皮网格，不看蓝骨人）。
enum class ViewMode : int {
    kFbxOnly        = 0,  // 只看源（红）：fbx rest 骨架 + fbx 自己的动画
    kGlbRetarget    = 1,  // 只看目标（蓝）：glb 骨架 + BodyRetarget 驱动（正式重定向）
    kBothRetarget   = 2,  // 两者并列：蓝用 BodyRetarget（推荐对比）
    kGlbNoRetarget  = 3,  // 只看目标（蓝）：数值直搬（消融对照，预期绕错轴）
    kBothNoRetarget = 4,  // 两者并列：蓝用无重定向直搬（消融对照）
    kBothSkinned    = 5,  // 并列：红骨人 + **蓝带皮网格**（glb 真皮，BodyRetarget 驱动）
    // 红骨人 + **3 个蓝带皮肉人**：三个肉人**同一 mesh + 同一 skeleton**，只是摆放/pose 不同
    //   —— 走**一次** instanced draw（glDrawElementsInstanced）。
    //   本模式的用途是**验收真 instancing**：3 个肉人 = 1 次 draw call。
    //   若退化回逐实例 draw，肉眼看上去会完全一样（画面对，但 draw call = 3）——
    //   所以还要看代码里的 glDrawElementsInstanced（或 GL_PROXY / apitrace）。
    kFbxBones3Skinned = 6,
    // 并列（红骨人 + 蓝带皮）：与 kBothSkinned 同一条蒙皮渲染链，**外加两个部位粗细滑条**
    //   （腿 / 手臂，0.3~2.0）—— 用来验收「per-instance 的骨通道膨胀」。
    kSkinnedThickness = 7,
    // 并列（红骨人 + **程序化蓝人模特**）：模特与 Mixamo23 骨架同源（interface/
    //   skeleton_mannequin.h），不依赖 glb；用于动捕视频验收（看体态/朝向/重心）。
    kBothMannequin = 8,
    // 只看蓝人模特（视频拍摄用：两角度对比时画面里不要红骨人）。
    kMannequinOnly = 9,
    // 只看蓝带皮（**真蒙皮**）：glb 的真皮网格 + BodyRetarget 驱动，画面里没有红骨人。
    //   动捕视频验收用：与 kMannequinOnly 同一个用途（看体态/朝向/重心），
    //   区别是模特换成资产真皮（程序化蓝人模特只是骨架比例的可视化代理）。
    kSkinnedOnly = 10,
};

// combo 下拉项文本（顺序 == 上面的枚举；两者必须同步改）。
inline const char* const kViewModeItems[] = {
    "只看源（红）",
    "只看目标（蓝，BodyRetarget）",
    "两者并列（蓝 = BodyRetarget）",
    "只看目标（蓝，无重定向对照）",
    "两者并列（蓝 = 无重定向对照）",
    "并列（红骨人 + 蓝带皮动画）",
    "并列（红骨人 + 3 蓝肉人·instanced）",
    "并列（红骨人 + 蓝带皮·粗细微调）",
    "并列（红骨人 + 蓝人模特）",
    "只看蓝人模特",
    "只看蓝带皮（真蒙皮）",
};
inline constexpr int kViewModeItemCount =
    static_cast<int>(sizeof(kViewModeItems) / sizeof(kViewModeItems[0]));

inline const std::vector<const char*>& ViewModeItems() {
    static const std::vector<const char*> kItems(
        kViewModeItems, kViewModeItems + kViewModeItemCount);
    return kItems;
}

// ── ViewMode 的便捷拆解（把“一个 combo”还原成“看谁 + 怎么驱动”两个正交事实）──

// 本模式是否显示源（红）骨架。
inline bool ViewShowsFbx(ViewMode m) {
    return m == ViewMode::kFbxOnly || m == ViewMode::kBothRetarget ||
           m == ViewMode::kBothNoRetarget || m == ViewMode::kBothSkinned ||
           m == ViewMode::kFbxBones3Skinned || m == ViewMode::kSkinnedThickness ||
           m == ViewMode::kBothMannequin;
}
// 本模式是否显示目标（蓝）。
inline bool ViewShowsGlb(ViewMode m) {
    return m != ViewMode::kFbxOnly;
}
// 本模式是否两者并列（决定摆放间距 / 相机适配）。
inline bool ViewIsSideBySide(ViewMode m) {
    return m == ViewMode::kBothRetarget || m == ViewMode::kBothNoRetarget ||
           m == ViewMode::kBothSkinned || m == ViewMode::kFbxBones3Skinned ||
           m == ViewMode::kSkinnedThickness || m == ViewMode::kBothMannequin;
}
// 本模式的蓝侧是否画**带皮网格**（而非火柴人）。kBothSkinned / kFbxBones3Skinned /
//   kSkinnedThickness 用真皮。
inline bool ViewGlbIsSkinned(ViewMode m) {
    return m == ViewMode::kBothSkinned || m == ViewMode::kFbxBones3Skinned ||
           m == ViewMode::kSkinnedThickness || m == ViewMode::kSkinnedOnly;
}

// 本模式是否画**程序化蓝人模特**（不依赖 glb 真皮）。
inline bool ViewUsesMannequin(ViewMode m) {
    return m == ViewMode::kBothMannequin || m == ViewMode::kMannequinOnly;
}

// 本模式是否显示「部位粗细」滑条（只有看得到蓝带皮网格时才有意义）。
inline bool ViewShowsThicknessSliders(ViewMode m) {
    return m == ViewMode::kSkinnedThickness;
}

// ---- 部位粗细：本演示的组号约定 + 滑条值域 ----
// 组号 = 骨架级配置（MakeGlbThicknessConfig）里的顺序，也 = 面板滑条顺序。
inline constexpr int kThicknessGroupLeg = 0;  // 组 0：腿（左右大腿/小腿/脚/脚趾）
inline constexpr int kThicknessGroupArm = 1;  // 组 1：手臂（左右上臂/前臂/手）
// 滑条值域：0.3 ~ 2.0（1.0 = 原样；<1 变细、>1 变粗）。
inline constexpr float kThicknessScaleMin = 0.3f;
inline constexpr float kThicknessScaleMax = 2.0f;

// ---- 部位额外旋转：本演示的通道约定 + 滑条值域 ----
// 通道号 = 骨架级配置（MakeGlbPartialRotationConfig）里的顺序，也 = 面板滑条顺序。
inline constexpr int kPartialChannelWaist = 0;  // 通道 0：腰（Spine）—— 扭腰
inline constexpr int kPartialChannelHead  = 1;  // 通道 1：头（Head）—— 仰头
// 滑条值域（度）：扭腰 ±90、仰头 ±30（2026-09-26 Danis 定）。
inline constexpr float kPartialTwistMaxDeg = 90.0f;
inline constexpr float kPartialTiltMaxDeg  = 30.0f;

// 把两个滑条角度构造成**模型系**四元数（语义见 interface/skeleton_types.h「部位额外旋转」）。
//   骨架空间 ≡ 模型系：本资产面朝 +X、上为 +Y ⇒
//     扭腰 = 绕 +Y（竖直轴）转（正角把朝向前方从 +X 扭向 -Z）；
//     仰头 = 绕 +Z（左右轴）转（正角把 +X 转向 +Y = 抬头向上）。
//   （用 SkeletonManager 的通道配置，这两个四元数会被施加到「腰/头关节的整个子树」。）
inline std::array<jpov::Quaternion<float>, jpov::kNumPartialRotation> MakeGlbPartialRotations(
    float twist_waist_deg, float tilt_head_deg) {
    constexpr float kDeg2Rad = 3.14159265358979323846f / 180.0f;
    std::array<jpov::Quaternion<float>, jpov::kNumPartialRotation> r;
    r[static_cast<size_t>(kPartialChannelWaist)] = jpov::Quaternion<float>::FromAxisAngle(
        jpov::Vec3f(0.0f, 1.0f, 0.0f), twist_waist_deg * kDeg2Rad);
    r[static_cast<size_t>(kPartialChannelHead)] = jpov::Quaternion<float>::FromAxisAngle(
        jpov::Vec3f(0.0f, 0.0f, 1.0f), tilt_head_deg * kDeg2Rad);
    return r;
}

// 本模式是否显示「部位额外旋转」滑条（扭腰 / 仰头）—— 只要画的是蓝带皮网格就有意义
//   （含 3 人 instanced 与粗细微调模式）；配 rest（TPose）也能生效，便于调试旋转方向。
inline bool ViewShowsPartialRotationSliders(ViewMode m) {
    return ViewGlbIsSkinned(m);
}

// 按骨名找 glb 骨架里的关节 index。找不到 → LOG(FATAL)：
//   index 是**资产内部编号**（重导出/换资产就变），骨名才是语义（同 BodyRetarget 的骨名对位）；
//   名字对不上说明配置或资产变了，必须早崩，不能静默少调一根骨。
inline int GlbJointIndexByName(const jpov::SkeletonType& skel, const char* name) {
    for (size_t j = 0; j < skel.joints.size(); ++j) {
        if (skel.joints[j].name == name) {
            return static_cast<int>(j);
        }
    }
    LOG(FATAL) << "GlbJointIndexByName: glb 骨架里没有关节 \"" << name
               << "\"（骨名写错 / 资产换了命名）";
    return -1;
}

// 本演示的部位额外旋转配置：通道 0 = 腰（mixamorig:Spine）、通道 1 = 头（mixamorig:Head）。
//   先用 GlbJointIndexByName 确认骨名存在（缺一根就带骨名早崩，消息指向本资产）；
//   名字→index 的最终解析与合法性（唯一性 / 两通道同指一骨）在 SkeletonManager 里二次校验。
inline std::array<std::string, jpov::kNumPartialRotation> MakeGlbPartialRotationConfig(
    const jpov::SkeletonType& skel) {
    const std::array<std::string, jpov::kNumPartialRotation> cfg = {"mixamorig:Spine",
                                                                  "mixamorig:Head"};
    for (const std::string& nm : cfg) {
        GlbJointIndexByName(skel, nm.c_str());
    }
    return cfg;
}

// 本演示的粗细配置：组 0 = 腿、组 1 = 手臂（其余组留空 = 不用）。
//   只列**真在骨架里的**骨名（本资产的 mixamo 命名已核对：LeftUpLeg…RightToeBase /
//   LeftArm…RightHand 都在）；缺一根就早崩（见 GlbJointIndexByName）。
inline std::array<std::vector<int>, jpov::kNumThicknessGroup>
MakeGlbThicknessConfig(const jpov::SkeletonType& skel) {
    std::array<std::vector<int>, jpov::kNumThicknessGroup> cfg{};
    cfg[kThicknessGroupLeg] = {
        GlbJointIndexByName(skel, "mixamorig:LeftUpLeg"),
        GlbJointIndexByName(skel, "mixamorig:LeftLeg"),
        GlbJointIndexByName(skel, "mixamorig:LeftFoot"),
        GlbJointIndexByName(skel, "mixamorig:LeftToeBase"),
        GlbJointIndexByName(skel, "mixamorig:RightUpLeg"),
        GlbJointIndexByName(skel, "mixamorig:RightLeg"),
        GlbJointIndexByName(skel, "mixamorig:RightFoot"),
        GlbJointIndexByName(skel, "mixamorig:RightToeBase"),
    };
    cfg[kThicknessGroupArm] = {
        GlbJointIndexByName(skel, "mixamorig:LeftArm"),
        GlbJointIndexByName(skel, "mixamorig:LeftForeArm"),
        GlbJointIndexByName(skel, "mixamorig:LeftHand"),
        GlbJointIndexByName(skel, "mixamorig:RightArm"),
        GlbJointIndexByName(skel, "mixamorig:RightForeArm"),
        GlbJointIndexByName(skel, "mixamorig:RightHand"),
    };
    return cfg;
}
// 本模式的蓝侧是否只画 **1 个真皮网格、不画红骨人**（kSkinnedOnly）。
//   动捕视频验收用：镜头里只有真角色。
inline bool ViewGlbIsSkinnedOnly(ViewMode m) {
    return m == ViewMode::kSkinnedOnly;
}
// 本模式的蓝侧是否画 **3 个 instanced 肉人**（而不是 1 个）。
//   用途：肉眼 + 代码双层验收「真 instanced draw」（一次 draw call 画 N 实例）。
inline bool ViewGlbIsTripleInstanced(ViewMode m) {
    return m == ViewMode::kFbxBones3Skinned;
}
// 蓝骨驱动方式（仅 ViewShowsGlb 时有意义）。
inline BlueDrive ViewBlueDrive(ViewMode m) {
    return (m == ViewMode::kGlbNoRetarget || m == ViewMode::kBothNoRetarget)
               ? BlueDrive::kNoRetarget
               : BlueDrive::kBodyRetarget;
}

// 「两者并列」时两骨人的横向间距（米）：取各自 rest 包围盒宽 + 该间隙，
// 使两根骨人不重叠且对称于世界 x=0（相机环绕中心 = 原点，故对称才不偏）。
inline constexpr float kPairGapMeters = 0.4f;

// FBX 观察器渲染核心 App。
class FbxViewerApp : public JPOV {
public:
    using JPOV::JPOV;

    // ── 场景状态（LoadFbx / LoadGltfSkeleton 装配后由 OneIteration 消费）──
    jpov::SkeletonType skeleton_;   // 源骨架（米制 rest_offset + bind 朝向）
    jpov::FBXClip clip_;            // 源动画（帧频 + 全帧增量旋转）
    uint32_t ground_mesh_ = 0;      // 地面板 GPU handle
    uint32_t bone_mesh_   = 0;      // 源火柴人 mesh GPU handle（红；每帧按位姿更新）
    jpov_viewer::ViewConfig view_;  // 相机（右键 drag / 滚轮，与查看器共用同一套）

    // ── 可选目标骨架（glb；"无重定向对照组"）──
    // has_glb_ == true 时：glb_skeleton_ 为从 glb 读出的 rest 骨架（通常 23 骨），
    // glb_bone_mesh_ 为它的火柴人 mesh（蓝），面板多出「mesh 来源」combo。
    jpov::SkeletonType glb_skeleton_;
    bool has_glb_ = false;
    uint32_t glb_bone_mesh_ = 0;
    int glb_mapped_bones_ = 0;      // 源/目标骨名命中数（面板显示；未命中骨保持 rest）

    // ── 蓝侧「带皮网格」（kBothSkinned 模式；glb 的真皮 mesh + 材质 + SkeletonManager）──
    // 装配时把 FBX 动画**逐帧重定向**成 glb 骨架的 pose 序列，一次性注册进 SkeletonManager；
    // 播放时用 {pose_a=k, pose_b=k+1, ratio=t} 让 VS 做双帧插值（见 skinning_shader.h）。
    // 只有 kBothSkinned 会用到；其它模式不装配/不绘制。
    uint32_t glb_skin_mesh_id_ = 0;            // glb 真皮网格（带 joints/weights）GPU 句柄
    uint32_t glb_skin_skel_id_ = 0;            // 上述 pose 序列的 SkeletonManager 句柄
    jpov::PBRMaterial glb_skin_mat_;           // glb 真皮材质（baseColor 贴图等）
    std::vector<jpov::SkeletonPose> glb_skin_poses_;  // 逐帧重定向后的 pose（下标 = 帧号）
    bool glb_skin_ready_ = false;
    // 挂在蓝侧骨架上的衣服（来自 --cloth_path；空 = 不穿衣服）。仅在带皮模式绘制。
    std::vector<ClothDrawMesh> cloths_;
    Bounds glb_skin_bounds_{};                 // 真皮网格的 rest 包围盒（摄像机适配用）
    int glb_skin_frame_count_ = 0;             // 源动画帧数（不含末尾 identity 槽）
    // 末尾 identity 槽在 pose 序列里的下标（= glb_skin_frame_count_）。rest 模式专用。
    int glb_skin_rest_pose_index_ = 0;
    // kFbxBones3Skinned 模式：3 个 instanced 肉人沿 x 的**实例间距**（米）。
    //   取真皮网格 rest 包围盒宽度 + 一个身位间隙，保证三者互不重叠。
    //   装配时算（见 LoadGlbSkeleton 尾部）。
    float glb_skin_pair_spacing_m_ = 0.0f;

    // ── 程序化蓝人模特（kBothMannequin）──
    //   与源 FBX 的 Mixamo23 骨架同源：网格由 skeleton_mannequin.h 按 rest 生成，
    //   每帧位姿直接从 clip_ 按骨名搬过来（不做 BodyRetarget，避免把「资产 rest 差异」
    //   混进动捕观感）。顶点/权重/atlas 全部在装配期一次性建好。
    jpov::SkeletonType mannequin_skeleton_;
    uint32_t mannequin_mesh_id_ = 0;
    uint32_t mannequin_skel_id_ = 0;
    std::vector<jpov::SkeletonPose> mannequin_poses_;
    int mannequin_rest_pose_index_ = 0;
    float mannequin_center_x_ = 0.0f;
    float mannequin_pair_sep_m_ = 0.0f;
    Bounds mannequin_bounds_{};
    bool mannequin_ready_ = false;

    // ── 显示/驱动（**一个 combo** 选的模式，见 ViewMode 注释里为何合并）──
    ViewMode view_mode_ = ViewMode::kFbxOnly;  // 本帧看哪个骨架 + 蓝骨怎么驱动

    // ── 部位粗细（kSkinnedThickness 模式的滑条值）──
    //   滑条直接写进**每个实例**的 thickness_scales → 渲染时走 per-instance attribute
    //   (loc11/12)，不做任何重注册/重建（这正是 per-instance 的意义）。
    float thickness_leg_ = 1.0f;  // 组 0 = 腿（1.0 = 原样）
    float thickness_arm_ = 1.0f;  // 组 1 = 手臂

    // ── 部位额外旋转（扭腰 / 仰头；任意「蓝带皮」模式下生效，含 TPose/rest 调试）──
    //   滑条值（度）→ 每实例的 partial_rotations（模型系四元数）→ per-instance attribute(loc13/14)。
    float partial_twist_waist_deg_ = 0.0f;  // 通道 0（腰）：绕模型上轴 +Y，±90°
    float partial_tilt_head_deg_  = 0.0f;   // 通道 1（头）：绕模型左右轴 +Z，±30°

    // ── 播放状态 ──
    double anim_time_seconds_ = 0.0;  // 动画时间（秒）；循环语义由 SampleClipPose 承担
    bool paused_          = false;    // 暂停：时间停止推进（"主频的时间停止更新"）
    bool rest_pose_mode_  = false;    // 固定 pose = identity 观察 rest（T-pose）模式

    // 装配场景：读 fbx 的骨架 + 动画，建地面板与首帧火柴人 mesh，按包围盒定初始机位。
    //   返回 false = 加载/装配失败（路径不存在 / 读不了 / 无 bone / 无动画），
    //   失败原因已 LOG(ERROR)，不静默、不 fallback。
    bool LoadFbx(const std::string& path);

    // 可选装配：读 glb 的 rest 骨架当**目标骨架**（蓝，无重定向对照组）。
    //   ⚠️ 命名刻意区别于 JPOV::LoadGltf（那个是"加载整份 glTF 模型"，本方法只取骨架，
    //   底层走 jpov::LoadGltfSkeleton，.gltf/.glb 都能读）。
    //   返回 false = 读不了 / 无 skin，失败原因已 LOG(ERROR)。
    //   须在 LoadFbx 之后调（骨名命中数依赖源骨架）；调用后 view_mode_ 默认切到
    //   kBoth（传了 glb 就是想对比），初始机位重新按两者并列的包围盒适配。
    bool LoadGlbSkeleton(const std::string& path);

    // 加载若干「已自动蒙皮的衣服」并挂到蓝侧骨架（带皮模式下与蓝人同步渲染）。
    //   path：一个目录（加载其中所有 *.glb / *.gltf，按名排序）或单个文件。
    //   前置：蓝侧真皮骨架已装配（LoadGlbSkeleton 成功）。
    //   每件衣服要求：① 带 JOINTS_0/WEIGHTS_0；② 骨序（骨数 + 逐骨名）与 glb_skeleton_
    //   一致（保证其 joint 索引在同一骨架下语义正确）；不符者跳过并 LOG(ERROR)（不崩）。
    //   返回成功挂载的 primitive 数（一件多 primitive 都计入）。
    int LoadCloths(const std::string& path);

    // 渲染/交互是否绘制顶部面板。
    //   true  = 交互窗口（OneIteration 末尾画面板）
    //   false = headless 单帧出图：截图是纯 3D（不画面板、不消费输入）
    void SetShowPanel(bool show) { show_panel_ = show; }

    // headless/捕获前置：--view 在装配之后才定，机位要按**最终模式**重算一次
    //   （否则 "只看真皮" 会按并列布局的包围盒取景，人物偏小偏侧）。
    void RefitViewForMode() { FitInitialView(); }

    // 注入真实字体文本测量回调（UI 内部用；交互与 headless 都装，装了无副作用）。
    void InstallTextMeasure() {
        ui_.SetTextMeasure(&FbxViewerApp::ViewerTextWidth, this);
    }

    // 唯一的渲染体：交互（Run 循环）与 headless 单帧（RunOnce）共用，零分叉。
    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;

        // 渲染分辨率 = 窗口分辨率（单点定义，与出图尺寸解耦）。
        cmds->camera.fbo_3d_width_  = kViewerWidth;
        cmds->camera.fbo_3d_height_ = kViewerHeight;

        // 交互输入 → 相机（仅可见窗口消费输入；headless 出图时相机由外部设定）。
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
        }
        cmds->camera.position = view_.Position();
        cmds->camera.target   = {0.0f, camera_target_height_, 0.0f};
        cmds->camera.up       = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov      = 60.0f;
        cmds->camera.near     = 0.05f;
        cmds->camera.far      = 1000.0f;

        // 光照：sunny day（天光 + 太阳 + 环境光，全由 sky 推导；同查看器晴天配置）。
        const jpov_viewer::NoonLighting light =
            jpov_viewer::MakeLighting(kSunElevDeg, kTurbidity, kDaylightSeasonR);
        cmds->sky     = light.sky;
        cmds->sun     = light.sun;
        cmds->ambient = light.ambient;
        cmds->tone_mapping = true;
        cmds->ao = jpov::AoConfig{/*enabled=*/true};
        // 地面板：中心下沉半厚 → 顶面 y=0，脚踩地。
        cmds->DrawObject3D(ground_mesh_, jpov_viewer::GroundMaterial(),
                           /*center*/ {0.0f, -kGroundHalfThickness, 0.0f},
                           /*up*/     {0.0f, 1.0f, 0.0f},
                           /*front*/  {0.0f, 0.0f, 1.0f},
                           /*scale*/  1.0f,
                           /*highlight*/ false,
                           /*picking_id*/ 0);

        // 火柴人（红）：本帧位姿 → 几何（位姿变了才重建），单看时 identity 摆放
        // （模型系 ≡ 世界系，骨架空间原点即世界原点 → 脚落在地面板顶面）。
        UpdateFramePose();
        UpdateBoneMeshIfPoseChanged();
        // 目标火柴人（蓝）：同一份位姿按骨名**数值直搬**到 glb 骨架（无重定向）后重建。
        UpdateGlbBoneMeshIfNeeded();

        // 摆放：单看时各自在原点；“两者并列”时以 x=0 对称分开（相机环绕中心在原点，
        // 对称才不偏）；横向位置再各自减去自身包围盒中心的 x（使两根骨人不重叠）。
        const bool show_mannequin = mannequin_ready_ && ViewUsesMannequin(view_mode_);
        const bool show_fbx = (has_glb_ || show_mannequin)
                                  ? ViewShowsFbx(view_mode_)
                                  : true;  // 无 glb 且没模特时只能看源，忽略模式
        const bool show_glb = (has_glb_ && ViewShowsGlb(view_mode_) && !show_mannequin);
        const bool side_by_side =
            ((has_glb_ || show_mannequin) && ViewIsSideBySide(view_mode_));
        const float pair_sep = show_mannequin ? mannequin_pair_sep_m_ : pair_sep_m_;
        const float red_x = side_by_side ? (-0.5f * pair_sep - fbx_center_x_) : 0.0f;
        const float blue_center_x = show_mannequin ? mannequin_center_x_ : glb_center_x_;
        const float blue_x = side_by_side ? (0.5f * pair_sep - blue_center_x) : 0.0f;
        if (show_fbx) {
            cmds->DrawObject3D(bone_mesh_, jpov::PBRMaterial::SolidColor(jpov::kColorRed),
                               /*center*/ {red_x, 0.0f, 0.0f},
                               /*up*/     {0.0f, 1.0f, 0.0f},
                               /*front*/  {0.0f, 0.0f, 1.0f},
                               /*scale*/  1.0f,
                               /*highlight*/ false,
                               /*picking_id*/ 0);
        }
        // 「带皮」模式要求真皮网格装配成功（有没有 joints/weights 看资产）。
        //   装配失败时**回落画蓝火柴人**：不静默留白（留白 = 用户以为坏了又查不出原因），
        //   装配期已 LOG(ERROR) 说明原因，这里只补一条「本帧回落」提示。
        const bool want_skinned = show_glb && ViewGlbIsSkinned(view_mode_);
        if (show_mannequin) {
            // 蓝人模特：与源骨架同源，每帧直接查 pose atlas（GPU 双帧插值）。
            const int n = mannequin_rest_pose_index_;
            CHECK_GT(n, 0) << "蓝人模特已装配但动画帧数为 0";
            int fi = 0;
            int fj = 0;
            float ratio = 0.0f;
            if (rest_pose_mode_) {
                fi = mannequin_rest_pose_index_;
                fj = mannequin_rest_pose_index_;
            } else {
                fi = ((frame_index_ % n) + n) % n;
                fj = (fi + 1) % n;
                ratio = static_cast<float>(inter_frame_ratio_);
            }
            jpov::SkinnedInstanceState inst;
            inst.transform.center = {blue_x, 0.0f, 0.0f};
            inst.transform.up     = {0.0f, 1.0f, 0.0f};
            inst.transform.front  = {0.0f, 0.0f, 1.0f};
            inst.transform.scale  = 1.0f;
            inst.pose_a = fi;
            inst.pose_b = fj;
            inst.ratio  = ratio;
            cmds->DrawMeshWithSkeleton(
                mannequin_mesh_id_, mannequin_skel_id_,
                jpov::PBRMaterial::SolidColorMR(jpov::kColorBlue, /*metallic=*/0.0f,
                                                /*roughness=*/0.45f),
                std::vector<jpov::SkinnedInstanceState>{inst});
        } else if (want_skinned && !glb_skin_ready_) {
            LOG_FIRST_N(WARNING, 1)
                << "kBothSkinned 但真皮网格未装配成功 —— 本帧回落画蓝火柴人";
        }
        if (want_skinned && glb_skin_ready_) {
            // 蓝侧 = glb 真皮网格，走 GPU 蒙皮管线（DrawMeshWithSkeleton）。
            // 双帧插值：{pose_a = floor(frame), pose_b = 下一帧, ratio = 帧内小数}，
            //   由 shader 逐骨在**对偶四元数空间**插值（NLERP，见 skinning_shader.h）
            //   —— 动画因此是连续的，中间帧也不会像矩阵插值那样缩体积。
            {
                const int n = glb_skin_frame_count_;
                CHECK_GT(n, 0) << "glb_skin_ready_ 但 pose 序列为空";
                // 源帧下标 → 目标 pose 下标（逐帧一一对应，越界回绕 = 循环动画）。
                //   ⚠️ rest 模式必须走**独立的 identity 槽**（见注册处注释），
                //   不能拿 frame_index_=-1 去回绕成第 n-1 帧（那会画成"最后一帧动作"）。
                //
                // **instanced 关键**：一批实例**只发一个** SkinnedMeshCommand，
                //   内里 N 个 SkinnedInstanceState（摆放 + pose 选择各异）→ 后端一次
                //   glDrawElementsInstanced 画完。绝不能循环发 N 个命令（那就退回 N 次 draw）。
                const int triple = ViewGlbIsTripleInstanced(view_mode_) ? 3 : 1;
                // 3 个肉人沿世界 x 轴摆开，间距取蓝侧自身包围盒宽 + 一个身位间隙，
                //   使三者互不重叠；整体以 blue_x 为中心对称。
                const float spacing = glb_skin_pair_spacing_m_;
                std::vector<jpov::SkinnedInstanceState> instances;
                instances.reserve(static_cast<size_t>(triple));
                for (int k = 0; k < triple; ++k) {
                    // 相位错开：让三个肉人不同步（看得出生动的“三个人在跳”），
                    //   同时仍共享同一份 pose atlas（meshes/skeleton 都同一份）。
                    //   ⚠️ 错开相位 ≠ 另做一次 draw —— 它只是每个实例的 pose 选择不同。
                    const int phase = (triple > 1) ? (k * (n / triple)) : 0;
                    int fi = 0;
                    int fj = 0;
                    float ratio = 0.0f;
                    if (rest_pose_mode_) {
                        fi = glb_skin_rest_pose_index_;
                        fj = glb_skin_rest_pose_index_;  // 静止：pose_a == pose_b, ratio=0
                    } else {
                        fi = (((frame_index_ + phase) % n) + n) % n;
                        fj = (fi + 1) % n;
                        ratio = static_cast<float>(inter_frame_ratio_);
                    }
                    jpov::SkinnedInstanceState inst;
                    // 第 k 个肉人偏移：(k - (triple-1)/2) * spacing（三者以 blue_x 对称）。
                    const float off =
                        (static_cast<float>(k) - 0.5f * static_cast<float>(triple - 1)) * spacing;
                    inst.transform.center = {blue_x + off, 0.0f, 0.0f};
                    inst.transform.up     = {0.0f, 1.0f, 0.0f};
                    inst.transform.front  = {0.0f, 0.0f, 1.0f};
                    // 只画真皮时：资产的人体系相对源转了 Q_body（本资产 Tripo glb = +89°，
                    //   它的“朝前”是 +X、源是 +Z）—— 不补一拍就是“侧对镜头”。
                    //   这里把整只角色绕自身原点转回 −Q_body，使 --azimuth-deg 的语义与其他
                    //   模式一致（0° = 正面）。
                    //   ⚠️ 只用于 kSkinnedOnly（单角色展示）；并列对比模式不改朝向——
                    //   那里 Q_body 是“资产差异”这一待观察的事实，不该被遮掉。
                    if (ViewGlbIsSkinnedOnly(view_mode_)) {
                        const jpov::Quaternion<float> to_source =
                            retarget_plan_.q_body.Conjugate();
                        inst.transform.up =
                            jpov::RotateVector(to_source, jpov::Vec3f(0.0f, 1.0f, 0.0f));
                        inst.transform.front =
                            jpov::RotateVector(to_source, jpov::Vec3f(0.0f, 0.0f, 1.0f));
                    }
                    inst.transform.scale  = 1.0f;
                    inst.pose_a = fi;
                    inst.pose_b = fj;
                    inst.ratio  = ratio;
                    // 部位粗细：滑条值 → 本实例的组系数（per-instance attribute；两帧插值无关）。
                    inst.thickness_scales[kThicknessGroupLeg] = thickness_leg_;
                    inst.thickness_scales[kThicknessGroupArm] = thickness_arm_;
                    // 部位额外旋转：两个滑条值 → 模型系四元数（per-instance；两帧插值无关）。
                    inst.partial_rotations =
                        MakeGlbPartialRotations(partial_twist_waist_deg_, partial_tilt_head_deg_);
                    instances.push_back(inst);
                }
                cmds->DrawMeshWithSkeleton(glb_skin_mesh_id_, glb_skin_skel_id_,
                                           glb_skin_mat_, instances);
                // 衣服：同一 skeleton_id + 同一 instances（pose/摆放）⇒ 与蓝人逐帧同步。
                //   （instances 按值传入 ⇒ 每次调用各拷一份；蓝人的也是拷贝，不再 move。）
                for (const ClothDrawMesh& cloth : cloths_) {
                    cmds->DrawMeshWithSkeleton(cloth.mesh_id, glb_skin_skel_id_,
                                               cloth.material, instances);
                }
            }
        } else if (show_glb) {
            // 蓝火柴人：常规蓝骨模式，以及「要带皮但网格没装配成功」的回落。
            cmds->DrawObject3D(glb_bone_mesh_,
                               jpov::PBRMaterial::SolidColor(jpov::kColorBlue),
                               /*center*/ {blue_x, 0.0f, 0.0f},
                               /*up*/     {0.0f, 1.0f, 0.0f},
                               /*front*/  {0.0f, 0.0f, 1.0f},
                               /*scale*/  1.0f,
                               /*highlight*/ false,
                               /*picking_id*/ 0);
        }

        // 面板（仅交互窗口）。时间推进放在最后：本帧画的是"推进前"的时刻，
        // 于是 headless 出图时先设 anim_time_seconds_ 再 RunOnce 即得到该时刻的帧。
        if (show_panel_) {
            DrawPanel(input, winfo);
            ui_.End();
            ui_.Emit(cmds);
        }
        AdvancePlayback(1.0 / static_cast<double>(kViewerFps));
    }

    // ── 白盒测试入口（friend FbxViewerPlaybackTest；ForTest 后缀明示用途，非公共 API）──
    void AdvancePlaybackForTest(double dt_seconds) { AdvancePlayback(dt_seconds); }
    void UpdateFramePoseForTest() { UpdateFramePose(); }
    const jpov::SkeletonPose& frame_pose_for_test() const { return frame_pose_; }
    int frame_index_for_test() const { return frame_index_; }
    // 蓝骨驱动（重定向模式）白盒入口，见 fbx_viewer_playback_test.cc 的 TestBlueDrive*。
    const jpov::SkeletonPose& glb_pose_for_test() const { return glb_pose_; }
    const jpov::BodyRetargetPlan& retarget_plan_for_test() const { return retarget_plan_; }
    jpov::SkeletonType& glb_skeleton_for_test() { return glb_skeleton_; }
    jpov::SkeletonType& skeleton_for_test() { return skeleton_; }
    void SetBlueDriveForTest(BlueDrive d) {
        // 测试用：保持“看谁”不变，只把驱动换成 d。
        const bool side_by_side = ViewIsSideBySide(view_mode_);
        if (d == BlueDrive::kNoRetarget) {
            view_mode_ = side_by_side ? ViewMode::kBothNoRetarget : ViewMode::kGlbNoRetarget;
        } else {
            view_mode_ = side_by_side ? ViewMode::kBothRetarget : ViewMode::kGlbRetarget;
        }
    }
    BlueDrive blue_drive_for_test() const { return ViewBlueDrive(view_mode_); }
    void RebuildBindForTest() {
        retarget_plan_ = jpov::BuildBodyRetargetPlan(glb_skeleton_, skeleton_);
    }
    bool has_glb_for_test() const { return has_glb_; }
    // ⚠️ 注入的位姿必须**长度量已是米**（与 loader 产物同一契约）：它绕过 UpdateFramePose，
    //    等价于“把采样结果直接换掉”。注入非零 root_offset 时请用米。
    void SetFramePoseForTest(const jpov::SkeletonPose& p) { frame_pose_ = p; }
    // 直接跑"算蓝骨位姿"那一步（不碰 GL；UpdateGlbBoneMeshIfNeeded 里的纯 CPU 部分）。
    void ComputeGlbPoseForTest() {
        switch (ViewBlueDrive(view_mode_)) {
            case BlueDrive::kNoRetarget:
                TransferPoseByNameNoRetarget(skeleton_, frame_pose_, glb_skeleton_,
                                             &glb_pose_);
                break;
            case BlueDrive::kBodyRetarget:
                jpov::BodyRetargetPose(retarget_plan_, frame_pose_, &glb_pose_);
                break;
        }
    }

private:
    // 单测 friend（白盒回归，见 fbx_viewer_playback_test.cc）。
    friend class FbxViewerPlaybackTest;

    // 本帧位姿（唯一真相）：rest 模式 = identity；动画模式 = 按 anim_time_seconds_ 采样。
    // 取帧结果（帧号）一并记在 frame_index_，供面板显示/测试读取。
    // Pre-condition: skeleton_.bone_count() > 0 且 clip_ 已加载（LoadFbx 保证）。
    void UpdateFramePose() {
        if (rest_pose_mode_) {
            frame_pose_ = jpov::SkeletonPose::Identity(skeleton_.bone_count());
            frame_index_ = kRestFrameIndex;
            inter_frame_ratio_ = 0.0;
            return;
        }
        // 源（红）侧是 CPU 采样 + CPU 插值（火柴人每帧重建几何，没有 GPU 插值的余地）。
        // （长度量已是米 —— loader 在加载边界换算，见 fbx_loader.h「单位铁律」。）
        frame_index_ = jpov::SampleClipPose(clip_, anim_time_seconds_, &frame_pose_);
        // 帧内小数：**给蓝带皮侧的 GPU 双帧插值用**（见 OneIteration 的 kBothSkinned 分支）。
        //   同一时刻的红（CPU 插值）与蓝（GPU 插值）因此落在同一相位上 —— 两边可比。
        //   这里刻意再调 LocateClipFrame 而非自己算：帧网格定位只应有一份真相。
        int fi = 0;
        float frac = 0.0f;
        jpov::LocateClipFrame(clip_, anim_time_seconds_, &fi, &frac);
        CHECK_EQ(fi, frame_index_) << "UpdateFramePose: 两个取帧入口的帧号不一致";
        inter_frame_ratio_ = static_cast<double>(frac);
    }

    // 推进动画时间（"主频"步进 = 1/kViewerFps 秒）。
    //   暂停 → 不推进（面板按下的暂停键让时间停住，画面定格在当前帧）；
    //   rest 模式 → 动画不参与显示，同样不推进（切回动画模式从停住的时刻继续）。
    // Pre-condition: dt_seconds > 0。
    void AdvancePlayback(double dt_seconds) {
        CHECK_GT(dt_seconds, 0.0) << "AdvancePlayback: dt 必须 > 0";
        if (paused_ || rest_pose_mode_) {
            return;
        }
        anim_time_seconds_ += dt_seconds;
    }

    // 位姿变了才重建源（红）mesh；目标（蓝）mesh 同款（但位姿要先直搬过去）。
    // 位姿由 (rest 模式, 动画时刻) 唯一决定，故用它作"是否变化"的键（两份各持一份）。
    void UpdateBoneMeshIfPoseChanged() {
        if (red_drawn_.Matches(rest_pose_mode_, anim_time_seconds_)) {
            return;
        }
        UpdateMesh(bone_mesh_,
                   jpov::BuildBoneMeshInBoneSpace(skeleton_, frame_pose_,
                                                  kBoneRadius));
        red_drawn_ = {true, rest_pose_mode_, anim_time_seconds_};
    }

    // 目标（蓝）mesh：按 view_mode_ 的驱动方式把源位姿搬到 glb 骨架后重建。
    //   kNoRetarget —— 数值直搬（对照组，预期四肢绕错轴）；
    //   kBodyRetarget —— 人体随动系重定向（见 interface/skeleton_retarget.h）。
    // 没 glb / 本帧不看蓝 → 标 key 失效（本帧没算蓝位姿，下次切回蓝模式必须重建）。
    void UpdateGlbBoneMeshIfNeeded() {
        if (!has_glb_ || !ViewShowsGlb(view_mode_)) {
            blue_drawn_.valid = false;
            return;
        }
        const BlueDrive drive = ViewBlueDrive(view_mode_);
        switch (drive) {
            case BlueDrive::kNoRetarget:
                TransferPoseByNameNoRetarget(skeleton_, frame_pose_, glb_skeleton_,
                                             &glb_pose_);
                break;
            case BlueDrive::kBodyRetarget:
                // 整段动画复用同一份 plan（对位表 + 人体随动系 + Q_body 只算一次）。
                jpov::BodyRetargetPose(retarget_plan_, frame_pose_, &glb_pose_);
                break;
        }
        // 键里含驱动模式：切 combo 必须重建（否则会留着上一个模式的 mesh）。
        // 键里含驱动模式：切 combo 必须重建（否则会留着上一个模式的 mesh）。
        if (blue_drawn_.Matches(rest_pose_mode_, anim_time_seconds_, drive)) {
            return;
        }
        UpdateMesh(glb_bone_mesh_,
                   jpov::BuildBoneMeshInBoneSpace(glb_skeleton_, glb_pose_,
                                                  kBoneRadius));
        blue_drawn_ = {true, rest_pose_mode_, anim_time_seconds_, drive};
    }

    // 顶部面板：一行控件（mesh 来源 combo + 暂停按钮 + rest 复选框）+ 一行状态文本。
    // ⚠️ 面板贴**顶部**而非底部（2026-09-14 Danis 定）：`Ui::Combo` 的下拉列表是**向下**
    //    画的（list_top = 框底、高 = 项数×行高），贴底时 3 个选项会伸出屏幕外。
    // ⚠️ 布局用**本帧渲染分辨率（winfo）**而非编译期常量：2D 指令的坐标空间就是当帧
    //    渲染分辨率（editor_app.h 记过这条坑 —— 写死尺寸会在窗口/出图尺寸变化后飘位）。
    void DrawPanel(const jpov::InputSnapshot& input,
                   const jpov::WindowInfo& winfo) {
        const float w = winfo.width;
        const float h = winfo.height;
        jpov::UiTheme theme = jpov::UiTheme::Default(kPanelFontSize);
        theme.font_alias = kViewerFontAlias;
        ui_.Begin(input, theme, w, h, 1000.0f / kViewerFps);

        const float kRowH    = 30.0f;
        const float kButtonW = 120.0f;
        const float kCheckW  = 300.0f;
        const float kComboW  = 320.0f;
        const float kGap     = 16.0f;
        const float kTop     = 16.0f;  // 到屏顶留白
        const float kTextGap = 8.0f;   // 控件行与状态行之间
        const float kTextRow = 26.0f;

        // 两行整体贴顶居中：控件行在最顶（下拉展开才有地方），状态文本行紧随其下。
        // 没传 glb 时不画 combo（没有目标骨架可选，多余的控件只会误导）。
        // ⚠️ 只放**一个** combo：`Ui::Combo` 的展开态是单例，同屏两个会互相
        //    干扰（点第一个展开、第二个立即把它关掉 → “一闪即收”）。
        //    故把“看谁 + 怎么驱动”合并成 ViewMode 一个 combo（见 ViewMode 注释）。
        float ctrl_w = kButtonW + kGap + kCheckW;
        if (has_glb_) {
            ctrl_w += kGap + kComboW;  // 显示/驱动（单个）
        }
        const float ctrl_left = (w - ctrl_w) * 0.5f;
        const float ctrl_top = kTop;
        const float text_top = ctrl_top + kRowH + kTextGap;

        float x = ctrl_left;
        if (has_glb_) {
            // 显示/驱动：看源（红）/ 看目标（蓝）/ 两者并列 × 蓝骨 BodyRetarget / 无重定向
            //（合并成一个 combo，见 ViewMode 注释）。Ui::Combo 的选中值是 int（下标），
            // 这里在边界处与枚举互转。
            int mode = static_cast<int>(view_mode_);
            ui_.Combo("显示/驱动", &mode, ViewModeItems(),
                      jpov::UiRect{{x, ctrl_top}, {kComboW, kRowH}});
            view_mode_ = static_cast<ViewMode>(mode);
            x += kComboW + kGap;
        }
        // 暂停按钮：按下切换暂停态（文案随状态变，一眼看出当前是停是放）。
        if (ui_.Button(paused_ ? "继续播放" : "暂停",
                       jpov::UiRect{{x, ctrl_top}, {kButtonW, kRowH}})) {
            paused_ = !paused_;
        }
        x += kButtonW + kGap;
        // rest 模式复选框：勾上 = 固定 pose=identity，观察骨架 rest（T-pose）形态。
        ui_.Checkbox("固定 rest 位姿(identity)", &rest_pose_mode_,
                     jpov::UiRect{{x, ctrl_top}, {kCheckW, kRowH}});

        // 状态文本：帧号 / 总帧 / 源帧频 / 动画时刻 / 播放态（+ glb 对照信息）。
        char head[192];
        if (rest_pose_mode_) {
            std::snprintf(head, sizeof(head),
                          "rest 模式：pose = identity（%d 骨 T-pose）",
                          skeleton_.bone_count());
        } else {
            std::snprintf(head, sizeof(head),
                          "帧 %d / %zu    fps %.1f    t = %.3f s    %s",
                          frame_index_,
                          clip_.frames.size(),
                          clip_.frames_per_second,
                          anim_time_seconds_,
                          paused_ ? "已暂停" : "播放中");
        }
        // glb 对照信息（仅传了 glb 时）：说清蓝骨是什么、驱动方式、命中多少骨。
        char mode_tag[288] = "";
        if (has_glb_) {
            const char* drive_name =
                (ViewBlueDrive(view_mode_) == BlueDrive::kBodyRetarget) ? "BodyRetarget"
                                                                       : "无重定向";
            if (!ViewShowsGlb(view_mode_)) {
                std::snprintf(mode_tag, sizeof(mode_tag), "  | 蓝：关（只看红）");
            } else if (!ViewIsSideBySide(view_mode_)) {
                std::snprintf(mode_tag, sizeof(mode_tag),
                              "  | 蓝=%s（命中 %d/%d）", drive_name, glb_mapped_bones_,
                              glb_skeleton_.bone_count());
            } else {
                std::snprintf(mode_tag, sizeof(mode_tag),
                              "  | 红=fbx 源，蓝=glb %s（命中 %d/%d）", drive_name,
                              glb_mapped_bones_, glb_skeleton_.bone_count());
            }
            // BodyRetarget 下额外报“蓝骨朝向差（保留）”：Q_body 让蓝骨保持自己的 bind 朝向。
            if (ViewBlueDrive(view_mode_) == BlueDrive::kBodyRetarget && ViewShowsGlb(view_mode_)) {
                std::snprintf(mode_tag + std::strlen(mode_tag),
                              sizeof(mode_tag) - std::strlen(mode_tag),
                              "  Q_body %.0f°", retarget_plan_.q_body_angle_deg);
            }
        }
        const std::string line = std::string(head) + mode_tag;
        ui_.Text(line.c_str(), jpov::UiRect{{ctrl_left, text_top},
                                            {w - 2.0f * ctrl_left, kTextRow}});

        // 滑条区从状态行下方开始；粗细与额外旋转两组滑条**上下堆叠**（都有时各自占一行）。
        const float kSliderW = 0.5f * w;
        const float kSliderLeft = (w - kSliderW) * 0.5f;
        float slider_y = text_top + kTextRow + kGap;

        // 部位粗细滑条（仅 kSkinnedThickness 模式）：值直接写进每实例的 thickness_scales。
        //   0.3~2.0（1.0 = 原样）；两位小数便于看出 1.00 这个"原样"刻度。
        if (has_glb_ && ViewShowsThicknessSliders(view_mode_)) {
            ui_.SliderFloat("腿粗细 (组0)", &thickness_leg_,
                            jpov::UiRect{{kSliderLeft, slider_y}, {kSliderW, kRowH}},
                            kThicknessScaleMin, kThicknessScaleMax, /*decimal_places*/2);
            ui_.SliderFloat("手臂粗细 (组1)", &thickness_arm_,
                            jpov::UiRect{{kSliderLeft, slider_y + kRowH + kGap},
                                         {kSliderW, kRowH}},
                            kThicknessScaleMin, kThicknessScaleMax, /*decimal_places*/2);
            slider_y += 2.0f * (kRowH + kGap);
        }

        // 部位额外旋转滑条（扭腰 / 仰头）：任意"蓝带皮"模式下显示，值 → 每实例
        //   partial_rotations（模型系四元数）。TPose（rest）下也生效，便于核对旋转方向。
        //   0° = 不转（默认，逐字节零回归）。
        if (has_glb_ && ViewShowsPartialRotationSliders(view_mode_)) {
            ui_.SliderFloat("扭腰 (通道0 ±90°)", &partial_twist_waist_deg_,
                            jpov::UiRect{{kSliderLeft, slider_y}, {kSliderW, kRowH}},
                            -kPartialTwistMaxDeg, kPartialTwistMaxDeg, /*decimal_places*/1);
            ui_.SliderFloat("仰头 (通道1 ±30°)", &partial_tilt_head_deg_,
                            jpov::UiRect{{kSliderLeft, slider_y + kRowH + kGap},
                                         {kSliderW, kRowH}},
                            -kPartialTiltMaxDeg, kPartialTiltMaxDeg, /*decimal_places*/1);
        }
    }

    // 文本测量回调 → JPOV::MeasureTextWidth（空别名 = 首个注册字体，同查看器接线）。
    static float ViewerTextWidth(const char* text, float font_size,
                                 const char* /*font_alias*/, void* userdata) {
        FbxViewerApp* app = static_cast<FbxViewerApp*>(userdata);
        return app->MeasureTextWidth(/*alias=*/std::string(),
                                     /*text=*/text ? text : "", font_size);
    }

    // rest 模式下"没有取帧"的哨兵帧号（面板据此不显示帧号）。
    static constexpr int kRestFrameIndex = -1;

    // 「已按哪个位姿建过 mesh」的键（位姿只由 (rest 模式, 动画时刻) 决定）。
    // 红/蓝两个 mesh 各持一份：各自记"我按哪个键建过"。
    // ⚠️ 蓝的键还要含 **驱动模式**（ViewBlueDrive）：切 combo 必须重建（否则留着旧模式的 mesh）。
    struct DrawnPoseKey {
        bool valid = false;  // 是否已建过
        bool rest  = false;  // 建时的 rest 模式
        double time = 0.0;   // 建时的动画时刻
        BlueDrive drive = BlueDrive::kBodyRetarget;  // 建时的蓝骨驱动（红骨不用，恒为默认）
        bool Matches(bool rest_mode, double t) const {
            return valid && rest == rest_mode && time == t;
        }
        bool Matches(bool rest_mode, double t, BlueDrive d) const {
            return valid && rest == rest_mode && time == t && drive == d;
        }
    };

    bool show_panel_ = true;          // 是否画面板/消费输入（headless 出图为 false）
    jpov::SkeletonPose frame_pose_;    // 本帧源位姿（UpdateFramePose 写入）
    jpov::SkeletonPose glb_pose_;      // 目标位姿（按 view_mode_ 的驱动算，UpdateGlbBoneMeshIfNeeded 写入）
    // BodyRetarget 的 plan（对位表 + 两侧人体随动系 + Q_body + Rb 表）：装配 glb 时建一次，
    // 之后**每帧复用**（不重复做骨名哈希与人体随动系估计）。
    jpov::BodyRetargetPlan retarget_plan_;
    int frame_index_ = kRestFrameIndex;  // 本帧采样到的源帧下标
    // 帧内小数 [0,1)：本帧时刻落在 frame_index_ 与下一帧之间的位置。蓝带皮侧用它做
    //   GPU 双帧插值的 ratio（pose_a = frame_index_, pose_b = frame_index_+1）。
    double inter_frame_ratio_ = 0.0;
    float camera_target_height_ = 0.0f;  // 相机注视高度（按骨架包围盒算，见 FitInitialView）
    // rest 火柴人 mesh 的包围盒（装配时算）：初始机位适配 + 「两者并列」摆位用。
    Bounds fbx_bounds_{};
    Bounds glb_bounds_{};
    // 「两者并列」摆放用：两骨人 rest 包围盒中心的 x 与对称间距（LoadFbx/LoadGltf 算）。
    float fbx_center_x_ = 0.0f;
    float glb_center_x_ = 0.0f;
    float pair_sep_m_ = 0.0f;

    DrawnPoseKey red_drawn_;   // 源（红）mesh 已按哪个键建过
    DrawnPoseKey blue_drawn_;  // 目标（蓝）mesh 已按哪个键建过

    // 初始机位：按**当前模式下真正会被画出来的东西**的包围盒自适应距离
    // （同查看器用 FitRadius 的做法），注视高度取包围盒中高（约胸口）。
    // 两者并列时按「最宽」适配：切 mesh 来源时相机**不跳**，且任何模式都不裁切。
    // 只画一侧的模式（kFbxOnly / kMannequinOnly / kSkinnedOnly）只按那一侧适配，
    //   否则画面里一半是空的（另一侧其实没画）。
    void FitInitialView() {
        // 与 OneIteration 的“画谁 / 怎么摆”保持同一套判断（两端分叉 = 机位与画面错位）。
        const bool show_mannequin = mannequin_ready_ && ViewUsesMannequin(view_mode_);
        const bool show_fbx =
            (has_glb_ || show_mannequin) ? ViewShowsFbx(view_mode_) : true;
        const bool show_blue = has_glb_ && ViewShowsGlb(view_mode_) && !show_mannequin;
        const bool side_by_side =
            (has_glb_ || show_mannequin) && ViewIsSideBySide(view_mode_);
        const float pair_sep = show_mannequin ? mannequin_pair_sep_m_ : pair_sep_m_;
        const float red_x = side_by_side ? (-0.5f * pair_sep - fbx_center_x_) : 0.0f;
        const float blue_center_x = show_mannequin ? mannequin_center_x_ : glb_center_x_;
        const float blue_x = side_by_side ? (0.5f * pair_sep - blue_center_x) : 0.0f;
        float bmin[3] = {0.0f, 0.0f, 0.0f};
        float bmax[3] = {0.0f, 0.0f, 0.0f};
        bool have_box = false;
        if (show_fbx) {
            bmin[0] = fbx_bounds_.min.x() + red_x;
            bmin[1] = fbx_bounds_.min.y();
            bmin[2] = fbx_bounds_.min.z();
            bmax[0] = fbx_bounds_.max.x() + red_x;
            bmax[1] = fbx_bounds_.max.y();
            bmax[2] = fbx_bounds_.max.z();
            have_box = true;
        }
        if (show_mannequin) {
            const float mx = blue_x;
            bmin[0] = mannequin_bounds_.min.x() + mx;
            bmin[1] = mannequin_bounds_.min.y();
            bmin[2] = mannequin_bounds_.min.z();
            bmax[0] = mannequin_bounds_.max.x() + mx;
            bmax[1] = mannequin_bounds_.max.y();
            bmax[2] = mannequin_bounds_.max.z();
            have_box = true;
        }
        if (show_blue) {
            // 蓝侧可能画火柴人（骨杆）或真皮网格（kBothSkinned）—— 两者包围盒不同，
            //   取 `glb_bounds_`（火柴人）与 `glb_skin_bounds_`（真皮，若已装配）的并集，
            //   这样切模式时相机**不跳**，且两种蓝侧形态都不裁切。
            const Bounds& gb = glb_skin_ready_ ? glb_skin_bounds_ : glb_bounds_;
            // kFbxBones3Skinned：蓝侧是 **3 个**instanced 肉人，横向铺开。相机适配
            //   必须按 3 个的整体跨度算（否则两侧肉人被裁切）—— 对称布局下总跨度
            //   = 2 * spacing（最左到最右），中心在 blue_x。
            const float blue_half_span =
                ViewGlbIsTripleInstanced(view_mode_)
                    ? std::max(glb_skin_pair_spacing_m_, 0.1f)
                    : 0.0f;
            if (have_box) {
                bmin[0] = std::min(bmin[0], gb.min.x() + blue_x - blue_half_span);
                bmin[1] = std::min(bmin[1], gb.min.y());
                bmin[2] = std::min(bmin[2], gb.min.z());
                bmax[0] = std::max(bmax[0], gb.max.x() + blue_x + blue_half_span);
                bmax[1] = std::max(bmax[1], gb.max.y());
                bmax[2] = std::max(bmax[2], gb.max.z());
            } else {
                bmin[0] = gb.min.x() + blue_x - blue_half_span;
                bmin[1] = gb.min.y();
                bmin[2] = gb.min.z();
                bmax[0] = gb.max.x() + blue_x + blue_half_span;
                bmax[1] = gb.max.y();
                bmax[2] = gb.max.z();
            }
        }
        view_ = jpov_viewer::DefaultView();
        view_.R = jpov_viewer::ViewConfig::FitRadius(bmin, bmax, /*fov_deg*/ 60.0);
        camera_target_height_ = 0.5f * (bmin[1] + bmax[1]);
        LOG(INFO) << "初始机位: 包围盒 x[" << bmin[0] << "," << bmax[0] << "] y["
                  << bmin[1] << "," << bmax[1] << "] 初始 R=" << view_.R;
    }

    jpov::Ui ui_;  // 跨帧持有（复选框/按钮/combo 内部状态记忆）
};

// ── LoadFbx 实现（放类外，避免头文件里塞大段实现；仅本头文件的唯一实现点）──

inline bool FbxViewerApp::LoadFbx(const std::string& path) {
    if (!jpov::LoadFbxSkeleton(path, &skeleton_)) {
        LOG(ERROR) << "LoadFbx: 读骨架失败: " << path;
        return false;
    }
    if (!jpov::LoadFbxAnimation(path, &clip_)) {
        LOG(ERROR) << "LoadFbx: 读动画失败（观察器需要带动画的 FBX）: " << path;
        return false;
    }
    // 两个 loader 入口必须给出同一种骨架（同骨序）：动画帧的 joint_rotation 是按
    // clip_.skeleton 的下标排的，若与 skeleton_ 不同源就会静默错位（把 A 骨的旋转
    // 套到 B 骨上），这里直接挡住。
    CHECK_EQ(clip_.skeleton.joints.size(), skeleton_.joints.size())
        << "LoadFbx: 两个 loader 入口的骨数不一致（动画帧与骨架会错位）: "
        << clip_.skeleton.joints.size() << " vs " << skeleton_.joints.size();
    for (size_t i = 0; i < skeleton_.joints.size(); ++i) {
        CHECK_EQ(clip_.skeleton.joints[i].name, skeleton_.joints[i].name)
            << "LoadFbx: joint[" << i << "] 骨名不一致（两个 loader 的收集顺序分叉）";
    }

    // 地面板：扁 box，顶面落在 y=0。
    ground_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(
        /*front_half_width*/ kGroundHalfSize,
        /*up_half_width*/    kGroundHalfThickness,
        /*left_half_width*/  kGroundHalfSize));

    // 火柴人：先按 identity（rest/T-pose）注册一次，之后每帧按位姿 UpdateMesh。
    const jpov::MeshData rest_mesh = jpov::BuildBoneMeshInBoneSpace(
        skeleton_,
        jpov::SkeletonPose::Identity(skeleton_.bone_count()), kBoneRadius);
    CHECK(!rest_mesh.positions.empty())
        << "LoadFbx: 火柴人 mesh 为空（骨架所有骨长均为 0？）—— 无法定机位";
    bone_mesh_ = RegisterMesh(rest_mesh);

    // 初始机位：按 rest 火柴人的包围盒自适应距离（见 FitInitialView）；此时还没 glb，
    // 若之后传了 glb，LoadGltf 会带着并列摆放再适配一次。
    fbx_bounds_ = ComputeMeshBounds(rest_mesh);
    fbx_center_x_ = fbx_bounds_.CenterX();
    pair_sep_m_ = 0.5f * fbx_bounds_.SizeX() + kPairGapMeters;  // 单骨人时的占位值

    // 程序化蓝人模特：与源骨架同源，直接吃 clip_ 的局部旋转（同名骨逐帧裸拷）。
    //   高度取 rest 火柴人的骨高（≈1.6m）；半径按 1.75m 成人比例缩放。
    {
        const float bone_height = std::max(0.5f, fbx_bounds_.max.y() - fbx_bounds_.min.y());
        mannequin_skeleton_ = jpov::Mixamo23Skeleton(bone_height);
        const float radius_scale = bone_height / 1.75f;
        const jpov::MeshData man_mesh =
            jpov::BuildMannequinMeshInBoneSpace(mannequin_skeleton_, radius_scale);
        CHECK(!man_mesh.positions.empty()) << "蓝人模特网格为空";
        mannequin_mesh_id_ = RegisterMesh(man_mesh);
        mannequin_bounds_ = ComputeMeshBounds(man_mesh);
        mannequin_center_x_ = mannequin_bounds_.CenterX();

        // 源骨架骨名 -> index；把每帧局部旋转按骨名搬到 Mixamo23（未命中骨留 identity）。
        std::unordered_map<std::string, int> src_by_name;
        for (size_t i = 0; i < skeleton_.joints.size(); ++i) {
            if (!skeleton_.joints[i].name.empty()) {
                src_by_name.emplace(skeleton_.joints[i].name, static_cast<int>(i));
            }
        }
        const int target_bones = mannequin_skeleton_.bone_count();
        mannequin_poses_.clear();
        mannequin_poses_.reserve(clip_.frames.size() + 1);
        for (const jpov::SkeletonPose& src : clip_.frames) {
            jpov::SkeletonPose dst = jpov::SkeletonPose::Identity(target_bones);
            for (int j = 0; j < target_bones; ++j) {
                const std::string& name = mannequin_skeleton_.joints[static_cast<size_t>(j)].name;
                if (name.empty()) {
                    continue;
                }
                const auto it = src_by_name.find(name);
                if (it != src_by_name.end() &&
                    it->second < static_cast<int>(src.joint_rotation.size())) {
                    dst.joint_rotation[static_cast<size_t>(j)] =
                        src.joint_rotation[static_cast<size_t>(it->second)];
                }
            }
            // 源根（Hips）的 root-motion 直接搬到目标根（Root）：两者都是「模型系平移」。
            dst.root_offset = src.root_offset;
            mannequin_poses_.push_back(std::move(dst));
        }
        mannequin_rest_pose_index_ = static_cast<int>(mannequin_poses_.size());
        mannequin_poses_.push_back(jpov::SkeletonPose::Identity(target_bones));
        {
            const int pose_count = static_cast<int>(mannequin_poses_.size());
            mannequin_skel_id_ =
                RegisterUnfilledSkeletonManager(mannequin_skeleton_, pose_count);
            const int slice_count = jpov::SkeletonUploadSliceCount(
                mannequin_skeleton_.bone_count(), pose_count);
            for (int i = 0; i < slice_count; ++i) {
                FillSkeletonManagerSlice(mannequin_skel_id_, i, mannequin_poses_);
            }
        }
        mannequin_ready_ = true;

        // 没给 glb 时，并列间距按「红骨人 + 蓝模特」算，保证 kBothMannequin 也能对称摆放。
        mannequin_pair_sep_m_ =
            0.5f * (fbx_bounds_.SizeX() + mannequin_bounds_.SizeX()) + kPairGapMeters;
        pair_sep_m_ = mannequin_pair_sep_m_;
        LOG(INFO) << "蓝人模特装配完成: bones=" << target_bones
                  << " mesh_id=" << mannequin_mesh_id_
                  << " skeleton_id=" << mannequin_skel_id_
                  << " 高=" << bone_height << "m";
    }
    FitInitialView();

    LOG(INFO) << "FBX 观察器装配完成: bones=" << skeleton_.bone_count()
              << " frames=" << clip_.frames.size()
              << " fps=" << clip_.frames_per_second
              << " 包围盒 y[" << fbx_bounds_.min.y() << "," << fbx_bounds_.max.y()
              << "]"
              << " 初始 R=" << view_.R;
    return true;
}

inline bool FbxViewerApp::LoadGlbSkeleton(const std::string& path) {
    CHECK(!skeleton_.joints.empty())
        << "LoadGlbSkeleton: 请先调 LoadFbx（目标骨架的骨名命中数依赖源骨架）";

    // glb 可能带多个 skin：取第一个（单骨架资产是常态；需要挑时另开参数）。
    std::vector<jpov::SkeletonType> skins;
    if (!jpov::LoadGltfSkeleton(path, &skins) || skins.empty()) {
        LOG(ERROR) << "LoadGlbSkeleton: 读骨架失败或无 skin: " << path;
        return false;
    }
    glb_skeleton_ = skins[0];
    glb_skeleton_.Validate();

    // 蓝 mesh：glb 骨架按 identity（其 rest/T-pose）注册一次，之后每帧按直搬位姿 UpdateMesh。
    const jpov::MeshData rest_mesh = jpov::BuildBoneMeshInBoneSpace(
        glb_skeleton_,
        jpov::SkeletonPose::Identity(glb_skeleton_.bone_count()), kBoneRadius);
    CHECK(!rest_mesh.positions.empty())
        << "LoadGlbSkeleton: glb 火柴人 mesh 为空（骨架所有骨长均为 0？）";
    glb_bone_mesh_ = RegisterMesh(rest_mesh);
    glb_bounds_ = ComputeMeshBounds(rest_mesh);
    glb_center_x_ = glb_bounds_.CenterX();

    // 骨名命中数（面板显示）：用**重定向 plan 的对位表**（与 BodyRetarget 同一真相，不另算）。
    retarget_plan_ = jpov::BuildBodyRetargetPlan(glb_skeleton_, skeleton_);
    glb_mapped_bones_ = retarget_plan_.matched_bone_count;
    LOG(INFO) << "BodyRetarget plan: 骨名命中=" << retarget_plan_.matched_bone_count << "/"
              << retarget_plan_.target_bone_count << "  Q_body="
              << retarget_plan_.q_body_angle_deg << "°"
              << "  源人体系 yaw=" << retarget_plan_.source_frame.yaw_deg << "°"
              << "  目标人体系 yaw=" << retarget_plan_.target_frame.yaw_deg << "°";

    // ── 蓝侧带皮网格：真皮 mesh + 材质 + 逐帧重定向后的 pose 序列（SkeletonManager）──
    // 一次装配全部搞定，播放期零 CPU 蒙皮（GPU 端查 atlas 双帧插值）。
    {
        // 1) 真皮网格 + 材质（走 JPOV::LoadGltf，直接拿到 mesh_id + PBRMaterial）。
        jpov::GltfObject skin_obj = LoadGltf(path);
        if (!skin_obj.empty()) {
            CHECK(!skin_obj.primitives.empty());
            glb_skin_mesh_id_ = skin_obj.primitives[0].mesh_id;
            glb_skin_mat_ = skin_obj.primitives[0].material;
            CHECK_NE(glb_skin_mesh_id_, 0u)
                << "LoadGlbSkeleton: glb 真皮网格句柄为 0（加载失败）";
            // ⚠️ LoadGltf 的 mesh 必须带 joints/weights，否则画出来是静止的 rest 网格
            //   （蒙皮 VS 读 loc3/4；无骨骼通道时那两路是常量 0 → 顶点全塌到原点）。
            //   这里用 CPU 侧再读一遍原始网格：既做骨骼通道断言，也顺便量真皮包围盒
            //   （GPU 侧不保留 CPU 几何，见 mesh_manager.h）。
            {
                jpov::MeshData probe;
                jpov::GltfMaterialInfo probe_mat;
                CHECK(jpov::LoadGltf(path, &probe, &probe_mat))
                    << "LoadGlbSkeleton: 无法读取原始网格做骨骼通道断言: " << path;
                CHECK(jpov::MeshHasFlag(probe.flags, jpov::MeshVertexFlags::kJoints))
                    << "LoadGlbSkeleton: " << path
                    << " 的第一个 primitive 不带骨骼蒙皮通道（JOINTS/WEIGHTS）——"
                       "无法走 GPU 蒙皮管线";
                glb_skin_bounds_ = ComputeMeshBounds(probe);
            }

            // 2) 逐帧把 FBX 动画重定向到 glb 骨架，凑成 pose 序列。
            //    ⚠️ 这里**用帧精确**采样（LocateClipFrame 只定位、不插值），因为插值由
            //    蒙皮 VS 承担（见 animation_sampler.h 的 LocateClipFrame 注释）—— 若在
            //    CPU 先插一遍再上传，GPU 会再插一次 = 双重插值，运动被压平。
            //    ⚠️ 直接遍历 clip_.frames（帧数组本身）,**不要**用 k/fps 反推时刻再采样 ——
            //    k/fps 有浮点误差（实测 123/30 = 122.99999999999999 → floor 得 122），
            //    会造成「我以为是第 k 帧，采样器却给了第 k-1 帧」的静默错位（血泪）。
            //    这里逐帧裸拷 joint_rotation（帧精确），重定向后直接入 atlas。
            const int nframes = static_cast<int>(clip_.frames.size());
            CHECK_GT(nframes, 0) << "LoadGlbSkeleton: 源动画没有帧";
            glb_skin_poses_.clear();
            glb_skin_poses_.reserve(static_cast<size_t>(nframes) + 1);
            for (int k = 0; k < nframes; ++k) {
                // 裸拷 clip_ 帧：长度量已是米（loader 边界换算），与米制 plan 同尺度。
                jpov::SkeletonPose src_pose = clip_.frames[static_cast<size_t>(k)];
                jpov::SkeletonPose target(glb_skeleton_.bone_count());
                jpov::BodyRetargetPose(retarget_plan_, src_pose, &target);
                glb_skin_poses_.push_back(std::move(target));
            }
            // 末尾追加一槽 **identity pose**（全骨恒等 = 骨架自己的 rest / T-pose）。
            //   ⚠️ 必须单独占一槽：`glb_skin_poses_[0]` 是源动画**第 0 帧**（人体已摆姿势），
            //   不是 rest。rest 模式若直接指到它，蓝带皮会停在"最后一帧/第一帧动作"上，
            //   而蓝骨人（走 glb_pose_=identity）却是标准 T-pose —— 两边对不上（血泪）。
            glb_skin_rest_pose_index_ = nframes;
            glb_skin_poses_.push_back(
                jpov::SkeletonPose::Identity(glb_skeleton_.bone_count()));
            // 部位粗细：把「腿 / 手臂」两组（骨名 → index）作为骨架级配置交给 SkeletonManager
            //   （校验 + 绑定表纹理都在它内部完成）；本工具只负责滑条值 → 实例系数。
            {
                const int pose_count = static_cast<int>(glb_skin_poses_.size());
                glb_skin_skel_id_ = RegisterUnfilledSkeletonManager(
                    glb_skeleton_, pose_count, MakeGlbThicknessConfig(glb_skeleton_),
                    MakeGlbPartialRotationConfig(glb_skeleton_));
                const int slice_count = jpov::SkeletonUploadSliceCount(
                    glb_skeleton_.bone_count(), pose_count);
                for (int i = 0; i < slice_count; ++i) {
                    FillSkeletonManagerSlice(glb_skin_skel_id_, i, glb_skin_poses_);
                }
            }
            glb_skin_frame_count_ = nframes;
            glb_skin_ready_ = true;
            LOG(INFO) << "蓝侧带皮网格装配完成: mesh_id=" << glb_skin_mesh_id_
                      << " skeleton_id=" << glb_skin_skel_id_
                      << " 重定向帧数=" << nframes;
        } else {
            LOG(ERROR) << "LoadGlbSkeleton: 读真皮网格失败（火柴人对照仍可用）: " << path;
        }
    }

    // 传了 glb 就是想对比：默认「两者并列」，并把间距按两骨人宽度算好（对称于 x=0）。
    has_glb_ = true;
    pair_sep_m_ =
        0.5f * (fbx_bounds_.SizeX() + glb_bounds_.SizeX()) + kPairGapMeters;
    // 3 个 instanced 肉人的**实例间距**（kFbxBones3Skinned 模式用）：真皮 mesh 的 rest
    //   宽度 + 一个身位间隙（与 pair_sep 同一套思路，但这个是**实例之间**的间距）。
    //   真皮未装配时回落到火柴人包围盒宽。
    {
        const float blue_w = glb_skin_ready_ ? glb_skin_bounds_.SizeX()
                                             : glb_bounds_.SizeX();
        glb_skin_pair_spacing_m_ = blue_w + kPairGapMeters;
    }
    view_mode_ = ViewMode::kBothRetarget;
    FitInitialView();

    LOG(INFO) << "glb 目标骨架装配完成: " << path
              << " bones=" << glb_skeleton_.bone_count()
              << " 骨名命中=" << glb_mapped_bones_ << "/" << glb_skeleton_.bone_count()
              << " 并列间距=" << pair_sep_m_ << "m"
              << " 3-instance 间距=" << glb_skin_pair_spacing_m_ << "m";
    return true;
}

inline int FbxViewerApp::LoadCloths(const std::string& path) {
    CHECK(glb_skin_ready_)
        << "LoadCloths: 请先成功装配蓝侧真皮骨架（LoadGlbSkeleton）";

    // 解析目标：目录（取其中所有 .glb/.gltf，按名排序）或单文件。
    namespace fs = std::filesystem;
    std::vector<std::string> files;
    std::error_code ec;
    if (fs::is_directory(path, ec)) {
        for (const fs::directory_entry& de : fs::directory_iterator(path, ec)) {
            if (!de.is_regular_file()) {
                continue;
            }
            const std::string ext = de.path().extension().string();
            if (ext == ".glb" || ext == ".gltf") {
                files.push_back(de.path().string());
            }
        }
        std::sort(files.begin(), files.end());  // 确定顺序（目录遍历不保证序）
    } else {
        files.push_back(path);
    }
    if (files.empty()) {
        LOG(WARNING) << "LoadCloths: 未找到任何 .glb/.gltf: " << path;
        return 0;
    }

    int added = 0;
    for (const std::string& file : files) {
        // ① CPU 侧先验：必须带骨骼蒙皮通道。
        jpov::MeshData probe;
        jpov::GltfMaterialInfo probe_mat;
        if (!jpov::LoadGltf(file, &probe, &probe_mat)) {
            LOG(ERROR) << "LoadCloths: 读取失败，跳过: " << file;
            continue;
        }
        if (!jpov::MeshHasFlag(probe.flags, jpov::MeshVertexFlags::kJoints)) {
            LOG(ERROR) << "LoadCloths: 无骨骼蒙皮通道（JOINTS/WEIGHTS），跳过: " << file;
            continue;
        }
        // ② 骨序必须与蓝骨一致（骨数 + 逐骨名）：否则 joint 索引语义错位。
        std::vector<jpov::SkeletonType> skins;
        if (!jpov::LoadGltfSkeleton(file, &skins) || skins.empty()) {
            LOG(ERROR) << "LoadCloths: 无 skin，跳过: " << file;
            continue;
        }
        if (skins[0].bone_count() != glb_skeleton_.bone_count()) {
            LOG(ERROR) << "LoadCloths: 骨数不符（" << skins[0].bone_count() << " vs "
                       << glb_skeleton_.bone_count() << "），跳过: " << file;
            continue;
        }
        bool names_ok = true;
        for (int i = 0; i < glb_skeleton_.bone_count(); ++i) {
            if (skins[0].joints[i].name != glb_skeleton_.joints[i].name) {
                LOG(ERROR) << "LoadCloths: 骨名不符 @" << i << "（"
                           << skins[0].joints[i].name << " vs "
                           << glb_skeleton_.joints[i].name << "），跳过: " << file;
                names_ok = false;
                break;
            }
        }
        if (!names_ok) {
            continue;
        }

        // ③ 上传 GPU 网格与材质；每个 primitive 一个可蒙皮绘制项。
        jpov::GltfObject obj = LoadGltf(file);
        if (obj.empty()) {
            LOG(ERROR) << "LoadCloths: GPU 上传失败或无 primitive，跳过: " << file;
            continue;
        }
        for (const jpov::GltfPrimitive& prim : obj.primitives) {
            CHECK_NE(prim.mesh_id, 0u);
            cloths_.push_back(ClothDrawMesh{prim.mesh_id, prim.material});
            ++added;
        }
        LOG(INFO) << "LoadCloths: 挂载 " << file << "（" << obj.primitives.size()
                  << " primitives）";
    }
    LOG(INFO) << "LoadCloths: 共挂载 " << added << " 个衣服 primitive（扫到 "
              << files.size() << " 个文件）";
    return added;
}

}  // namespace jpov_fbx_viewer

#endif  // JPOV_DEMO_FBX_VIEWER_FBX_VIEWER_APP_H_
