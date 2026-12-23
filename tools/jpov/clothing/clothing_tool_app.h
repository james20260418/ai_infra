// JPOV 穿衣工具 — 渲染核心 App（可视化框架 + 软体仿真）
//
// 与 jpov_soft_mesh_viewer / jpov_model_editor 是**姊妹工具**（同款渲染核心骨架：
// 场景静态资源 + 交互面板宿主 + 唯一 OneIteration 渲染体），职责聚焦：把「一件人体
// reference」与「一件衣服模型」加载进同一场景显示，并让衣服**被软体仿真器驱动**
// （重力 + 顶点间弹簧力场 + 地面投影），为后续「衣服贴合人体」的穿衣管线提供底座。
//
// 能力演进：
//   - M0（2026-09-27）：加载 + 显示。
//   - 2026-09-29：后台建图（最近邻三角形）+ 左上角 x/y/z 粗调。
//   - 2026-09-30：完整变换调节（平移 / 旋转 / 缩放；一律直接改衣服 mesh 顶点）+ 保存 glb。
//   - 2026-10-01（本 PR，Step 1）：**纳入软体仿真器**——
//       ① 衣服几何被 soft_mesh_simulator::Simulator 驱动（每 primitive 一个仿真器）；
//       ② 右上角面板控制动力学系数（重力 g / 总质量 M / 力系数 F / 衰减 k）；
//       ③ 「暂停 / 继续」与「重置衣服」两个按钮（重置回到**启动时**的原始几何）；
//       ④ 删除「绝对平移」输入框——平移 / 旋转 / 缩放改为**即时作用于仿真器状态**
//          （见 Simulator::ApplyTranslation/ApplyRotation/ApplyScaling）：仿真进行中也能调，
//          不中断（位置与绑定姿态同步变换；速度只随旋转转动）。
//       ⑤ Step 2：**人体排斥**（glb_repulsion 设计）——右上角开关 + buffer(0~0.1m，默认 0.01)；
//          衣服被人体顶开、不穿模。另加全局「速度上限」兑底（低质量数值失稳）。
//   - 2026-10-02：人体排斥强化——① 逃逸改用「入射线段二分」（新穿入按 [x(t),x(t+dt)]
//       二分 10 轮取边界点；仿真前已在体内则用旧投影）；② buffer 重新启用（作为“带 buffer 的
//       体内判定”）；③ 新增切向速度保留系数（默认 1.0）；④ 关联图连通性修复；
//       ⑤ 修「重置未能真正重置」（Reset 改用独立启动快照 startup_positions_）。
//   - 2026-10-05：① 蒙皮修复「缝合开裂」——位置重合的重复顶点（导出器在 UV/材质缝合处拆开的）
//       先在权重图上焊接成组（生长/平滑前），缝合两侧权重逐位一致，消除撕裂。焊接阈值做成可配
//       「焊接容差(mm)」（面板输入框，0~10mm，默认 5，0 = 关闭）。② 蒙皮升级为**种子生长**：
//       距离身体 <=「种子半径 seed_eps(mm)」的顶点为种子（权重冻结为直接投影权重），离体顶点
//       由种子冻结的调和扩散生长补出；面板新增「种子半径(mm)」（默认 10）与「权重生长」勾选。
//   - 2026-10-06：焊接判据新增**相对局部边长**模式（面板勾选「焊接用相对局部边长」）——
//       与「绝对距离(mm)」并列：判据是「相距 < 比例 × 局部边长」，与模型缩放 / 局部密度
//       均无关，拉伸后无需重调（详见 weight_transfer.h 的 WeldMode）。
//   - 2026-10-07（本 PR）：**随机摆动测试**——用**真骨架蒙皮**驱动参考人体做程序化随机动作
//       （见 random_pose_driver.h；不导入外部动画 ⇒ **无需重定向**），蒙皮过的衣服绑到
//       **同一骨架实例**后逐帧跟随（零新增同步逻辑）。左下角面板（贴底左）：启用勾选 +
//       播放/暂停 + 「主轴」相位（播放时自动推进、暂停时可拖动查看任意时刻动作）+ 关节幅度
//       + **随机种子输入框**（0~65535，换种子 = 换一套随机动作）。
//       「衣服没蒙皮则不用动」：衣服未蒙皮时该动作不带动衣服（保持静止）。
//   - 2026-10-08：**关联距离 d 旋钮**——右上仿真面板新增「关联距离 d (m)」滑条
//       （0.005~1 m，默认 0.1）+ CLI `--bind_distance`。d 是仿真点的「缝合」半径（关联邻居
//       表 + 长边加密阈值）；此前它硬编码为 kDefaultBindDistance，无旋钮（姊妹 soft_mesh_viewer
//       早有该滑条）。拖它 → 从**启动几何**重建仿真点集合（几何回启动姿态、仿真暂停）。
//   - 2026-10-09：**补洞（推进法）面板**——底部中间新增「执行补洞」按钮 + 细分/平滑
//       勾选 + 「最大洞周长 (m)」滑条（+ CLI `--hole_fill`/`--hole_perimeter`）。补洞在**建仿真器
//       （关联邻居表）之前**跑（"关联前先补洞"），把网格破洞/裂缝补上（见 mesh_hole_fill.h）。
//   - 2026-10-09（本 PR）：**3D 画笔（选区）+ 中键纵向 pan**——顶部中间「3D 画笔」面板
//       （激活/结束按钮 + 「画笔半径 (px)」滑条 5~200，默认 100）。画笔**激活态**下才有「选区」
//       概念：鼠标周围画淡黄半透明圆表示尺寸，左键非 UI 区涂抹把靠近鼠标射线的衣服顶点选入
//       选区（淡黄 2px 方块标记）；ESC / 再点按钮结束并清空选区（见 brush_tool.h /
//       camera_projection.h）。中键纵向 drag pan 相机注视点（半屏 = 1m，见 VerticalPanDeltaY）。
//   - 2026-10-09（本 PR）：**base color alpha 归一 + 选区变换**——
//       ① 右下蒙皮面板新增「base color alpha 归一」按钮：把 base color 贴图 alpha 置 1
//          （不透明），修补透明/镂空贴图的破洞；画笔有选区 → 只处理「被选中顶点围成的三角形」
//          覆盖的 texel，无选区 → 整图（见 base_color_alpha.h）。「重置衣服」会一并重置该贴图
//          （后端把 mesh reset 与 material reset 分开：ResetClothMesh / ResetClothMaterial）。
//       ② 左侧平移/旋转/缩放：画笔有选区时**只作用于被选中的顶点**，旋转/缩放枢轴 = 选区顶点
//          包围盒中心；无选区时作用于全体（原行为）。选区变换属「几何编辑」——**只改当前位置**，
//          **不改力学参照**也**不**更新关联邻居表；力的参照 = **原始 mesh + 全体 scale/rotation**
//          （不含选区变换 / 仿真形变），见 README「用户须知」。底层 = soft_mesh_simulator 新增
//          ApplyPartial{Translation,Rotation,Scaling}。
//       ③ 仿真面板新增「显示力学参照网格」勾选：把参照网格（reference_positions()）的原始顶点
//          用**蓝色 2D 像素**画出（参照响应全体旋转/缩放；平移时参照包围盒中心对齐实际 cloth）。
//       ④ **仿真焊接（方案 B）**：把位置重合的顶点在仿真里并成**一个质点**（容差默认 0.1mm，
//          CLI --weld_tolerance），Step 后写回组内所有顶点 ⇒ 缝合缝不裂（修“碎了裂缝”）。
//          输出 mesh 顶点数/拓扑/属性不变 ⇒ 法线/UV/蒙皮权重仍合法。
//   - 2026-10-11（本 PR）：**布料 LAG 松弛度（由固定点自动推导）**——顶部中间（画笔面板下方）
//       新增「布料 LAG 松弛度」面板：用 3D 画笔涂抹**固定点**（如腰口）后点「由固定点推导松弛度」，
//       按**测地距离**（见 relax_derive.h）自动推导逐顶点 lag_ratio（固定点 0 → 远处 1，
//       Laplacian 平滑），另配全局 max_lag；勾选「显示松弛度场」（蓝→红 2D 像素）核对；保存 glb
//       时写入自定义顶点属性 _JPOV_RELAX（VEC2）。底层 VS 尚未消费 aRelax（#169），故不改变渲染外观。
//   - 2026-10-12（本 PR）：**展示态与操作解耦**（Danis）——① 载入的 glb 若**自带**蒙皮
//       （JOINTS/WEIGHTS）或松弛度（_JPOV_RELAX），开图时即读回（见 LoadExistingMeshState）⇒
//       随机摆动可带动衣服、松弛度场可直接显示，**不再要求**本会话先「一键蒙皮 / 由固定点推导」；
//       ② 去掉「蒙皮后冻结几何」——不跑仿真几何本就是静止的，禁用只会带来 surprise。改判据为
//       **按 mesh 内容现判**（ClothMeshHasSkin()），仅用于展示 / 保存，**不再禁用任何编辑**
//       （平移/旋转/缩放/仿真/重置/补洞 全可用）。
//   仍不做：**穿衣对齐 / 自动贴合**（其余功能已接）。
//
// 与 soft_mesh_viewer 的关键差异：
//   - 人体 reference 与衣服都是**静态 glTF 资产**（LoadGltf → GltfObject 画）；
//     衣服侧额外保留 CPU 几何（clothing_init 后台加载时顺带保留）用于变换 / 保存 / 仿真。
//   - 衣服几何每帧可能被仿真改写 → 必须 UpdateMesh 把新顶点推上 GPU（GltfObject 进
//     GPU 后几何就固化了，塞不进动态形变）。
//
// 坐标空间（⚠️ Danis 特别提醒：别把「窗口尺寸」和「3D FBO」搞混）：
//   - 2D 面板/文字画在**主 FBO**上，其尺寸 = **本帧窗口尺寸** winfo.width/height
//     （JPOV 每帧 `BeginFrame(winfo.width, winfo.height)`）；随窗口 resize 而变。
//     ⇒ 面板布局**必须**从 winfo 推算（不能用常量），否则窗口一变面板就飘。
//   - 3D 场景渲染到 **3D FBO**（cmds->camera.fbo_3d_width_/height_）。本工具让它
//     **跟随窗口尺寸**（同 model_editor 的做法），避免 resize 时 3D 被拉伸。
//
// 状态模型（读代码前先看这里，别把「内容」与「操作」搞混）：
//   - geometry：cloth_current_（每 primitive 的当前 CPU 几何 + 材质）= 显示 / 仿真 / 保存的
//     唯一真相。仿真 / 变换改它后经 SyncSimsToCloth 推上 GPU；sims_ 只是驱动它的软体仿真器。
//   - skin（蒙皮）：**记在 mesh 上**（flags 带 kJoints + joint_indices/weights）。「是否带蒙皮」
//     用 ClothMeshHasSkin() **现判**（不设状态位）；蒙皮可来自本会话「一键蒙皮」或载入自带。
//   - relax（松弛度）：推导结果存**工具内** relax_lag_ratio_（本会话推导或载入读回）；**仅在
//     保存时**注入 mesh 的 kRelax（_JPOV_RELAX）—— 底层 VS 尚未消费，故编辑期不改 GPU 布局。
//   - 展示功能（随机摆动带动衣服 / 显示松弛度场）**只认「当前 mesh / 工具里有没有」**，
//     不绑定「本会话点没点过按钮」。
//   - 改顶点数的只有**补洞**：它会给新增顶点插值 JOINTS/WEIGHTS/_JPOV_RELAX，故蒙皮 / 松弛后
//     仍可补洞（其余操作都保顶点数 ⇒ 权重↔顶点对应不破坏）。
//
// 命名空间 jpov::clothing、文件夹 tools/jpov/clothing/ 均为**独立**的一整套。

#ifndef JPOV_CLOTHING_CLOTHING_TOOL_APP_H_
#define JPOV_CLOTHING_CLOTHING_TOOL_APP_H_

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include <glog/logging.h>
#include "tools/jpov/interface/geom.h"

#include "tools/jpov/assets/models/models_path.h"
#include "tools/jpov/clothing/base_color_alpha.h"
#include "tools/jpov/clothing/brush_tool.h"
#include "tools/jpov/clothing/camera_projection.h"
#include "tools/jpov/clothing/clothing_axis_input.h"
#include "tools/jpov/clothing/clothing_tool_config.h"
#include "tools/jpov/clothing/clothing_init.h"
#include "tools/jpov/clothing/clothing_save.h"
#include "tools/jpov/clothing/clothing_transform.h"
#include "tools/jpov/clothing/mesh_hole_fill.h"
#include "tools/jpov/clothing/random_pose_driver.h"
#include "tools/jpov/clothing/relax_derive.h"
#include "tools/jpov/clothing/weight_transfer.h"
#include "tools/jpov/interface/skeleton_motion_lag.h"
#include "tools/jpov/demo/skylight_scene.h"
#include "tools/jpov/demo/view_config.h"
#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/interface/skeleton_types.h"
#include "tools/jpov/interface/tint_ui.h"
#include "tools/jpov/interface/ui.h"
#include "tools/jpov/soft_mesh_simulator/soft_mesh_simulator.h"
#include "tools/jpov/src/gltf_loader.h"

namespace jpov {
namespace clothing {

// 视角 / 光照 / 地面工具：复用姊妹查看器的纯函数（ViewConfig、ApplyInput、
// MakeGroundQuad、GroundMaterial 在 jpov_viewer 命名空间）。
using jpov_viewer::ApplyInput;
using jpov_viewer::DefaultView;
using jpov_viewer::GroundMaterial;
using jpov_viewer::MakeGroundQuad;
using jpov_viewer::VerticalPanDeltaY;
using jpov_viewer::ViewConfig;
// 软体仿真器（纯 CPU / GL-free，独立包）。
using soft_mesh_simulator::Axis;
using soft_mesh_simulator::Simulator;

// 穿衣工具渲染核心 App。
//
// 场景 = 一件人体 reference + 一件衣服 + 灰地面；光照固定 45° 天光 + 三色 ambient。
// 视角靠鼠标操作（右键 drag 转、滚轮 zoom），与姊妹查看器完全同款。
class ClothingToolApp : public JPOV {
public:
    using JPOV::JPOV;

    // ── 场景状态（main 在 Init() 后装配）──
    jpov::GltfObject body_;        // 人体 reference（--body_reference_path）
    jpov::GltfObject cloth_;       // 衣服模型（--cloth_path）
    std::string body_path_;        // 人体 reference 来源路径（面板显示）
    std::string cloth_path_;       // 衣服模型来源路径（面板显示 + 保存定位）

    // ── 后台初始化（建最近邻三角形匹配器；顺带保留衣服 CPU 几何）──
    ClothingInitController init_;

    uint32_t ground_mesh_ = 0;           // 300×300 地面 quad 的 GPU handle
    jpov::PBRMaterial ground_mat_;       // 高粗糙灰色地面材质

    // ── 当前视角：交互与 headless 出图共用的单一事实源。──
    ViewConfig view_;

