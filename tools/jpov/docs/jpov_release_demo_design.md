# JPOV Release Demo 设计（1.0 归档展示 + 用户教材）

> 状态：**设计定稿（2026-12-08，需求方已 review 名录）**。批 1（`instancing` / `lighting` /
> `particles` / `sp_ui` / `ssr-mirror`）**已落地**（2026-12-08）；
> 批 2（`water` / `fog` / `strip` / `model` / `picking`）**已落地**（2026-12-09，
> `water_config.h` 已进 dist）；批 3 按 §11 推进。
> 相关：[`jpov_release_launch_design.md`](jpov_release_launch_design.md) §8.5（Demo/Example 结构）、
> [`release_demos/README.md`](../release_demos/README.md)（行事标准）。

## 0. 结论

- **14 个 demo** 覆盖现有 viewer 的展示职责：**12 个必做 + 2 个补齐**（`canvas2d` / `postfx`）。
  加已完成的 `skylight`，1.0 展示面就是这批。
- **三批**：批 1 = 轻量/模板（`sp_ui`、`particles`、`instancing`、`lighting`、`ssr-mirror`）；
  批 2 = 旗舰与收尾（`water`、`fog`、`strip`、`model`、`picking`）；
  批 3 = `canvas2d` / `postfx` / `skinning`。
- **动画 API 本 PR 补齐**（§9）：dist 从 22 头扩到 25 头，`LoadGltfSkeleton` / `LoadFbxAnimation`
  成为公共入口，蒙皮 demo 不再被 API 卡住。
- **仍未解决**：`interface/water_config.h` 不在 dist（`render_command.h` 只有低层 `WaterWaves`）。
  `water` 是旗舰 demo，**做它之前必须先补这个头**（单独小 PR，见 §10）。

## 1. 目的与成功判据

这批 demo 同时承担两件事，缺一不可：

| 身份 | 要求 |
|---|---|
| **归档展示**（产品门面） | 下轮删除冗余 viewer 时，每个被删 viewer 的能力都在这批 demo 里有归宿；用户不装 25 个 viewer 也能看全 |
| **用户教材**（example） | 只用 dist 的公共头；一个 demo 讲透一个概念；读者能照着改、能自己排错 |

**成功判据（验收时逐条对）**：

1. 一个没看过 JPOV 的图形程序员，**30 分钟内**能跑起 3 个 demo 并说出它们分别演示什么。
2. 每个 demo 的**教学部分** ≤ 300 行；外壳代码（命令行/字体/相机/面板）内联在同一 `.cc` 里、
   明确标注为「demo 自带外壳」；**只 include `<jpov/...>`（+ 同目录 demo 私有头）**，不 include 其它 demo 的文件。
3. 每个 demo 能在 **llvmpipe / 1280×720** 下以默认参数流畅交互（目标见 §3）。
4. 每个 demo 有 `--capture` 的 hero 图 + `--selfcheck` 的可判失败输出。
5. 删掉对应 viewer 后，用户资料里没有任何「只有那个 viewer 才能看」的能力。

## 2. 设计原则

1. **一场景一结论**：一个 demo 只回答一个问题；不设「场景下拉」，需要看两种状态用**章节机位/隔离开关**。
2. **公共 API only**：只用 `dist/include/jpov/`（25 头）+ `libjpov.a`。demo 编不过 = API 不够，
   先补 API，不许 include `src/`。
3. **默认档就是能跑的档**：llvmpipe 上默认参数必须可交互；重档只能手动上调，且 HUD 有 ms。
4. **可验收**：`--capture` / `--selfcheck` / `screenshot.png` / README「看什么」四件套。
5. **教材化**：README 不写实现细节，写「问题 → 现象 → 动手改 → 排错」（§8）。
6. **美术统一**：中性灰 PBR + 一个强调色；地面/天空/机位有共用约定（§8.5），归档看起来是一套产品，
   不是 14 个测试场。

## 3. 体量与性能预算（llvmpipe 纪律）

