# cloud_slice_exp v4 —— 4×2D 周期云纹理：Nubis 2.5D 垂直剖面解读 + 离线渲染

> 2026-12-17。目标：把「4 张 2D 周期纹理（存 3D 云）」这件事解读对、离线渲出声。
> 结论：**4×2D 的正确语义不是「4 张高度切片」，而是 Nubis 的 4 个字段**
> （weather / type / 3D-shape-noise atlas / high），密度用 **减法侵蚀** 而不是阈值切割。

## 1. 文献口径（照抄业界）

- Schneider & Vos, *The Real-time Volumetric Cloudscapes of Horizon: Zero Dawn* (SIGGRAPH 2015)
- Schneider, *Nubis: Authoring Real-Time Volumetric Cloudscapes with the Decima Engine* (SIGGRAPH 2017)
- Schneider, *Nubis, Evolved* (SIGGRAPH 2022) / *Nubis³* (2023)
- Hillaire, *Physically Based Sky, Atmosphere and Cloud Rendering in Frostbite* (2016)

Nubis 2.5D Vertical Profile 主线（2015/2017/2022 一脉相承）：

```
dimensional_profile = coverage * vertical_profile(bottomType, topType, height)
base_cloud_density  = remap(perlin_worley_lf, 1 - worley_hf, 1, 0, 1)   // 2015 版
cloud_density       = saturate(noise_composite - (1 - dimensional_profile))  // 2022 版
```

要点：

1. **2D 图只管「哪里有多少云」+「云顶多高」**（weather/coverage、type/top），
   垂直结构是一条 **profile 曲线**（层云低平、积云高耸）。
2. **形状来自 3D Perlin-Worley 噪声**：Perlin 提供大块团，Worley（倒置）挖出球状边，
   高频再侵蚀出「菜花」边。
3. **密度是减法**：`noise - (1 - dim)`，dim 越大阈值越低 ⇒ 云「膨胀」；
   不是 `noise > threshold` 这种硬切（硬切就是 v3 那种切片感）。
4. 光照：单散射 Beer-Lambert + 太阳方向短 march + 多次散射倍频近似
   （Hillaire 的 `a^n, b^n, c^n` 或简化的 `T + √T + T^0.25`）+ HG 双叶相函数。

## 2. 4 张 2D 纹理怎么分（存储格式，依然是 4×2D，无 3D 纹理）

| 文件 | 尺寸 | 通道 | 语义 |
|---|---|---|---|
| `tex_cover.png` | 2048² | R | **weather / coverage**（x/z 周期 48 km，AI 母图平滑 + 大尺度天气调制） |
| `tex_type.png`  | 2048² | R | **云型 / 云顶高度**（0=层云低而薄，1=积云高而厚） |
| `tex_noise_atlas.png` | 2048×1024 | RGBA | **3D Perlin-Worley 噪声 atlas**：16×16 个 128² tile = 128 个 y 切片 × 4 通道 = 128³×4 体数据（R=LF Perlin-Worley，G=HF Perlin-Worley，B=LF billow，A=HF billow） |
| `tex_high.png` | 2048² | R | 高层丝缕（沿用 v1） |

总计 ≈ 16 MB R8 + 8 MB RGBA。**没有任何 GL_TEXTURE_3D**：3D 噪声摊平在 2D atlas 里，
采样时按 y 切片取 2 张 2D 图 + 沿 y 双线性（等价 trilinear）。也可换成一个 128³ RGBA 的
sampler3D（8 MB）——存储总量一致。

`build_cloud_v4.py` → `output/cloud_slice_exp/textures_v4/` 与 `textures_v4_sheet.png`。

## 3. 离线渲染（`render_cloud_v4.py`）

流程：

1. **密度场烘成体积网格** `512 × 128 × 512`（48 km×48 km, 2.4 km 高；xz 94 m, y 19 m）。
   每个体格点按上面的公式从 4×2D 求出 `D∈[0,1]`。
   - 垂直域扭曲：`h' = h + 0.20*(billow - 0.5)`，让云底/云顶起伏（不是一块平板）。
   - 渲染时细侵蚀：网格分辨率以下的菜花边由 3D 噪声在 ray march 时补
     （周期 2.2 km / 1.1 km，`D -= (1-D)*0.38*detail`）。