    // ── 显示开关（面板勾选）──
    bool show_body_  = true;   // 画人体 reference
    bool show_cloth_ = true;   // 画衣服模型

    // 地面高度（米）滑条值，[-3, +3]。同时写入仿真器的物理地面（同值）。
    float ground_y_ = -3.0f;

    // ══════════════ 衣服几何（当前态快照）══════════════
    //
    // **唯一事实源是仿真器**（sims_[i].mesh()）：平移 / 旋转 / 缩放、仿真推进都直接作用于
    // 仿真器的内部状态（见 Simulator::ApplyTranslation 等），随后把结果同步过来显示 / 保存。
    // cloth_current_ 只是「当前几何快照」，供保存 glb（main 线程按值取走）。
    std::vector<jpov::GltfSaveMesh> cloth_current_;     // 当前态（显示 / 保存用）

    // 被替换下来的旧 GPU mesh id（延迟到**下一帧开头**再 Release）。
    // 为什么：面板按钮在 OneIteration 的**后半段**执行，而本帧的 DrawGltfObject 命令已经
    // 记录了旧 mesh_id；立刻 Release 会让渲染阶段查到「未注册」而崩（或撞 id 复用）。
    // 下一帧开始时上一帧已渲染完，才真正释放。
    std::vector<uint32_t> stale_cloth_mesh_ids_;

    // 各步长 / 系数（供步进按钮使用；用户可在面板里用输入框改，提交时 clamp）。
    float trans_step_[3] = {kDefaultTransStep, kDefaultTransStep, kDefaultTransStep};
    float rot_step_[3]   = {kDefaultRotStep, kDefaultRotStep, kDefaultRotStep};
    float scale_step_    = kDefaultScaleStep;
    // 累计缩放系数（相对启动几何），仅用于把整体缩放夹在 [kClothScaleMin, kClothScaleMax]。
    float cloth_scale_   = 1.0f;

    // ── 相机中键纵向 pan：注视点世界 Y 偏移（米）。相机 position 与 target **同步**平移
    //    该量（朝向不变 = 纯平移）。半屏 pan = 1m（见 VerticalPanDeltaY）。──
    float cam_target_y_ = 0.0f;

    // ── 3D 画笔（选区）──
    //   brush_ 存画笔激活态 + 半径 + 选区（衣服各 primitive 的顶点 index）。
    //   panel_rects_ 每帧收集各面板的屏幕矩形，供「鼠标是否落在 UI 上」判定（画笔用）。
    BrushTool brush_;
    std::vector<jpov::UiRect> panel_rects_;

    // ══════════════ 顶点 base tint 覆盖（MVP：2 个通道）══════════════
    //
    // 「顶点配置覆盖」编辑：**复用 3D 画笔的选区**——画笔激活态下涂出的点，点 tint 面板里的
    // 三个按钮之一（Tint 1 / Tint 2 / 清除）一键刷到这些顶点上（0 = 不换色）。
    // 不再有独立的 tint 涂抹模式（避免多一个画笔态/圆环，2026-10-27 Danis）。
    // 染白不在这里做（建模时涂白更自然）——本工具只写 id，引擎做一次乘法。
    // 调色板（默认打开；默认红/绿 = 一刷就能看出分区，两个通道都可改色）
    jpov::BaseTint tint_ui_{true, {{1.0f, 0.0f, 0.0f, 1.0f},
                                   {0.0f, 1.0f, 0.0f, 1.0f}}};
    bool show_tint_field_ = false;   // 用 2D 像素显示各顶点 id（A/B 通道色）
    std::string tint_msg_;           // 面板状态提示

    // ── 面板折叠（Accordion）展开态（2026-10-14 Danis：除「平移/旋转/保存 glb」面板外，
    //    其余面板一律可折叠；折叠时只显示面板标题栏）。状态外置，跨帧由本工具持有：
    //    true = 展开（标题栏 + 内容行），false = 折叠（仅标题栏）。
    //    默认全部折叠（2026-10-14 Danis：开启工具时默认收起）。──
    bool brush_panel_open_    = false;  // 顶部中间：3D 画笔
    bool tint_panel_open_     = false;  // 顶部中间：顶点 tint 覆盖（一键刷选区）
    bool tint_palette_panel_open_ = false;  // 顶部中间：Tint 调色/显示（与刷色面板分开）
    bool relax_panel_open_    = false;  // 顶部中间：布料 LAG 松弛度
    bool right_panel_open_    = false;  // 右上：仿真动力学
    bool skin_panel_open_     = false;  // 右下：软布自动蒙皮
    bool holefill_panel_open_ = false;  // 底部中间：补洞（推进法）
    bool motion_panel_open_   = false;  // 左下：随机摆动测试

    // 面板数值输入框的跨帧文本 + 聚焦态（初始值来自上面的默认常量，避免字面量分叉）。
    NumberField trans_step_field_[3] = {NumberField(kDefaultTransStep),
                                        NumberField(kDefaultTransStep),
                                        NumberField(kDefaultTransStep)};
    NumberField rot_step_field_[3] = {NumberField(kDefaultRotStep),
                                      NumberField(kDefaultRotStep),
                                      NumberField(kDefaultRotStep)};
    NumberField scale_step_field_ = NumberField(kDefaultScaleStep);

    // 衣服保存控制器（后台线程写 glb）。
    ClothingSaveController save_ctrl_;

    // ── 软布自动蒙皮（weight transfer）状态 ──
    // 人体 reference 的骨架：蒙皮产出的权重按该骨架的关节序索引，保存时写进 glb 的 skin。
    jpov::SkeletonType body_skeleton_;
    bool has_body_skeleton_ = false;   // body_skeleton_ 是否有效（人体 glb 带 skin）
    // 衣服「是否带蒙皮」不用状态位记录，而是每帧按 **mesh 内容**判定（ClothMeshHasSkin()）——
    // 本次会话点过「一键蒙皮」**或**载入 glb 自带蒙皮（JOINTS/WEIGHTS ⇒ kJoints）皆算。展示
    //（随机摆动带动衣服）与保存（写 skin）据此走；**不**再因此禁用任何编辑
    //（Danis 2026-10-12：冻结几何这个保护不需要 —— 不跑仿真几何本来就是静止的）。
    std::string skin_msg_;             // 蒙皮结果 / 失败提示（面板显示）
    bool skin_grow_ui_ = true;         // 「权重生长」勾选（默认开；关掉 = 只留直接投影权重）
    float seed_eps_mm_ = kSkinSeedEpsMm;  // 种子半径（mm）
    NumberField seed_eps_field_ = NumberField(kSkinSeedEpsMm);
    float weld_tolerance_mm_ = kSkinWeldToleranceMm;  // 缝合焊接容差（mm；0 = 关闭）
    NumberField weld_tolerance_field_ = NumberField(kSkinWeldToleranceMm);
    // 焊接判据模式：false = 绝对距离(mm)（默认，保持既有行为）；true = 相对局部边长(比例)。
    bool weld_relative_ui_ = false;
    float weld_ratio_ = kSkinWeldRatio;  // 相对模式比例（× 局部边长；0 = 关闭）
    NumberField weld_ratio_field_ = NumberField(kSkinWeldRatio);

    // ── base color alpha 归一（2026-10-09 Danis）──
    // 把 base color 贴图 alpha 置 1（不透明）：画笔有选区时只处理「被选中顶点围成的三角形」
    // 覆盖的 texel，无选区时整图。见 base_color_alpha.h。
    //   - alpha_orig_ref_ / alpha_orig_handle_：启动时贴图的原始**来源**与 GPU 句柄（材料重置恢复）。
    //   - alpha_custom_tex_：本工具新上传的贴图 id（0 = 未改），重置/再次编辑时回收，避免泄漏。
    std::vector<jpov::GltfTextureRef> alpha_orig_ref_;  // 每 primitive 的原始贴图来源
    std::vector<uint32_t> alpha_orig_handle_;           // 每 primitive 的原始 GPU 贴图 id
    std::vector<uint32_t> alpha_custom_tex_;            // 每 primitive 的编辑后 GPU 贴图 id（0=无）
    std::string alpha_msg_;                             // 面板状态提示

    // ══════════════ 随机摆动测试（2026-10-07 Danis）══════════════
    //
    // 用**真骨架蒙皮**驱动参考人体做程序化随机动作（random_pose_driver.h）；蒙皮过的衣服绑到
    // **同一骨架实例**后逐帧跟随。衣服未蒙皮时该动作不带动衣服（保持静止）。
    bool motion_test_enabled_ = false;  // 勾选：启用（人体走 GPU 蒙皮渲染路径）
    bool motion_playing_ = false;       // 播放/暂停（播放时主轴相位自动推进，速度=固定常量）
    float motion_phase_ = 0.0f;         // 主轴相位 ∈ [0,1)（1 = 一个周期）
    float motion_amplitude_deg_ = kDefaultMotionAmplitudeDeg;  // 关节幅度（度；按 5° 量化）
    int motion_seed_ = kDefaultMotionSeed;  // 随机种子 [0, kMotionSeedMax]（变则重烘焙姿态集）
    NumberField motion_seed_field_ = NumberField(static_cast<float>(kDefaultMotionSeed));
    uint32_t body_skel_id_ = 0;         // 人体骨架句柄（RegisterSkeleton 产物；0 = 未注册）
    std::vector<jpov::SkeletonPose> body_motion_poses_;  // 预烘焙 pose（幅度档 × 相位）
    std::string motion_msg_;            // 面板状态提示（每帧刷新）

    // ══════════════ 整体平动 + 布料 LAG（副运动 v2；2026-10-12 Danis）══════════════
    //
    // Danis 定：**先不做 pose 的 lag**（pose 差值脱离不了动作幅度、裙子匀速飘很诡异、用户难用）；
    // 先做**整体平动（世界 translation）的一阶/二阶延迟**：随机动作面板给 XYZ 整体平动 3 滑条
    //（±2m，人体 + 衣服世界平移），对平动跑 tracker，滞后量 → 布料 per-instance 的 `pos_lag`
    //（VS 按 _JPOV_RELAX 松弛度 mix 到滞后位置）。布料网格自带 kRelax 时渲染器才走 LAG 路径。
    // 平动用 SkeletonPose 的 root_offset 承载（`TransPose`），直接复用 tracker（root_offset 一并滞后）。
    float body_trans_ui_[2] = {0.0f, 0.0f};  // 整体平动（世界 m；±2；X/Y）
    bool lag_enabled_ui_ = false;         // 勾选：布料按滞后平动（pos_lag）滞后
    bool lag_second_order_ui_ = false;    // 勾选：二阶（否则一阶）
    float lag_rise_ms_ui_ = kLagRiseMsDefault;      // 上升时间（ms）
    float lag_overshoot_ui_ = kLagOvershootDefault; // 超调量（仅二阶）
    float lag_rise_applied_ = -1.0f;      // 上次 Configure 用过的上升时间（ms）
    float lag_overshoot_applied_ = -1.0f; // 上次 Configure 用过的超调量
    jpov::FirstOrderLagTracker lag_first_;   // 平动 LAG·一阶
    jpov::SecondOrderLagTracker lag_second_; // 平动 LAG·二阶

    // ══════════════ 布料 LAG 松弛度（由固定点自动推导，2026-10-11）══════════════
    //
    // 在衣物上涂抹「固定点」（如腰口；松弛度 = 0），用 relax_derive.h 按测地距离自动推导
    // 其余顶点的松弛度 lag_ratio ∈ [0,1]，并配上全局 max_lag。结果存在**本工具内**
    // （relax_lag_ratio_），**保存 glb 时**才注入 mesh 的 kRelax 属性（_JPOV_RELAX）—— 底层
    // VS 尚未消费 aRelax（见 #169），故不在编辑期改动 GPU mesh 布局。
    //
    // 固定点来源：3D 画笔选区（各 primitive） ∪ 可选的「高度带」（CLI headless 用）。
    std::vector<std::vector<float>> relax_lag_ratio_;  // 每 primitive 逐顶点 lag_ratio（空 = 未推）
    float relax_max_lag_ui_ = kRelaxDefaultMaxLagM;    // 逐顶点 max_lag（米；填给所有顶点）
    float relax_radius_ui_ = kRelaxRadiusAuto;         // 松弛度饱和半径（米；0 = 自动定标）
    bool show_relax_field_ = false;                    // 勾选：用 2D 像素画出松弛度场
    std::string relax_msg_;                            // 面板状态提示
    // 可选的「高度带」固定点（世界 Y ∈ [ymin, ymax]；CLI headless 用；与画笔选区取并集）。
    bool relax_anchor_band_set_ = false;
    float relax_anchor_ymin_ = 0.0f;
    float relax_anchor_ymax_ = 0.0f;

    // ══════════════ 软体仿真（Step 1）══════════════
    //
    // 每 clothes primitive 一个仿真器（多为单 primitive）。生命周期：
    //   - 场景就绪（GPU 上传）后按启动几何 Init（绑定姿态）；
    //   - 平移 / 旋转 / 缩放**即时作用于仿真器状态**（不重建、不中断，见 ApplyXxx）；
    //   - 「重置」= sim.Reset()（回绑定姿态）；「推进仿真」时逐帧 Step。
    //   ⇒ 仿真中也能点击变换，衣服会带着速度继续演化。
    std::vector<Simulator> sims_;

    // 仿真点的**启动几何**快照（每 primitive 一份）：关联距离 d 变更需重建仿真点集合，
    // 重建必须基于启动几何（而非 cloth_current_，后者会被仿真/变换改过——拿形变当绑定姿态）。
    std::vector<jpov::MeshData> sim_startup_mesh_;

    // ── 补洞（推进法）面板状态 ──
    // 补洞在「建仿真器（关联邻居表）之前」跑，把网格里的破洞/裂缝补上（见 mesh_hole_fill.h）。
    bool hole_refine_ui_ = true;        // 细分（按周围边长拆分补丁长边）
    bool hole_fair_ui_ = true;          // fairing（Laplacian 平滑新增点）
    float hole_max_perimeter_ = 0.2f;   // 只补周长 ≤ 该值（米）的洞；0 = 不限制
    std::string hole_fill_msg_;         // 面板状态回显

    bool sim_running_ = false;       // 是否推进仿真（暂停按钮的反相）

    // 仿真「焊接容差」（米，方案 B，Danis 2026-10-09）：位置相距 ≤ 该值的原始顶点在仿真器里并成
    // 一个质点（缝不裂）。默认 = kClothSimWeldToleranceM（0.1mm）；CLI --weld_tolerance 可覆。
    float sim_weld_tolerance_ = kClothSimWeldToleranceM;

