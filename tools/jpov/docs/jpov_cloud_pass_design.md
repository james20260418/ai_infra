# JPOV 云层 pass 设计（CloudCommand → WBO 透明层）

> 2026-12-09。对应实现：
> `interface/render_command.h`（接口）、`src/skydome/cloud_layout.{h,cc}`（布局）、
> `src/skydome/cloud_volume_glsl.h`（密度场）、`src/skydome/cloud_renderer.{h,cc}`（pass）、
> `src/renderer.cc`（接线）、`demo/jpov_cloud_viewer.cc`（调试 viewer）。

## 1. 定位与数据流

```
CloudLayer × N（12 个美术旋钮 + 介质常量）
        │  BuildCloudPuffs(layer, seed, time_s)        ← 纯 CPU，可单测
        ▼
CloudPuff × ≤24（中心/半径/密度/朝向/种子/云间可见度）
        │  实例化 draw（一个 puffer = 一个屏幕对齐 quad）
        ▼
ray-box 求交 → 盒内体积 march（连续 fbm 密度）
        │  逐采样：太阳短程光程 + 多次散射近似 + 软深度
        ▼
WBO 目标（accum RGBA16F / reveal R16F / depth R32F，**半分辨率**）
        │  TransparentLayerSet
        ▼
fog_composite：与雾场 / 粒子 / 条带 / 水皮按代表深度统一合成
```

云**不直接画进 HDR**：它和粒子/条带/水皮一样，只解算成一层 WBO，由合成器
决定它插在介质积分的哪一段。这样：

- 云能被水体/雾正确衰减；
- 云与其它透明层的顺序由代表深度决定，不依赖 pass 的调用顺序；
- 云不会被误当成"不透明背景"。

## 2. 为什么是体积云盒（不是 billboard、也不是全天空 raymarch）

- **够便宜**：空像素不跑 fragment；每团云的积分上限 = 盒对角线弦长，
  成本与"云占屏幕多少"成正比，而不是与"天空有多少"成正比。
- **够真实**：盒内是连续密度场（平底凝结面 + 圆顶 + 多尺度侵蚀），
  有厚度、有视差、有自阴影；不是一张会随镜头转的贴图。
- **够简单**：一个 draw call 一批实例；没有 3D 纹理、没有 compute、
  没有跨帧缓存，llvmpipe 也能跑。

## 3. 12 个美术旋钮（CloudLayer）

| 旋钮 | 作用 | 备注 |
|---|---|---|
| `type` | 云型（积云/层积云/高积云/卷云） | 只给默认倾向，可逐项覆盖 |
| `altitude_m` | 云底高度 | 米，y-up |
| `thickness_m` | 层厚 | 决定单团竖直半径与剖面 |
| `coverage` | 云量 | **世界占地面积比**，不是画面白度 |
| `medium.extinction_1pm` | σ_t | 唯一"多实"的物理旋钮 |
| `medium.density` | 密度倍率 | 在 σ_t 之上再乘一档 |
| `feature_scale_m` | 特征半宽 | 噪声基频 = 该值 × 0.33 |
| `erosion` | 侵蚀 | 越大边缘越碎、内部明暗越丰富 |
| `verticality` | 高宽比 | 0.1 扁盘 … 0.9 塔 |
| `brightness` | 曝光补偿 | 受光面整体亮度 |
| `wind_speed_ms` | 风速 | 平流速度（吹向） |
| `wind_dir_deg` | 风向 | **吹向**：0=+x，90=+z |

介质另有两个物理常量（不放进"12 个"）：`single_scattering_albedo`（≈0.999）、
`phase_g` / `phase_g_back`（双瓣 HG）。近场白化与场范围也是场景级字段。

## 4. 时间：不是旋钮，是宿主授时

`CloudCommand::time_s` 由宿主从 `FrameTime::elapsed_seconds` 填（viewer 已接线）。
它只做一件事：**风平流** —— 整场云盒沿风向平移 `wind_speed × time_s`。

