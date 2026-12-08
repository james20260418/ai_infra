# 云海（volumetric cloud）设计：现状汇总 + 后续 TODO + 重构评估

> 2026-12-08。本文对应实验分支 `feature/20261207-jpov-particle-cloud-exp`
> （head `58a6f12f`），以及它的三个备份分支
> `backup/20261208-cloud-{fixes,analytic-core,aesthetic-v1}`。
>
> 目标：给 JPOV 一套**能像天光那样被美术调**的云海 —— 低负担配置接口
> （云量/密度/风/云型…）+ 可接受的画面 + 可控的成本。
> 参考图：`/james_pm/danis/cloud/`（团状 / 片状 / 稀疏 / 晚霞）。

---

# Part 1 · 本轮实验的 feature 汇总（已落地）

## 1.1 数据结构与渲染路径

```
RenderCommandList::particle_cloud          （optional，未设 = 零开销）
  └─ ParticleCloudCommand                  命令级：一次 draw 的全部"同款"参数
       ├─ CloudParticle × N                每实例：center / radii / density / seed
       │                                   + yaw/tilt（体积档当"形状变体"用）
       │                                   + sun_visibility（CPU 预计算）
       └─ shape / sigma / view_steps / sun_taps / noise_amp / feature_m /
          brightness / integrator / aniso(dir) / use_bsm(+bsm_*)
```

绘制时机：**天空垫底之后、不透明 3D 之前**；关深度测试、不写深度；预乘 alpha
（`ONE, ONE_MINUS_SRC_ALPHA`），粒子按相机距离**从远到近**排序。
（本轮修过：这段曾经被嵌进 `if (cmds.sky)` 里 ⇒ 没天空的帧云静默消失、耗时还被
记到 `kSky` pass 上。）

**8 种 shape**（历史产物，见 §3 的重构讨论）：

| id | 名字 | 密度形态 |
|---|---|---|
| 0 | kSoft | `(1−r²)` |
| 1 | kDenseCore | `(1−r²)³` |
| 2 | kFlatBottom | `(1−r²)²·平滑底窗` |
| 3 | kCauliflower | 4 个偏置球取 max，再平方 |
| 4 | kEroded | 半径被 fbm 扭曲 |
| 5 | kLobedEroded | 3 的多瓣 + 4 的侵蚀 + 平底（上一轮 hero） |
| 6 | kRealistic | 平底 + 圆顶 + 3 尺度带限侵蚀（无瓣核） |
| 7 | **kVolumeBox** | **一个粒子 = 一朵云的包围盒**，盒内连续场（当前主力） |

## 1.2 密度场（`src/skydome/cloud_volume_glsl.h`，**渲染与 BSM 共用的单一真相**）

```
p  = (wp − center) / (radii · 0.78)          // 归一化到"半径 1"
q  = wp / feature_m (+ seed 偏移)             // 噪声空间（各向异性在 xz 上拉伸）
d  = [ core·cov + skirt ] · (0.80 + 0.40·n2) · prof
```

- **域扭曲**：低频 fbm 推 `xz`；**两级径向扰动** `rn`：轮廓在多个尺度上不规则。
- **双层包络**：`core`（实体）+ `halo`（低密度外裙）—— 消"塑料边"的关键。
- **水平截面**：基底宽、顶部收窄（`taper`）⇒ 平底 + 圆顶。
- **垂直剖面**：底部 ~13% 过渡（带低频起伏）、顶部 `h_top < 1`（否则被盒面硬切）。
- **3 尺度侵蚀**：低频掏洞、中频撕边、高频颗粒；只调"覆盖率"不硬减密度 ⇒ 外缘连续。
- **带限 fbm（`FbmLod`）**：`fp` = 每个采样跨过的特征胞元数，超过 Nyquist 的 octave
  直接丢（吃均值 0.5）。这是"不 grain"的根基。
- **各向异性**：`aniso_dir / aniso` 把**噪声坐标**沿风向拉长（卷云 4×）—— 各向同性
  fbm 只能给"白道道"，这是本轮补的。
- **早退**：`|p.y| > 1.25` 或 `|p.xz|² > 5`（= 1.76×radii 的外缘）。

**包围盒的约束**：可见外形由 halo 决定，最远 ~1.76×radii；所以
ray-box / billboard / BSM 剔除三处都用 **1.8×radii**（`kVolumeMarchScale`），
否则会在盒面切出一条笔直的平面边（本轮修）。