2. **太阳透过率预烘** `256 × 64 × 256`（半分辨率）：从每个体格点沿太阳方向走
   40 步 × 160 m（三线性采样密度场），`T_sun = exp(-σ·τ)`。更换太阳方向必须重烘。
3. **Ray march**：1280×720，120 步（离线可以狠），逐样本：
   - `σ_ext = 0.018 /m`
   - 相位：`0.7·HG(0.70) + 0.3·HG(-0.25)` 双叶
   - 多散射倍频近似：`ph0·T + 0.6·ph1·T^0.5 + 0.3·ph2·T^0.25`
   - 环境光：天穹色 × (0.24)，随高度混合
   - 空气透视 + ACES 色调映射
4. 天空：地平线→天顶解析渐变 + 太阳光晕；地面是简单平面（占位）。

耗时（本机 CPU numpy）：密度场 35–45 s，太阳透过率 10–12 s，
1280×720 @ 96–120 步 每张 50–110 s（hero/low ≈ 50–70 s，up 112 s）。

## 4. 为什么 v1/v2/v3 不行（实测归因）

| 版本 | 解读 | 现象 | 根因 |
|---|---|---|---|
| v1 | 3 张高度切片 + 高层 | 百叶窗 / 一摞同形薄片 | 同一张 2D 轮廓按高度阈值切 → 各高度轮廓嵌套；无 3D 噪声 |
| v2 | cover/type/detail/high，2D 投影拼 3D 噪声 | 轻-中度横纹 | 3 个投影由同一张 2D 图平移组合 → 投影相关 → 沿射线条纹 |
| v3 | + 192×64×192 3D 噪声，`saturate((thr-N)*2.2)` | 更重百叶窗 + 矩形块 | 噪声 w 用 `yn` 而非世界 y ⇒ 竖直特征 15 m vs 水平 250 m（6× 各向异性）；硬阈值切割；24 步射线采样；噪声体 250 m 级 |
| **v4** | Nubis 垂直剖面 + Perlin-Worley + 减法侵蚀 + 散射光照 | 团状体积云 | 各向同性世界坐标采样；减法密度；细侵蚀放到 ray march；太阳透过率预烘 |

条纹量化（相邻像素竖向/横向梯度均值比，越小越无横纹）：
v3 hero **3.01** → v2 hero **1.80** → v4 hero **1.26**。

## 5. 复跑

```bash
cd /james_pm/ai_infra_1
python3 tools/jpov/cloud_slice_exp/build_cloud_v4.py
python3 tools/jpov/cloud_slice_exp/render_cloud_v4.py --rebuild \
  --out output/cloud_slice_exp/renders_v4 --views hero,low,up,away --steps 120
```

产物：

- `output/cloud_slice_exp/textures_v4/` + `textures_v4_sheet.png`
- `output/cloud_slice_exp/renders_v4/render_{hero,low,up,away}.png`
- 对比图（v2 / v3 / v4）：`/root/.openclaw/workspace/cloud_v2v3v4_hero.png`

## 6. 已知边界 / 在线化路标

- 云底太平（同一凝结高度 + 薄底过渡）→ 远处看是多层「托盘」；可加大底/顶域扭曲、
  或给云底加 wispy 侵蚀（HZD：底部用倒置 Worley）。
- 没有云影（云投影到地面/云上自阴影）、没有高层 cirrus 合成进 v4（`tex_high` 未接）。
- `tex_cover` 来自 AI 母图（拼 2×2），48 km 周期内仍有可感知重复；需更大尺度天气调制或更大母图。
- 在线化（后续）：
  - 实时不必烘 512³ 密度场：每步 1 次 cover/type 双线性 + 1 次 3D 噪声（atlas 手动
    三线性）+ 1 次细噪声即可（约 5–8 次采样/步）；
  - 3D 噪声 atlas 可换成 sampler3D（8 MB）；
  - 太阳透过率体积可继续预烘（256×64×256 ≈ 1.5 MB R8）或改每步 4–6 步光 march；
  - 现阶段（llvmpipe）按调研口径：半分辨率 + 16–32 步，估算 30–60 ms。