| 项 | 上限 | 说明 |
|---|---|---|
| `main.cc` | 教学部分 ≤ 300 行 | 外壳代码内联、不计入；**不抽公共头、不跨 demo 共享** |
| demo 可执行文件 | Linux ≤3.5 MB / Windows ≤6.5 MB | 编译后 `strip --strip-debug`（保留符号）；不 strip 时 30/45 MB |
| demo 字体 | 1.9 MB | `NotoSansCJK-DemoSubset.otf` = 通用规范汉字表 8105 字 + Latin/符号；完整 TTC 19.5 MB 只给开发期 viewer |
| 演员/模型 | ≤ 8 个 | 场景要能一眼读完 |
| 单 demo 资产 | ≤ 5 MB（water/model ≤ 8 MB） | 贴图 ≤ 1024²；模型按需裁剪 |
| 首帧 | ≤ 500 ms | 启动不许卡死（llvmpipe 编译 shader 计入） |
| 默认档 | 1280×720 可交互 | 目标 30 fps 以上；重档 HUD 显示 ms |
| 低档 | 960×540 必须能跑 | 所有 demo 都要验证 |
| instancing | 默认 **64**，滑条上限 2000 | >500 显示警告；**不许 1000 起步** |
| particles | 默认 2k，上限 8k | 数量变化不重新上传整批纹理 |
| SSR | 默认 N=2 / 220 px | 关掉时零开销 |
| fog | 默认 nz=256 / tile=16 | 低档 nz=128 |
| water | 默认 1280×720 | 目标 ≤200 ms；960×540 为低档 |

每个 demo 的 README 必须写「本机（llvmpipe）实测：默认档 xx ms @ 1280×720」。

## 4. 名录总表

| # | demo | 一句话 | 替代 viewer | 批次 |
|---|---|---|---|---|
| 1 | `skylight` ✅ | 天光参数如何改变整个画面 | skylight scene2 | 已完成 |
| 2 | `ssr-mirror` | 四种地面上的 SSR 反射阶梯 | skylight scene1 | 1 |
| 3 | `water` | 全局水：海面 + 船 + 蓝人 + 水下 | skylight scene3/4/5 | 2 |
| 4 | `lighting` | 材质阶梯 + 点光 tile + 阴影 A/B | jpov_demo 光照部分 | 1 |
| 5 | `fog` | 局部 box 雾：god ray / 自发光 / 圆角 | fog_viewer | 2 |
| 6 | `particles` | 火/烟/余烬/水花：发光 vs 吸收 | particle_viewer | 1 |
| 7 | `sp_ui` | 控件全集 + 中英 + 折叠 | ui_demo、sp_ui_demo | 1 |
| 8 | `strip` | 半透明条带 + 采样档 A/B | strip_viewer | 2 |
| 9 | `instancing` | 一次 draw 画 N 份，per-instance 状态 | 无（架构演示） | 1 |
| 10 | `model` | 真实 glTF：材质通道 / 包围盒 / 单位 | model_viewer | 2 |
| 11 | `picking` | 三类 renderer 都能点选 + 描边 | pick_highlight_viewer | 2 |
| 12 | `skinning` | 蒙皮/动画/粗细/局部旋转/LAG | fbx_viewer | 3 |
| 13 | `canvas2d` | 2D 图元 + 文字 + 平滑折线 | jpov_demo、polyline、text、sp_ui(Plate) | 3 |
| 14 | `postfx` | 曝光/分级/bloom/SMAA/坏点 | skylight scene6 | 3 |

## 5. 逐 demo 场景设计

> 统一约定：F3 默认开；`--capture` 干净图（无面板/无 HUD）；`--ui-capture` 带面板；
> 中英双语；窗口最小 900×600。以下只写**本 demo 特有**的内容。

### 5.1 `skylight`（已完成，作为其余 demo 的样板）

- **场景**：三块同 albedo 0.55 的方块（metallic/roughness 阶梯）+ 灰地面 + 柱 + 墙。
- **必须体现**：天光梯度、日月切换、季节色温、夜空双色、IBL 探针、太阳阴影方向。
- **参考价值**：面板规范（三层黑底、标题条、中英、折叠、右侧注释）从这里复制。

### 5.2 `ssr-mirror`（需求方点名）