## 1.3 两条积分器（命令级切换，默认 march = 零回归）

### kMarch（逐点 march）

- `fp = max(t·pixelAngle, dt) / feature`；逐像素 hash 抖动；24~256 步（`uViewSteps`）。
- 每步一次带限 fbm（最多 7 octave）。

### kAnalyticCore（「解析核 + 噪音边」，本轮新增）

- **24 步**（`uViewSteps/4`），`fp = max(t·pixelAngle, dt)/feature`；
- 噪声只在**入交点**求一次（4 octave）：半径抖动 ±6%（轮廓绒边）+ 低频域扭曲
  （0.8×feature、2 octave），再叠一层 1 octave 的大块明暗；
- **2×2 相干抖动**（幅度 0.65）+ 边缘位移按距离淡出（16→34 km）。
- 定位：**不是数学闭式**。`τ = σ∫d ds` 对多项式剖面有闭式，但 `T = exp(−∫σds)`
  与 in-scattering 没有 ⇒ 现在赢在"步数少 + 噪声只在可见处"。

**成本（1280×720 / 24~28 个云盒 / llvmpipe）**

| | 每帧 |
|---|---|
| kMarch | 475 / 565 / 598 ms |
| kAnalyticCore | **133 / 148 / 175 ms**（3.3~3.6×） |

画质主观同档；analytic 更干净，march 多一点点高频颗粒。

## 1.4 光照

- **太阳光程**：slab method，从片元沿太阳方向到**盒外**（`(±1−bp)·box_r/L`，
  必须乘 box_r）；乘 `vDensity`；`fp` 按像素足迹/步长带限。
  （历史 bug：漏乘 box_r ⇒ 10 个 tap 只扫 10 m ⇒ 自阴影全消失。）
- **多次散射**：3 阶廉价 octave（`odx *= 0.55, att *= 0.55`）。
- **粉末/前向散射**：`powder = 1−exp(−4d)`；`pow(mu_fwd,5)` 的银边。
- **空气透视**：`veil = 1−exp(−dist/45000)`，颜色与 alpha 同步（预乘，避免灰边）。
- **BSM（Beer Shadow Map）**：2 级光空间级联、256²、每 texel 两段云
  `(front, thickness, od)`；48 步、所有盒子参与；与 CPU `sun_visibility` **二选一**
  （两者叠加 = 双重计数，且 CPU 那份是硬乘子，会把 BSM 完全盖掉）。
  云海尺度下（30~50 km）texel≈200 m、深度量化≈800 m，**比云层厚度还粗** ⇒ 默认关。

## 1.5 配置层（`interface/cloud_config.h`，与 `water_config.h` 同构）

```
CloudSeaConfig（用户只碰它，14 个旋钮）
  ① 层    type / altitude_m / thickness_m / coverage
  ② 介质  extinction_1pm / density
  ③ 形状  feature_scale_m / erosion / verticality / brightness
  ④ 风    wind_speed_ms / wind_dir_deg（**吹向**）
  ⑤ 分层  layer_count / layer_altitude_step_m / layer_spread
  ⑥ 各向  aniso（卷云 4×）
  ⑦ 分布  field_near_m / field_radius_m / field_center_az_deg / field_spread_deg
          / max_puffs / seed
        │
        ▼  BuildCloudSea(cfg, quality, time_s, &cmd, &readout)   ← 纯 CPU、可单测
ParticleCloudCommand
```

**布局装置**（"模拟装置"）：

1. 极坐标抖动网格撒 **3× 候选**；
2. **两层 2D 值噪声**（大尺度云团 + 中尺度缝隙）做云量掩膜，
   `mask_norm > 1 − coverage` 才保留 ⇒ 保留比例 ≈ coverage（世界占地比）；
3. **距离对数均匀** + 水平尺寸随距离缩放（垂直尺寸跟层厚走，否则云海会肿成一坨）；
4. **分层**：`layer_count + layer_altitude_step_m`（不同高度的独立云层）；
5. **风 = 平流**（`pos −= wind·t`），形状不随风变形（静态布局 + 时移，可复现）。

`CloudType` 只提供**默认倾向**（厚度/垂直比/侵蚀/消光），用户可逐项覆盖 ——
与 UE5 的"云型只是 4 个 height profile"同一思路。

## 1.6 Demo / 工具

