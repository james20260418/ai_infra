# JPOV 用户手册

> **状态**：框架稿 · 2026-12-13（已 rebase 到 main `82d5b83c`，demo 批 1 / 批 2 已合入）
> **本 PR 的范围**：只定序章与目录、每章边界和写作顺序；**不写正文**。
> **读者**：使用 JPOV 库的工程师、运行 demo/tool 的用户、按 API 生成画面的 agent。
> **与设计文档的关系**：`docs/*.md` 回答「为什么这样设计」；本手册回答「怎么用」。

---

## 0. 序章：先建立全局图景

> 这一章回答三件事：**这本手册怎么读**、**JPOV 是什么 / 不是什么**、**它在你的系统里站哪一层**。
> 后面五章（Tutorial / 运行模型 / 管线 / 命令 / 工具）都建立在这张图景上。

### 0.1 这本手册怎么用

- **可见性约定**：`include/jpov/` 是唯一入口门面；`interface/` 放对外数据结构与命令；
  `src/` 是后端实现，不对外。手册正文只写前两者的 API，`src/` 里的东西一律标注「引擎内部」。
- **唯一定义处**：第 1 章 Tutorial 是**概念的唯一解释处**。后面章节第一次提到 PBR、CSM、SSR、
  WBO、froxel 这类词时，只写「见 Tutorial §x」，不再重复解释。
- **口径以实现为准**：CLI 参数、依赖开关、demo 状态（已落地 / 待做）全部按当前 `main` 的
  实际行为写；没实现的能力不写成既成事实，只进「待做」占位。
- **产物**：本目录的 Markdown 是手册源；后续由 pandoc 出单文件 `jpov_reference.html` 随 dist
  发布（构建脚本在下一个 PR，见 `docs/jpov_release_launch_design.md` P1）。
- **与 L0/L1/L2 三层地图的对应**（同一篇设计文档）：序章 = **L0 一页纸**；
  第 1~5 章 = **L1 每子系统一页**；附录 E 与各章末尾的「对应设计文档」= **L2 链到设计文档**。

### 0.2 读者与阅读路线

| 你是谁 | 建议顺序 |
|---|---|
| 第一次接触 JPOV / 3D 基础不牢 | 0.3 / 0.4 → 1.1 → 1.6 → 2 → 3 → 4.0 → 4.4 → 5.2（先跑 `skylight`） |
| 只做 2D / UI | 0.3 / 0.4 → 1.2 → 3.5 → 4.1 / 4.2 → 5.2（`sp_ui`；`canvas2d` 批 3 合入后补） |
| 只做 3D | 0.4 → 1.3 → 1.4 → 1.5 → 1.6 → 3.4 → 4.3 / 4.4 → 5.2（`model` / `skylight`） |
| 要接自己的宿主循环 | 0.4 → 2.1 / 2.3 → 3.1 / 3.2 → 4.7 |
| 只想跑工具 | 5 |

### 0.3 JPOV 是什么、不是什么

- **一句话**：一个「给定输入、产出一帧」的渲染库 —— 用户每帧填一次 `RenderCommandList`，
  `Renderer::Render` 负责把这一帧画出来。
- **不是什么**：不是游戏引擎（没有场景图 / 物理 / 脚本系统），不是后端与线程框架
  （不替你开线程、不管窗口事件循环），不是资源管理系统（纹理 / 网格 / 骨架的所有权
  与释放时机归宿主）。
- **三种使用者，三种交付形态**：

| 使用者 | 拿到什么 | 入口 |
|---|---|---|
| 库的使用者 | `include/jpov/` + `libjpov.a`（+ `jpov.pc` / `jpovConfig.cmake`） | `OneIteration` |
| demo 的读者 | 预编译 exe + 同级 `fonts/` / `assets/` | §5.2 |
| 工具的跑者 | 编辑器与离线工具 | §5.3 / §5.4 |

### 0.4 整体架构（一张图）

```text
你的程序（宿主）
  ├─ 窗口 / 输入 / 授时 / 线程 / 资源所有权          ← 宿主负责
  └─ 每帧提交：FrameTime + InputSnapshot + WindowInfo + RenderCommandList
                              │
                              ▼
  ┌────────────────── JPOV 库（libjpov.a）───────────────────┐
  │ JPOV::Renderer::Render(cmds, winfo)                      │
  │   1 阴影 → 2 天空/环境探针 → 3 不透明 3D                  │
  │   4 拾取(color-ID) → 5 SSR → 6 透明层(粒子/条带/水皮)     │
  │   7 雾与水体介质合成 → 8 高亮 → 9 bloom                   │
  │  10 tone map → 11 坏点修复 → 12 SMAA                      │
  └──────────────────────────┬───────────────────────────────┘
                             ▼
            2D 图元 / 文本 / 面板（在 SMAA 之后直接画）
                             ▼
                         屏幕像素
```