    // 动力学滑条镜像值（UI 写、每帧同步到仿真器）。
    // 关联距离 d（米）：决定仿真点集合（长边加密）与关联邻居表（= 仿真点"缝合"半径）。
    // 拖动它 → 与 sim.bind_distance() 不一致时重建仿真点集合（见 SyncSimParams）。
    float bind_distance_ui_ = Simulator::kDefaultBindDistance;
    float gravity_ui_ = Simulator::kDefaultGravity;
    float total_mass_ui_ = Simulator::kDefaultTotalMass;
    // 力系数 F 用**指数坐标**滑条：存滑条位置 t∈[0,1]，F = min*(max/min)^t（对数均匀）。
    // 初值取自 kDefaultForceCoeff（默认 F=3 N ⇒ t≈0.75），保证 UI 与物理默认一致。
    float force_coeff_t_ui_ = ForceNewtonToT(Simulator::kDefaultForceCoeff);
    float damping_ui_ = Simulator::kVelocityDamping;
    // 全局速度上限（m/s；0 = 不限）。低质量数值失稳的兑底（danis 2026-10-01）。
    float max_speed_ui_ = kDefaultMaxSpeed;
    // 人体排斥（Step 2）：开关 + buffer（米，离开体表的最小距离）。
    bool body_repulsion_ui_ = true;
    float body_buffer_ui_ = Simulator::kDefaultBodyBuffer;
    // 人体排斥的切向速度保留系数（0~1；默认 1.0 = 全保留）。Danis 2026-10-02。
    float body_parallel_damping_ui_ = Simulator::kDefaultBodyParallelDamping;
    // 「显示力学参照网格」开关（右上面板）：开启后把每个仿真器的**力学参照**
    // （绑定姿态 reference_positions()，= 原始 mesh + 全体 scale/rotation）的原始顶点用**蓝色
    // 2D 像素**画出来，用于核对「力参照的网格」（Danis 2026-10-09）。显示位置把参照整体平移，
    // 使其包围盒中心对齐**实际 cloth 几何**的包围盒中心（平移不参与参照）。
    bool show_ref_mesh_ = false;

    // F 的指数映射：t(0..1) ↔ F(N)。
    static float ForceTToNewton(float t) {
        const float lo = Simulator::kMinForceCoeff;
        const float hi = Simulator::kMaxForceCoeff;
        return lo * std::pow(hi / lo, t);
    }
    static float ForceNewtonToT(float f) {
        const float lo = Simulator::kMinForceCoeff;
        const float hi = Simulator::kMaxForceCoeff;
        return std::log(f / lo) / std::log(hi / lo);
    }

    // 装配真实字体文本测量回调（UI 内部用），Init() 后调用一次。
    void InstallTextMeasure() {
        ui_.SetTextMeasure(&ClothingToolApp::ViewerTextWidth, this);
    }

    // 供 headless / 脚本用：立即执行一键蒙皮（等价面板「一键蒙皮」按钮）。
    void RunAutoSkinNow() { RunAutoSkin(); }

    // 供 headless / 脚本用：立即执行补洞（等价面板「执行补洞」按钮）。
    void RunHoleFillNow() { RunHoleFill(); }

    // 供 headless / 脚本用：立即执行「由固定点推导松弛度」（等价面板按钮）。
    void RunDeriveRelaxNow() { RunDeriveRelax(); }

    // 供 headless / 脚本用：立即发起「保存衣服 glb」并阻塞至完成（返回是否成功）。
    // 等价面板按钮；用于脚本化验证 _JPOV_RELAX 落盘。
    bool SaveClothNowBlocking() {
        StartSaveCloth();
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(120);
        while (save_ctrl_.state() == ClothSaveState::kSaving) {
            if (std::chrono::steady_clock::now() > deadline) {
                LOG(ERROR) << "保存超时";
                return false;
            }
            save_ctrl_.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        LOG(INFO) << save_ctrl_.message();
        return save_ctrl_.state() == ClothSaveState::kDone;
    }

    // 供 headless / 脚本用：设置「高度带」固定点（世界 Y ∈ [ymin, ymax]；与画笔选区并集）。
    void SetRelaxAnchorBand(float ymin, float ymax) {
        CHECK_LE(ymin, ymax);
        relax_anchor_band_set_ = true;
        relax_anchor_ymin_ = ymin;
        relax_anchor_ymax_ = ymax;
    }

    // 供 headless / CLI 设置松弛度推导参数（在 RunDeriveRelaxNow 前设好）。
    void SetRelaxParams(float radius_m, float max_lag_m) {
        relax_radius_ui_ = radius_m;
        relax_max_lag_ui_ = max_lag_m;
    }

    // 供 headless / CLI 开启松弛度场显示。
    void SetShowRelaxField(bool show) { show_relax_field_ = show; }

    // 供 headless / 脚本用：立即执行 base color alpha 归一（等价面板按钮）。
    void RunAlphaNormalizeNow() { RunAlphaNormalize(); }

    // 供 headless / CLI 设置补洞参数（在 RunHoleFillNow 前设好）。
    void SetHoleFillParams(float max_hole_perimeter_m, bool refine, bool fair) {
        hole_max_perimeter_ = max_hole_perimeter_m;
        hole_refine_ui_ = refine;
        hole_fair_ui_ = fair;
    }

    // 渲染/出图时是否绘制面板（交互窗口 = true；headless 纯 3D 截图 = false）。
    void SetShowPanel(bool show) { show_panel_ = show; }
    bool show_panel() const { return show_panel_; }

    // ⭐ 主入口：推进 N 步仿真（headless 出图前推进用；交互窗口由 sim_running_ 驱动）。
    // 每步 = 1/60 s 动力学。返回是否真的推进了（无仿真器时返回 false）。
    bool AdvanceSimulationSteps(int steps) {
        if (sims_.empty() || steps <= 0) {
            return false;
        }
        for (int i = 0; i < steps; ++i) {
            StepSimulationOnce();
        }
        return true;
    }

    // 把衣服整体平移 delta（等价于面板平移一次）。供 headless 预摆位 / 脚本用。
    // 场景未就绪（sims_ 空）时 no-op。
    void TranslateCloth(const jpov::Vec3f& delta) {
        if (sims_.empty()) {
            return;
        }
        for (Simulator& sim : sims_) {
            sim.ApplyTranslation(delta);
        }
        SyncSimsToCloth();
    }

    // 后台初始化泵（每帧，在主/GL 线程调用；供 OneIteration 与 headless main 循环使用）。
    //
    // 三阶段：
    //   1) kBuilding：后台线程建图，屏幕上显示进度文案（不阻帧）。
    //   2) kDone 第一帧：先把进度页切成"正在上传 GPU 资源..."（本帧只画不做事）。
    //   3) 下一帧：真正做 GPU 上传（LoadGltf 必须走 GL，仅主线程；会阻帧几秒）。
    //
    // 返回：本帧是否已就绪（可画 3D 场景，即 GPU 资产已上传）。
    bool TickInit() {
        init_.Tick();  // 推进后台建图状态机
        if (init_.state() != InitState::kDone) {
            return false;  // kBuilding（继续显进度）/ kFailed（由调用方显失败页）
        }
        if (gpu_uploaded_) {
            return true;
        }
        if (!upload_screen_drawn_) {
            upload_screen_drawn_ = true;
            return false;
        }
        UploadGpuAssets();
        return true;
    }

    // 上传两份 GPU 资产（仅主线程/GL 上下文）+ 相机自适应 + 取回衣服 CPU 几何 + 建仿真器。
    // Pre-condition: init_.state() == kDone。
    void UploadGpuAssets() {
        CHECK_EQ(static_cast<int>(init_.state()), static_cast<int>(InitState::kDone));
        // GPU 上传（主线程）。失败会 LOG(FATAL)（与旧版一致，资产缺失是硬错误）。
        body_ = LoadGltf(body_path_);
        CHECK(!body_.empty()) << "人体 reference 加载失败或为空: " << body_path_;
        cloth_ = LoadGltf(cloth_path_);
        CHECK(!cloth_.empty()) << "衣服模型加载失败或为空: " << cloth_path_;

        // 取回后台顺带保留的衣服 CPU 几何（base 几何 + 材质），供仿真 / 保存用。
        // 顺序与 LoadGltf 内部的 LoadGltfScene 一致（同一次遍历的同一顺序），故可下标对齐。
        std::vector<jpov::GltfMeshEntry> startup_geometry = init_.TakeClothGeometry();
        CHECK_EQ(startup_geometry.size(), cloth_.size())
            << "衣服 CPU 几何与 GPU primitive 数量不一致："
            << startup_geometry.size() << " vs " << cloth_.size();

        // 当前几何快照：初值 = 启动几何（未做任何变换）。
        cloth_current_.resize(startup_geometry.size());
        for (size_t i = 0; i < startup_geometry.size(); ++i) {
            cloth_current_[i].mesh = startup_geometry[i].mesh;
            cloth_current_[i].material = startup_geometry[i].material;
        }
        // 3D 画笔：选区容器对齐衣服 primitive 数（初始为空选区）。
        brush_.EnsurePrimitives(cloth_current_.size());

        // 展示态：载入的 glb 若**自带**蒙皮 / 松弛度，直接反映到状态（与本次会话操作无关）。
        // 这样「随机摆动看效果 / 显示松弛度场」是**只要当前 mesh 里有就生效**的展示功能。
        LoadExistingMeshState();

        // 记录 base color 贴图的**原始**来源与 GPU 句柄（「重置」的材料重置据此恢复）。
        alpha_orig_ref_.resize(cloth_current_.size());
        alpha_orig_handle_.resize(cloth_current_.size());
        alpha_custom_tex_.assign(cloth_current_.size(), 0u);
        for (size_t i = 0; i < cloth_current_.size(); ++i) {
            alpha_orig_ref_[i] = cloth_current_[i].material.base_color_tex;
            alpha_orig_handle_[i] = cloth_.primitives[i].material.base_color_tex;
        }

        // 建仿真器（绑定姿态 = 启动几何）。仿真器的人体排斥匹配器（Step 2）由
        // InitSimulators() 内部统一挂载（见 AttachBodyMatcherToSims；匹配器在 init_ 里，
        // 比 sims_ 活得久：init_ 声明在 sims_ 之前 ⇒ 后析构）。
        InitSimulators();

        // 仅当匹配器不可用时提示（人体排斥将无效果）。
        if (!init_.body_matcher().valid()) {
            LOG(WARNING) << "人体匹配器不可用，人体排斥将无效果";
        }

        gpu_uploaded_ = true;
        // 人体骨架（蒙皮产出的权重按它索引；保存 glb 时作为 skin）。无 skin 时自动蒙皮不可用。
        std::vector<jpov::SkeletonType> body_skins;
        if (jpov::LoadGltfSkeleton(body_path_, &body_skins) && !body_skins.empty()) {
            body_skeleton_ = body_skins[0];
            body_skeleton_.Validate();
            has_body_skeleton_ = true;
        } else {
            LOG(WARNING) << "人体 reference 无骨架（skin），软布自动蒙皮 / 随机摆动测试"
                            "不可用: "
                         << body_path_;
        }
        // 随机摆动测试：预烘焙周期 pose 序列 + 注册骨架（有骨架时一次注册，见 renderer.h
        // 骨架注册表无释放接口）。
        if (has_body_skeleton_) {
            BakeMotionPoses();
            body_skel_id_ = RegisterUnfilledSkeletonManager(
                body_skeleton_, static_cast<int>(body_motion_poses_.size()));
            CHECK_NE(body_skel_id_, 0u) << "随机摆动测试：骨架注册失败";
            for (int i = 0; i < jpov::SkeletonUploadSliceCount(
                                    body_skeleton_.bone_count(),
                                    static_cast<int>(body_motion_poses_.size()));
                 ++i) {
                FillSkeletonManagerSlice(body_skel_id_, i, body_motion_poses_);
            }
            LOG(INFO) << "随机摆动测试：已注册骨架 skeleton_id=" << body_skel_id_
                      << "，预烘焙 pose " << body_motion_poses_.size() << " 帧（"
                      << kMotionAmplitudeLevels << " 幅度档 × " << kMotionPhasesPerCycle
                      << " 相位）";
        }
        LOG(INFO) << "人体 reference: " << body_path_ << "（" << body_.size()
                  << " primitives）";
        LOG(INFO) << "衣服模型: " << cloth_path_ << "（" << cloth_.size()
                  << " primitives）";
        FitViewToScene();
    }

    // 相机注视点（叠加中键纵向 pan 的 Y 偏移）。渲染相机与画笔射线/投影都用它，保证一致。
    jpov::Vec3f CameraTarget() const {
        return jpov::Vec3f(0.0f, cam_target_y_, 0.0f);
    }

    // ⭐ 唯一的渲染体：交互循环与 headless 出图共用（zero 分叉）。
    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        // 上一帧替换下来的旧 GPU mesh 现在才释放（本帧的 Draw 命令还没构建，安全）。
        ReleaseStaleClothMeshes();

        // 3D FBO 跟随窗口尺寸（见文件头坐标空间说明）：scene 按窗口分辨率渲染，
        // resize 时不拉伸。注意这与「2D 面板用的 winfo」是**同一个本帧窗口尺寸**，
        // 而不是某个固定常量。
        CHECK_GT(winfo.width, 0.0f);
        CHECK_GT(winfo.height, 0.0f);
        cmds->camera.fbo_3d_width_  = static_cast<int>(winfo.width);
        cmds->camera.fbo_3d_height_ = static_cast<int>(winfo.height);

        // 后台初始化泵：完成分两帧（先显"上传中"再真传，见 TickInit）。
        const bool scene_ready = TickInit();

        if (init_.state() == InitState::kFailed) {
            DrawInitFailedScreen(winfo, cmds);
            return;
        }
        if (!scene_ready) {
            DrawInitProgressScreen(winfo, cmds);
            return;
        }

        // 保存状态机泵（每帧）。
        save_ctrl_.Tick();

        // 随机摆动测试：播放时主轴相位自动推进（按 1 周期取模；周期函数保证循环无缝）。
        if (motion_playing_ && MotionTestActive()) {
            motion_phase_ += kMotionPlaySpeedHz / kViewerFps;
            while (motion_phase_ >= 1.0f) {
                motion_phase_ -= 1.0f;
            }
            while (motion_phase_ < 0.0f) {
                motion_phase_ += 1.0f;
            }
        }

        // 交互输入 → 视角（仅可见窗口消费输入；headless 的相机由外部赋 view_）。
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
            ApplyInput(&view_, dx, dy, scroll,
                       static_cast<int>(winfo.width),
                       static_cast<int>(winfo.height));

            // 中键纵向 pan：平移相机注视点（相机 position 与 target 同步跟随，朝向不变）。
            // 半屏 pan = 1m（见 jpov_viewer::VerticalPanDeltaY）。
            if (input.middle.IsDrag()) {
                cam_target_y_ += VerticalPanDeltaY(input.mouse_dy, winfo.height);
            }
        }

        // ── 滑块 / 参数同步到仿真器（每个 primitive 一份）。──
        SyncSimParams();

        // ── 仿真推进：勾选运行时逐帧 Step（headless 由 AdvanceSimulationSteps 驱动）。──
        if (sim_running_) {
            StepSimulationOnce();
        }

