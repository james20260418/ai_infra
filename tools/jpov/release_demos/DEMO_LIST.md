# JPOV 1.0 Demo 清单（1~n）

> 状态：**草案，待 Danis 拍板**（2026-12-08）。
> 这份文档补的是 [`docs/jpov_release_launch_design.md`](../docs/jpov_release_launch_design.md) §8.5.8 里
> 明写「1.0 的 demo 清单（目标 6~8 个）尚未定」的那条遗留。定了就按这里执行，改清单先改这份文件。

## 一、一个能力「值不值得一个 demo」

四条全满足才进 `release_demos/`，否则留 lab：

1. **公共 API 能讲完**：只用 `dist/include/jpov/` 的 22 个头 + `libjpov.a` 就能演示完整能力，
   不需要 `src/` 的内部头（demo 同时是消费者编译测试，编不过就说明 API 不够）。
2. **一场景一结论**：固定场景 + 一组旋钮，看的人能在 30 秒内回答「这个功能解决什么问题」。
3. **可验收**：`--capture` 出图 + 面板矩阵（尺寸/语言/折叠）+ README 写清「看什么」，
   不依赖「手动点一点感觉一下」。
4. **值得维护**：功能行为稳定；公共 API 变了我们愿意同步改这个 demo。仍在频繁变形的留 lab。

反面例子（不进 dist）：`skylight_viewer`（多场景工地）、`model_editor`、`clothing_tool`
（工具，走 `INSTALL-tools.md` 那套）、`soft_mesh`（模拟还在变）。

## 二、现状（2026-12-08）

- ✅ `skylight`：天光 + PBR + IBL + 太阳阴影。第一个落地 demo，也是当前 `build_demo.sh` /
  面板 / 验收流程的唯一样板。
- 设计文档 §8.5.8 原定首批模板是 `water / ui / particles`，实际先做了 `skylight`。
  **本清单维持「模板三件套」的判断，但顺序改为 `ui → particles → water`**：前两个小、
  能把 `demo_kit` / 资源收集 / `--selfcheck` 这些横切件压稳，水最复杂，放最后。

## 三、横切前置（做第 2 个 demo 时一起解决，不做会复制粘贴 8 份）

| # | 事项 | 为什么现在做 | 验收 |
|---|---|---|---|
| P1 | **`demo_kit.h`**（header-only：面板骨架 / 相机 / 截图 / 折叠 / 中英） | skylight 的 ~250 行面板代码会被抄 8 次；§8.5.2 已定「随每个 demo 复制一份」 | 第二个 demo 只声明参数，`main.cc` ≤ 300 行 |
| P2 | **`assets.txt` + 构建期资源收集** | 粒子/模型/水都要贴图；全量 149 MB 不能进 dist（§8.5.4） | demo 目录自带最小 `assets/`，相对 exe 解析 |
| P3 | **`--selfcheck`** | §8.5.8 要求每个 demo 都能进 A 套件；skylight 目前只有 `--capture` | 固定场景 N 帧 → 出 json + 非零退出码可判失败 |
| P4 | **`screenshot.png` 基线** | 每个 demo 的「预期效果」要能被 diff，不靠人眼记 | README 首图 = `--capture` 产物，与代码同版本 |
| P5 | **命名对账**：设计文档写 `demos/`，实际是 `release_demos/` | 两套名字会一直有人问 | 在设计文档 §8.5.4 标注「目录名以 `release_demos/` 为准」 |

## 四、候选清单（按 feature 家族）

规模 = 预计 `main.cc` 行数（不含 `demo_kit`）。「1.0」列：✅ 进 1.0 的 8 个；⏳ 1.0 后；❌ 不做。