---

## 7. v4 调优轮（2026-12-17 下午）

### 7.1 顶部发糊（分辨率不够感）
- 垂直剖面顶部截断收短：`top = 1 - smoothstep(top_start, top_start+0.10, h)`（原来 0.28 的长渐变）——
  顶部边界交给 3D 噪声侵蚀，不再是一条软糊带。
- 渲染时「等值面菜花扰动」：在 ray march 里额外采 2.2 km / 1.1 km 两个尺度的 3D 噪声，
  `D += 1.30*(det1-0.35)*4D(1-D) + 0.55*(det2-0.40)*4D(1-D)`（只在 D≈0.5 的边缘生效）。
- 密度场网格 512² → **768²**（xz 62.5 m），`DENSITY_SHARP` 2.0 → 3.0。
- 结果：顶部边缘出现 100–300 m 的团块/菜花，不再是均匀渐变。

### 7.2 天穹 ambient（补物理）
- 新增 **向上透过率体积** `tup = exp(-σ ∫_y^top D dy)`（对 dens 沿 y 反向 cumsum，不占额外缓存）。
- 着色：
  ```
  ambc = lerp(amb_hor, amb_top, h)          // 天空色随高度
  skyamb = ambc * (0.30 + 0.70*tup) * amb_gain
  bounce = bounce_color * (1 - 0.6*tup) * bounce_gain   // 地面反弹（云底明显）
  ```
  旧版用 `Tsun`（太阳方向透过率）近似遮挡并固定 ×0.24，所以云体暗、缺少天光。
- 太阳直射项的多散射倍频系数 0.60/0.30 → 0.35/0.15（避免厚云全被 sqrt(T) 抬成灰白）。

### 7.3 夕阳 / 夜晚 / 云遮日
- `--preset {day,sunset,sunset_block,night}`，每个场景独立 `trans_<preset>.npz`
  （**换太阳方向必须重建 trans**：`--rebuild-trans`）。
- 天空新增：天体圆盘（按角半径 smoothstep，0.53°/0.62°）、紧/宽两级 glow（`glow_hi/lo`）、
  月亮色；`night` 加程序星图（1024×2048，2200 颗，1 px 点）。
- 天体会被云层 `T` 自动遮挡 ⇒ 天然「云遮日」：`sunset_block`（太阳 az20° el6.0°，τ≈23）。
  注意 `MAX_DIST=60 km` 的 fade 会在 48→60 km 淡出：太阳仰角过低（<4°）时云在 50 km 外
  会被 fade 掉、日盘会直接透出来，所以 blocked 场景要用 6° 而不是 3.4°。
- `sunset`（el 2.6°，τ≈0）：太阳在云底下方、贴地平线可见。
- `night`：月亮 az20° el22°（正好被云边半遮，有光晕）+ 星空。

---

## 8. 远云「切糕 / 颗粒」修正（2026-12-18）

**现象**：上半屏近云（仰视、路径短）棉絮感正常；下半屏远云（掠射、路径长）呈平顶竖壁的块状
「切糕」，屏幕更下方还有颗粒状纹路。

**根因（两层）**：
1. **云体形状是 2D 轮廓的竖直挤出**：`vertical_profile` 的云顶高度只由 6 km 尺度的
   `tex_type` 决定，顶/底过渡仅 ~0.1×层厚（≈240 m），3D 噪声几乎雕刻不动云顶 ⇒
   每朵云都是同高平顶、竖壁的柱体（xz 截面是 cover 的等高线，沿 y 不变化）。