| 命令 | 用途 |
|---|---|
| `--capture-cloud-styles` | 4 个风格（积云 / 层积云海 / 稀疏卷云 / 晚霞） |
| `--capture-cloud-sea` | 随机云海（`--cloud-sea-count/seed/bsm/steps/integrator`） |
| `--capture-cloud-gallery` | 9 个形状/层叠场景长廊 |
| `--capture-bsm` | BSM on/off A/B + 成本 |
| `--bench-volume-clouds` | 分辨率 × 步数 × 场景成本扫谱 |

## 1.7 验收数据与踩坑

**视觉**（独立 vision 评审，同一提示词可比）：积云 5 / 层积云 6 / 卷云 **9** /
晚霞 **8**。卷云那条就是各向异性的收益（"没有悬浮感，流动感和拉伸感最好"）。
抖动改 2×2 相干后高频能量下降 22~39%，且没有引入 banding（全关抖动会出同心环，5/10）。

**回归**：`//tools/jpov/test/{object3d,fog,debug_overlay}` = 29 targets / 49 cases 绿
（必须 `xvfb-run -a --test_strategy=standalone --test_env=DISPLAY --test_env=XAUTHORITY`；
直连 `:99` 会 `XIO: fatal IO error 22`，是环境问题）。

**踩过的坑（都写进代码注释了）**：

1. **halo 比盒子大**（1.76×radii）⇒ 盒面刀切；march 盒放大后**步数必须同比例**，
   否则 dt 变粗 → 带限砍掉细节 → 云退化成光滑馒头。
2. **6 步 + 逐像素 jitter = 白霜**；步数少时必须固定中点采样。
3. **位移尺度必须 ≥ 噪声波长**，否则轮廓"撒盐"。
4. **带限的两个足迹不能混**：像素足迹管抗锯齿，步长管积分精度。
5. **slab method 漏乘 box_r** ⇒ 自阴影整体消失（最容易漏也是最难看出的一个）。
6. 逐像素抖动 = 单采样噪声源：远处最刺眼；2×2 相干是"没有 TAA"时的最便宜折中。

---

# Part 2 · TODO（细化）

> 排序 = 影响面 × 依赖关系。每条给：**问题 / 期望 / 接口草案 / 验收 / 风险**。

## P0-1 多命令 / 每层独立介质 ★最大杠杆

**问题**：`ParticleCloudCommand` 只有**一套** σ/feature/erosion/brightness。叠层只能
共用"同一批棉花参数"，所以积云/层积云的判分一直卡在 5~6。

**期望**：一帧可以挂多条云命令，每条一套介质；渲染顺序按"层高度"或调用顺序。

**接口草案**

```cpp
struct RenderCommandList {
  std::optional<ParticleCloudCommand> particle_cloud;          // 兼容旧调用（= 1 层）
  std::vector<ParticleCloudCommand>   particle_cloud_layers;   // 新：按顺序叠加
};
```
- 渲染侧：把两条路径合成一个 `span`，逐层 `Draw`（各自 BSM 关；≤16 盒才开）。
- `BuildCloudSea` 增加重载：`BuildCloudSea(layers: CloudSeaConfig[N])`，
  每层独立 `sigma/feature/brightness`。

**验收**：同一机位下「层积云甲板(σ.026/feat1500) + 高层薄云(σ.012/feat3000)」同帧出现，
视觉评审 ≥8；旧路径（`particle_cloud` 单值）逐像素不变（gold 级回归）。

**风险**：多条命令 = 多趟 draw + 多份 WBO？不 —— 云是直接画进 HDR（不透明前），
没有 WBO，成本只是多几个 quad。真正风险是**排序**：不同层的预乘 over 顺序会改变画面，
需要定义"按层底高度升序"而不是调用顺序。

## P0-2 交互面板 + 变更即重建

**问题**：现在只能改 demo 源码再重编。

**期望**：像 skylight 一样，滑条一拖画面就变；风/时间连续变化。

**要点**

- `SkylightApp` 加 `CloudPanel`：type combo + 7 个滑条 + 每层覆盖 + wind 速度/吹向
  + layers/step + aniso + integrator/BSM 开关。
- **重建策略**：`BuildCloudSea` 纯 CPU（40 朵 ≈ 1~2 ms）+ `ApplySunVisibility` O(N²)
  （40² = 1600 次）⇒ 可以"参数变化时重建"；**时间推进时只更新位置**（平流），
  不重跑掩膜（掩膜与时间无关，可缓存）。