- 章节对应：`OneIteration` 契约见 §2.1；上面 12 步的真实顺序与依赖见 §3.4；
  每个绘制入口见第 4 章；库与宿主的职责划分见 §2.3。

### 0.5 API 分层与稳定性承诺

- **三层可见性**：`include/jpov/`（对外门面）→ `interface/`（对外数据结构与命令）→
  `src/`（后端实现，不对外，随时可改）。
- **L1 源码级承诺**：1.x 内 `#include` 照旧能编过，接口只增不删；
  **升级 JPOV 必须重新编译你的程序**（不承诺 ABI / L2）。
- **平台**：库以 Ubuntu 为主，1.0 不发 Windows `.dll`；Windows 交付**静态链接的 exe**（demo / tool）。

---

## 第 1~5 章：目录与写作边界

> 序章见上。下面 1~5 章本 PR 只定目录与每章边界（正文按章逐个 PR 写）。

### 1. Tutorial：从入门到精通

> 目标：让没系统学过 3D 管线的读者，先建立**能读懂后面章节的 context**。
> 写法：讲直觉、讲「它在解决什么问题」、给一个通俗例子；**不讲算法推导、不贴 shader**。

- 1.0 这一章怎么读：每节固定四块 —— 要建立的直觉 / 一个例子 / JPOV 里的入口 / 对应 demo
- 1.1 先建立三个直觉：一帧是什么、坐标怎么定、颜色为什么分线性/sRGB
- 1.2 2D：像素、alpha、UI 面板为什么是“画在最上面”
- 1.3 3D 基础：顶点、三角形、mesh、相机、投影、深度缓冲
  - 例子：为什么远处的物体会被近处的挡住；z-fighting 是什么
- 1.4 光照与材质：法线、方向光/点光、PBR 的 metal/roughness 到底在描述什么
  - 例子：同一块材质在正午和黄昏为什么看起来不一样
- 1.5 阴影：shadow map 的直觉 → 为什么需要 CSM → PCF 为什么能让边缘变软
  - 例子：近处阴影清晰、远处阴影糊，不是 bug，是分辨率分配
- 1.6 反射：环境贴图/IBL → **SSR 如何形成镜像**
  - 通俗版：把屏幕当镜子，沿反射方向在屏幕空间一步步走，撞到哪个像素就用它的颜色；撞不到就用环境贴图兜底
  - 边界：只能反射屏幕里有的东西；屏幕外/被挡住的内容会缺失（disocclusion）
  - JPOV 的定位：SSR 是 `env_specular` 的**精确化**，不是替代品
- 1.7 透明：alpha 混合、排序、WBO（加权混合 OIT）
  - 例子：为什么半透明物体顺序画反了颜色会错；WBO 如何用“加权平均”绕开排序
  - JPOV 的做法：粒子 / 条带 / 水皮各画进自己的 WBO 缓冲，再把**引擎内部**的
    `TransparentLayer` 交给同一个合成器（内部类型，见 `src/particles/particle_renderer.h`，用户不直接构造）
- 1.8 体积效果：雾、froxel、参与介质、水体吸收/散射
  - 例子：为什么远处的山会发灰；为什么水下越深越暗、越远越蓝
  - froxel 直觉：屏幕切小格 + 深度切片，每个格子算一次雾
- 1.9 后处理：HDR、Bloom、Tone map、SMAA、坏点修复
  - 例子：为什么太阳附近会“溢光”；为什么 HDR 要压回 LDR；为什么先修坏点再抗锯齿
- 1.10 骨骼、蒙皮、实例化、LAG
  - 例子：为什么同一个 mesh 能摆出一千个人；裙摆的“滞后”不是物理仿真
- 1.11 组合：把上面的技术按 JPOV 的真实 pass 顺序串一遍（对应第 3 章）
- 1.12 **JPOV 术语 vs 业界术语**（对照表，见下）
- 1.13 进阶路线与练习：每个概念对应跑哪个 demo、改哪个参数

**1.12 术语对照（初稿）**

