# JPOV 用户手册

> **状态**：框架稿 · 2026-12-04
> **本 PR 的范围**：只定目录、每章边界和写作顺序；**不写正文**。
> **读者**：使用 JPOV 库的工程师、运行 demo/tool 的用户、按 API 生成画面的 agent。
> **与设计文档的关系**：`docs/*.md` 回答「为什么这样设计」；本手册回答「怎么用」。

---

## 0. 阅读路线

| 你是谁 | 建议顺序 |
|---|---|
| 第一次接触 JPOV | 1 → 2 → 3.0 → 3.4 → 4.2 |
| 只做 2D / UI | 2.5 → 3.1 / 3.2 → 4.2（ui / sp_ui / text） |
| 只做 3D | 2.4 → 3.3 / 3.4 → 4.2（model / skylight） |
| 要接自己的宿主循环 | 1.4 / 1.5 → 2.1 / 2.2 → 3.7 |
| 只想跑工具 | 4 |

---

## 目录

### 1. JPOV 库的定位

- 1.1 一句话定位：一个「给定输入、产出一帧」的渲染库
- 1.2 不是什么：不是游戏引擎、不是后端/线程框架、不是资源管理系统
- 1.3 三种使用者与三种交付形态（库 / demo / tool）
- 1.4 核心运行模型：一帧 = 一次 `OneIteration`
- 1.5 与宿主的分工：窗口、输入、授时、线程、资源所有权
- 1.6 API 分层：`include/jpov/`、`interface/`、`src/` 的可见性
- 1.7 平台与版本承诺：Ubuntu-only 库、Windows 静态 exe、L1 源码级
- 1.8 能力地图：2D / 3D / PBR / SSR / 水 / 雾 / 粒子 / UI / 骨骼
- 1.9 最小可运行示例（约 30 行，后续补）

**本章要回答**：JPOV 在系统里站哪一层？我该把哪些职责留给宿主？
**不写**：具体 API 参数（放第 3 章）、安装步骤（放附录 D）。

### 2. 一帧内的渲染管线

- 2.1 总数据流：宿主 → `FrameTime` / `InputSnapshot` / `WindowInfo` → `OneIteration` → `RenderCommandList` → `Renderer::Render` → 像素
- 2.2 帧输入：`FrameTime`、`InputSnapshot`、`WindowInfo`、`Camera` 各自负责什么
- 2.3 `RenderCommandList` 的组成：命令池 + `order` + 全局配置（光照 / 天空 / 水 / 后处理）
- 2.4 3D pass 顺序：
  `shadow → sky → 不透明 3D（instanced / object3d / skeleton）→ SSR(opaque) → 透明层（粒子 / 条带 / 水皮）→ fog build + composite → highlight → bloom → tone map → outlier → SMAA`
- 2.5 2D pass 与 3D 的关系：2D 在 tone map **之后**、输出分辨率下覆盖；2D 不参与 3D 深度/光照
- 2.6 Renderer 内部模块关系：
  `Renderer`（编排）/ `Primitives2D/3D` / `Object3DRenderer` / `SkeletonRenderer` / `ParticleRenderer` / `StripRenderer` / `WaterSkinRenderer` / `FogRenderer + FogCompositeRenderer` / `SsrChain` / `SmaaRenderer` / `OutlierLutRenderer` / `Bloom` / `TextureManager` / `ShaderManager` / `MeshManager` / `SkeletonManager`
- 2.7 资源生命周期：注册 / 引用 / 帧边界 / 尺寸变化 / 释放
- 2.8 关键开关与依赖矩阵：`tone_mapping`、HDR、MRT 场景深度、SMAA/outlier、SSR、env_specular、water skin/medium
- 2.9 一帧数据流图（ASCII，占位；实现见本节正文）

**本章要回答**：我的命令最后在哪个 pass 被消费？2D 和 3D 为什么不会互相遮挡？
**不写**：每个 pass 的 shader 实现细节（放设计文档）。

### 3. RenderCommand 绘制入口

#### 3.0 公共约定

- 坐标系：2D 左上原点、像素单位；3D 世界空间、右手系
- 颜色：线性空间 / sRGB 的边界；alpha 与混合
- 绘制顺序：`cmds.order` 的语义；2D 与 3D 各自独立
- 默认值：未设置时的行为（零开销 / 不画 / 默认光）
- 约束：哪些命令要求 `tone_mapping=true`，哪些要求 `sky` / `water` / `env_specular`
- 常见错误：参数顺序、未注册资源、空 viewport、纹理槽上限

#### 3.1 2D 图元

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

#### 3.2 2D 图像 / 文本 / 面板