| # | demo | feature 家族 | 演示什么（一句话） | 迁移自 | 规模 | 1.0 |
|---|---|---|---|---|---|---|
| 1 | `skylight` | 天光 / IBL | 天光参数如何改变整个画面的色与光 | `skylight_viewer` | 818 | ✅ |
| 2 | `ui` | 2D / UI | 立即模式 UI 的全部控件与中英排版 | `ui_demo` / `sp_ui_demo` | ~250 | ✅ |
| 3 | `particles` | 粒子 | 火 / 烟 / 水花：发光体 vs 吸收体、软深度、flipbook | `particle_viewer` | ~300 | ✅ |
| 4 | `water` | 水体 | 近场水：吸收/散射、波形、水皮、水下视角 | `skylight_viewer` 的水场景 | ~450 | ✅ |
| 5 | `lighting` | PBR / 光源 | 材质阶梯 + 点光源 tile + 方向光/阴影 A/B | `jpov_demo` + `skylight_scene` | ~300 | ✅ |
| 6 | `fog` | 体积雾 | 局部 box 雾：god ray、发光雾、圆角剖面 | `fog_viewer` | ~300 | ✅ |
| 7 | `instancing` | 实例化 | 千级同 mesh 一次 draw；per-instance tint/pose | 无（新写） | ~250 | ✅ |
| 8 | `model` | glTF | 加载真实模型：材质通道、包围盒自适应、单位 | `model_viewer` | ~300 | ✅ |
| 9 | `ocean` | 水体（远场） | 风/涌/风区 → 谱；远场颜色 | `skylight_viewer` ocean lab | ~400 | ⏳ |
| 10 | `strip` | 半透明条带 | 剑气/拖尾/玻璃：4/8/16/32 采样 A/B | `strip_viewer` | ~350 | ⏳ |
| 11 | `skinning` | 蒙皮 / 动画 | 姿势混合、部位粗细、局部旋转、LAG | `fbx_viewer` / `skylight_viewer` | ~400 | ⏳ |
| 12 | `postfx` | 后处理 | 曝光/分级/bloom/SMAA/坏点修复 | `skylight_viewer` 开关 | ~250 | ⏳ |
| 13 | `picking` | 拾取 / 高亮 | 点选物体 + 恒定像素描边（含遮挡） | `pick_highlight_viewer` | ~250 | ⏳ |
| 14 | `canvas2d` | 2D 图元 | 图元全家桶 / 文字对齐 / 图像 | `jpov_demo` + `text_demo` | ~250 | ⏳ |
| 15 | `vegetation` | 植被 / 风 | 树/草随风；风参数逐物体 | `vegetation_v2_viewer` | ~350 | ⏳ |
| — | `soft_mesh` | 软体模拟 | 模拟还在变，公共 API 未定 | — | — | ❌ |
| — | `ssr` | 屏幕空间反射 | 依赖水/玻璃链路，先随 `water` 演示 | — | — | ❌ |
| — | `refraction` | 折射 | 开发已暂停（PR #293 备份） | — | — | ❌ |

## 五、1.0 的 8 个，分三批

### 批次 A：把模板压稳（`ui` + `particles`）

目的不在功能，而在把 P1~P4 跑通：`demo_kit.h` 真能复用吗？`assets.txt` 真够吗？
`--selfcheck` 真能进 A 套件吗？这两个 demo 都小，改起来便宜。

**`ui`**
- 场景：一个缓慢自转的 PBR 方块 + 地台（只为给 UI 一个可见的作用对象）。
- 面板：`SliderFloat` / `Checkbox` / `Button` / `Combo` / 文本输入回显 / 主题色切换；
  演示「标签实测宽度 + 滑条 label 传空」这套排版约定（skylight 已验证）。
- 验收：1280×720 / 900×600 / 1600×900 × 中英 × 折叠；所有控件可用键盘/鼠标操作；
  窗口拉伸时面板重排不重叠。
- 公共 API：`jpov/interface/ui.h` + `RenderCommandList` 的 2D 命令。

**`particles`**
- 场景：营火（火 + 余烬 + 烟柱）+ 一处水花，地面/水皮做软深度遮挡物。
- 面板：`emissive`（发光/吸收）开关、`soft_depth_m`、`align`/`stretched`、flipbook 帧速、
  粒子数/尺寸/寿命。**同一批粒子只切一个开关**，让人一眼看到「火 vs 烟」的物理差别。
- 验收：软深度与地面相交处无硬切；flipbook 无跳帧/漏色；发光层叠加不遮挡背景、
  吸收层正确遮挡；`--capture` 能出图进 A 套件。