| JPOV 用词 | 业界常见叫法 | 一句话解释 |
|---|---|---|
| `OneIteration` | frame update / render callback | 用户每帧填一次 `RenderCommandList` |
| `RenderCommandList` | draw list / command buffer | 一帧要画的所有东西 + 全局配置 |
| `Object3DCommand` | mesh draw call | 一个 PBR mesh 的一次绘制 |
| `InstancedObjectCommand` | instanced draw | 同一 mesh 的批量摆放 |
| `SkinnedMeshCommand` | skinned instanced draw | 同一骨架/ mesh 的批量蒙皮 |
| `PBRMaterial` | metallic-roughness material | base color / metal / rough / normal / AO / emissive |
| `CSM` | cascaded shadow maps | 按距离分层的 shadow map |
| `PCF` | percentage-closer filtering | 阴影边缘多点采样柔化 |
| `env_specular` | IBL specular | 用环境贴图估计镜面反射 |
| `SSR` | screen-space reflection | 屏幕空间内追反射射线 |
| `WBO` | weighted blended OIT | 不排序的近似透明合成 |
| `TransparentLayer` | transparent layer for compositing | 引擎内部：粒子/条带/水皮交给合成器的统一格式 |
| `froxel` | froxel volumetric fog | 屏幕格子 + 深度切片的雾 |
| `water skin` | water surface | 水面那一层界面 |
| `water medium` | participating water volume | 水体内部的吸收/散射介质 |
| `tone_mapping` | HDR tonemapping | 把 HDR 亮度压到屏幕可显示范围 |
| `outlier_lut` | dead-pixel / outlier fix | 单像素坏点修复（在 AA 之前） |
| `base_tint` | per-vertex color palette | 逐顶点颜色查表/调色 |
| `LAG` | secondary motion / lag | 布料/裙摆的滞后副运动 |
| `Strip16` / `Strip4` | ribbon / trail with N samples | 半透明条带，按采样数分命令 |

> 这张表会随正文补全；目的不是“统一业界”，而是让读者知道**JPOV 的黑话对应什么**。

**1.13 进阶路线与练习**

> 全部指 `tools/jpov/release_demos/<demo>/` 下的标准 demo（清单见 §5.2），
> 不指向开发期 viewer —— viewer 不再是最终入口。

| 概念 | 先跑这个 demo | 建议动手改什么 |
|---|---|---|
| 2D 图元 / UI | `sp_ui` | 加一个按钮、改 alpha、切中英/折叠 |
| PBR 材质 | `model` | metal / roughness / 法线贴图、单位切换 |
| CSM 阴影 | `lighting` | 太阳角度、点光 tile、阴影 A/B |
| SSR / IBL | `ssr-mirror` / `skylight` | 四种地面材质、开/关 SSR 看反射差异 |
| 粒子 | `particles` | 发射率、颜色、软深度 |
| 条带 / 水 | `strip` / `water` | 条带采样档、水体吸收、水下机位 |
| 雾 | `fog` | 雾浓度、光源位置、硬边 vs 圆角 |
| 蒙皮 / 骨骼 | `skinning`（批 3） | 播放动画、换 pose、LAG |
| 拾取 / 高亮 | `picking` | 点物体、看描边与遮挡 |
| 实例化 / 层级 | `instancing` | per-instance 颜色/变换、数量档 |
| 后处理 | `postfx`（批 3） | 曝光、bloom、SMAA、坏点 |

### 2. 运行模型与宿主分工

> 定位、分层、稳定性承诺已在 **§0.3 / §0.5** 讲完，本章不重复；这里只讲「一帧怎么跑起来」和
> 「哪些事不是 JPOV 干的」。

- 2.1 核心运行模型：一帧 = 一次 `OneIteration`（概念见 Tutorial 1.1，数据流见 §3.1）
  - 回调签名、返回值、允许在里面做什么 / 不允许做什么（不阻塞、不销毁正在被画的资源）
- 2.2 帧输入：`FrameTime`、`InputSnapshot`、`WindowInfo`、`Camera` 各自负责什么
- 2.3 宿主职责边界：窗口事件循环、输入分发、授时、线程模型、资源所有权与释放时机
- 2.4 能力地图：2D / 3D / PBR / SSR / 水 / 雾 / 粒子 / UI / 骨骼（各自对应哪个 demo / 设计文档）
- 2.5 最小可运行示例（约 30 行，后续补）

**本章要回答**：我的主循环长什么样？JPOV 什么时候被调用？哪些职责必须我自己扛？
**不写**：具体 API 参数（放第 4 章）、安装步骤（放附录 D）、pass 内部顺序（放第 3 章）。

### 3. 一帧内的渲染管线

