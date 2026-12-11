# strip — 半透明条带：拖尾 / 光带 / 玻璃壳

> 前置：[`lighting`](../lighting/README.md)（不透明 PBR）  
> 下一课：[`particles`](../particles/README.md)（粒子）· [`water`](../water/README.md)（水皮也是半透明）

## ① 这个 demo 回答什么问题

半透明的东西（拖尾、光带、玻璃薄膜）和普通物体不一样：它们**不能靠深度缓冲排序**，
必须用「覆盖集 / 加法集」这种与顺序无关的合成方式。这个 demo 把三种典型用法放在一起：
三条发光条带、一个玻璃缸（薄膜）、一张 `4/8/16/32` 采样的对照。

## ② 画面里有什么

| 演员 | 为什么要它 |
|---|---|
| 波 / 螺旋 / 弧 三条条带 | 一个 batch 里多条不同浓度 —— draw call 数与条带数无关 |
| 玻璃缸（16 点闭合条带） | 覆盖集 + fresnel + 天光：正对看透、掠射有亮边 |
| 缸里的小树 | 验证"玻璃后面的东西按 α 被正确遮挡/照亮" |
| 参考方块 | 检查条带的软深度（与几何相交处不出现硬切） |

面板「场景」有三个互相隔离的模式：`三条带 + 玻璃缸` / `采样 A/B` / `覆盖集 vs 加法集`。

## ③ 核心 20 行在哪

`EmitRibbonBatch()`（`★ 本 demo 的核心就这 20 行`）：条带的三层数据 + 批级材质。

```cpp
jpov::TranslucentStrip16Batch batch;
batch.texture_id = state_.use_texture ? ribbon_tex_ : 0;
batch.blend      = jpov::StripBlend::kCoverage;     // 吸收介质；kEmissive = 加法
batch.geometry   = state_.smooth ? jpov::StripInterpolation::kSmooth
                                 : jpov::StripInterpolation::kPolyline;
batch.soft_depth_m = 0.35f;                          // 与不透明几何相交处软过渡
batch.fresnel   = jpov::StripFresnel{...};           // 玻璃边反
batch.sky_light = jpov::StripSkyLight{...};          // 缸壁吃天光（只允许覆盖集）
batch.strips    = {wave, helix, arc};                // 一个 batch = 一次 draw
cmds->DrawStrip16Batch(std::move(batch));
```

几何本身是 `Strip16`：`left[] / right[] / point_color[] / width_profile[9] / point_count`，
**全部是世界空间**（本层不做任何变换）。

## ④ 动手改一改

1. **把「场景」切到 `覆盖集 vs 加法集`**：两块帘子后面各有一个方块。左边（覆盖集）把方块
   挡成灰影；右边（加法集）**挡不住**方块，只在上面加了一层橙色光。
   把 `blend` 选错的后果是"物理错了"，不是"颜色差一点"。
2. **切到 `采样 A/B`**：同一根正弦用 4/8/16/32 个点描述。最下面 4 点是折线，
   最上面 32 点几乎看不出多边形 —— **采样数是拓扑，不是精度**（像素语义完全相同）。
3. **关掉「软深度」**：条带与地面/方块相交处出现硬切边；打开后按 35 cm 线性淡出。
4. **关掉「玻璃边反」**：缸壁立刻变成一层均匀薄膜，没有"掠射发亮"的玻璃感。

## ⑤ 参数表

| 面板名 | 实现字段 | 范围 | 默认 | 物理含义 |
|---|---|---|---|---|
| 场景 | — | 3 档 | 三条带 | 单课隔离（不同概念不同画面） |
| 使用纹理 | `StripBatchStyle::texture_id` | 开/关 | 关 | 关 = 纯色（ribbon 素材只有上下两条彩边） |
| 柔边剖面 | `width_profile` | 9 knot | 软边 | 片元里逐像素求值（4 点几何也能软边） |
| 平滑插值 | `StripInterpolation` | 折线/平滑 | 平滑 | 平滑 = C1 曲线 + 解析法线（fresnel 才正确） |
| 软深度 | `soft_depth_m` | 0/0.35 m | 0.35 | 与不透明场景相交处按视深线性淡出 |
| 玻璃边反 | `StripFresnel` | f0/power/graze_alpha | 0.04/5/0.22 | Schlick；掠射时 α → graze_alpha |
| 条带吃天光 | `StripSkyLight` | 只覆盖集 | 开 | 缸壁按天光补注入，跟随太阳/昼夜 |
| 玻璃缸 | — | 开/关 | 开 | 16 点闭合条带（15 段绕一圈） |
| 玻璃不透明度 | `point_color.a` | 0–1 | 0.08 | 薄膜本体（边反不受它影响） |

## ⑥ 看到 X 说明 Y

| 现象 | 原因 |
|---|---|
| 条带一片死黑 | 用了 `kCoverage` 但逐点颜色是 0；或者纹理的 alpha 全 0 |
| 条带挡住了后面的东西 | 应该用 `kEmissive`（加法集），或把 α 调小 |
| 边缘出现与几何无关的"竖条亮带" | 几何用了 `kSmooth` 但法线用了折面（本库不允许混搭；检查 `geometry`） |
| 玻璃没有边反 | `fresnel` 没设，或 `geometry=kPolyline`（折面法线的边反是断的） |
| `CHECK` 崩：`point_color.a 必须在 [0,1]` | α 算出来越界（浮点误差也算）；写入前自己 clamp |
| 条带在远处闪烁 | 关掉 mipmap，或没有 `soft_depth` 与地面相交 |

## ⑦ 已知边界（引擎级，不是本 demo 的锅）

- 条带**不参与阴影**（不写 shadow map），也不采样环境镜面（只有 fresnel 伪反射）。
- 覆盖集里多条条带互相叠加是单层 OIT 近似：加法集永远画在覆盖集之后。
- `kSmooth` 的外扩上限是 8×（按最细一列）；比这更细的尖端可能缺一条亚像素。
- 采样数 4/8/16/32 是四条并列命令（不是运行时参数），传错档位编译期就报。

## ⑧ 下一课

- 粒子（另一种"顺序无关"半透明）：[`particles`](../particles/README.md)
- 水皮（覆盖集 + SSR + 介质）：[`water`](../water/README.md)
- 设计文档：`tools/jpov/docs/jpov_strip3d_translucent_design.md`

## 构建 / 运行

```bash
tools/jpov/release_demos/strip/build_demo.sh
tools/jpov/release_demos/strip/build_demo.sh --no-export

output/release_demos/strip/linux/strip_demo --capture hero.png
output/release_demos/strip/linux/strip_demo --mode 1 --capture sampling.png
output/release_demos/strip/linux/strip_demo --mode 2 --capture blend.png
output/release_demos/strip/linux/strip_demo --selfcheck
```

- 资产：`ribbon_test.png`（19 KB）+ `houseplant.glb`（18 KB）。
- 本机（llvmpipe）实测：默认档 **≈50 ms @ 1280×720**。