- **场景**：20×20 m 平台，沿 X **四段各 5 m**：镜面(metal=1,r=0.02) / 金属(1,0.30) /
  光滑石砖(0,0.20) / 粗糙岩石(0,0.85)。镜面段前站**蓝人**（mixamo_male，蒙皮站姿），
  金属段侧立**叶卡树**（约 3 m，叶卡 alpha cutout），另加 2 个道具（凳子/方块）。
- **必须体现**：
  1. 四段反射清晰度阶梯（镜面锐 → 金属带色模糊 → 石砖更糊 → 岩石退 env）；
  2. 蓝人（**蒙皮 pass**）倒影完整、肩/腿不漏边；
  3. 叶卡树（**alpha 薄片**）倒影不碎、背面朝向正确；
  4. **屏幕空间边界**：把相机转到让某物体离开屏幕 → 它的倒影消失（SSR 最重要的限制）；
  5. SSR 关 → 全 env 的对照。
- **面板**：SSR 开关、降采样 1/N、射线预算、rough cutoff、掠射淡出、补洞/离群/à-trous、
  调试档（A / 命中率四色 / 背面）。
- **机位**：hero（35°，四段全见）/ 低机位（掠射）/ 屏幕边界演示。
- **验收图**：四段对比（SSR on/off）、蓝人倒影特写、叶卡特写、屏外消失对照。
- **预算**：1280×720 / N=2 / 220 px，目标 ≤150 ms；960×540 低档。

### 5.3 `water`（需求方点名：全局水）

- **场景**：一整片海面（**全局一个 water 平面**），风 8 m/s、涌 0.4 m / 8 s；**荷兰帆船**
  在 60–90 m（必须在屏幕内）；**蓝人**站在近处礁石/小码头上；低太阳（glitter）。
- **必须体现**：
  1. 波形随时间连续；风/涌参数改变 Hs/周期（面板显示 `WaterReadout`）；
  2. 水皮反射：环境探针 + 水面 SSR，船与蓝人都有倒影；
  3. 水中吸收：水下物体逐通道变蓝变暗（10 m 后只剩蓝）；
  4. 水下视角：Snell window + 全反射；水下照明衰减（蓝人/方块被水柱衰减）；
  5. 水位切换水上/水下，**不换布局**。
- **面板**：风（速/向/风区）、涌（高/向/周期）、`sigma_a`（水色）、`sigma_s`（浑浊）、水位、
  质量档、曝光；机位预设：水上 / 水下 / 近景。
- **预算**：默认 1280×720 ≤200 ms；960×540 低档。
- **资产**：船 4.4 MB + 蓝人 0.9 MB + flow 图 2.1 MB + 礁石贴图 ≤1 MB。
- **前置**：`water_config.h` 必须先纳入 dist（§10）。

### 5.4 `lighting`

- **场景**：3×3 材质阶梯（roughness 0.05/0.3/0.8 × metallic 0/0.5/1）+ 3 个彩色点光 +
  一盏低角太阳 + 地面 + 2 个道具。
- **必须体现**：灯越大高光**越宽**（不是越亮）；`intensity` vs `linear_radius`；
  `tile_culling` 开/关 A/B；PCF 两种模式；三色 ambient；阴影无 acne / peter-panning。
- **面板**：每灯 intensity/physical_radius/linear_radius/color；太阳角度/强度；ambient 三色；
  tile_culling；PCF 档；曝光。
- **预算**：≤80 ms。
- **落地差异（2026-12-09 定稿）**：面板只暴露「选中灯」的 intensity / physical_radius /
  linear_radius + 太阳仰角 + tile_culling + PCF + 曝光；灯色固定三色、太阳强度/ambient
  三色未做旋钮（场景里由天光统一给，避免和 tile/材质阶梯混成两个变量）。

### 5.5 `fog`

- **场景**：走廊（两侧墙 + 地面）+ 一棵橡树 + 3 个雾体：①尽头大 box（god ray）②火盆自发光
  小 box ③硬边 vs 圆角对照（同尺寸，radius 0 vs 0.5）。
- **必须体现**：雾与树的前后裁剪；god ray 方向/相位；自发光雾黑屋自亮；圆角外壳无硬边；
  4 档 attenuation；`nz`/`tile_px` 画质档差；面板显示 ms。
- **面板**：每个雾体 sigma/albedo/emission/radius/attenuation；phase_g/sun_gain；nz/tile_px。
- **预算**：默认 nz=256/tile=16，≤120 ms；低档 nz=128。