- 3.1 总数据流：宿主 → `FrameTime` / `InputSnapshot` / `WindowInfo` → `OneIteration` → `RenderCommandList` → `Renderer::Render` → 像素
- 3.2 帧输入在管线里的消费点：`Camera`/viewport 决定 FBO 与裁剪；`FrameTime` 驱动动画/粒子采样；`InputSnapshot` 只给应用与调试面板（引擎只保留 F3）。字段定义见 §2.2
- 3.3 `RenderCommandList` 的组成：命令池 + `order` + 全局配置（光照 / 天空 / 水 / 后处理）
- 3.4 3D pass 顺序（按 `Renderer::Render` 的真实调用序）：
  `shadow → sky（含环境探针 Cube）→ 不透明 3D（instanced / object3d / skeleton）→ 拾取（color-ID）→ SSR（属性趟 + 不透明反射）→ 透明层 WBO（粒子 → 条带 4/8/16/32 → 水皮；水上机位再追加水皮 SSR 的 query + 着色两趟）→ 雾场 build + 合成（雾 + 水体介质 + 透明层交替积分）→ highlight → bloom → tone map → outlier_lut → SMAA → 2D`
  - 拾取是独立一趟（画 ID 缓冲供 `last_pick()` 回读），**不是** SSR 的一部分。
  - 2D 排在最后，见 3.5。
- 3.5 2D pass 与 3D 的关系：2D 在 **SMAA 之后**直接画到窗口 FBO（输出分辨率），不参与 3D 深度/光照，
  **也不经过 outlier_lut 与 SMAA** —— 这就是 UI 文字比 3D 画面锐的原因（直觉见 Tutorial 1.2）。
- 3.6 Renderer 内部模块关系（括号内为真实类型名）：
  `Renderer`（编排，含 bloom 四趟 shader，没有独立的 Bloom 类）/ `Primitives2DRenderer` / `Primitives3DRenderer` / `Object3DRenderer` / `SkeletonRenderer` / `ParticleRenderer` / `StripRenderer` / `WaterSkinRenderer` / `FogRenderer + FogCompositeRenderer` / `SsrChain` / `SmaaRenderer` / `OutlierLutRenderer` / `TextureManager` / `ShaderManager` / `MeshManager` / `SkeletonManager`
- 3.7 资源生命周期：注册 / 引用 / 帧边界 / 尺寸变化 / 释放
- 3.8 关键开关与依赖矩阵：`tone_mapping`、HDR、MRT 场景深度、SMAA/outlier、SSR、env_specular、water skin/medium
- 3.9 一帧数据流图（ASCII，占位）：与 §0.4 的概览图分工 —— 0.4 画库边界，这里画每趟的输入/输出纹理

**本章要回答**：我的命令最后在哪个 pass 被消费？2D 和 3D 为什么不会互相遮挡？
**不写**：每个 pass 的 shader 实现细节（放设计文档）。

### 4. RenderCommand 绘制入口

> 本章只讲“怎么调”。概念解释一律回 Tutorial，例如 `见 Tutorial 1.6`。

#### 4.0 公共约定

- 坐标系：2D 左上原点、像素单位；3D 世界空间、右手系（Tutorial 1.1/1.3）
- 颜色：线性空间 / sRGB 的边界；alpha 与混合（Tutorial 1.1/1.7）
- 绘制顺序：`cmds.order` 的语义；2D 与 3D 各自独立
- 默认值：未设置时的行为（零开销 / 不画 / 默认光）
- 约束：哪些命令要求 `tone_mapping=true`，哪些要求 `sky` / `water` / `env_specular`
- 常见错误：参数顺序、未注册资源、空 viewport、纹理槽上限

#### 4.1 2D 图元

| 入口 | 命令体 | 用途 | 状态 |
|---|---|---|---|
| `DrawRect` | `Rect2DCommand` | 实心矩形 | 待写 |
| `DrawCircle` | `Circle2DCommand` | 圆 / 圆环 | 待写 |
| `DrawPolyline` | `Polyline2DCommand` | 折线 / 线段带 | 待写 |
| `DrawRoundRect` | `RoundRect2DCommand` | 圆角矩形 | 待写 |
| `DrawFillRect` | `FillRect2DCommand` | 渐变/填充矩形 | 待写 |
| `DrawArc2D` | `Arc2DCommand` | 圆弧 / 扇形 | 待写 |
| `DrawStrip2D` | `Strip2DCommand` | 2D 条带 | 待写 |

每节固定写：函数签名、字段含义、坐标/单位、混合与深度行为、最小示例、常见错误。

#### 4.2 2D 图像 / 文本 / 面板