        // ── 相机：由 view_ 推导（叠加中键 pan 的注视点 Y 偏移；position 与 target 同步平移）。──
        const jpov::Vec3f cam_target = CameraTarget();
        cmds->camera.position = view_.Position() + cam_target;
        cmds->camera.target   = cam_target;
        cmds->camera.up       = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov      = kCameraFovDeg;
        cmds->camera.near     = 0.05f;
        cmds->camera.far      = 1000.0f;

        // ── 光照：skylight viewer 同款天光（太阳仰角 45° + 三色环境光）──
        const jpov_skylight::SkyDegrees sky_deg;  // 默认：仰角 45°、方位 45°
        const jpov_skylight::SkyLighting light =
            jpov_skylight::MakeSkyLighting(sky_deg, /*tricolor_ambient*/ true);
        cmds->sky     = light.sky;
        cmds->sun     = light.dir_light;
        cmds->ambient = light.ambient;
        cmds->tone_mapping = true;
        cmds->ao = jpov::AoConfig{/*enabled=*/true};

        // ── 场景：地面 + 人体 reference + 衣服。──
        if (ground_y_ != ground_y_last_built_) {
            UpdateMesh(ground_mesh_, MakeGroundQuad(ground_y_));
            ground_y_last_built_ = ground_y_;
        }
        cmds->DrawObject3D(ground_mesh_, ground_mat_,
                           /*center*/ {0.0f, 0.0f, 0.0f},
                           /*up*/     {0.0f, 1.0f, 0.0f},
                           /*front*/  {0.0f, 0.0f, 1.0f});

        // 随机摆动测试生效时：人体 / 衣服共用**同一份**实例状态（摆放 + pose），故逐帧同步。
        // 整体平动（世界 translation）由面板 3 滑条给，人体 / 衣服都用它；布料另按 tracker 滞后。
        const bool motion_active = MotionTestActive();
        const jpov::Vec3f trans(body_trans_ui_[0], body_trans_ui_[1], 0.0f);
        jpov::SkinnedInstanceState motion_inst;
        jpov::Vec3f cloth_pos_lag(0.0f, 0.0f, 0.0f);
        if (motion_active) {
            motion_inst = MotionInstanceState();
            motion_inst.transform.center = trans;
            if (lag_enabled_ui_) {
                // 对「整体平动」跑一阶/二阶 tracker：滞后量 = tracked − 当前（→ 布料 pos_lag）。
                SyncLagTracker();
                const float dt = 1.0f / kViewerFps;
                if (lag_second_order_ui_) {
                    lag_second_.Update(TransPose(trans), dt);
                    cloth_pos_lag = lag_second_.tracked().root_offset - trans;
                } else {
                    lag_first_.Update(TransPose(trans), dt);
                    cloth_pos_lag = lag_first_.tracked().root_offset - trans;
                }
            }
        }

        // 人体 reference（固定 + 整体平动；不参与衣服调节）。
        if (show_body_) {
            if (motion_active) {
                for (const jpov::GltfPrimitive& prim : body_.primitives) {
                    cmds->DrawMeshWithSkeleton(prim.mesh_id, body_skel_id_,
                                               prim.material, {motion_inst});
                }
            } else {
                cmds->DrawGltfObject(body_,
                                     /*center*/ {trans.x(), trans.y(), trans.z()},
                                     /*up*/     {0.0f, 1.0f, 0.0f},
                                     /*front*/  {0.0f, 0.0f, 1.0f});
            }
        }
        // tint 调色板是**运行期**参数（glb 只存逐顶点 id）：每帧写进衣服各 primitive 材质。
        // 注意：MVP 只有 object3d 着色器消费 tint；随机摆动开启（走蒙皮路径）时暂不生效。
        for (jpov::GltfPrimitive& prim : cloth_.primitives) {
            prim.material.base_tint = tint_ui_;
        }

        // 衣服：静态绘制用恒等放置（顶点已含变换 / 仿真形变）；摆动测试 + 衣服带蒙皮时用
        // **同一骨架 + 同一实例状态**画（⇒ 与人体逐帧同步跟随）。未蒙皮则不动（静态绘制）。
        if (show_cloth_) {
            if (motion_active && ClothMeshHasSkin()) {
                // 布料：与他人同 pose（**不做 pose 的 lag**，Danis 2026-10-12）；只做**平动滞后**：
                // pos_lag = tracker(整体平动) 的滞后量，VS 按 _JPOV_RELAX 松弛度 mix → 松的部分拖尾。
                jpov::SkinnedInstanceState cloth_inst = motion_inst;
                cloth_inst.pos_lag = cloth_pos_lag;  // 平动滞后（pose lag 机制已移除）
                // 逐实例 tint：蒙皮路径读的是实例 state 的调色板（材质上的那份不参与），
                // 让「lag 检测」时裙子仍按 Tint1/2 上色。
                cloth_inst.base_tint = tint_ui_;
                for (const jpov::GltfPrimitive& prim : cloth_.primitives) {
                    cmds->DrawMeshWithSkeleton(prim.mesh_id, body_skel_id_,
                                               prim.material, {cloth_inst});
                }
            } else {
                cmds->DrawGltfObject(cloth_,
                                     /*center*/ {trans.x(), trans.y(), trans.z()},
                                     /*up*/     {0.0f, 1.0f, 0.0f},
                                     /*front*/  {0.0f, 0.0f, 1.0f});
            }
        }

        // 力学参照网格（蓝色 2D 像素；右上面板开关）。画在面板之下。
        DrawReferenceMesh(winfo, cmds);

        // 松弛度场（蓝→红 2D 像素；松弛度面板开关）。画在面板之下。
        DrawRelaxField(winfo, cmds);

        // tint 分区（2D 像素；tint 面板开关）。同样画在面板之下。
        DrawTintField(winfo, cmds);

        // ── 面板（仅交互窗口；headless 是纯 3D 截图）──
        if (show_panel_) {
            DrawPanels(input, winfo, cmds);
            ui_.End();
            ui_.Emit(cmds);
            // 画笔在面板之后处理（此刻已知本帧面板矩形 + 画笔激活态），并把画笔圆 /
            // 顶点标记画在面板之上。
            ProcessBrush(input, winfo, cmds);
        }
    }

private:
    // ---- 文本测量回调：转发到 JPOV::MeasureTextWidth（真实字体进宽）。----
    static float ViewerTextWidth(const char* text, float font_size,
                                 const char* /*font_alias*/, void* userdata) {
        ClothingToolApp* app = static_cast<ClothingToolApp*>(userdata);
        return app->MeasureTextWidth(/*alias=*/std::string(),
                                     /*text=*/text ? text : "", font_size);
    }

    // ==================== 载入资产自带的展示态 ====================

    // 衣服当前几何是否**带蒙皮**（JOINTS/WEIGHTS ⇒ kJoints）：逐 primitive 看 mesh 内容。
    // 与「本次会话是否点过一键蒙皮」无关 —— 载入自带蒙皮的 glb 也为真。用途：随机摆动带动
    // 衣服（展示）+ 保存时写 skin。**不**用于禁用任何编辑（见文件头 / Danis 2026-10-12）。
    bool ClothMeshHasSkin() const {
        for (const jpov::GltfSaveMesh& c : cloth_current_) {
            if (jpov::MeshHasFlag(c.mesh.flags, jpov::MeshVertexFlags::kJoints)) {
                return true;
            }
        }
        return false;
    }

    // 从**载入的衣服几何**读回展示所需的逐顶点数据（与本次会话操作无关，只认 mesh 内容）：
    //   - 自带松弛度（_JPOV_RELAX ⇒ kRelax）→ 读进 relax_lag_ratio_ / relax_max_lag_ui_
    //     （勾选「显示松弛度场」即可显示）。
    //   - 自带蒙皮（kJoints）无需搬数据（用 ClothMeshHasSkin() 现判），只给面板一句状态。
    // 背景（Danis 2026-10-12）：本工具原本只靠自己会话内「一键蒙皮 / 由固定点推导」置位状态，
    // 重开一个**自带**蒙皮 + 松弛度的 glb 时两者都读不出来 —— 展示功能不该耦合操作状态。
    void LoadExistingMeshState() {
        relax_lag_ratio_.assign(cloth_current_.size(), {});
        size_t relax_prims = 0;
        size_t relax_verts = 0;
        float loaded_max_lag = 0.0f;
        size_t tint_prims = 0;
        size_t tint_verts = 0;
        for (size_t i = 0; i < cloth_current_.size(); ++i) {
            const jpov::MeshData& m = cloth_current_[i].mesh;
            if (jpov::MeshHasFlag(m.flags, jpov::MeshVertexFlags::kBaseTint) &&
                m.base_tint.size() == m.positions.size()) {
                ++tint_prims;
                for (uint8_t id : m.base_tint) {
                    if (id != 0) {
                        ++tint_verts;
                    }
                }
            }
            if (!jpov::MeshHasFlag(m.flags, jpov::MeshVertexFlags::kRelax) ||
                m.relaxations.size() != m.positions.size()) {
                continue;
            }
            std::vector<float>& lag = relax_lag_ratio_[i];
            lag.resize(m.relaxations.size());
            for (size_t v = 0; v < m.relaxations.size(); ++v) {
                lag[v] = m.relaxations[v].x();
                loaded_max_lag = std::max(loaded_max_lag, m.relaxations[v].y());
            }
            ++relax_prims;
            relax_verts += lag.size();
        }
        if (ClothMeshHasSkin()) {
            skin_msg_ = "载入的 glb 已含蒙皮：可直接随机摆动看效果 / 保存";
            LOG(INFO) << skin_msg_;
        }
        if (relax_prims > 0) {
            relax_max_lag_ui_ = loaded_max_lag;
            relax_msg_ = Format(
                "载入的 glb 已含松弛度（%zu primitive / %zu 顶点）：勾选「显示松弛度场」即可查看",
                relax_prims, relax_verts);
            LOG(INFO) << relax_msg_;
        }
        if (tint_prims > 0) {
            tint_msg_ = Format(
                "载入的 glb 已含 tint 分区（%zu primitive / %zu 个非 0 顶点）："
                "调色板改色即可查看，勾「显示 tint 分区」看归属",
                tint_prims, tint_verts);
            LOG(INFO) << tint_msg_;
        }
    }

    // ==================== 仿真器接线 ====================

    // 按当前几何（cloth_current_）建每个 primitive 的仿真器（绑定姿态）。
    // Pre-condition: cloth_current_ 非空且与 cloth_ 的 primitive 数一致。
    void InitSimulators() {
        CHECK_EQ(cloth_current_.size(), cloth_.primitives.size());
        sims_.clear();
        sims_.resize(cloth_current_.size());
        // 启动几何快照：关联距离 d 变更时据此重建（见 ReinitSimulators）。
        // 场景首次就绪时 cloth_current_ == 启动几何，故此处拷贝即「启动姿态」。
        sim_startup_mesh_.resize(cloth_current_.size());
        for (size_t i = 0; i < sims_.size(); ++i) {
            sim_startup_mesh_[i] = cloth_current_[i].mesh;
            sims_[i].Init(cloth_current_[i].mesh, bind_distance_ui_, sim_weld_tolerance_);
            PushSimParams(&sims_[i]);
        }
        AttachBodyMatcherToSims();
        LOG(INFO) << "已建软体仿真器 × " << sims_.size() << "（绑定姿态 = 启动衣服几何，d="
                  << bind_distance_ui_ << " m）";
    }

    // 用当前 d 滑条值**重建**所有仿真器（从启动几何出发，丢弃仿真/变换带来的形变）。
    // 与 soft_mesh_viewer 的 ReinitSimulation 同语义：d 变了 ⇒ 仿真点集合与邻居表都变，
    // 只能重建。重建后回到启动姿态（缩放归 1、仿真暂停），再推 GPU。
    // Pre-condition: 已 InitSimulators。
    void ReinitSimulators() {
        CHECK_EQ(sims_.size(), sim_startup_mesh_.size());
        for (size_t i = 0; i < sims_.size(); ++i) {
            sims_[i].Init(sim_startup_mesh_[i], bind_distance_ui_, sim_weld_tolerance_);
            PushSimParams(&sims_[i]);
        }
        cloth_scale_ = 1.0f;
        sim_running_ = false;   // 重建回启动姿态，停机回到可重调状态
        SyncSimsToCloth();
        if (!sims_.empty()) {
            LOG(INFO) << "重建仿真点（d=" << bind_distance_ui_ << " m）：仿真点 原始 "
                      << sims_.front().original_point_count() << " + 虚拟 "
                      << sims_.front().virtual_point_count() << " = "
                      << sims_.front().sim_point_count();
        }
    }

    // 把人体「最近三角形」匹配器借给各仿真器（人体排斥用）。重建仿真器后也要重挂。
    // 匹配器在 init_ 里（比 sims_ 活得久）；未就绪时 no-op。
    void AttachBodyMatcherToSims() {
        if (!init_.body_matcher().valid()) {
            return;
        }
        for (Simulator& sim : sims_) {
            sim.SetBodyMatcher(&init_.body_matcher().matcher.value());
        }
    }

    // 把本 primitive 的仿真器参数写成 UI 镜像值（建/重建后调用，保证一致）。
    void PushSimParams(Simulator* sim) {
        CHECK(sim != nullptr);
        sim->SetGravity(gravity_ui_);
        sim->SetTotalMass(total_mass_ui_);
        sim->SetForceCoeff(ForceTToNewton(force_coeff_t_ui_));
        sim->SetVelocityDamping(damping_ui_);
        sim->SetGroundY(ground_y_);
        sim->SetMaxSpeed(max_speed_ui_);
        sim->SetBodyRepulsionEnabled(body_repulsion_ui_);
        sim->SetBodyBuffer(body_buffer_ui_);
        sim->SetBodyParallelDamping(body_parallel_damping_ui_);
    }

    // 每帧把滑条镜像值同步到所有仿真器（值没变则跳过，避免无谓 setter）。
    void SyncSimParams() {
        // 关联距离 d 不是逐点 setter：它决定仿真点集合与邻居表，变了必须重建。
        if (!sims_.empty() && bind_distance_ui_ != sims_.front().bind_distance()) {
            ReinitSimulators();
            return;  // 重建已同步了全部状态
        }
        for (Simulator& sim : sims_) {
            if (sim.gravity() != gravity_ui_) {
                sim.SetGravity(gravity_ui_);
            }
            if (sim.total_mass() != total_mass_ui_) {
                sim.SetTotalMass(total_mass_ui_);
            }
            const float f = ForceTToNewton(force_coeff_t_ui_);
            if (sim.force_coeff() != f) {
                sim.SetForceCoeff(f);
            }
            if (sim.velocity_damping() != damping_ui_) {
                sim.SetVelocityDamping(damping_ui_);
            }
            if (sim.ground_y() != ground_y_) {
                sim.SetGroundY(ground_y_);
            }
            if (sim.max_speed() != max_speed_ui_) {
                sim.SetMaxSpeed(max_speed_ui_);
            }
            if (sim.body_repulsion_enabled() != body_repulsion_ui_) {
                sim.SetBodyRepulsionEnabled(body_repulsion_ui_);
            }
            if (sim.body_buffer() != body_buffer_ui_) {
                sim.SetBodyBuffer(body_buffer_ui_);
            }
            if (sim.body_parallel_damping() != body_parallel_damping_ui_) {
                sim.SetBodyParallelDamping(body_parallel_damping_ui_);
            }
        }
    }