长跑不秃的关键（`cloud_layout.cc`）：

- 在风轴上把坐标按 `[-R, R]` 取模（R = `field_radius_m`）；
- 云量掩膜用**周期值噪声**，周期恰好 = 2R；
- 于是云盒跨过边界时掩膜/尺寸/密度逐位相同，只是从远端换到近端，
  视觉上等价于"无限云海从地平线另一侧补进来"；
- 布局每帧从 (配置, 时间) 重新生成，不持有跨帧状态 ⇒ 可复现、可回放。

**当前版本只有整体平移，云内部不随时间翻滚/演化。** 要做"活"的积云，
下一步是在密度噪声域里加时间滚动（或两相 4D 噪声交叉淡化），那是另一根旋钮。

## 5. 软深度与合成

- MRT#1（不透明场景窗口深度）→ 视空间米 → 沿视线的 `t_scene`。
- 每个 march 采样按 `(t_scene - t) / soft` 淡出；`soft = max(soft_depth_m, 0.004·t_scene)`
  ⇒ 过渡宽度随距离约等于 2~4 px，云贴山体/建筑时不会硬切。
- `soft_depth_m = 0` 是显式的**硬切调试档**。
- WBO 输出：
  - `accum = Σ(色·α·w, α·w)`
  - `reveal = Π(1−α)`
  - `depth = Σ(z̄·α·w)`，`z̄ = Σ(t·α)/Σα`
- 半分辨率（`CloudRenderer::kScale = 0.5`）+ LINEAR 上采样。云是低频介质，
  这是 llvmpipe 上的主要成本杠杆；带限仍按半分辨率像素足迹算（否则上采样后是糊噪）。

## 6. 光照模型（v1）

- 太阳方向短程光程：从采样点沿太阳方向到盒外（slab method），5 个 tap；
  用步长做带限（阴影是低频量），视线密度用像素足迹（保细节）。
- CPU 预计算逐团 `sun_visibility`：把其他云盒当球求弦长，折算光学厚度。
  只做同层遮挡；跨层遮挡留给将来的 BSM。
- 单次散射 HG（双瓣：前向 0.85 + 后向 −0.25）。
- 多次散射：3 阶廉价 octave（×0.55 衰减）。
- 粉末效应 + 前向银边 + 空气透视（颜色与 alpha 同步，避免灰边）。
- 近场白化：相机贴近云面时颜色推向多次散射渐近色、alpha → 1。

## 7. 已知边界（诚实清单）

1. **BSM 未实现**：`CloudCommand::bsm = true` 会 warning 并忽略；
   当前只有短程自阴影 + CPU 云间近似。
2. **形状只有一种基元**：一个盒 = 一个锥化椭球；塔/砧这类多段轮廓需要多盒拼。
3. **没有云影投到地面**：云只影响自身光照；地面云影需要 BSM/俯视 LUT。
4. **云内部不演化**：只有整体平流（见 §4）。
5. **半分辨率**：边缘会比全分辨率软一档；需要更锐的展示图时把 `kScale` 调 1.0。
6. **透视/掠射**：极低仰角下 box 投影与步长仍可能出条带；预留了 `view_steps` 质量档。

## 8. 调试 viewer

`tools/jpov/build_cloud_viewer.sh` → `output/jpov_cloud_viewer/`。

- 场景/天光配方沿用 release_demos/skylight（三块 PBR + 地面 + 柱 + 墙）；
- 底部面板 = 12 个旋钮（云型下拉 + 11 滑条）+ 云层开关 + 冻结时间；
- 右键旋转、滚轮缩放、Tab 面板、F3 调试 HUD；
- F3 HUD 的 PASS 表里有独立的 `cloud` 行（CPU/GPU），与其它 pass 同一套计时；
- `--capture out.png --time 30` 可复现地验证平流；`--ui-capture` 检查面板布局。