- 公共 API：`ParticleRenderCommand` / `ParticleInstance` / `RegisterTexture`。
  **模拟是私有的**（`src/particles/particle_system.h` 不进 dist）⇒ demo 自己写 ~120 行 CPU 模拟，
  README 明确写「这里只演示怎么喂数据，模拟是调用方的事」。
- 资源：`assets/fire` + `assets/smoke` 各挑 1 张图集（目标 < 3 MB）。

### 批次 B：旗舰（`water` + `lighting`）

**`water`**
- 场景：一个石砌水池（池底 + 池壁 + 台阶），水面 `WaterConfig`（风 8 m/s、涌 0.4 m、
  浊度中等），可切水上/水下两个机位；`env_specular` 用天光探针；`tone_mapping=true`。
- 面板：风速/风向、涌高/涌向/周期、`sigma_a`（水色）/`sigma_s`（浑浊）、水位、
  `WaterQuality`（4/8 主波 × 32/64 细节）、曝光；显示 `WaterReadout`（Hs / 周期 / 坡度）。
- 验收：水下看水面有斯涅尔窗 + 全反射；水上俯视可见吸收（浅处清、深处暗）；
  波形随 `time_s` 连续；已知边界（CSM 不消费、天体倒影不可靠）写进 README。
- 公共 API：`WaterConfig` / `BuildWater` / `WaterQuality` / `WaterReadout` + `WaterCommand`。
  ⚠️ **`interface/water_config.h` 目前不在 dist 的 22 个头里**（`render_command.h` 只有低层
  `WaterWaves`）⇒ 做这个 demo 前先把 1 个头纳入 dist，见 §七-1。
- 资源：`assets/water/water_s5_flow_12x6.png` + 池底贴图（从 `assets/models/scene` 挑小图）。

**`lighting`**
- 场景：材质阶梯（roughness × metallic 网格，6~9 块）+ 3 个可移动点光源 + 一盏太阳。
- 面板：每个点光的 `intensity` / `physical_radius` / `linear_radius`（高光带宽 vs 代表点，
  这是最容易讲反的一对）；`tile_culling` 开/关 A/B；`shadow_pcf` 两种模式 A/B；环境光三色。
- 验收：灯越大高光越宽（不是越亮）；tile culling 边界无可见分界线（或能解释分界线来源）；
  阴影无 acne / peter-panning；`--capture` 能进 gold 矩阵。
- 公共 API：`PointLight` / `DirectionalLight` / `ShadowConfig` / `ShadowPcfConfig` / `PBRMaterial`。

### 批次 C：1.0 收尾（`fog` + `instancing` + `model`）

**`fog`**
- 场景：一条走廊 + 两个 box 雾（一个 god ray、一个自发光）+ 一个硬边 vs 圆角的对照。
- 面板：`sigma` / `albedo` / `emission` / `radius` / `attenuation`（4 档）；`sun_phase_g` /
  `sun_gain` / `nz` / `tile_px`（性能档）。
- 验收：圆角外壳无硬边；发光雾在黑屋自亮、散射雾依赖光照；`z_far` 内无切片台阶；
  给出 1280×720 llvmpipe 的 ms 数（供用户选档）。
- 公共 API：`PointFog` / `FogParams`。

**`instancing`**
- 场景：1000~10000 个同 mesh 方块/人形排成阵，一半静态、一半逐帧换 tint/pose。
- 面板：数量、per-instance tint、`highlight` 单批开关、实例包围盒可视化。
- 验收：一次 draw call（HUD 可见）；数量从 1k → 10k 帧率曲线；不出现 attribute 串位。
- 公共 API：`InstancedObjectCommand` / `InstanceState`。

**`model`**
- 场景：3 个自带模型（如 lantern / wallet / catapult，目标 < 5 MB）+ 一个地面；
  相机按 `GltfObject::bounds` 自适应；`unit_meters` 可切（cm/m 资产对照）。
- 面板：材质通道可视化（base color / normal / roughness / metallic）、环境镜面开关、
  太阳/天光开关、模型列表。
- 验收：双击 exe 能加载（相对 exe 解析，不依赖 cwd）；单位换算正确（1 m 网格对照）；
  释放后无 GL 泄漏（`Finalize` 正常）。
- 公共 API：`LoadGltf` / `ReleaseGltf` / `DrawGltfObject` / `GltfObject::bounds`。
- 风险：资产许可与体积，必须逐模型确认可随 dist 分发。