2. **低仰角光线采样不足**：`render_view` 固定 48 步覆盖 `t0→t1`，掠射光线的
   `t1-t0` 可达 20+ km ⇒ 单步 200–400 m，采样跳格产生阶梯/片状；且 ray march 的
   细侵蚀噪声是 128³ 高频 Perlin-Worley（等效波长 30–300 m），远处小于像素、逐像素
   采样闪成颗粒。

**修法**：
- `density_field`：
  - cover/type 采样坐标加 **3D billow 域扭曲**（2.6 km 尺度、±1.2 km），云侧壁随高度起伏；
  - 云顶高度 = `type` 基础 × 云核（cover 高值，`TOP_BASE_TAPER=0.65`）隆起
    + 3.2 km / 1.3 km 2D billow 噪声（`TOP_NOISE_AMP=0.8`，钳制 [0.14, 0.96]），
    顶部过渡 `0.10 → 0.22`；云底加 3D 噪声微起伏（`BASE_NOISE_AMP=0.30`）。
- `render_view`：细侵蚀按距离收掉（28 km 起 8 km 内 fade 到 0）。
- `render_sunrise_anim.py`：`STEPS 48 → 256`；太阳透过率 `res_div 3→2`、
  `nsteps 20→40`、`step_m 250→160`。
- 产物：`anim_sunrise/frames_x0.125/`（48 帧重渲染，256 步）、`sunrise_x0.125.mp4`；
  旧版备份 `frames_x0.125_prev_20261217/`、`sunrise_x0.125_prev_20261217.mp4`。
- 对比图：`/root/.openclaw/workspace/cloud_far_compare_f30.png`。

### 8.1 竖纹 / 亮暗周期感修正（2026-12-18 二轮）

- 反馈：8 的结构改动后云体出现隐约「竖纹」/整体亮暗周期变化（近云也有）。
- 根因：云顶噪声取自 3D billow 体在 **3.2 km / 1.3 km 采样周期** 的固定 w 切片——
  vol[...,2] 的主体是 6/12/24 cell 的 Worley，3.2km 周期对应的特征波长仅 ~500/270/130 m，
  且整个 2D 图案每 3.2 km 原样重复；顶高被切成 <500 m 的竖直起伏 → 亮暗竖条 + 周期性。
  水平域扭曲同时用了 ch3（HF Worley，cells 32/64，40–80 m 波长）→ 更细的竖纹/噪声。
- 修法：尺度放大回与原有噪声同量级并停止用 HF 通道：
  - `TOP_NOISE_SCALE_A/B = 12000 / 6000`（主波长 ~2 km / 1 km，重复周期 12/6 km，不可见）；
  - 水平域扭曲改用 ch2（billow）9000 m 周期（第二分量加 (3500,1700,2600) 偏移去相关），
    `CLOUD_WARP_M=1000`；
  - 云底起伏复用同一 ch2 扭曲场（`wdx+wdz`）。
- 效果：第 30 帧近云竖纹消失、远云仍保持圆润（对比图 `cloud_far_compare_f30.png` 已更新为新版）。

### 8.2 细节找回（不引入周期纹，2026-12-18 三轮）

- 反馈：8.1 后竖纹没了，但云整体变糊（细节感下降）。
- 原因：8.1 为了去掉 3.2km 重复周期，把顶高/域扭曲的噪声波长从 ~0.5km 整体抬到 ~2km，
  高频细节被抽干（加上 28km 外细节侵蚀 fade）。
- 修法：不再缩短采样周期，而是**用 12 km 大周期 + 高频通道**补细节（周期 12km 不可见，频率仍细）：
  - 云顶细碎起伏：`vol[...,3]`（HF Worley，187/375m 波长）2D 切片，`TOP_DETAIL_AMP=1.1`；
  - 域扭曲细分量：`vol[...,3]` 3D（12km 周期，x/z 各自偏移去相关），`CLOUD_WARP_DETAIL_M=900`；
  - 中尺度顶高噪声 12/6km 与扭曲 9km 保持不变（无周期纹）。