    // 推进一个外部步（1/60 s）：每个 primitive 各自 Step，然后同步到显示 / 快照。
    void StepSimulationOnce() {
        if (sims_.empty()) {
            return;
        }
        for (Simulator& sim : sims_) {
            sim.Step(Simulator::kDefaultDt);
        }
        SyncSimsToCloth();
    }

    // ==================== 衣服变换（即时作用于仿真状态） ====================

    // 同步仿真器状态 → 显示：把每个 primitive 的当前 mesh 取回、重算法线、推上 GPU、
    // 刷新保存用快照。
    void SyncSimsToCloth() {
        for (size_t i = 0; i < sims_.size(); ++i) {
            jpov::MeshData m = sims_[i].mesh();
            // 仿真器只持有**几何**，不持有顶点**注释**（蒙皮 JOINTS/WEIGHTS ⇒ kJoints）。
            // 若当前快照已带蒙皮且顶点数一致，就把它**挪回来**（否则会把蒙皮写没，并与已注册
            // GPU mesh 的 flags 不一致 → UpdateMesh CHECK 崩）。仿真 / 变换只改几何、不带顶点
            // 注释，故凡快照带 kJoints 的（本次会话蒙皮或载入自带）都要在此保住外层蒙皮。
            const jpov::MeshData& prev = cloth_current_[i].mesh;
            if (jpov::MeshHasFlag(prev.flags, jpov::MeshVertexFlags::kJoints) &&
                prev.joint_indices.size() == m.positions.size()) {
                m.joint_indices = prev.joint_indices;
                m.joint_weights = prev.joint_weights;
                m.flags = static_cast<jpov::MeshVertexFlags>(
                    static_cast<uint8_t>(m.flags) |
                    static_cast<uint8_t>(jpov::MeshVertexFlags::kJoints));
            }
            // 同理保住 tint 分区（仿真器只持有几何）：丢了会与已注册 GPU mesh 的 flags
            // 不一致（UpdateMesh CHECK 崩），或静默把已涂好的 id 清零。
            if (jpov::MeshHasFlag(prev.flags, jpov::MeshVertexFlags::kBaseTint) &&
                prev.base_tint.size() == m.positions.size()) {
                m.base_tint = prev.base_tint;
                m.flags = static_cast<jpov::MeshVertexFlags>(
                    static_cast<uint8_t>(m.flags) |
                    static_cast<uint8_t>(jpov::MeshVertexFlags::kBaseTint));
            }
            // 顶点被物理改过 / 被即时变换过 → 法线须重算，否则着色停留在旧姿态。
            RecomputeVertexNormals(&m);
            UpdateMesh(cloth_.primitives[i].mesh_id, m);
            cloth_current_[i].mesh = std::move(m);
        }
    }

    // 旋转 / 缩放共用的枢轴 = 所有仿真点（全部 primitive）的合并包围盒中心。
    // 空仿真器返回原点。
    jpov::Vec3f SimsBoundsCenter() const {
        jpov::Vec3f lo(0.0f, 0.0f, 0.0f);
        jpov::Vec3f hi(0.0f, 0.0f, 0.0f);
        bool any = false;
        for (const Simulator& sim : sims_) {
            for (const jpov::Vec3f& p : sim.sim_positions()) {
                if (!any) {
                    lo = p;
                    hi = p;
                    any = true;
                } else {
                    lo = jpov::Vec3f(std::min(lo.x(), p.x()), std::min(lo.y(), p.y()),
                                     std::min(lo.z(), p.z()));
                    hi = jpov::Vec3f(std::max(hi.x(), p.x()), std::max(hi.y(), p.y()),
                                     std::max(hi.z(), p.z()));
                }
            }
        }
        if (!any) {
            return jpov::Vec3f(0.0f, 0.0f, 0.0f);
        }
        return jpov::Vec3f((lo.x() + hi.x()) * 0.5f, (lo.y() + hi.y()) * 0.5f,
                           (lo.z() + hi.z()) * 0.5f);
    }

    // app 的轴号（0/1/2 = X/Y/Z）→ 仿真器 Axis。
    static Axis ToSimAxis(int axis) {
        switch (axis) {
            case 0:
                return Axis::kX;
            case 1:
                return Axis::kY;
            case 2:
                return Axis::kZ;
            default:
                LOG(FATAL) << "ToSimAxis: axis 必须 ∈ {0,1,2}，got " << axis;
        }
        return Axis::kX;  // 不可达（LOG(FATAL) 已终止）；为满足返回类型。
    }

    // 平移步进：有画笔选区时**只平移选中的顶点**（其余不动）；无选区时平移全体
    // （所有仿真器状态沿 axis 轴平移 direction * trans_step_[axis]，速度不变）。
    // Pre-condition: 0 <= axis < 3。
    void StepTranslation(int axis, float direction) {
        CHECK_GE(axis, 0);
        CHECK_LT(axis, 3);
        const float d = direction * trans_step_[axis];
        const jpov::Vec3f delta(axis == 0 ? d : 0.0f, axis == 1 ? d : 0.0f,
                                axis == 2 ? d : 0.0f);
        if (brush_.HasSelection()) {
            ApplyPartialTranslationToSelection(delta);
        } else {
            for (Simulator& sim : sims_) {
                sim.ApplyTranslation(delta);
            }
        }
        SyncSimsToCloth();
    }

    // 旋转步进：有画笔选区时**只旋转选中的顶点**，枢轴 = 选区顶点包围盒中心；无选区时
    // 绕全体合并中心、绕 axis 轴逆时针转 direction * rot_step_[axis] 度
    // （位置与**速度**一起转）。Pre-condition: 0 <= axis < 3。
    void StepRotation(int axis, float direction) {
        CHECK_GE(axis, 0);
        CHECK_LT(axis, 3);
        const float deg = direction * rot_step_[axis];
        if (brush_.HasSelection()) {
            ApplyPartialRotationToSelection(ToSimAxis(axis), deg,
                                            SelectedVertsBoundsCenter());
        } else {
            const jpov::Vec3f pivot = SimsBoundsCenter();
            for (Simulator& sim : sims_) {
                sim.ApplyRotation(ToSimAxis(axis), deg, pivot);
            }
        }
        SyncSimsToCloth();
    }

    // 缩放步进：有画笔选区时**只缩放选中的顶点**，枢轴 = 选区顶点包围盒中心；无选区时整体
    // 缩放乘 factor（> 1 放大、< 1 缩小）、绕全体合并中心，累计系数夹到
    // [kClothScaleMin, kClothScaleMax]（超界则本次不生效）。**速度**不参与缩放。
    // 说明：cloth_scale_（累计整体缩放镜像）只统计**全体**缩放；选区缩放是「几何编辑」，
    //   不改变该镜像（因此也不受其上下界限制）。
    // Pre-condition: factor > 0。
    void StepScale(float factor) {
        CHECK_GT(factor, 0.0f);
        if (brush_.HasSelection()) {
            ApplyPartialScalingToSelection(factor, SelectedVertsBoundsCenter());
            SyncSimsToCloth();
            return;
        }
        const float target = ClampClothScale(cloth_scale_ * factor);
        const float applied = target / cloth_scale_;  // 实际生效的比例（可能被 clamp 到 1）
        if (applied == 1.0f) {
            return;  // 已到缩放上下界，本次不动
        }
        const jpov::Vec3f pivot = SimsBoundsCenter();
        for (Simulator& sim : sims_) {
            sim.ApplyScaling(applied, pivot);
        }
        cloth_scale_ = target;
        SyncSimsToCloth();
    }

    // ── 选区顶点变换（左侧平移 / 旋转 / 缩放的「只作用于选区」路径）──
    //
    // 语义（Danis 2026-10-09）：3D 画笔存在选区时，左侧变换只作用于被选中顶点；
    //   旋转 / 缩放的枢轴 = **选区顶点包围盒中心**。各 primitive 各自施于其选中的原始顶点
    //   index（选区本就按 primitive 分组）。空选区的 primitive 是 no-op。
    // 注意：这些是「几何编辑」——**只改当前位置**，既**不**改力学参照（绑定姿态）也**不**更新
    //   关联邻居表（父类 ApplyPartial* 的语义）。力始终参照「**原始 mesh + 全体 scale/rotation**」
    //   （= reference_positions()，可用右上面板「显示力学参照网格」查看），不含选区变换。

    // 选区顶点包围盒中心（世界坐标，取当前几何）；无选区返回原点。
    jpov::Vec3f SelectedVertsBoundsCenter() const {
        jpov::Vec3f lo(0.0f, 0.0f, 0.0f);
        jpov::Vec3f hi(0.0f, 0.0f, 0.0f);
        bool any = false;
        const size_t prims = std::min(cloth_current_.size(), brush_.primitive_count());
        for (size_t i = 0; i < prims; ++i) {
            const std::vector<jpov::Vec3f>& pos = cloth_current_[i].mesh.positions;
            for (uint32_t idx : brush_.selected(i)) {
                if (idx >= pos.size()) {
                    continue;
                }
                const jpov::Vec3f& p = pos[idx];
                if (!any) {
                    lo = p;
                    hi = p;
                    any = true;
                } else {
                    lo = jpov::Vec3f(std::min(lo.x(), p.x()), std::min(lo.y(), p.y()),
                                     std::min(lo.z(), p.z()));
                    hi = jpov::Vec3f(std::max(hi.x(), p.x()), std::max(hi.y(), p.y()),
                                     std::max(hi.z(), p.z()));
                }
            }
        }
        if (!any) {
            return jpov::Vec3f(0.0f, 0.0f, 0.0f);
        }
        return jpov::Vec3f((lo.x() + hi.x()) * 0.5f, (lo.y() + hi.y()) * 0.5f,
                           (lo.z() + hi.z()) * 0.5f);
    }

    // 选区顶点平移（各 primitive 各自动作）。
    void ApplyPartialTranslationToSelection(const jpov::Vec3f& delta) {
        const size_t prims = std::min(sims_.size(), brush_.primitive_count());
        for (size_t i = 0; i < prims; ++i) {
            sims_[i].ApplyPartialTranslation(brush_.selected(i), delta);
        }
    }

    // 选区顶点旋转（绕 pivot；位置与速度一起转）。
    void ApplyPartialRotationToSelection(Axis axis, float degrees,
                                         const jpov::Vec3f& pivot) {
        const size_t prims = std::min(sims_.size(), brush_.primitive_count());
        for (size_t i = 0; i < prims; ++i) {
            sims_[i].ApplyPartialRotation(brush_.selected(i), axis, degrees, pivot);
        }
    }

    // 选区顶点缩放（以 pivot 为中心；速度不参与）。
    void ApplyPartialScalingToSelection(float factor, const jpov::Vec3f& pivot) {
        const size_t prims = std::min(sims_.size(), brush_.primitive_count());
        for (size_t i = 0; i < prims; ++i) {
            sims_[i].ApplyPartialScaling(brush_.selected(i), factor, pivot);
        }
    }


    // 「重置衣服」：所有仿真器 Reset（回**启动时**的绑定姿态），停仿真回到可重调状态。
    // （Danis：重置按钮把 mesh 重置回 clothing tool 启动时的样子。）
    void ResetClothMesh() {
        for (Simulator& sim : sims_) {
            sim.Reset();
        }
        cloth_scale_ = 1.0f;
        sim_running_ = false;   // 停机，回到可重调状态
        SyncSimsToCloth();
        LOG(INFO) << "重置衣服：仿真器已回启动姿态（缩放归 1、仿真暂停）";
    }

    // ==================== 力学参照网格（蓝色 2D 像素可视化）====================
    //
    // 用于核对「力参照的网格」（Danis 2026-10-09）：仿真力的参照是「原始 mesh + 全体
    // scale/rotation」（= 各仿真器 reference_positions()，见 soft_mesh_simulator.h），**不含**
    // 选区变换与仿真形变。本方法把该参照的原始顶点（前 original_point_count() 个）投到屏幕，
    // 用 2px 蓝色方块标记。
    // 显示位置：把参照整体平移 offset = 实际 cloth 包围盒中心 − 参照包围盒中心
    //（平移不参与参照；这样参照总与 cloth 居中对齐）。
    // 仅当 show_ref_mesh_ 开（右上面板勾选）时绘制。
    void DrawReferenceMesh(const jpov::WindowInfo& winfo, jpov::RenderCommandList* cmds) {
        if (!show_ref_mesh_ || sims_.empty()) {
            return;
        }
        auto grow = [](jpov::Vec3f* lo, jpov::Vec3f* hi, bool* any, const jpov::Vec3f& p) {
            if (!*any) {
                *lo = p;
                *hi = p;
                *any = true;
            } else {
                *lo = jpov::Vec3f(std::min(lo->x(), p.x()), std::min(lo->y(), p.y()),
                                  std::min(lo->z(), p.z()));
                *hi = jpov::Vec3f(std::max(hi->x(), p.x()), std::max(hi->y(), p.y()),
                                  std::max(hi->z(), p.z()));
            }
        };

        // 参照包围盒（各 primitive 的原始顶点）。
        jpov::Vec3f ref_lo(0.0f, 0.0f, 0.0f);
        jpov::Vec3f ref_hi(0.0f, 0.0f, 0.0f);
        bool any_ref = false;
        for (const Simulator& s : sims_) {
            const std::vector<jpov::Vec3f>& rp = s.reference_positions();
            const size_t n = std::min(s.original_point_count(), rp.size());
            for (size_t j = 0; j < n; ++j) {
                grow(&ref_lo, &ref_hi, &any_ref, rp[j]);
            }
        }
        // 实际 cloth 包围盒（当前几何）。
        jpov::Vec3f cur_lo(0.0f, 0.0f, 0.0f);
        jpov::Vec3f cur_hi(0.0f, 0.0f, 0.0f);
        bool any_cur = false;
        for (const jpov::GltfSaveMesh& m : cloth_current_) {
            for (const jpov::Vec3f& p : m.mesh.positions) {
                grow(&cur_lo, &cur_hi, &any_cur, p);
            }
        }
        if (!any_ref || !any_cur) {
            return;
        }
        const jpov::Vec3f ref_c((ref_lo.x() + ref_hi.x()) * 0.5f,
                                (ref_lo.y() + ref_hi.y()) * 0.5f,
                                (ref_lo.z() + ref_hi.z()) * 0.5f);
        const jpov::Vec3f cur_c((cur_lo.x() + cur_hi.x()) * 0.5f,
                                (cur_lo.y() + cur_hi.y()) * 0.5f,
                                (cur_lo.z() + cur_hi.z()) * 0.5f);
        const jpov::Vec3f offset(cur_c.x() - ref_c.x(), cur_c.y() - ref_c.y(),
                                 cur_c.z() - ref_c.z());

        // 相机基（与渲染相机 / 画笔一致）。
        const jpov::Vec3f target = CameraTarget();
        const CameraBasis basis =
            MakeCameraBasis(view_.Position() + target, target,
                            /*world_up*/ {0.0f, 1.0f, 0.0f}, kCameraFovDeg, winfo.width,
                            winfo.height);
        const jpov::Color kRefBlue{0.20f, 0.55f, 1.0f, 1.0f};
        const float kMarkSize = 2.0f;
        for (const Simulator& s : sims_) {
            const std::vector<jpov::Vec3f>& rp = s.reference_positions();
            const size_t n = std::min(s.original_point_count(), rp.size());
            for (size_t j = 0; j < n; ++j) {
                float px = 0.0f;
                float py = 0.0f;
                const jpov::Vec3f p(rp[j].x() + offset.x(), rp[j].y() + offset.y(),
                                    rp[j].z() + offset.z());
                if (!ProjectToScreen(basis, p, &px, &py, nullptr)) {
                    continue;
                }
                cmds->DrawRect(
                    /*pos*/ {px - kMarkSize * 0.5f, py - kMarkSize * 0.5f},
                    /*size*/ {kMarkSize, kMarkSize}, kRefBlue);
            }
        }
    }

