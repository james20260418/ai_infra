# JPOV 云体积粒子 · 预实验报告（2026-12-07）

> 结论先行：**「云画成团状体积粒子」这条路能跑，而且很便宜**（20 个粒子成云，
> 1280×720 llvmpipe 上云开销 6.5–29 ms）。但**纯解析的平滑剖面一律读成"台球"**；
> 只有「多瓣（花椰菜）+ 噪声侵蚀 + 平底」这一档能读成积云。粒子之间的混合
> 是下一道坎，本轮刻意不做（靠拉开间距规避）。

## 0. 路线与实现落点

参考 Yusov 2014 (HPG) *High-Performance Rendering of Realistic Cumulus Clouds
Using Pre-computed Lighting* 的粒子路线，但本轮**不做 LUT**：先用最便宜的
「解析 ray-ellipsoid 求交 + 弦内少量采样」把形状与成本这条轴量出来。

- `interface/render_command.h`：`CloudParticleShape` + `CloudParticle` +
  `ParticleCloudCommand` + `RenderCommandList::particle_cloud`（`std::optional`，
  未设置 = 零开销零回归）。
- `src/skydome/particle_cloud_renderer.{h,cc}`：instanced billboard 包围盒 +
  FS 解析求交；粒子按相机距离**从远到近**排序；预乘 alpha 混合。
- `src/renderer.cc`：天空垫底之后、不透明 3D 之前画（深度测试关、不写深度）。
- `demo/jpov_skylight_viewer.cc`：`--capture-particle-clouds <dir>` 出 6 档 ×
  4 个机位 = 24 张，并在同进程内打 baseline 相减的耗时。

## 1. 粒子模型

每个粒子 = 可旋转椭球（三个半轴 + yaw/tilt），local space 归一化为单位球。
密度剖面 `rho(r) = (1-r^2)^p` 或在其上叠结构：

| 档 | 定义 | 预期 |
|---|---|---|
| soft | `(1-r^2)` | 最柔，像一团雾 |
| dense | `(1-r^2)^3` | 核心更实、边缘更快衰减 |
| flat | `(1-r^2)^2 × smoothstep(底窗)` | 平底积云 |
| cauli | 粒子内 4 个偏置球取 max，再平方 | 表面有团块感 |
| eroded | 半径被 2-oct fbm 扭曲（不是密度硬阈值） | 边缘被撕碎 |
| **hero** | 域被 fbm 扭曲 + 花椰菜多瓣 + 平底窗口 | 本轮推荐档 |

光照：沿太阳方向在粒子内部再取 4–10 个采样点求 `T_sun`；HG 双瓣相函数 +
多次散射廉价近似 + 前向散射（银边）+ 低仰角三通道消光（火烧云）。

## 2. 关键实现细节（踩过的坑）

1. **不能 `const int n = <uniform 表达式>`**：GLSL 不认（这个工程里第三次踩）。
2. **轮廓淡出必须同时乘到颜色上**：只淡 alpha、不淡 `L` ⇒ 边缘出现一圈
   **加法亮环**（远看像一道脱离主体的新月）。改成 `color *= rim` 后消失。
3. **侵蚀不要用"密度 × 噪声阈值"**：噪声频率相对采样率一高就变成椒盐；
   改成**用 fbm 扭曲半径**，得到的是团块状边缘而不是噪点。
4. **需要细节的档要加太阳方向采样数**（4 → 10），否则太阳光程上的低频噪声
   会被 4 个点采成斑点。
5. **平底窗口不能是绝对平面**；用 `smoothstep` 在归一化高度上切，才有凝结底。

## 3. 实测（llvmpipe，1280×720，20 个粒子成云）

同进程 baseline 相减（baseline ≈ 60 ms，含 PNG 写盘），3 次取 min：

| 档 | 云开销 |
|---|---|
| soft | 6.5 ms |
| flat | 7.7 ms |
| dense | 9.1 ms |
| cauli | 8.9 ms |
| eroded | 26.4 ms |
| hero | 29.4 ms |

对比上一轮解析云（32 步全天空 raymarch）：**400–700 ms**。
便宜的原因不是"采样更少"（hero 每像素覆盖区仍要 12×(1+10) 次密度求值），
而是**空间稀疏**：空像素零成本，粒子包围盒之外一个 fragment 都不跑。

## 4. 审美结论（vision 模型 + 肉眼）

- **soft / dense / flat 全部读成"台球"**：平滑解析剖面没有内部结构，
  明暗只是一个球面渐变，怎么调都不像云。
- **cauli** 的轮廓是对的（多瓣），但内部明暗还是"一个球"。
- **hero** 在「形状 / 边缘 / 光照响应」三项同时最好：正午能看出受光面与阴影面，
  日落能出暖色受光面 + 冷色暗部；20 个粒子成云时最不像"一串球"。
- **单粒子近景仍有 grain**：噪声没有按像素足迹做带限（下一轮要补），
  但在成云尺度上不可见。
- 粒子重叠处仍能看出「实心球相交」：**这就是混合要解决的问题**，本轮不做。

## 5. 下一轮（待 Danis 拍板）

1. **混合**：最小可用方案 = 深度排序 + 前向预乘 + 每粒子贡献按覆盖率归一化；
   更好的是 Yusov 的体积交叠混合。判据：重叠处不再出现"硬相交"。
2. **粒子间阴影**：接 BSM（Beer Shadow Map），每个粒子查一次 `T_sun`。
3. **噪声带限**：把 `fp = max(dt, t·pixelAngle)/radius` 喂给 fbm 的 octave 权重，
   消掉近景 grain。
4. **形状库**：单参考团会被看出"同一颗纸团"；需要 3–5 种 authored 形状轮换
   （Nubis 的 cloud library 做法）。