### 5.6 `particles`

- **场景**：黄昏篝火（火 + 余烬 + 烟柱）+ 右侧小水花喷泉；湿润地面；一盏火光点光。
- **必须体现**：发光层加法不遮背景；烟走覆盖集正确遮挡；软深度与地面无硬切；
  flipbook 帧混合不闪；火星沿速度拉伸；粒子数/寿命。
- **面板**：粒子数 / 火焰尺寸 / 时间快慢 / 软深度 + 四层开关（火/火星/烟/水花）。
- **隔离**：**「只看火 / 只看烟 / 只看水花」三个开关**（教学必须能单看一层）。
- **预算**：≤80 ms；资产 ≤5 MB。
- **落地差异（2026-12-09 定稿）**：火/烟/火星改成与 particle viewer 同源的发射器
  （`viewer_particles.h`，逐行照抄 `src/particles/particle_system` + 原参数 + 240 帧预演）；
  按验收决定删掉风力旋钮，也不再暴露寿命/flipbook 速度（用 viewer 调好的固定值）。
  实际默认约 400 个粒子（火 80 / 火星 60 / 烟按死亡点 spawn / 水花 290），
  资产 4.8 MB（V7.1 火 1.0 + S5 烟 1.6 + S5 水 2.1 + 火星点 0.004 MB）。

### 5.7 `sp_ui`

- **场景**：一个自转 PBR 方块 + 地台做背景；面板 = 常用控件 + 2 个电机子面板。
- **落地差异（2026-12-09 定稿）**：不做实时 Log / 色块（验收要求「别加面板」）；
  面板底板与按钮统一成 sp_ui 的流水板材 + 整键钢面皮（按钮 hover 0.35 s 延迟渐变）。
  场景额外加两个小方块 + 一堵矮墙给画面层次。
- **必须体现**：滑条/复选/Combo/输入框/色块/按钮全部可用；输入光标与编辑；Combo 弹层不越界；
  折叠；中英；尺寸变化重排；文本实测宽度（滑条 label 传空）。
- **教材化**：提供「最小面板（5 个控件）」与「完整调试台」两种布局，前者是 80% 用户真正需要的。

### 5.8 `strip`

- **场景**：三条带（波/螺旋/弧）+ 玻璃缸罩小树 + 参考方块；一条加法集、一条覆盖集；
  **同一条带**切 4/8/16/32 采样做 A/B。
- **必须体现**：采样数视觉差；逐点 alpha + 宽度剖面；纹理平铺；软深度；fresnel/rim 预设；
  玻璃缸消费天光。已知边界（条带不采环境镜面、不参与阴影）写进 README。
- **预算**：≤100 ms。

### 5.9 `instancing`

- **场景**：默认 **64** 个同 mesh（人形或方块）排成阵；滑条 1–2000；per-instance tint；
  可选每帧旋转（默认关）。
- **落地差异（2026-12-09 定稿）**：默认自转 0.6 rad/s（给归档图动感，可拖到 0）；
  per-instance 只演示 center/tint，scale 固定 1.0（没有单独旋钮）；实测默认 64 约 39 ms，
  未达 30 ms 目标（见 P8 review）。
- **必须体现**：**一次 draw call**；per-instance 变换/tint/scale；与 object3d 画质一致；
  数量-帧率曲线；attribute 不串位。
- **教学 A/B**：「逐个 `DrawObject3D` vs 一次 `DrawInstancedObject`」的画质/耗时对照。
- **预算**：64 默认 ≤30 ms；2000 时 HUD 显示 ms 并提示。

### 5.10 `model`

- **场景**：2–3 个自带模型（lantern / wallet / catapult，总 ≤5 MB）+ 地面 + 天光/太阳；
  相机按 `bounds` 自适应；1 m 网格做单位对照。
- **必须体现**：PBR 各通道；纹理去重；法线正确；cm/m 单位换算；大小模型自适应；
  `ReleaseGltf` 无泄漏。
- **面板**：材质通道可视化（base color / normal / roughness / metallic）、环境镜面、太阳/天光。

### 5.11 `picking`