| 入口 | 命令体 | 用途 | 状态 |
|---|---|---|---|
| `DrawImage` | `Image2DCommand` | 纹理贴图 / 图标 | 待写 |
| `DrawText` | `Text2DCommand` | 2D 文本（字体别名/字号/对齐） | 待写 |
| `DrawPlate` | `Plate2DCommand` | 九宫格面板 / 底板 | 待写 |

补充：字体注册（`Config::fonts`）、`MeasureTextWidth`、文本对齐与 DPI 缩放。

#### 4.3 3D 图元

| 入口 | 命令体 | 用途 | 状态 |
|---|---|---|---|
| `DrawLine3D` | `Line3DCommand` | 世界空间线段 | 待写 |
| `DrawTriangle3D` | `Triangle3DCommand` | 单三角形 / 调试面片 | 待写 |
| `DrawStrip3D` | `Strip3DCommand` | 3D 条带（轨迹/丝带） | 待写 |
| `DrawText3D` | `Text3DCommand` | 世界空间文本（深度测试） | 待写 |

#### 4.4 3D 模型 / 实例 / 蒙皮

| 入口 | 命令体 | 用途 | 状态 |
|---|---|---|---|
| `DrawObject3D` | `Object3DCommand` | 单个 PBR 模型 | 待写 |
| `DrawGltfObject` | 展开为多个 `Object3DCommand` | 整个 glTF 对象 | 待写 |
| `DrawInstancedObject` | `InstancedObjectCommand` | 同 mesh 批量摆放（植被/道具） | 待写 |
| `DrawMeshWithSkeleton` | `SkinnedMeshCommand` | 骨骼蒙皮批量（人群/LAG） | 待写 |

补充：`PBRMaterial`、alpha mode（opaque/mask）、double-sided、`WindCommand`、`ssr_reflector`、`picking_id`、`highlight`。
概念回看：PBR 见 Tutorial 1.4；蒙皮/实例化见 1.10。

#### 4.5 特效：粒子 / 条带 / 水 / 天空 / 雾 / 风

| 入口 | 命令体 | 用途 | 状态 |
|---|---|---|---|
| `DrawParticles` | `ParticleRenderCommand` | 广告牌粒子（火/烟/余烬） | 待写 |
| `DrawStrip4Batch` / `8` / `16` / `32` | `TranslucentStrip*Batch` | 半透明条带，按采样数分四条命令 | 待写 |
| `water` | `WaterCommand` | 水皮 / 水体介质 / 水下照明衰减 | 待写 |
| `sky` | `SkyCommand` | 程序化天空 / 日月 / 环境探针 | 待写 |
| `point_fogs` / `fog` | `PointFog` / `FogParams` | froxel 体积雾 | 待写 |
| `Object3DCommand::wind` | `WindCommand` | 逐物体植被风 | 待写 |

补充：透明层的代表深度、与雾/介质的合成顺序、水下相机的特殊行为。
概念回看：透明见 Tutorial 1.7；体积见 1.8。

#### 4.6 后处理与环境

| 配置 | 作用 | 依赖 | 状态 |
|---|---|---|---|
| `tone_mapping` | HDR → LDR（ACES） | 开 HDR 路径 | 待写 |
| `exposure` / `grade` / `final_contrast` / `final_brightness` | 曝光与色彩分级 | `tone_mapping` | 待写 |
| `bloom` | HDR 高亮提取 + 模糊 | `tone_mapping` | 待写 |
| `smaa` | 后处理抗锯齿 | `tone_mapping` + 非空 viewport | 待写 |
| `outlier_lut` | 离群点修复（在 SMAA 之前） | `tone_mapping` | 待写 |
| `highlight_style` | 物体描边 | 物体 `highlight=true` | 待写 |
| `pick` | color-ID 拾取 | `picking_id>0` | 待写 |
| `ssr` | 屏幕空间反射 | `env_specular` + `sky` + HDR | 待写 |
| `env_specular` | 环境镜面 IBL | `sky` | 待写 |
| `debug_overlay` | F3 HUD | 无 | 待写 |

概念回看：HDR/tonemap/bloom/AA 见 Tutorial 1.9；SSR/IBL 见 1.6。

#### 4.7 资源注册与释放

- `RegisterTexture` / `RegisterTextureFromMemory` / `ReleaseTexture`
- `RegisterMesh` / `ReleaseMesh`
- `LoadGltf` / `ReleaseGltf`
- `RegisterSkeleton` / `ReleaseSkeleton`
- ID 生命周期、帧边界、重复注册去重规则、失败时的行为（CHECK / LOG(FATAL)）

#### 4.8 命令速查表与默认值