- BSM 重建贵（200~400 ms）⇒ 只在"BSM 开 且 参数变化"时重建（已有 key 缓存，
  但要把它从"每帧调用"改成"变更驱动"）。
- 面板必须显示 **readout**（见 P0-3），否则调了参数不知道生成了什么。

**验收**：拖动覆盖率滑条 60 fps 交互（llvmpipe 下允许 10~20 fps，但**不能卡死**）；
滑条值与 readout 一致。

## P0-3 Readout 修正

**问题**：`CloudReadout.coverage_actual` 在 `max_puffs` 截断时虚高（统计发生在截断
之后，把"被截断掉的候选"也算成 kept）。

**期望**：`coverage_actual` = 「命中掩膜的候选 / 全部候选」，与 `max_puffs` 无关；
另加 `puffs_capped`（是否被截断）。

**验收**：coverage=0.5 / max_puffs=8 时 readout 仍 ≈0.5，且 `puffs_capped=true`。

## P0-4 相机/机位预设

**问题**：现在每次调参都要手写 `view_.phi/theta/R`，且**方位搞错过一次**
（`theta+180°` vs `atan2(−cosθ, −sinθ)`，差 90°）。

**期望**：4 个命名机位（对应 4 张参考）+ 一个"自动对准云场"的 helper
（给定 `field_center_az` 反解 `theta`）。

**验收**：预设切换后云场始终在画面中心 ±10%。

## P1-5 云型的本质化（与重构绑定）

**问题**：8 种 shape 并存，其中 6 种是"球"路线的历史残留，两套密度函数
（`DensityLocal` / `CloudVolumeDensity`）、两套太阳光程（`SunOD` / `SunTapsN`）。

**期望**：收敛成「**体积盒 + 4 种 height profile**」（UE5 口径），球路径删除或降级为
`kLegacySphere`（默认关，只给老 demo 用）。

**验收**：4 个风格图用新路径逐像素/视觉等价（允许 ≤2% 差异）。

## P1-6 BSM 质量或明确边界

**问题**：云海尺度下 256²/48 步太粗，云内出现平行暗带（A/B 实测）。

**两条路**：① 分辨率 512² + 自适应步数（约 4× 内存、2~4× 构建时间）；
② 明确写成"仅适用于 ≤16 盒、≤20 km 的局部云"，云海一律关。

**建议**：先做 ②（文档 + readout 里标 `bsm_active` 条件），等有真卡实测再决定 ①。

## P1-7 远处噪点根治

**现状**：2×2 相干抖动 + 距离淡出（HF −22~39%，无 banding），但仍有 2×2 砂纸感。

**候选**：① **TAA**（需要历史缓冲 + 重投影；引擎目前没有，工作量大）；
② 2 spp + 空间滤波（成本 ×2）；③ 只对 alpha∈(0.05,0.95) 的像素做 2×2 超采样
（成本 +10~20%，最便宜）。

**建议**：先做 ③，把 ① 记成"云+水共用的后处理议题"。

## P1-8 dist 打包 `cloud_config.h`

与 `water_config.h` 同一个问题：用户要"低负担接口"，第一步是能 `#include`。
`stage_headers.py` 的闭包检查已经会覆盖它（加一个头 + 一条检查）。

## P2-9 卷云真纤维

现在各向异性 4× 已能读成丝缕（评审 9），但仍是"拉长的团"。真纤维需要
**沿风向 3~6 倍 + 高频衰减的域**，且通常配合"薄片多层"。

## P2-10 测试

云链路目前**零测试**。可纯 CPU 对拍的项：
- `CloudVolumeDensity`：固定点 → 期望值表（含 aniso）；
- slab 光程：盒内/盒外/掠射三个 case 的解析对照（这条能抓住本轮 `box_r` 那个 bug）；
- `BuildCloudSea`：同 seed 同输出；coverage 单调性（coverage↑ ⇒ puffs↑）；
- `kAnalyticCore` vs `kMarch`：单光线 τ 的相对误差 < 5%（GPU test）。

---

# Part 3 · 反思：粒子云这个设计要不要重构？

## 3.1 现在这套的真实结构

一句话：**"一堆独立的体积 impostor，每个盒子自带一份程序化密度场，逐盒分支 march"**。

三个"两套并存"是重构冲动的主要来源：