- **场景**：6–8 个道具（凳子/灯笼/方块/树）+ 一个蒙皮蓝人；左键点选，选中描边；
  HUD 显示 `picking_id` / 命中点。
- **必须体现**：object3d / instanced / skinned 三类都能拾取；**有遮挡时描边仍完整**
  （含遮挡外包络）；线宽恒定像素；多选/取消。
- **预算**：≤60 ms。

### 5.12 `skinning`（本 PR 已解除 API 阻塞）

- **场景**：蓝人主角色 + 3 个定格 pose 镜像（同一骨架一次 instanced draw）；可选穿衣。
- **必须体现**：`pose_a/b` 混合；DQS 无糖纸扭曲；部位粗细；局部旋转（扭腰/仰头）；
  LAG 副运动；**动画播放**（`LoadFbxAnimation` → `SampleClipPose` → `BodyRetargetPose`）。
- **面板**：时间/暂停、pose 混合比、粗细、局部旋转、LAG 强度、rest/动画切换。
- **预算**：≤100 ms；资产（蓝人 0.9 MB + 一段 30fps 动作 ≤2 MB）。

### 5.13 `canvas2d`

- **场景**：图元全家桶（polyline/rect/circle/arc/roundrect/fillrect/strip2d/plate/image/text）
  + 文字对齐矩阵 + 平滑折线 vs 直折线 A/B。
- **必须体现**：坐标/拉伸/blend/裁剪；文字对齐与中文；Plate SDF 材质；平滑 pass 的逐点 alpha。
- **价值**：这是「hello world」入口，也是 `sp_ui` 的前置课。

### 5.14 `postfx`

- **场景**：复用 skylight 场景（日盘 + 阴影 + 金属高光，强对比）+ 一张照片 quad（outlier 坏点）。
- **必须体现**：曝光 EV；ASC-CDL 分级；bloom 阈值/强度；SMAA 开/关（细线与叶卡）；
  坏点修复率与误杀；tonemap/sRGB 关掉的对照。

## 6. viewer 覆盖映射（完备性）

| viewer | 归宿 | 处置 |
|---|---|---|
| `jpov_skylight_viewer` | 拆进 `skylight` / `ssr-mirror` / `water` / `lighting` / `postfx` / `instancing` / `skinning` | 拆完留精简版做 lab |
| `jpov_demo` | `canvas2d` | 删 |
| `jpov_ui_demo` / `jpov_sp_ui_demo` | `sp_ui` + `canvas2d`（Plate） | 删 |
| `jpov_model_viewer` | `model` | 删 |
| `jpov_fbx_viewer` | `skinning` | 删（本 PR 已补 API） |
| `jpov_particle_viewer` | `particles` | 删 |
| `jpov_fog_viewer` | `fog` | 删 |
| `jpov_strip_viewer` | `strip` | 删 |
| `jpov_pick_highlight_viewer` | `picking` | 删 |
| `jpov_polyline_demo` / `_verify` / `jpov_text_demo` | `canvas2d` | 删 |
| `jpov_screenshot_demo` | 每个 demo 自带 `--capture` | 删 |
| `jpov_soft_mesh_viewer` | — | **留 lab**（模拟还在演进） |
| `vegetation_v2_viewer` | — | 转 tool（资产链） |
| `model_editor` / `clothing_tool` | — | tool，保留 |

**判据**：上表「删」的每一行，都在某个 demo 的「必须体现」里有对应条目；对不上就不许删。

## 7. 横切基础设施（第二批 demo 出现前必须就位）

| # | 事项 | 说明 |
|---|---|---|
| P1 | demo 自带外壳 | 面板骨架 / 相机 / 截图 / 语言 / 折叠：**直接内联在每个 `<demo>_demo.cc`**；不抽公共头、不共享，demo 之间唯一共享的是 JPOV 发布包 |
| P2 | `assets.txt` + 构建期收集 | 每 demo 自带最小 `assets/`；构建时按清单从 `tools/jpov/assets/` 拷；相对 exe 解析 |
| P3 | `--selfcheck` | 固定场景 N 帧 → stdout JSON（`ok/checks/stats`）+ 失败非零退出；进 A 套件 |
| P4 | `screenshot.png` | 每 demo 一张 hero 图，与代码同版本 |
| P5 | 学习路径 | 新文档：`canvas2d → lighting → skylight → water → ...`；每 demo README 写「前置/下一课」 |