| 入口 | 命令体 | 用途 | 状态 |
|---|---|---|---|
| `DrawImage` | `Image2DCommand` | 纹理贴图 / 图标 | 待写 |
| `DrawText` | `Text2DCommand` | 2D 文本（字体别名/字号/对齐） | 待写 |
| `DrawPlate` | `Plate2DCommand` | 九宫格面板 / 底板 | 待写 |

补充：字体注册（`Config::fonts`）、`MeasureTextWidth`、文本对齐与 DPI 缩放。

#### 3.3 3D 图元

| 入口 | 命令体 | 用途 | 状态 |
|---|---|---|---|
| `DrawLine3D` | `Line3DCommand` | 世界空间线段 | 待写 |
| `DrawTriangle3D` | `Triangle3DCommand` | 单三角形 / 调试面片 | 待写 |
| `DrawStrip3D` | `Strip3DCommand` | 3D 条带（轨迹/丝带） | 待写 |
| `DrawText3D` | `Text3DCommand` | 世界空间文本（深度测试） | 待写 |

#### 3.4 3D 模型 / 实例 / 蒙皮

| 入口 | 命令体 | 用途 | 状态 |
|---|---|---|---|
| `DrawObject3D` | `Object3DCommand` | 单个 PBR 模型 | 待写 |
| `DrawGltfObject` | 展开为多个 `Object3DCommand` | 整个 glTF 对象 | 待写 |
| `DrawInstancedObject` | `InstancedObjectCommand` | 同 mesh 批量摆放（植被/道具） | 待写 |
| `DrawMeshWithSkeleton` | `SkinnedMeshCommand` | 骨骼蒙皮批量（人群/LAG） | 待写 |

补充：`PBRMaterial`、alpha mode（opaque/mask/blend）、double-sided、`WindCommand`、`ssr_reflector`、`picking_id`、`highlight`。

#### 3.5 特效：粒子 / 条带 / 水 / 天空 / 雾 / 风

| 入口 | 命令体 | 用途 | 状态 |
|---|---|---|---|
| `DrawParticles` | `ParticleRenderCommand` | 广告牌粒子（火/烟/余烬） | 待写 |
| `DrawStrip4Batch` / `8` / `16` / `32` | `TranslucentStrip*Batch` | 半透明条带，按采样数分四条命令 | 待写 |
| `water` | `WaterCommand` | 水皮 / 水体介质 / 水下照明衰减 | 待写 |
| `sky` | `SkyCommand` | 程序化天空 / 日月 / 环境探针 | 待写 |
| `point_fogs` / `fog` | `PointFog` / `FogParams` | froxel 体积雾 | 待写 |
| `Object3DCommand::wind` | `WindCommand` | 逐物体植被风 | 待写 |

补充：透明层的代表深度、与雾/介质的合成顺序、水下相机的特殊行为。

#### 3.6 后处理与环境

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

#### 3.7 资源注册与释放

- `RegisterTexture` / `RegisterTextureFromMemory` / `ReleaseTexture`
- `RegisterMesh` / `ReleaseMesh`
- `LoadGltf` / `ReleaseGltf`
- `RegisterSkeleton` / `ReleaseSkeleton`
- ID 生命周期、帧边界、重复注册去重规则、失败时的行为（CHECK / LOG(FATAL)）

#### 3.8 命令速查表与默认值

- 一张总表：入口 → 命令体 → 2D/3D → 依赖 → 默认值 → 典型用途
- 一张“不要这样用”表：常见误用与后果
- 一张“最小示例索引”：每个入口对应 `demos/` 里的哪个文件

#### 3.9 常见错误与约束

- `smaa` / `outlier_lut` 需要 `tone_mapping=true`
- `env_specular` 需要 `sky`
- 水皮需要 HDR + sky
- 点光源上限 255、纹理槽上限、FBO/viewport 非空
- 2D 在 tone map 之后，颜色不要再做 gamma 假设
- 未注册的 mesh/texture/skeleton 会 CHECK

**本章要回答**：我要画这个元素，应该调哪个入口？参数怎么填？会受哪些全局开关影响？
**不写**：每个 shader 的数学推导（放设计文档）。

### 4. JPOV 工具的使用

#### 4.1 工具总览与通用约定

- 一个工具 = 一个可执行体；Linux / Windows 各一版（能出则出）
- 资源相对 exe 解析；`--help` / `--version` / `--capture` / `--selfcheck` 的通用语义
- 日志、退出码、截图目录、报告目录
- 本文只覆盖**随 release 发布的工具**；`lab/` 与 `legacy/` 单列附录

#### 4.2 查看器（Viewers）