    // ==================== 松弛度场可视化（蓝→红 2D 像素）====================
    //
    // 把已推导的逐顶点松弛度 lag_ratio ∈ [0,1] 投到屏幕，用 2px 方块标记：
    //   0（固定点）= 蓝，1（全自由）= 红，中间线性过渡。
    // 仅当 show_relax_field_ 开（松弛度面板勾选）且该 primitive 已推导、顶点数匹配时绘制。
    void DrawRelaxField(const jpov::WindowInfo& winfo, jpov::RenderCommandList* cmds) {
        if (!show_relax_field_ || relax_lag_ratio_.empty()) {
            return;
        }
        const jpov::Vec3f target = CameraTarget();
        const CameraBasis basis =
            MakeCameraBasis(view_.Position() + target, target,
                            /*world_up*/ {0.0f, 1.0f, 0.0f}, kCameraFovDeg, winfo.width,
                            winfo.height);
        const float kMarkSize = 2.0f;
        // 固定（0）= 蓝；自由（1）= 红。
        const jpov::Vec3f kBlue(0.25f, 0.50f, 1.0f);
        const jpov::Vec3f kRed(1.0f, 0.20f, 0.12f);
        const size_t prims =
            std::min(cloth_current_.size(), relax_lag_ratio_.size());
        for (size_t i = 0; i < prims; ++i) {
            const std::vector<jpov::Vec3f>& pos = cloth_current_[i].mesh.positions;
            const std::vector<float>& lag = relax_lag_ratio_[i];
            if (lag.size() != pos.size()) {
                continue;  // 几何顶点数已变（如补洞）→ 该 primitive 的推导结果已失效
            }
            for (size_t v = 0; v < pos.size(); ++v) {
                float px = 0.0f;
                float py = 0.0f;
                if (!ProjectToScreen(basis, pos[v], &px, &py, nullptr)) {
                    continue;
                }
                const float t = std::clamp(lag[v], 0.0f, 1.0f);
                const jpov::Vec3f c(kBlue.x() + (kRed.x() - kBlue.x()) * t,
                                    kBlue.y() + (kRed.y() - kBlue.y()) * t,
                                    kBlue.z() + (kRed.z() - kBlue.z()) * t);
                cmds->DrawRect(
                    /*pos*/ {px - kMarkSize * 0.5f, py - kMarkSize * 0.5f},
                    /*size*/ {kMarkSize, kMarkSize}, jpov::Color{c.x(), c.y(), c.z(), 1.0f});
            }
        }
    }

    // ==================== 顶点 base tint 覆盖（MVP：2 通道）====================

    // 用新数据替换第 i 个 primitive 的 GPU mesh：先注册新的、把旧 id 记入延迟释放表。
    // Pre-condition: i < cloth_.primitives.size()。
    void ReplaceClothMesh(size_t i, const jpov::MeshData& m) {
        CHECK_LT(i, cloth_.primitives.size());
        const uint32_t old_id = cloth_.primitives[i].mesh_id;
        cloth_.primitives[i].mesh_id = RegisterMesh(m);
        stale_cloth_mesh_ids_.push_back(old_id);
    }

    // 释放上一帧替换下来的旧 mesh（在 OneIteration 开头调用；此时上一帧已渲染完）。
    void ReleaseStaleClothMeshes() {
        for (uint32_t id : stale_cloth_mesh_ids_) {
            ReleaseMesh(id);
        }
        stale_cloth_mesh_ids_.clear();
    }

    // 保证**第 i 个**衣服 primitive 的 CPU/GPU mesh 带 kBaseTint（没有就补全 0 并重注册）。
    //
    // 为什么按 primitive 做：只有**选区真的落到**这个 primitive 上才需要加属性；给没涂到的
    // primitive 也加会让保存的 glb 多出一份全 0 的 `_JPOV_TINT`（无意义的数据/带宽）。
    // 为什么必须重注册：MeshManager::UpdateMesh 要求 flags 与注册时一致（VBO 布局不能变）。
    // Pre-condition: i < cloth_current_.size() == cloth_.primitives.size()。
    void EnsureClothTintAttributeForPrimitive(size_t i) {
        CHECK_LT(i, cloth_current_.size());
        CHECK_EQ(cloth_current_.size(), cloth_.primitives.size());
        jpov::MeshData& m = cloth_current_[i].mesh;
        if (jpov::MeshHasFlag(m.flags, jpov::MeshVertexFlags::kBaseTint)) {
            return;
        }
        m.base_tint.assign(m.positions.size(), 0);
        m.flags = static_cast<jpov::MeshVertexFlags>(
            static_cast<uint8_t>(m.flags) |
            static_cast<uint8_t>(jpov::MeshVertexFlags::kBaseTint));
        m.Validate();
        ReplaceClothMesh(i, m);
        LOG(INFO) << "primitive " << i << "：已启用 tint 顶点属性（"
                  << m.positions.size() << " 顶点，初始 id=0）";
    }

    // 把**当前 3D 画笔选区**的顶点一键刷成 tint id（0 = 清除）。
    //
    // 选区是画笔的生命周期产物（结束画笔即清空）⇒ 必须先在「3D 画笔」面板激活并涂点，
    // 再回来点这三个按钮。没有选区时只给提示，不做任何副作用。
    //
    // 数据变更只落在**选区非空的 primitive**：第一次给某个 primitive 刷 id>0 时按需补
    // `kBaseTint`（一次性重注册 GPU mesh），之后只 UpdateMesh；**清除**不会给还没 tint
    // 数据的 mesh 凭空加一份全 0 属性。
    void ApplyTintToSelection(uint8_t id) {
        CHECK_LE(static_cast<int>(id), jpov::kNumBaseTintColors);
        if (cloth_current_.empty()) {
            tint_msg_ = "衣服几何尚未就绪";
            return;
        }
        if (!brush_.active() || !brush_.HasSelection()) {
            tint_msg_ = "请先用顶部「3D 画笔」涂出选区，再点这里一键刷";
            return;
        }
        // 清除（id=0）且当前根本没有任何 tint 数据 → 无操作，也不新增属性。
        if (id == 0) {
            bool any_tint = false;
            for (const jpov::GltfSaveMesh& c : cloth_current_) {
                if (jpov::MeshHasFlag(c.mesh.flags, jpov::MeshVertexFlags::kBaseTint)) {
                    any_tint = true;
                    break;
                }
            }
            if (!any_tint) {
                tint_msg_ = "当前没有 tint 数据（无需清除）";
                return;
            }
        }

        size_t selected_total = 0;
        size_t changed_total = 0;
        for (size_t i = 0; i < cloth_current_.size(); ++i) {
            if (i >= brush_.primitive_count()) {
                continue;
            }
            const std::vector<uint32_t>& sel = brush_.selected(i);
            if (sel.empty()) {
                continue;
            }
            selected_total += sel.size();
            // 清除只处理**已经有 tint 属性**的 primitive；刷 id>0 时才按需补属性。
            if (!jpov::MeshHasFlag(cloth_current_[i].mesh.flags,
                                   jpov::MeshVertexFlags::kBaseTint)) {
                if (id == 0) {
                    continue;
                }
                EnsureClothTintAttributeForPrimitive(i);
            }
            jpov::MeshData& m = cloth_current_[i].mesh;
            const size_t changed = AssignByteToVertices(sel, id, &m.base_tint);
            if (changed == 0) {
                continue;
            }
            UpdateMesh(cloth_.primitives[i].mesh_id, m);
            changed_total += changed;
        }
        tint_msg_ = Format("选区 %zu 顶点 → id=%d（0=不换色）；本次变更 %zu 顶点",
                           selected_total, static_cast<int>(id), changed_total);
        LOG(INFO) << tint_msg_;
    }

    // 用 2D 像素显示各顶点的 tint id（id 1/2 用对应调色板色；id 0 不画）。
    // 供「一键刷选区」后核对哪些点被标了，与松弛度场同款显示方式。
    void DrawTintField(const jpov::WindowInfo& winfo,
                       jpov::RenderCommandList* cmds) {
        if (!show_tint_field_ || cloth_current_.empty()) {
            return;
        }
        const jpov::Vec3f target = CameraTarget();
        const CameraBasis basis =
            MakeCameraBasis(view_.Position() + target, target,
                            /*world_up*/ {0.0f, 1.0f, 0.0f}, kCameraFovDeg,
                            winfo.width, winfo.height);
        const float kMarkSize = 2.0f;
        for (size_t i = 0; i < cloth_current_.size(); ++i) {
            const jpov::MeshData& m = cloth_current_[i].mesh;
            if (!jpov::MeshHasFlag(m.flags, jpov::MeshVertexFlags::kBaseTint) ||
                m.base_tint.size() != m.positions.size()) {
                continue;
            }
            for (size_t v = 0; v < m.base_tint.size(); ++v) {
                if (m.base_tint[v] == 0) {
                    continue;
                }
                float px = 0.0f;
                float py = 0.0f;
                if (!ProjectToScreen(basis, m.positions[v], &px, &py, nullptr)) {
                    continue;
                }
                const int channel = std::min(
                    static_cast<int>(m.base_tint[v]) - 1, jpov::kNumBaseTintColors - 1);
                const jpov::Color c = tint_ui_.color[channel];
                cmds->DrawRect(
                    /*pos*/ {px - kMarkSize * 0.5f, py - kMarkSize * 0.5f},
                    /*size*/ {kMarkSize, kMarkSize}, c);
            }
        }
    }

    // ==================== 面板（绘制 / UI）====================
    // 代码量大（约占本文件 1/3），拆到 `clothing_tool_panels.inc`，用「部分类」写法在**类体内**
    // #include 展开（仍是同一个 ClothingToolApp，零接口改动）。见该文件头说明。
    #include "tools/jpov/clothing/clothing_tool_panels.inc"

    // 提交「随机种子」输入：解析 → clamp [0, kMotionSeedMax] →（变了则）重烘焙姿态集。
    // 文本框规范化为**最终生效值**（用户可见 clamp 后的结果）。
    void CommitMotionSeedField() {
        float parsed = 0.0f;
        int next = motion_seed_;
        if (ParseAxisValue(motion_seed_field_.text, &parsed)) {
            next = static_cast<int>(std::clamp(
                std::lround(parsed), 0L, static_cast<long>(kMotionSeedMax)));
        }
        snprintf(motion_seed_field_.text, kAxisInputCapacity, "%d", next);
        if (next != motion_seed_) {
            motion_seed_ = next;
            RebakeMotionPoses();
        }
    }

    // 按当前种子重烘焙姿态集并**替换**骨架（ReleaseSkeleton + RegisterSkeleton；骨架槽位复用，
    // 不会泄漏 GL 资源）。先释放旧骨架再注册（复用同一槽位，id 稳定），中间不做任何 Draw。
    // Pre-condition: has_body_skeleton_。
    void RebakeMotionPoses() {
        if (!has_body_skeleton_) {
            return;
        }
        BakeMotionPoses();
        ReleaseSkeleton(body_skel_id_);
        body_skel_id_ = RegisterUnfilledSkeletonManager(
            body_skeleton_, static_cast<int>(body_motion_poses_.size()));
        CHECK_NE(body_skel_id_, 0u) << "随机摆动测试：骨架注册失败";
        for (int i = 0; i < jpov::SkeletonUploadSliceCount(
                                body_skeleton_.bone_count(),
                                static_cast<int>(body_motion_poses_.size()));
             ++i) {
            FillSkeletonManagerSlice(body_skel_id_, i, body_motion_poses_);
        }
        LOG(INFO) << "随机摆动测试：种子=" << motion_seed_ << "，重烘焙 pose "
                  << body_motion_poses_.size() << " 帧（skeleton_id=" << body_skel_id_
                  << "）";
    }

    // 幅度按 kMotionAmplitudeStepDeg 量化为档位（与预烘焙 pose 集对齐）。
    static float SnapAmplitudeDeg(float deg) {
        const float level = std::round(deg / kMotionAmplitudeStepDeg);
        const float clamped =
            std::clamp(level, 0.0f, static_cast<float>(kMotionAmplitudeLevels - 1));
        return clamped * kMotionAmplitudeStepDeg;
    }

    // 随机摆动测试是否生效（启用 + 有已注册骨架）。衣服是否跟随由 ClothMeshHasSkin() 判定。
    bool MotionTestActive() const {
        return motion_test_enabled_ && body_skel_id_ != 0;
    }

    // 当前幅度对应的烘焙档位（0..kMotionAmplitudeLevels-1）。
    int MotionAmplitudeLevel() const {
        const int level = static_cast<int>(
            std::lround(motion_amplitude_deg_ / kMotionAmplitudeStepDeg));
        return std::clamp(level, 0, kMotionAmplitudeLevels - 1);
    }

    // 本帧人体 / 衣服共享的实例状态：摆放在原点（与静态绘制一致），pose = 预烘焙序列里
    // 「当前幅度档 + 主轴相位」相邻两帧之间插值（末尾环绕到本档首帧，无缝）。
    jpov::SkinnedInstanceState MotionInstanceState() const {
        const int total = kMotionPhasesPerCycle;
        const int level = MotionAmplitudeLevel();
        float scaled = motion_phase_ * static_cast<float>(total);
        if (scaled < 0.0f) {
            scaled = 0.0f;
        }
        int a = static_cast<int>(scaled);
        float frac = scaled - static_cast<float>(a);
        if (a >= total) {
            a = 0;
            frac = 0.0f;
        }
        const int b = (a + 1) % total;
        jpov::SkinnedInstanceState inst;
        inst.pose_a = level * total + a;
        inst.pose_b = level * total + b;
        inst.ratio = frac;
        return inst;
    }