- 结果：近云边缘恢复 200–400m 级菜花细节、远云仍圆润；无竖纹/亮暗周期。48 帧重渲染（256 步）。

### 8.3 细节与竖纹解耦（2026-12-18 四轮 / 最终）

- 反馈：v4 加回细节后竖纹又有迹象——细节与周期纹总是同现。
- 根因：v4 的「细节」用的是 **2D 云顶高度场**上的高频噪声（`TOP_DETAIL`）。2D 高度场
  是沿 y 竖直挤出的：相邻列顶高差形成大量竖直壁 → 竖纹/周期性；这是 2D 高度的固有产物，
  换随机纹理也没用（除非去掉这种机制）。真正 3D 的云细节应该来自 **3D 密度/形状噪声**。
- 修法（`render_cloud_v4.py`）：
  - 去掉 2D `TOP_DETAIL`；改用 **3D 形状细节** `SHAPE_DETAIL_AMP=1.0`（`vol[...,3]`，
    6km 周期 → ~94-187m），直接加到 `comp`（3D 等向，非柱状）；
  - 加 **3D 密度细调制** `DENSITY_DETAIL_AMP=0.6`：`D *= 1 + amp*(n_mid-0.5)`（云内部明暗细节）；
  - 细节采样坐标引入「随机性」：XZ 旋转 34°、三轴非等比缩放 (1.13/0.91) + 平移偏移；
    扭曲细分量同理（不同偏移）→ 打散体素轴对齐与规则格子感；
  - ray-march 细节幅度 1.30/0.55 → **3.2/1.4**（细边缘更清晰）；移除未使用的
    `DETAIL_OCTAVES/detail` 死代码。
- 指标（近云 200×150 竖向 vs 横向带通比，越小越无竖纹）：old 0.68 / v2 1.00 / v3 0.77 /
  v4 0.78 → **v5 0.57**；细节观感接近 old/v4。
- 产物：`anim_sunrise/frames_x0.125/`（v5，48 帧 256 步）、`sunrise_x0.125.mp4`；
  备份 `frames_x0.125_prev_v4_20261218/`。workspace：`cloud_sunrise_eighth_v5.mp4` 等。

### 8.4 碎片感 / 分辨率（2026-12-18 五轮 / v6）

- 反馈：①云碎片感偏强、有被「侵蚀过度」的感觉；②细节不再有周期纹，但像素级云纹发糊。
- ①碎片感：
  - 量化（768² 密度场 D>0.25 连通域）：v5 有 3152 个（小碎片占比 0.083）vs 无细节基线 689
    （0.016）——v5 的 `SHAPE_DETAIL_AMP=1.0` / `DENSITY_DETAIL_AMP=0.6` / 扭曲 900 /
    ray detail 3.2 把云缘切太碎。
  - 修法：`SHAPE_DETAIL_AMP 1.0→0.15`、`DENSITY_DETAIL_AMP 0.6→0.15`、`CLOUD_WARP_DETAIL_M
    900→400`、`DETAIL_ERODE 0.5→0.40`、`COVER_TH 0.02→0.06` → 碎片 1486 个（0.037），
    同时用 ray-march 细节把 crispness 找回（见②）。
- ②分辨率（三处瓶颈 + 对策）：
  - 输出：800×450 → **1280×720 原生**（原来 1.6× 上采样，必然糊）；
  - 3D 噪声体：**128³ → 256³**（6km 周期下体素 47m→23m；2200m detail 17→8.6m；
    1100m detail 8.6→4.3m；550m detail 4.3→2.1m）。`build_cloud_v4.py` NV 支持
    `CLOUD_NV` 环境变量（默认 256；atlas rows 通用化）。构建 213s / `noise_vol.npy` 268MB。
  - ray-march 加回第 3 个细节层 `MARCH_DETAIL_AMP_3=1.4`：`vol[...,1]` 在 550m 尺度，
    256³ 下波长 8.6–69m（近景 1–5 px），直接以全像素分辨率补嘴感；`AMP_1/2 = 2.8/1.2`。
  - 仍存瓶颈：密度场网格 768²（62.5m）承载不了 <100m 的形状细节（在线化应逐步程序化采样
    3D 噪声，而非烘死 768³ 网格）。