| 工具 | 一句话 | 状态 |
|---|---|---|
| `jpov_demo` | 最小 RenderCommand 示例 | 待写 |
| `jpov_model_viewer` | glb/gltf 模型查看 | 待写 |
| `jpov_skylight_viewer` | 综合场景：PBR / SSR / 水 / 雾 / 天光 | 待写 |
| `jpov_particle_viewer` | 广告牌粒子（火/烟/余烬） | 待写 |
| `jpov_strip_viewer` | 半透明条带 / 水缸场景 | 待写 |
| `jpov_fog_viewer` | 点状雾 / froxel 体积雾 | 待写 |
| `jpov_pick_highlight_viewer` | 拾取与高亮描边 | 待写 |
| `jpov_soft_mesh_viewer` | 软体 / 布料仿真 | 待写 |
| `jpov_ui_demo` | 2D UI 图元与面板 | 待写 |
| `jpov_sp_ui_demo` | SP UI 材质 / 面板 | 待写 |
| `jpov_text_demo` | 2D 文本与字体 | 待写 |
| `jpov_polyline_demo` | 折线绘制 | 待写 |
| `jpov_polyline_verify` | 折线几何验证 | 待写 |
| `jpov_screenshot_demo` | headless 截图最小示例 | 待写 |
| `jpov_vegetation_v2_viewer` | 植被 shape/bark/leaf 组合与风 | 待写 |
| `jpov_fbx_viewer` | FBX 骨骼动画查看 | 待写 |

#### 4.3 编辑器（Editors）

| 工具 | 一句话 | 状态 |
|---|---|---|
| `jpov_model_editor` | 模型平移/旋转/缩放 + 平面裁剪 + 保存 glb | 待写 |
| `jpov_clothing_tool` | 衣服对齐 / 自动蒙皮 / 保存带骨骼 glb | 待写 |

#### 4.4 离线 / 批处理工具

| 工具 | 一句话 | 状态 |
|---|---|---|
| `gen3d/static` | 文本/图片 prompt → 静态 PBR GLB | 待写 |
| `gen3d/skeleton` | prompt → 带 Mixamo 骨架的 GLB | 待写 |
| `mocap` | 视频/连环画 → Mixamo23 骨骼动画 FBX | 待写 |
| `vegetation_tool_v2` | shape + bark + leaf → 植物 GLB（含风数据） | 待写 |
| `texture_tool` | 法线贴图 / seamless 化 | 待写 |
| `depth_tool` | 单图深度（MoGe）/ 法线积分 | 待写 |
| `2d_inpaint` | 给四边、补中间（quilting / criminisi） | 待写 |

#### 4.5 每个工具的标准页模板

每节固定结构，保证用户能快速扫读：

1. **一句话**：这个工具解决什么问题
2. **输入 / 输出**：文件格式、路径约定
3. **最短可跑命令**：相对路径、从哪个目录起
4. **参数表**：名称 / 默认值 / 范围 / 说明（优先由 `--dump-args` 生成）
5. **典型工作流**：2~3 个真实例子
6. **截图 / 产物**：预期效果
7. **已知限制**：平台、依赖、性能

#### 4.6 退出码 / 日志 / 截图约定

- `0` = 成功；非 0 = 失败（具体码表待补）
- 日志默认 stderr；`--log-dir` 落文件
- `--capture <path>` 的命名与目录约定
- `--selfcheck` 的结果 JSON 字段

#### 4.7 常见问题

- 起不来：DISPLAY / Xvfb / 驱动 / GL 版本
- 字体缺失：`fonts/` 是否随 exe
- 找不到资产：相对路径与 exe 目录
- 截图黑屏：是否 headless、是否开了 HDR 后处理
- Windows 双击闪退：控制台日志与 `--selfcheck`

---

## 附录

- **A 术语表**：WBO、SSR、CSM、MRT、froxel、L1/L2、demo/tool/lab
- **B 公共头文件与 API 稳定性**：`include/jpov/`、`interface/`、`src/` 的边界；L1 承诺
- **C CLI 参数索引**：所有工具的 `--help` 汇总（后续由 `--dump-args` 生成）
- **D 版本、安装与升级**：release 包、`jpov.pc`、`jpovConfig.cmake`、升级必须重编
- **E 设计文档索引**：每篇 `docs/jpov_*.md` 一句话 + 适用读者
- **F 已知问题**：known issues、平台差异、未实现能力

---

## 写作与验收约定（本 PR 的检查项）

- [ ] 目录覆盖用户提出的四块：定位 / 管线 / RenderCommand / 工具
- [ ] 每章有明确的“回答什么问题”和“不写什么”
- [ ] 第 3 章按 2D / 3D / 特效 / 后处理分组，不按文件顺序堆砌
- [ ] 第 4 章按 查看器 / 编辑器 / 离线工具分组，每个工具有一句话
- [ ] 不写正文；不复制设计文档；不承诺未实现的能力
- [ ] 后续正文的每个 API 条目都能追到代码或已有设计文档