- 一张总表：入口 → 命令体 → 2D/3D → 依赖 → 默认值 → 典型用途
- 一张“不要这样用”表：常见误用与后果
- 一张“最小示例索引”：每个入口对应 `release_demos/<demo>/` 里的哪一行（清单见 5.2）

#### 4.9 常见错误与约束

- `smaa` / `outlier_lut` 需要 `tone_mapping=true`
- `env_specular` 需要 `sky`
- 水皮需要 HDR + sky
- 点光源上限 255、纹理槽上限、FBO/viewport 非空
- 2D 在 tone map 之后，颜色不要再做 gamma 假设
- 未注册的 mesh/texture/skeleton 会 CHECK

**本章要回答**：我要画这个元素，应该调哪个入口？参数怎么填？会受哪些全局开关影响？
**不写**：每个 shader 的数学推导（放设计文档）。

### 5. JPOV 工具的使用

#### 5.1 工具总览与通用约定

- 一个工具 = 一个可执行体；Linux 必出，Windows 能出则出；Python 侧工具给脚本入口 + 依赖说明
- **资源相对 exe 解析**：`fonts/` / `assets/` 与 exe 同级，不读 CWD
- **通用参数（当前实现）**：`--help`、`--capture <png>`、`--ui-capture <png>`、`--collapsed`、
  `--size <W>x<H>`、`--lang zh|en`；demo 另有 `--selfcheck`（`skylight` 例外，见 §5.2）
  - 没有 `--version`（版本看 release 包目录名 / `jpovConfigVersion.cmake`）；没有 `--log-dir`（日志位置固定，见下）
- **日志**：固定写 exe 同级 `jpov_debug.log`；崩溃时另存 `jpov_debug.log.crash.<YYYYmmdd-HHMMSS>.log`
- **退出码**：`0` 成功 / 非 `0` 失败（码表见 §5.6）
- 收录范围：**随 release 发布、外部用户能自己跑出结果**的工具。开发期 `legacy/`、`spikes/`
  与内部烘焙链（`genVolume`，见 §5.4）不进正文；附录 F 记待办与已知限制

#### 5.2 标准 Demo（1.0 对外的“查看器”）

> **demo 清单已定稿**：`docs/jpov_release_demo_design.md` §4 名录总表（14 个）。
> 原 16 个开发期 viewer **不再作为最终入口**：成熟能力迁移到 `release_demos/<name>/`，
> viewer 保持原样、不再加新东西；未迁移的留在 `tools/jpov/legacy/` 或开发期 viewer 目录，
> 不进本手册正文章节。

**现状（2026-12-13）**：`skylight` + 批 1（`ssr-mirror` / `lighting` / `particles` /
`sp_ui` / `instancing`）+ 批 2（`water` / `fog` / `strip` / `model` / `picking`）共 **11 个已落地**；
批 3（`skinning` / `canvas2d` / `postfx`）待做，本表先占位、合入后补正文。

| # | demo | 一句话 | 主要看什么 | 源码目录 | 状态 |
|---|---|---|---|---|---|
| 1 | `skylight` | 天光参数如何改变整个画面 | 天光梯度、日月切换、季节色温、IBL 探针 | `release_demos/skylight/` | ✅ |
| 2 | `ssr-mirror` | 四种地面上的 SSR 反射阶梯 | 镜面/金属/石砖/岩石四段对比、SSR 开关差异 | `release_demos/ssr-mirror/` | ✅ |
| 3 | `water` | 全局水：海面 + 船 + 蓝人 + 水下 | 水皮/水体吸收、水上/水下两机位、质量档 | `release_demos/water/` | ✅ |
| 4 | `lighting` | 材质阶梯 + 点光 tile + 阴影 A/B | PBR 通道、点光上限、CSM 与 PCF | `release_demos/lighting/` | ✅ |
| 5 | `fog` | 局部 box 雾：god ray / 自发光 / 圆角 | 光柱、火盆 emission、硬边 vs 圆角 | `release_demos/fog/` | ✅ |
| 6 | `particles` | 火/烟/余烬/水花：发光 vs 吸收 | 发射器参数、软深度、透明合成 | `release_demos/particles/` | ✅ |
| 7 | `sp_ui` | 控件全集 + 中英 + 折叠 | 面板/按钮/滑条、主题、折叠布局 | `release_demos/sp_ui/` | ✅ |
| 8 | `strip` | 半透明条带 + 采样档 A/B | 4/8/16/32 采样差异、覆盖集 vs 加法集 | `release_demos/strip/` | ✅ |
| 9 | `instancing` | 一次 draw 画 N 份，per-instance 状态 | 实例属性/变换、数量档与预算 | `release_demos/instancing/` | ✅ |
| 10 | `model` | 真实 glTF：材质通道 / 包围盒 / 单位 | 材质档、包围盒自适应、cm/mm 单位 | `release_demos/model/` | ✅ |
| 11 | `picking` | 三类 renderer 都能点选 + 描边 | color-ID 拾取、屏幕空间描边、遮挡外包络 | `release_demos/picking/` | ✅ |
| 12 | `skinning` | 蒙皮/动画/粗细/局部旋转/LAG | 骨骼动画、体型参数、LAG 副运动 | `release_demos/skinning/` | 批 3 |
| 13 | `canvas2d` | 2D 图元 + 文字 + 平滑折线 | 图元全集、文本对齐/DPI、九宫格面板 | `release_demos/canvas2d/` | 批 3 |
| 14 | `postfx` | 曝光/分级/bloom/SMAA/坏点 | HDR 后处理链顺序、各开关单独效果 | `release_demos/postfx/` | 批 3 |