- 结果（第 30 帧近云）：细节接近 old/v4，无竖纹；云缘更圆润少碎片；碎片连通域 1486（v5 3152）。

### 8.5 云遮日光照（银边/前向散射）+ 远景云雾（2026-12-18 六轮 / v7）

1. **云遮日光照**：
   - 发现相位函数传参符号反了：`cos_sun = -(ray·sun_dir)` 把前向散射峰（看太阳方向）
     算成了后向（g=0.7 时峰值 18.9 vs 0.10，差 ~180×），所以云挡太阳时只是变暗而不爆亮。
     修正为 `cos_sun = +ray·sun_dir`（ray=视线方向，sun_dir=指向太阳）。
   - 物理口径：云滴 Mie 散射前向峰极强（HG g≈0.7–0.85，双叶 0.8/-0.3 常见）；太阳被云
     遮挡时，薄云/云缘处光学厚度小 + 前向相位大 → 银边/光环（silver lining/aureole）；
     厚云核 T_sun 很小仍然暗。多重散射用 T、T^0.5、T^0.25 三阶近似（已保留）。
   - 注意：符号修正会翻转所有云的高光方向（朝向太阳的云缘变亮），符合物理。
2. **远景云雾（无限远云海）**：
   - 现象：低仰角处云海在 48km 周期图 / 60km MAX_DIST fade 之外突然结束，地平线上方留一条
     干净的空白带（云海硬边）。
   - 修法：`render_view` 增加 `apply_far_cloud_sea()`：对仰角 < ~3.8° 的像素（屏幕底部
     约 5–8% 高度），从 30 km 到 1.2e6 km 做 24 步粗积分，密度来自**大周期 3D noise**
     （ch2 90km / ch3 30km，无 48km 气象图依赖）+ 软垂直剖面（0–0.1 起、0.5–0.92 收），
     `FAR_SEA_COVER=0.55`、`FAR_SEA_SIGMA=0.32`、太阳项 ×0.55，逐样本叠加空气透视 +
     30km 起 20km 渐入；作为背景合成在近云后面。结果：地平线处均匀糊成一片云海，
     近云的稀疏缝隙与云海融合，无可见边界。

### 8.6 远景云雾改为气象图同源（2026-12-18 七轮 / v8）

- 反馈：远景云参数是否根据 2D 图自动生成？浓度/云型过渡是否自然？
- 原先（v7）：远景层是固定常量（`FAR_SEA_COVER=0.55`、固定垂直剖面）+ 大周期 3D noise，
  **没有**用 2D cover/type 图 → 与近云的浓度/云顶高度不同源，只是靠 30km 渐入 + 雾化硬拼。
- 改为同源（v8，`apply_far_cloud_sea` 接收 `cover/typ`）：
  - `Cw = cover(x,z)`、`Tw = typ(x,z)`（周期 48km，世界坐标采样）；
  - 云顶高度 `top_w = 0.24 + 0.66*Tw`、垂直剖面 `Pw` 用与近云相同的 `top ramp 0.22` 公式
    → 远景云的「云型/云顶」直接继承 2D type 图；
  - `Dmap = Cw * Pw * clip(0.35 + 1.3*shape3D,0,1)` 提供与近云同源的覆盖/浓度；
  - 再加一层均匀云海填缝：`Dsea`（大周期 3D noise + 软剖面）× `FAR_SEA_FILL=0.60`
    × `smoothstep(60km,160km,t)` → 越远越糊成一片（消除地平线空隙）；
  - 起点 `FAR_SEA_START_M=45000`、渐入 15km，正好接上近云 48→60km 的 fade 区间，
    近云淡出时远景云以同源浓度接续，无双重云影/硬边。
- 仍为 24 步粗积分（地平线以下仅 ~5% 像素），成本可忽略。