    // 用「只带 root_offset 的 pose」承载整体平动 → 复用动作延迟 tracker（root_offset 一并滞后）。
    static jpov::SkeletonPose TransPose(const jpov::Vec3f& t) {
        jpov::SkeletonPose p;
        p.bone_count = 1;
        p.root_offset = t;  // joint_rotation 留空 ⇒ tracker 只追踪 root_offset
        return p;
    }

    // 按面板参数配置 tracker（参数变了才重配；二阶 Configure 含数值标定，别每帧跑）。
    void SyncLagTracker() {
        const float rise_s = std::max(lag_rise_ms_ui_ * 0.001f, 1.0f / 1000.0f);
        if (lag_second_order_ui_) {
            if (lag_rise_applied_ != lag_rise_ms_ui_ ||
                lag_overshoot_applied_ != lag_overshoot_ui_) {
                lag_second_.Configure(rise_s, lag_overshoot_ui_);
                lag_rise_applied_ = lag_rise_ms_ui_;
                lag_overshoot_applied_ = lag_overshoot_ui_;
            }
        } else if (lag_rise_applied_ != lag_rise_ms_ui_) {
            lag_first_.Configure(rise_s);
            lag_rise_applied_ = lag_rise_ms_ui_;
        }
    }

    // 预烘焙「一个主轴周期」的姿态序列（幅度档 × 相位），交给 RegisterSkeleton。
    // pose 下标 = level * kMotionPhasesPerCycle + 相位序号。
    // Pre-condition: has_body_skeleton_。
    void BakeMotionPoses() {
        CHECK(has_body_skeleton_) << "BakeMotionPoses: 人体无骨架";
        body_motion_poses_.clear();
        body_motion_poses_.reserve(
            static_cast<size_t>(kMotionAmplitudeLevels * kMotionPhasesPerCycle));
        for (int level = 0; level < kMotionAmplitudeLevels; ++level) {
            RandomMotionParams params;
            params.amplitude_deg = static_cast<float>(level) * kMotionAmplitudeStepDeg;
            params.seed = motion_seed_;
            for (int k = 0; k < kMotionPhasesPerCycle; ++k) {
                const float phase =
                    static_cast<float>(k) / static_cast<float>(kMotionPhasesPerCycle);
                body_motion_poses_.push_back(RandomPoseAt(body_skeleton_, phase, params));
            }
        }
    }

    // 一块面板的公共布局：按 rows 行算高、画半透明黑底、记录屏幕矩形，返回**行游标**。
    // 各面板只负责自己的锚点（panel_x/panel_y/panel_w）与内容；行游标 f.left/f.row_w/f.row_y
    // + 每行后 f.Next()。布局常量（kPanelPad/kPanelSpacing/kPanelRowH）集中于此，避免各面板重复。
    static float PanelHeight(int rows) {
        return kPanelPad * 2.0f + static_cast<float>(rows) * kPanelRowH +
               static_cast<float>(rows - 1) * kPanelSpacing;
    }
    PanelFrame BeginPanel(jpov::RenderCommandList* cmds, float panel_x, float panel_y,
                          float panel_w, int rows) {
        const float panel_h = PanelHeight(rows);
        cmds->DrawRect(/*pos*/ {panel_x, panel_y}, /*size*/ {panel_w, panel_h},
                       jpov::Color{0.0f, 0.0f, 0.0f, 0.5f});
        RecordPanel(panel_x, panel_y, panel_w, panel_h);
        PanelFrame f;
        f.left   = panel_x + kPanelPad;
        f.row_w  = panel_w - kPanelPad * 2.0f;
        f.step_y = kPanelRowH + kPanelSpacing;
        f.row_y  = panel_y + kPanelPad;
        return f;
    }

    // 记录一块面板的屏幕矩形（画笔判定「鼠标是否落在 UI 上」用；每帧 DrawPanels 先 clear）。
    void RecordPanel(float x, float y, float w, float h) {
        panel_rects_.push_back(jpov::UiRect{{x, y}, {w, h}});
    }

    // 「可折叠（Accordion）面板」的总高（像素）：折叠 = 仅标题栏（1 行）；
    // 展开 = 标题栏 + content_rows 行内容。与 BeginAccordionPanel 的取高一致。
    static float AccordionHeight(bool expanded, int content_rows) {
        return PanelHeight(expanded ? content_rows + 1 : 1);
    }

    // 画一块「可折叠（Accordion）面板」：底板 + 标题栏（点击切换展开态）。
    //   - content_rows = 展开时的**内容行数**（不含标题栏）。
    //   - *open 为展开态（in/out，状态外置，由调用方跨帧持有）；点击标题栏翻转。
    // 返回内容首行游标 + 本帧展开态 + 面板总高（供相邻面板定位）。
    // 调用方据 expanded 决定是否画内容行（折叠时只画标题栏）。
    // ⚠️ 底板高度按**进入本函数时**的 *open 取；点击切换下一帧生效（与相邻面板
    //    定位用同一帧快照一致，不会出现“本面板已缩、相邻面板还没让位”的 1 帧错位）。
    // Pre-condition: open != nullptr。
    AccordionFrame BeginAccordionPanel(jpov::RenderCommandList* cmds, float panel_x,
                                       float panel_y, float panel_w,
                                       const char* title, bool* open /*inout*/,
                                       int content_rows) {
        CHECK(open != nullptr) << "BeginAccordionPanel open pointer must not be null";
        const bool expanded = *open;  // 进入时快照（点击切换下一帧生效）。
        const int total_rows = expanded ? content_rows + 1 : 1;
        const float panel_h = PanelHeight(total_rows);
        cmds->DrawRect(/*pos*/ {panel_x, panel_y}, /*size*/ {panel_w, panel_h},
                       jpov::Color{0.0f, 0.0f, 0.0f, 0.5f});
        RecordPanel(panel_x, panel_y, panel_w, panel_h);

        AccordionFrame af;
        af.expanded = expanded;
        af.height   = panel_h;
        af.frame.left   = panel_x + kPanelPad;
        af.frame.row_w  = panel_w - kPanelPad * 2.0f;
        af.frame.step_y = kPanelRowH + kPanelSpacing;
        af.frame.row_y  = panel_y + kPanelPad;

        // 标题栏 = 第一行：点击切换展开态（三角方向随切换后的 *open 变化，即时反馈）。
        ui_.AccordionHeader(title, open,
                            jpov::UiRect{{af.frame.left, af.frame.row_y},
                                         {af.frame.row_w, kPanelRowH}});
        af.frame.row_y += af.frame.step_y;  // 游标移到内容首行（折叠时调用方不读）。
        return af;
    }

    // 画一个左对齐、垂直居中的标签（不拉伸：内容居中于给定宽度）。
    void DrawLabel(const char* text, float x, float width, float y) {
        ui_.Text(text, jpov::UiRect{{x, y}, {width, kPanelRowH}}, false, false);
    }

    // 焊接容差（mm）clamp：0（关闭）~ 上界（对应 kWeldToleranceMaxM）。
    static float ClampWeldToleranceMm(float mm) {
        return std::min(std::max(mm, 0.0f), kWeldToleranceMaxM * 1000.0f);
    }

    // 焊接比例（× 局部边长）clamp：0（关闭）~ kMaxLocalEdgeWeldRatio。
    static float ClampWeldRatio(float ratio) {
        return std::min(std::max(ratio, kMinLocalEdgeWeldRatio),
                        kMaxLocalEdgeWeldRatio);
    }

    // 种子半径（mm）clamp：[0.1, 200]（种子半径必须为正）。
    static float ClampSeedEpsMm(float mm) {
        return std::min(std::max(mm, 0.1f), 200.0f);
    }

    // 发起保存：把当前衣服几何快照交给保存控制器（按值快照，之后改动不影响本次）。
    // 已自动蒙皮时带上骨架（写 glb 的 skin + inverseBindMatrices）。
    // 已推导松弛度时，把逐顶点 (lag_ratio, max_lag) 注入快照 mesh 的 kRelax 属性
    //（_JPOV_RELAX；顶点数不匹配的 primitive 跳过 = 推导结果已失效）。
    void StartSaveCloth() {
        if (cloth_current_.empty()) {
            LOG(WARNING) << "保存被忽略：衣服几何尚未就绪";
            return;
        }
        std::optional<jpov::SkeletonType> skin;
        if (ClothMeshHasSkin() && has_body_skeleton_) {
            skin = body_skeleton_;
        }
        // 注入松弛度（copy-on-write：不改 cloth_current_，只改交给保存器的快照）。
        std::vector<jpov::GltfSaveMesh> meshes = cloth_current_;
        size_t relax_prims = 0;
        for (size_t i = 0; i < meshes.size(); ++i) {
            if (i >= relax_lag_ratio_.size() || relax_lag_ratio_[i].empty()) {
                continue;
            }
            // ApplyRelaxToMesh 在顶点数不匹配（推导结果已过期）时返回 false 并不动 mesh。
            if (ApplyRelaxToMesh(relax_lag_ratio_[i], relax_max_lag_ui_,
                                 &meshes[i].mesh)) {
                ++relax_prims;
            }
        }
        if (relax_prims > 0) {
            LOG(INFO) << "保存：写入 _JPOV_RELAX（" << relax_prims << " 个 primitive，max_lag="
                      << relax_max_lag_ui_ << " m）";
        }
        save_ctrl_.Start(std::move(meshes), std::move(skin), cloth_path_, "cloth");
    }

    // 补洞（推进法，见 mesh_hole_fill.h）：对每个衣物 primitive 跑补洞，把网格里的破洞 /
    // 裂缝补上。补洞在**建仿真器（关联邻居表）之前**做（"关联前先补洞"）：补完把结果当作
    // 新的启动姿态，重建仿真器 + 推 GPU（重算法线）。
    void RunHoleFill() {
        if (cloth_current_.empty()) {
            hole_fill_msg_ = "衣服几何尚未就绪";
            return;
        }
        HoleFillOptions opts;
        opts.max_hole_perimeter = hole_max_perimeter_;
        opts.refine = hole_refine_ui_;
        opts.fair = hole_fair_ui_;
        size_t loops_total = 0;
        size_t loops_filled = 0;
        size_t tris_added = 0;
        size_t verts_added = 0;
        float max_perim = 0.0f;
        for (size_t i = 0; i < cloth_current_.size(); ++i) {
            MeshData filled;
            HoleFillStats st;
            if (FillMeshHoles(cloth_current_[i].mesh, opts, &filled, &st)) {
                cloth_current_[i].mesh = std::move(filled);
            }
            loops_total += st.loops_total;
            loops_filled += st.loops_filled;
            tris_added += st.triangles_added;
            verts_added += st.vertices_added;
            max_perim = std::max(max_perim, st.max_filled_perimeter);
        }
        // 几何变了 → 以新几何为启动姿态重建仿真器（关联前先补洞）+ 推 GPU（重算法线）。
        InitSimulators();
        SyncSimsToCloth();
        hole_fill_msg_ =
            Format("补洞：环 %zu 补 %zu，+三角 %zu，+顶点 %zu（最大环周长 %.3f m）",
                   loops_total, loops_filled, tris_added, verts_added,
                   static_cast<double>(max_perim));
        LOG(INFO) << hole_fill_msg_;
    }

    // 一键：软布自动蒙皮（weight transfer，见 weight_transfer.h）。成功后就地给每个
    // 衣物 primitive 写入 JOINTS_0/WEIGHTS_0（并在 flags 置 kJoints）。之后仍可继续变换 /
    // 仿真（都保顶点数 ⇒ 权重↔顶点对应不破坏）；仅补洞这类改顶点数的操作需注意。
    //
    // 全程主线程同步：顶点数万量级、最近三角形查询近 O(1)，实测亚秒级。
    // Pre-condition: 场景就绪（gpu_uploaded_）。
    void RunAutoSkin() {
        if (ClothMeshHasSkin()) {
            skin_msg_ = "已蒙皮（可保存）";
            return;
        }
        if (!has_body_skeleton_) {
            skin_msg_ = "人体 reference 无骨架（skin），无法自动蒙皮";
            LOG(WARNING) << skin_msg_;
            return;
        }
        if (!init_.body_matcher().valid() || init_.body_skin().triangle_count() == 0) {
            skin_msg_ = "人体无蒙皮信息（JOINTS_0/WEIGHTS_0），无法自动蒙皮";
            LOG(WARNING) << skin_msg_;
            return;
        }
        if (cloth_current_.empty()) {
            skin_msg_ = "衣服几何尚未就绪";
            return;
        }
        SyncSimsToCloth();  // 以当前（仿真后）几何为准

        const int passes = skin_grow_ui_ ? kSkinGrowthPasses : 0;
        const geom::TriangleMatcher3d<double>& matcher =
            init_.body_matcher().matcher.value();
        // 焊接判据：相对局部边长（比例）或绝对距离（mm）。
        const WeldSpec weld =
            weld_relative_ui_ ? WeldSpec::Relative(weld_ratio_)
                              : WeldSpec::Absolute(weld_tolerance_mm_ * 0.001f);
        size_t total_verts = 0;
        size_t total_seed = 0;
        size_t total_non_seed = 0;
        size_t total_weld = 0;
        size_t max_growth = 0;
        float max_body_dist_m = 0.0f;
        for (size_t i = 0; i < cloth_current_.size(); ++i) {
            const SkinTransferStats s = TransferSkinWeights(
                init_.body_skin(), matcher, &cloth_current_[i].mesh,
                seed_eps_mm_ * 0.001f, weld, kSkinMaxInfluences, passes);
            total_verts += s.vertex_count;
            total_seed += s.seed_vertex_count;
            total_non_seed += s.non_seed_vertex_count;
            total_weld += s.weld_merged_vertex_count;
            max_growth = std::max(max_growth, s.growth_passes);
            max_body_dist_m = std::max(max_body_dist_m, s.max_body_distance_m);
        }
        sim_running_ = false;
        // 衣服几何现在带上 JOINTS/WEIGHTS（kJoints）→ 换成**可蒙皮**的 GPU mesh：
        // 先注册带骨几何、把旧 id 记入延迟释放表（本帧已构建的 Draw 命令仍引用旧 id）。
        // 静止外观不变；摆动测试时按骨架蒙皮绘制。
        // （骨架注册表无释放接口，故这里只换 mesh，不重建骨架。）
        for (size_t i = 0; i < cloth_.size(); ++i) {
            ReplaceClothMesh(i, cloth_current_[i].mesh);
        }
        skin_msg_ = Format(
            "已蒙皮 %zu 顶点 / 种子 %zu（非种子 %zu, max %.1f mm）/ 焊接 %s %zu / 生长 %zu 轮",
            total_verts, total_seed, total_non_seed,
            static_cast<double>(max_body_dist_m * 1000.0f),
            weld_relative_ui_ ? "(相对局部边长)" : "(绝对距离)", total_weld,
            max_growth);
        LOG(INFO) << "软布自动蒙皮完成：" << skin_msg_;
    }