**怎么跑**（每个 demo 一样，正文只写一次，各 demo 页引用本节）：

```bash
# 默认：先 export_dist.sh 出双平台发布包，再用发布包编译本 demo
cd tools/jpov/release_demos/<demo> && ./build_demo.sh
# 快速迭代：复用 output/jpov_dist/ 下最新包，不重新 export
./build_demo.sh --no-export
# 产物：output/release_demos/<demo>/{linux,windows}/<demo>_demo[.exe]
```

**每个 demo 页固定结构**（= `release_demos/README.md` §二 第 11 条的 8 节模板，现有 demo 的
README 已按它写；手册页在后面追加两项）：

1. **一句话**：这个 demo 回答什么问题
2. **画面里有什么**：演员表（谁在演什么、hero 机位）
3. **核心 20 行在哪**：教学点标注位置，外壳代码标「照抄即可，不是本课内容」
4. **动手改一改**：3 个由浅到深的实验（改参数 → 改场景 → 改代码）
5. **参数表**：每个旋钮的物理含义、单位、默认值与合理范围（中英双语，F3 默认开）
6. **看到 X 说明 Y**：排错表（跑不起来 / 画面不对 / 性能超预算）
7. **已知边界**：引擎级限制，不是本 demo 的锅
8. **下一课**：前置与后续 demo
9. **实测性能**（手册追加）：本机 llvmpipe 默认档 ms @ 1280×720，低档 960×540
10. **对应设计文档**（手册追加）：这个能力「为什么这样设计」看哪篇 `docs/jpov_*.md`

**验收尺寸矩阵**（每个 demo 页都适用）：1280×720 / 960×540 必过，900×600 最小窗口，
中英双语 × 面板折叠；`--capture` 出干净图、`--ui-capture` 出带面板图。

**自检命令**：批 1 / 批 2 的 10 个 demo 用 `--selfcheck`（退 0 = 通过）；
`skylight` 例外 —— 目前是 `--diag`（出诊断图）/ `--smoke <png>`，尚未统一到 `--selfcheck`
（记在附录 F 待办）。

> 正文写作顺序：先按批 1/批 2 已落地的 demo 写，批 3 合入后补三节；
> 不写“计划中但未实现”的能力。

#### 5.3 编辑器（Editors）

| 工具 | 一句话 | 状态 |
|---|---|---|
| `jpov_model_editor` | 模型平移/旋转/缩放 + 平面裁剪 + 保存 glb | 待写 |
| `jpov_clothing_tool` | 衣服对齐 / 自动蒙皮 / 保存带骨骼 glb | 待写 |

#### 5.4 离线 / 批处理工具

| 工具 | 一句话 | 状态 |
|---|---|---|
| `gen3d/static` | 文本/图片 prompt → 静态 PBR GLB（需要外部生成服务/额度） | 待写 |
| `gen3d/skeleton` | prompt → 带 Mixamo 骨架的 GLB（同上） | 待写 |
| `mocap` | 视频/连环画 → Mixamo23 骨骼动画 FBX（实验性） | 待写 |
| `vegetation_tool_v2` | shape + bark + leaf → 植物 GLB（含风数据） | 待写 |
| `texture_tool` | 法线贴图 / seamless 化 | 待写 |
| `depth_tool` | 单图深度（MoGe）/ 法线积分 | 待写 |
| `2d_inpaint` | 给四边、补中间（quilting / criminisi） | 待写 |