## 六、1.0 之后的候选（先记着，别提前做）

| demo | 为什么后置 | 触发条件 |
|---|---|---|
| `ocean` | 远场颜色需要分层 LOD（`jpov_water_farfield_design.md` 只到方案）；现在硬做只能遮丑 | 远场 LOD 落地 |
| `strip` | 半透明条带已知边界多（§7.1~7.8），且用户群窄 | 有人要剑气/拖尾类效果 |
| `skinning` | **公共 API 缺口**：`animation_clip.h` / `animation_sampler.h` 不在 dist 22 头里，`GltfObject` 也不含 skin/animation | 先把动画入口补进公共 API |
| `postfx` | 与 `skylight`/`water` 的曝光面板重叠，单独成 demo 的边际价值低 | 有人要把后处理当卖点 |
| `picking` | 交互能力，演示价值高但不是渲染卖点 | 编辑器类用户反馈 |
| `canvas2d` | `ui` 已覆盖大半；纯图元 demo 教学价值大于产品价值 | 手册需要 |
| `vegetation` | `.vegshape` 没有公共 loader（现在在工具侧） | 公共资产加载器定稿 |

## 七、这份清单暴露的公共 API 缺口（demo 作为消费者测试的价值）

按影响排序：

1. **水（阻塞 1.0 旗舰 demo）**：`interface/water_config.h`（`WaterConfig` / `BuildWater` /
   `WaterQuality` / `WaterReadout`）**不在 dist 的 22 个头里**。`render_command.h` 只有低层
   `WaterWaves`（8 主波 + 64 细节），dist 消费者只能手搓谱、拿不到「风速/风向/涌」这层。
   修法很便宜：`water_config.h` 只依赖 `render_command.h` + 标准库，纳入 stage 列表
   （或由 `jpov.h` include）即可；顺带把 flow 图/法线细节的约定写进头注释。
2. **蒙皮动画**：`animation_clip.h` / `animation_sampler.h` 是公共头，但不在 dist；
   `GltfObject` 只有 primitives，不含 `skin` / `animations`。⇒ 只用 dist 的 skinning demo
   只能摆静态 pose（`RegisterSkeleton` + 手搓 `SkeletonPose`），讲不了动画。
3. **粒子模拟**：`ParticleRenderCommand` 是公共的，模拟器 `particle_system.h` 是私有的。
   demo 自己写模拟可以，但「官方推荐怎么模拟」没有样例可抄。
4. **植被资产**：`.vegshape` 解析在工具侧，公共 API 没有 loader。⇒ vegetation demo 只能程序化树。

第 1 条不补，`water` demo 做不了（只能退化成「手搓 72 条波」的教学反例）；第 2~4 条不阻塞
1.0 的 8 个（`skinning` 已后置），但要在 1.0 前决定：是补 API，还是明确写「这些能力不出 example」。

## 八、每个 demo 的验收口径（统一）

沿用 [`README.md`](README.md) §二，另加三条（1.0 起生效）：

1. `--capture` 至少一张 `screenshot.png`，与代码同版本，进 A 套件的 G4 场景矩阵；
2. `--selfcheck` 输出 `{"ok": bool, "checks": [...], "stats": {...}}`，失败非零退出；
3. README 必须有「看什么 / 怎么跑 / 用了哪些 API / 已知边界」四节，且**不写实现细节**
   （实现细节回引擎文档）。

## 九、待拍板（3 个问题）

1. **1.0 就这 8 个？** 特别是 `instancing` 与 `model` 是否算 1.0 卖点
   （`model` 有资产体积/许可成本，`instancing` 更偏架构演示）。
   另：`water` 需要先补 1 个 dist 头（§七-1），这个前置要不要单独开一个小 PR？
2. **`ocean` 是否 1.0 做？** 做的话要先补远场 LOD，工期不小；不做就把 `water` 的验收口径
   限定在「近场水池」，别让人拿它当海面。
3. **`skinning` 要不要为 1.0 补公共动画 API？** 补 = 多一个小 PR（2 个头 + 1 个 loader 入口 +
   1 个 example），不补 = 1.0 没有人物动画样例。