    // 求某 primitive 的固定点顶点 index（升序去重）：画笔选区 ∪ 可选「高度带」。
    // 高度带未设时只取画笔选区。越界下标跳过。
    std::vector<uint32_t> RelaxAnchorsForPrimitive(
        size_t prim, const std::vector<jpov::Vec3f>& positions) const {
        std::vector<uint32_t> out;
        if (prim < brush_.primitive_count()) {
            for (uint32_t idx : brush_.selected(prim)) {
                if (idx < positions.size()) {
                    out.push_back(idx);
                }
            }
        }
        if (relax_anchor_band_set_) {
            for (size_t i = 0; i < positions.size(); ++i) {
                const float y = positions[i].y();
                if (y >= relax_anchor_ymin_ && y <= relax_anchor_ymax_) {
                    out.push_back(static_cast<uint32_t>(i));
                }
            }
        }
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }

    // 由固定点自动推导布料的逐顶点松弛度（relax_derive.h）。固定点 = 画笔选区（各 primitive）
    // ∪ 可选「高度带」；每个有固定点的 primitive 各自推导，无固定点的 primitive 跳过。
    // 结果存 relax_lag_ratio_（本工具内）；**保存 glb 时**才注入 mesh 的 kRelax（见 StartSaveCloth）。
    // 注：变换 / 仿真不改顶点 index ⇒ 推导结果持续有效；补洞等**改顶点数**的操作会使某
    //     primitive 失效（顶点数不匹配时自动跳过，可用面板重新推导）。
    void RunDeriveRelax() {
        if (cloth_current_.empty()) {
            relax_msg_ = "衣服几何尚未就绪";
            return;
        }
        // ⚠️ **不要**在这里 SyncSimsToCloth()：几何以 cloth_current_ 为准（每次仿真 / 变换后
        //   都已同步到它），而仿真器的网格是**蒙皮前**的副本、不含 JOINTS/WEIGHTS —— 若在蒙皮
        //   后回拉几何会把蒙皮清掉（并与已注册 GPU mesh 的 flags 冲突 → UpdateMesh CHECK 崩）。
        //   松弛度是**逐顶点标注**，只读 positions，无需回拉几何。
        std::vector<std::vector<float>> result(cloth_current_.size());
        size_t prims_done = 0;
        size_t total_anchor = 0;
        size_t total_verts = 0;
        size_t total_unreach = 0;
        float max_geo = 0.0f;
        for (size_t i = 0; i < cloth_current_.size(); ++i) {
            const std::vector<jpov::Vec3f>& positions = cloth_current_[i].mesh.positions;
            const std::vector<uint32_t> anchors =
                RelaxAnchorsForPrimitive(i, positions);
            if (anchors.empty()) {
                continue;  // 该 primitive 无固定点：不动
            }
            RelaxDeriveStats stats;
            result[i] = DeriveLagRatioFromAnchors(
                cloth_current_[i].mesh, anchors, sim_weld_tolerance_, relax_radius_ui_,
                kRelaxDeriveSmoothPasses, &stats);
            ++prims_done;
            total_anchor += stats.anchor_count;
            total_verts += stats.vertex_count;
            total_unreach += stats.unreachable_count;
            max_geo = std::max(max_geo, stats.max_geodesic_m);
        }
        if (prims_done == 0) {
            // 无固定点 = 没得推。**保留**已有的推导 / 载入结果（误点一次按钮不该丢数据），只提示。
            relax_msg_ =
                "无固定点：先用 3D 画笔涂抹固定点（或设高度带），再推导（已有结果保留）";
            LOG(WARNING) << "松弛度推导：" << relax_msg_;
            return;
        }
        relax_lag_ratio_ = std::move(result);
        relax_msg_ = Format(
            "松弛度：%zu/%zu primitive，固定点 %zu，顶点 %zu（不连通 %zu），"
            "max测地 %.3f m（平滑 %d 轮）",
            prims_done, cloth_current_.size(), total_anchor, total_verts, total_unreach,
            static_cast<double>(max_geo), kRelaxDeriveSmoothPasses);
        LOG(INFO) << relax_msg_;
    }

    // base color alpha 一键归一（面板按钮，见 base_color_alpha.h）：把贴图 alpha 置 1（不透明）。
    //   - 画笔有选区 → 只处理「三顶点都被选中」的三角形覆盖的 texel（各 primitive 分别）；
    //     某 primitive 若无这样的三角形 → 跳过（不动其贴图）。
    //   - 画笔无选区 → 每个带 base color 贴图的 primitive 整图归一。
    // 结果：更新 cloth_current_ 的材质来源（内嵌 PNG 字节，供保存）+ 重新上传 GPU。
    void RunAlphaNormalize() {
        if (cloth_current_.empty()) {
            alpha_msg_ = "衣服几何尚未就绪";
            return;
        }
        const bool whole = !brush_.HasSelection();
        size_t done = 0;
        size_t skipped = 0;
        for (size_t i = 0; i < cloth_current_.size(); ++i) {
            const jpov::GltfTextureRef& ref = cloth_current_[i].material.base_color_tex;
            if (ref.empty()) {
                ++skipped;  // 无 base color 贴图：无 alpha 可归一
                continue;
            }
            std::vector<unsigned char> rgba;
            int w = 0;
            int h = 0;
            if (!DecodeImageRgba(ref.uri, ref.bytes, &rgba, &w, &h)) {
                ++skipped;
                continue;
            }
            if (whole) {
                NormalizeAlphaWholeImage(w, h, &rgba);
            } else {
                const std::vector<jpov::Vec2f> tris =
                    CollectSelectedTrianglesUv(cloth_current_[i].mesh, brush_.selected(i));
                if (tris.empty()) {
                    ++skipped;  // 该 primitive 没有被全部选中的三角形：不动它
                    continue;
                }
                NormalizeAlphaInUvTriangles(tris, w, h, &rgba);
            }
            std::vector<unsigned char> png;
            if (!EncodeRgbaToPng(rgba, w, h, &png)) {
                ++skipped;
                continue;
            }
            PublishBaseColorTexture(i, png);
            ++done;
        }
        alpha_msg_ = Format("base color alpha 归一：%zu 个 primitive（%s）、跳过 %zu",
                            done, whole ? "整图" : "选区三角形", skipped);
        LOG(INFO) << alpha_msg_;
    }

    // 把编辑后的 base color PNG 字节发布：更新 cloth_current_ 的材质来源 + 上传 GPU，
    // 并回收上一次的临时贴图（避免泄漏；**原始**贴图由 GltfObject 持有，不在此释放）。
    // Pre-condition: prim < cloth_current_.size()（且已上传资产，alpha_custom_tex_ 已就绪）。
    void PublishBaseColorTexture(size_t prim, const std::vector<unsigned char>& png) {
        CHECK_LT(prim, cloth_current_.size());
        CHECK_EQ(alpha_custom_tex_.size(), cloth_current_.size());
        const std::string key =
            "cloth_alpha_" + std::to_string(prim) + "_" + HashBytes(png);
        const uint32_t tex_id = RegisterTextureFromMemory(png, key);
        const uint32_t prev = alpha_custom_tex_[prim];
        if (prev != 0u && prev != tex_id) {
            ReleaseTexture(prev);
        }
        alpha_custom_tex_[prim] = tex_id;
        // 材质来源换成内嵌字节（保存时按内嵌图写回；下次归一从它继续解码，累计效果）。
        jpov::GltfTextureRef edited;
        edited.bytes = png;
        edited.key = key;
        cloth_current_[prim].material.base_color_tex = edited;
        cloth_.primitives[prim].material.base_color_tex = tex_id;
    }

    // 材料重置（“重置衣服”的一半）：恢复 base color 贴图为**启动时**的原始来源 + GPU 句柄，
    // 并回收本工具新上传的临时贴图。与 ResetClothMesh（几何重置）分开，便于各自复用/单测。
    void ResetClothMaterial() {
        for (size_t i = 0; i < alpha_custom_tex_.size(); ++i) {
            if (alpha_custom_tex_[i] != 0u) {
                ReleaseTexture(alpha_custom_tex_[i]);
                alpha_custom_tex_[i] = 0u;
            }
            if (i < cloth_current_.size()) {
                cloth_current_[i].material.base_color_tex = alpha_orig_ref_[i];
                cloth_.primitives[i].material.base_color_tex = alpha_orig_handle_[i];
            }
        }
        alpha_msg_ = "base color alpha 已重置";
        LOG(INFO) << alpha_msg_;
    }

    // 「重置衣服」按钮：几何重置（ResetClothMesh）+ 材料重置（ResetClothMaterial）。两者分开
    // 实现（后端可各自单独调用）；材质重置与蒙皮无关（贴图与权重无关）。
    void ResetCloth() {
        ResetClothMesh();
        ResetClothMaterial();
    }

    // 内容哈希（FNV-1a 64）：给编辑后的贴图生成内容相关的去重 key 后缀。
    static std::string HashBytes(const std::vector<unsigned char>& bytes) {
        uint64_t hash = 1469598103934665603ull;
        for (unsigned char b : bytes) {
            hash ^= static_cast<uint64_t>(b);
            hash *= 1099511628211ull;
        }
        char buf[17];
        snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(hash));
        return std::string(buf);
    }

    // ---- 资产包围盒的并集（相机自适应用）。----
    struct BoundsUnion {
        float min[3] = {0.0f, 0.0f, 0.0f};
        float max[3] = {0.0f, 0.0f, 0.0f};
        bool valid = false;
    };

    static void AccumulateBounds(const jpov::GltfObject& obj,
                                 BoundsUnion* out /*inout*/) {
        CHECK(out != nullptr);
        if (!obj.bounds_valid) {
            return;
        }
        for (int i = 0; i < 3; ++i) {
            if (!out->valid) {
                out->min[i] = obj.bounds_min[i];
                out->max[i] = obj.bounds_max[i];
            } else {
                out->min[i] = std::min(out->min[i], obj.bounds_min[i]);
                out->max[i] = std::max(out->max[i], obj.bounds_max[i]);
            }
        }
        out->valid = true;
    }

    // 按「人体 ∪ 衣服」两个资产的包围盒，把相机距离 R 自适当前夹。
    void FitViewToScene() {
        BoundsUnion bounds;
        AccumulateBounds(body_, &bounds);
        AccumulateBounds(cloth_, &bounds);
        if (!bounds.valid) {
            return;
        }
        // 把**地面高度**也纳入 y 范围：衣服会在重力下落到地面，若只按模型包围盒取景，
        // 落地过程可能跑出画面（无法一眼看到“砸地”效果）。
        bounds.min[1] = std::min(bounds.min[1], ground_y_);
        view_.R = ViewConfig::FitRadius(bounds.min, bounds.max, /*fov_deg*/ 60.0);
        LOG(INFO) << "场景包围盒 [" << bounds.min[0] << "," << bounds.min[1] << ","
                  << bounds.min[2] << "] ~ [" << bounds.max[0] << "," << bounds.max[1]
                  << "," << bounds.max[2] << "]，初始 R=" << view_.R;
        if (body_.bounds_valid) {
            LOG(INFO) << "  人体包围盒 [" << body_.bounds_min[0] << "," << body_.bounds_min[1]
                      << "," << body_.bounds_min[2] << "] ~ [" << body_.bounds_max[0]
                      << "," << body_.bounds_max[1] << "," << body_.bounds_max[2] << "]";
        }
        if (cloth_.bounds_valid) {
            LOG(INFO) << "  衣服包围盒 [" << cloth_.bounds_min[0] << "," << cloth_.bounds_min[1]
                      << "," << cloth_.bounds_min[2] << "] ~ [" << cloth_.bounds_max[0]
                      << "," << cloth_.bounds_max[1] << "," << cloth_.bounds_max[2] << "]";
        }
    }

    // 后台初始化进度页：整屏黑底（不透明）+ 居中白字。尺寸用**本帧窗口尺寸**。
    void DrawInitProgressScreen(const jpov::WindowInfo& winfo,
                                jpov::RenderCommandList* cmds) {
        const jpov::Color kBlack{0.0f, 0.0f, 0.0f, 1.0f};
        const jpov::Color kWhite{1.0f, 1.0f, 1.0f, 1.0f};
        cmds->DrawRect(/*pos*/ {0.0f, 0.0f}, /*size*/ {winfo.width, winfo.height},
                       kBlack);
        std::string msg = init_.progress_message();
        if (init_.state() == InitState::kDone && !gpu_uploaded_) {
            msg = "正在上传 GPU 资源...";
        }
        cmds->DrawText(msg.empty() ? "正在初始化..." : msg,
                       /*pos*/ {winfo.width * 0.5f, winfo.height * 0.5f},
                       /*font_size*/ 24.0f, kWhite,
                       jpov::TextAlignment::kCenter, kViewerFontAlias);
    }

    // 后台初始化失败页：整屏黑底 + 居中白字（出错原因）。尺寸用**本帧窗口尺寸**。
    void DrawInitFailedScreen(const jpov::WindowInfo& winfo,
                              jpov::RenderCommandList* cmds) {
        const jpov::Color kBlack{0.0f, 0.0f, 0.0f, 1.0f};
        const jpov::Color kWhite{1.0f, 1.0f, 1.0f, 1.0f};
        cmds->DrawRect(/*pos*/ {0.0f, 0.0f}, /*size*/ {winfo.width, winfo.height},
                       kBlack);
        const std::string msg = init_.error_message();
        cmds->DrawText(msg.empty() ? "初始化失败" : ("初始化失败：" + msg),
                       /*pos*/ {winfo.width * 0.5f, winfo.height * 0.5f},
                       /*font_size*/ 20.0f, kWhite,
                       jpov::TextAlignment::kCenter, kViewerFontAlias);
    }

    // 取路径的文件名部分（去目录），用于面板只读行避免长路径溢出。
    static std::string BaseNameOf(const std::string& path) {
        const size_t slash = path.find_last_of("/\\");
        return (slash == std::string::npos) ? path : path.substr(slash + 1);
    }

    // 极简 snprintf 包装（面板只读文本用）。
    static std::string Format(const char* fmt, ...) {
        char buf[512];
        va_list args;
        va_start(args, fmt);
        vsnprintf(buf, sizeof(buf), fmt, args);
        va_end(args);
        return std::string(buf);
    }

    bool show_panel_ = true;             // 是否绘制面板（headless 出图 = false）
    bool gpu_uploaded_ = false;          // 后台建图完成后是否已上传 GPU 资产（一次性）
    bool upload_screen_drawn_ = false;   // 是否已画过"上传中"页（见 TickInit 两帧安排）
    float ground_y_last_built_ = -3.0f;  // 上次建 quad 用的地面高度（变了才重建）

    jpov::Ui ui_;                        // 跨帧持有（滑条拖动态 / 聚焦态等内部记忆）

    static constexpr float kFontSize = 16.0f;
    static constexpr float kPanelRowH = 26.0f;  // 面板每行高度（DrawPanel / DrawLabel 共用）
};

}  // namespace clothing
}  // namespace jpov

#endif  // JPOV_CLOTHING_CLOTHING_TOOL_APP_H_