> **不收的工具**：`genVolume`（Mantaflow / OpenVDB → `.jpovvol` + flipbook）是给**体积火 / 粒子**
> 烘资产的内部链，依赖上游仿真运行时、产出不面向第三方，故不进本手册。
> 收录判据：**外部用户能自己跑出结果**（有自己的输入、能独立运行），不是「仓库里有」。

#### 5.5 每个工具的标准页模板

每节固定结构，保证用户能快速扫读：

1. **一句话**：这个工具解决什么问题
2. **输入 / 输出**：文件格式、路径约定
3. **最短可跑命令**：相对路径、从哪个目录起
4. **参数表**：名称 / 默认值 / 范围 / 说明（先手工维护；`--dump-args` 未实现）
5. **典型工作流**：2~3 个真实例子
6. **截图 / 产物**：预期效果
7. **已知限制**：平台、依赖、性能

#### 5.6 退出码 / 日志 / 截图约定

- `0` = 成功；非 `0` = 失败（当前 demo：参数错误退 `2`；`--selfcheck` 不过退 `1`；完整码表待补）
- 日志：同时写 stderr 与 exe 同级 `jpov_debug.log`（**没有** `--log-dir`）；崩溃另存时间戳副本
- `--capture <path>` / `--ui-capture <path>`：路径相对 CWD，缺的目录会自动创建；
  写盘失败直接 `CHECK` 中止（日志出现 `Failed to write PNG`）
- `--selfcheck` 的 stdout JSON：`{"demo": "<name>", "checks": [{"name","ok","detail"}...], "ok": true|false}`

#### 5.7 常见问题

- 起不来：DISPLAY / Xvfb / 驱动 / GL 版本
- 字体缺失：`fonts/` 是否随 exe
- 找不到资产：相对路径与 exe 目录
- 截图黑屏：是否 headless、是否开了 HDR 后处理
- Windows 双击闪退：看 exe 同级 `jpov_debug.log`（崩溃还有 `.crash.<时间戳>.log`），
  或用 `--selfcheck`（`skylight` 用 `--diag` 出诊断图）

---

## 附录

- **A 术语表**：完整版术语对照（Tutorial 1.12 是入门版）
- **B 公共头文件与 API 稳定性**：`include/jpov/`、`interface/`、`src/` 的边界；L1 承诺
- **C CLI 参数索引**：所有工具的 `--help` 汇总（先手工维护；`--dump-args` 只是设计目标、
  尚未实现，实现后再改为生成 + CI diff 校验）
- **D 版本、安装与升级**：release 包、`jpov.pc`、`jpovConfig.cmake`、升级必须重编
- **E 设计文档索引**：每篇 `docs/jpov_*.md` 一句话 + 适用读者
- **F 已知问题**：known issues、平台差异、未实现能力
  - 手册待办：`skylight` 自检统一到 `--selfcheck`（当前 `--diag` / `--smoke`）；
    `--dump-args` 未实现（附录 C 暂手工维护）；`--version` 未实现（版本看包目录名 / `jpovConfigVersion.cmake`）

---

## 写作与验收约定（本 PR 的检查项）

- [x] 序章先放全局图景：手册用法 / 阅读路线 / 定位（是什么·不是什么·三种使用者）/ 整体架构图 / API 分层与 L1 承诺
- [x] 目录覆盖用户提出的四块：定位 / 管线 / RenderCommand / 工具
- [x] Tutorial 按「从入门到精通」覆盖 PBR、CSM、SSR、WBO、froxel、tonemap、蒙皮等概念
- [x] Tutorial 讲直觉和例子，不讲算法推导、不贴 shader
- [x] 第 2~5 章第一次提到概念时，只引用 Tutorial 章节号，不重复解释
- [x] 每章有明确的“回答什么问题”和“不写什么”
- [x] 第 4 章按 2D / 3D / 特效 / 后处理分组，不按文件顺序堆砌
- [x] 第 5 章编辑器 / 离线工具已定型；查看器（5.2）已按 demo 清单定稿为 14 个标准 demo（批 3 留占位）
- [x] 只写序章与目录，第 1~5 章正文留给后续 PR；不复制设计文档；不承诺未实现的能力
- [x] 后续正文的每个 API 条目都能追到代码或已有设计文档
- [x] **事实核对**：CLI 参数、日志位置、自检命令、依赖开关、demo 名单/状态逐条对过当前 `main`
      （`--version` / `--log-dir` / `--dump-args` 均未实现，不写进手册）
- [ ] **待办（附录 F）**：`skylight` 自检统一到 `--selfcheck`；`--dump-args` 实现后由它生成附录 C