## 8. 作为教材的审视（教师视角）

**结论：这批 demo 作为「归档展示」合格，作为「教材」还差一层。** 差的不是技术，是**教学结构**。
以下 7 条是评审后要落到每个 demo 的标准（不改引擎、不加 feature）：

1. **学习路径**：读者不知道先看谁。加一张课程表（`canvas2d` 打底 → `lighting` → `skylight` →
   `water` → `ssr-mirror` → 特效 → `skinning`），每个 README 首行写「前置 / 下一课」。
2. **只讲 what，不讲 why**：每个 demo 加 **3 个「动手改一改」**实验（改一行 → 预期现象），
   例如 `water` 关掉 `tone_mapping` 会怎样、`ssr-mirror` 不开 `env_specular` 会 FATAL、
   `particles` 的烟忘了 `emissive=false` 会变成发光霾。
3. **错误示范比正确示范值钱**：每个 demo README 都有「看到 X = 说明 Y」排错表
   （反射全黑=没设 env、水下发灰=忘了 tone map、描边被切=用了不带遮挡的掩膜…）。
4. **核心 20 行必须能被指出来**：源码里用 `// ★ 本 demo 的核心就这 20 行` 标出真正的教学点；
   其余（面板/相机）明确标注「这是本 demo 自带外壳（不共享），照抄即可，不是本课内容」。
   否则读者会把 250 行面板当成「JPOV 的写法」。
5. **面板标签用物理词 + 单位**：`环境镜面强度 (0–1)` 而不是 `env_scale`；
   `粗糙度 cutoff (0–1)` 而不是 `ssr_rough_cutoff`。实现词放第二行或注释。
6. **一屏只讲一件事**：`water` 的四个概念（谱/吸收/水下/SSR）用「章节机位 + 面板分组」隔离；
   `particles` 必须有单层开关；`sp_ui` 提供「最小面板」模式。默认画面不许是「什么都有」的汤。
7. **美术统一**：共用一套中性灰 PBR + 一个强调色、地面材质三选一、天空用 skylight 的
   noon/sunset 预设、相机 35–50° FOV、固定 hero 机位。归档要像一套产品，不是 14 个测试场。

**README 统一模板**（8 节，≤120 行）：

```
① 一句话（这个 demo 回答什么问题）
② 画面里有什么（演员表 + 为什么这么摆）
③ 核心 20 行在哪（文件名 + 行号锚点 + 一段最小代码）
④ 动手改一改（3 个实验：改什么 → 预期看到什么）
⑤ 参数表（名字 / 物理含义 / 范围 / 默认值）
⑥ 看到 X 说明 Y（排错表）
⑦ 已知边界（引擎级限制，不是 demo 的锅）
⑧ 下一课（前置 / 后续 / 相关设计文档）
```

这 7 条 + 模板已写进 `release_demos/README.md` §二（第 11/12 条验收线），后续 demo 按此验收。

## 9. 本 PR 的动画 API 补齐

### 9.1 问题

上一轮公共接口去 glog/geom 重构（PR #291）把骨架/动画的**加载入口**留在了 `src/`：

- `LoadGltfSkeleton` 声明在 `src/gltf_loader.h`、`LoadFbxAnimation` 在 `src/fbx_loader.h`，
  dist 的公共头里没有；
- `animation_clip.h` / `animation_sampler.h` / `skeleton_retarget.h` 虽已是“公共风格”头，
  但不在 `jpov.h` 的 include 闭包里，打包时被漏掉；
- 结果：只用 dist 的消费者拿不到骨架和动画 ⇒ 蒙皮 demo 只能摆静态 pose。

### 9.2 改法（最小面）

1. **公开声明**（不新增实现，函数本来就在）：
   - `interface/animation_clip.h`：`bool LoadFbxAnimation(const std::string&, FBXClip*)`；
   - `interface/gltf_object.h`：`bool LoadGltfSkeleton(path, std::vector<SkeletonType>*, options = {})`。
2. **入口闭包**：`include/jpov/jpov.h` include 三个 CPU 头（clip / sampler / retarget），
   打包脚本按 include 闭包自动收集 ⇒ dist 从 22 头变 **25 头**。