| 维度 | 现存 |
|---|---|
| 密度 | `DensityLocal`（球，7 种 shape） vs `CloudVolumeDensity`（盒） |
| 太阳光程 | `SunOD`（解析椭球） vs `SunTapsN`（slab + 采样） |
| 积分 | `kMarch`（逐点） vs `kAnalyticCore`（低步数 + 边缘噪声） |

再叠加：材质参数是**命令级**（所以多层只能多命令）、遮挡是**CPU 球近似**
（O(N²)、与 BSM 重叠）、BSM 只支持 16 盒。

## 3.2 三条候选路线

**A. 收敛到「体积盒 + 世界噪声场」（保留 impostor 骨架）**

- 删掉球路径（0–6）、统一密度/光程/积分；shape → 4 个 height profile。
- 每层一条命令（P0-1），材质参数自然分层。
- 工作量：中（2~3 天）；风险：低（逐盒回归可 A/B）；收益：代码砍 1/3，
  "多层不同云型"这条产品需求直接成立。

**B. 云 = 介质层，接进现有 fog/composite（像水体那样）**

- 现在云是"不透明前的直接绘制"，与雾/水体的介质链路完全平行。
- 若把云做成一个 `medium`（有 froxel / 解析积分），就能复用：
  与水体同栈的合成、透明层排序、Beer 光程的统一实现。
- 工作量：大（要动合成器契约）；风险：高（水/雾/云三条链路互相影响）；
  收益：长期架构统一（"一个介质层级"是 2026-12-07 就记下的空档）。

**C. 天气图 + 单一大体积（UE5 路线）**

- 不再"粒子 = 一朵云"，而是"云层 = 一个高度区间 + 3D 天气图 + 覆盖率掩膜"，
  粒子只做近场细节。
- 工作量：大；风险：中（画质上限最高，但需要 3D 纹理/时序重建）；
  收益：**云量/云型/风的调参与画面稳定性**是三条里最好的（这正是"像调天光那样调"
  想要的）。

## 3.3 我的判断（可讨论）

1. **现在不要做大重构**。本轮的 `kAnalyticCore` 已经把"成本"这条腿站住了
   （3.5×），`cloud_config.h` 已经把"用户接口"这条腿站住了；缺的是
   **多层独立介质**（P0-1）和 **交互**（P0-2）—— 这两条都是**加法**，不是重构。
   先把它们做完，拿到真实调参手感，再判断骨架要不要换。
2. **A 是低风险必做**：8 种 shape 里 6 种是历史负担，`DensityLocal` 与
   `CloudVolumeDensity` 并存会让后面每个 feature 都要写两遍（这轮已经发生了：
   改 aniso 要动两个文件三处）。收敛到"盒 + profile"能把后续每个 TODO 的成本砍半。
3. **B 与 C 不是二选一**：C 是"云的形态学"，B 是"云的合成位置"。若要长期专业级，
   最终形态大概率是 **C 的形态 + B 的合成**（云作为一个有解析远场的介质层，近场
   用粒子/体素补细节）—— 但那是 1.0 之后的事，现在做会把 demo 线拖死。
4. **判据**（什么时候真的该重构）：
   - 同一种能力需要在**不止 2 处**实现（现在已经出现 3 次：aniso、BSM 门控、光程）；
   - 或者"多层"需求逼出第 3 条命令级参数；
   - 或者远端噪点/时序问题必须引入 TAA —— 那时合成链路要重排，顺带做 B 更划算。

## 3.4 如果只做一件事

**P0-1（多命令/每层独立介质）**。它同时解决"云型不像"和"材质参数没处放"，
并且把"重构 A"变成一次**自然的收敛**（每层一个 profile）而不是一场大手术。

---

## 附：文件清单（本轮新增/改动）

```
interface/cloud_config.h                 新增（配置层 + 布局装置，纯 CPU）
interface/render_command.h               CloudParticleCommand/ParticleCloudCommand/CloudIntegrator
src/skydome/particle_cloud_renderer.h/.cc 渲染（两条积分器、光照、BSM 接入、状态恢复）
src/skydome/cloud_volume_glsl.h          密度场（渲染 + BSM 共用；含 aniso）
src/skydome/cloud_bsm.h/.cc              光空间阴影（front/thickness/od、2 级级联）
src/renderer.cc / .h                     接入（天空后、不透明前）
demo/jpov_skylight_viewer.cc             4 个拍摄模式 + 风格预设
```