3. **链接闭包**：`include/jpov/BUILD` 显式依赖 `//tools/jpov/src:fbx_loader`
   （`LoadFbxAnimation` 的实现与 ufbx 在那边；不加的话 dist 的 `libjpov.a` 里没有符号）。
4. **默认实参只留一处**：`src/gltf_loader.h` 去掉 `= {}`（两份默认实参在 GCC 下是
   `-fpermissive` 错误），公共头保留，内部两参调用不受影响。

### 9.3 验证（已跑）

- `bazel build //tools/jpov/include/jpov:jpov` + 三个 viewer 绿；
- `export_dist.sh` 双平台绿；dist **24 interface 头 + jpov.h = 25**；
- `libjpov.a` 内 `LoadFbxAnimation` / `LoadGltfSkeleton` 符号存在（Linux + Windows 归档）；
- **dist 冒烟**（只 include `<jpov/jpov.h>`，纯 CPU 无 GL）：
  `mixamo_male.glb` 23 骨 + `hip_hop_dance.fbx` 65 骨 / 30 fps / 518 帧 →
  `SampleClipPose(0.5s)` → `BodyRetargetPoses` 518 帧 × 23 骨，Linux 运行通过、Windows 交叉编译通过。
- 验证程序不入库（§10 的 demo 才是正式样例）。

## 10. 未解决 / 明确不做

1. ~~**`water_config.h` 不在 dist**~~（2026-12-09 已修：进 `jpov.h` 闭包 + `required` 硬检查）：`WaterConfig` / `BuildWater` /
   `WaterQuality` / `WaterReadout` 全在这个头里；`render_command.h` 只有低层 `WaterWaves`。
   修法：加入 stage 闭包（纯 CPU、只依赖 `render_command.h`）——**单独一个小 PR**。
2. **glTF 动画通道不支持**：`LoadGltf` 不读 `animations`；本期动画走 FBX（已有能力）。
   以后要「一个 glb 带一切」再加，不在本期。
3. **叶卡树资产**：需要 bake 一棵 ≤2 MB 的叶卡树 glb（现在 `willow_baked.glb` 12 MB）。
   用 vegetation v2 工具生成，入库到 demo 资产。
4. **不做**：`soft_mesh`（模拟在演进）、`refraction`（已暂停）、`ssr` 独立 demo
   （合并进 `ssr-mirror`）。
5. **不抽 demo 公共头**：外壳代码随每个 demo 内联（从 skylight 的面板代码各自提炼），
   避免新人误以为某个 `demo_kit` 是 JPOV 的主体、把 app 建在 demo 上。

## 11. 批次与依赖

| 批次 | demo | 前置 |
|---|---|---|
| 1 ✅ | `sp_ui`、`particles`、`instancing`、`lighting`、`ssr-mirror` | 已落地：外壳代码内联在各自 `.cc`；资产由各 `build_demo.sh` 拷到 exe 同级 |
| 2 ✅ | `water`、`fog`、`strip`、`model`、`picking` | 已落地（`water_config.h` 进 dist；模型资产 3.8 MB） |
| 3 | `canvas2d`、`postfx`、`skinning` | 动画 API（✅ 本 PR） |

先做 `sp_ui` + `particles`：它们小、能把「自带外壳 / 资源收集 / `--selfcheck`」三件横切件压稳。

## 12. 验收清单（每个 demo 合入前）

- [ ] `main.cc` 教学部分 ≤ 300 行，只 include `<jpov/...>`（+ 同目录私有头）；外壳内联且标注；
- [ ] 1280×720 / 960×540 都能跑；README 记实测 ms；
- [ ] `--capture`（无面板）+ `--ui-capture`（带面板）+ `--size` + `--lang` + `--selfcheck`；
- [ ] README 按 §8 模板写满 8 节，含 3 个实验与排错表；
- [ ] 源码标出「核心 20 行」，自带外壳部分明确标注非教学内容、不跨 demo 共享；
- [ ] 资产 ≤ 预算，双击可跑（相对 exe 解析）；
- [ ] 覆盖映射（§6）里对应的 viewer 能力逐条对得上。
