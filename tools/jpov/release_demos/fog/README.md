# fog — 体积雾：雾是空间里的介质，不是一层颜色

> 前置：[`lighting`](../lighting/README.md)（太阳/阴影/点光源）  
> 下一课：[`particles`](../particles/README.md)（软粒子）· [`water`](../water/README.md)（水的介质）

## ① 这个 demo 回答什么问题

一团雾（烟、霾、光柱里的空气）放进场景，怎么才能既**被光照**、又**挡住后面的东西**、
还能**有形状**（盒 / 圆角 / 自发光）？这个 demo 用三个雾体把三种典型用途摆在一起。

## ② 画面里有什么

| 演员 | 为什么这么摆 |
|---|---|
| 尽头大雾箱（11×5.2×9 m） | 低密度大气积：逆光看是 god ray；顺光看是一层霾 |
| 火盆（小雾箱 + 点光 + 金属斗） | `emission` 让雾在无光处自亮 —— "黑屋里的火堆" |
| 硬边 vs 圆角两个雾箱 | 同尺寸、同密度，只差外侧圆角壳厚度（0 / 1.0 m） |
| 橡树 | 验证"雾在树前 / 树后"的深度裁剪（树影打进雾里就是光柱的来源） |
| 地面 | 5 km 灰地，只为有投影与参照 |

## ③ 核心 20 行在哪

`OneIteration` 的 `★ 本 demo 的核心就这 20 行`：

```cpp
for (const FogBody& body : bodies_) {
    cmds->point_fogs.push_back(jpov::PointFog{
        .center      = body.center,
        .size        = body.size,       // 无衰减的内盒
        .radius      = body.radius,     // 外侧圆角壳厚度：0 = 硬边盒
        .sigma       = body.sigma,      // 消光系数（1/m）—— 决定"多厚"
        .albedo      = body.albedo,     // 单散射反照率 —— 决定"什么颜色"
        .emission    = body.emission,   // 自发光（HDR）
        .attenuation = body.attenuation,
    });
}
jpov::FogParams params;
params.sun_phase_g = state_.phase_g;    // HG 前向散射：越大，逆光越亮（光柱）
params.sun_gain    = state_.sun_gain;
params.nz          = kNzChoices[...];   // z 切片数（完全平方）
params.tile_px     = kTileChoices[...]; // Nxy 单元边长（像素）
cmds->fog = params;
```

雾**始终走物理光照**（ambient + 太阳 × CSM + 点光源）；没有"无光照叠加一层颜色"的旁路。

## ④ 动手改一改

1. **把选中雾体的「消光 σ」从 0.075 拉到 0.5**：雾立刻变成"墙" —— 因为 σ 是**吸收/散射
   总量**（1/m），不是"亮度"。想让雾更亮应该调 `albedo`/`sun_gain`，不是加 σ。
2. **选「火盆」把「自发光」拉到 0**：火盆那团雾瞬间黑掉 —— `emission` 是唯一让它
   在没有直射光时也亮的东西（与密度无关）。
3. **选「硬边 vs 圆角」，把「圆角半径」在 0 ↔ 2.5 之间拖**：左边那个盒子的六条硬棱
   逐渐变成柔和外壳；右边的同尺寸盒子是固定参照（半径 1.0）。
4. **把「太阳仰角」压到 2–5°**：god ray 更长更明显（低角度侧光穿过树影）；
   抬高到 50° 后光柱几乎消失，只剩均匀霾。

## ⑤ 参数表

| 面板名 | 实现字段 | 范围 | 默认 | 物理含义 |
|---|---|---|---|---|
| 选中雾体 | — | 3 个 | ① | 面板只改"选中的那个"（单课隔离） |
| 消光 σ 1/m | `PointFog::sigma` | 0–0.8 | 0.075/0.30/0.16 | 消光系数：多厚，不是多亮 |
| 自发光 | `PointFog::emission.r` | 0–5 | 0 / 2.2 / 0 | HDR 自发光（与密度无关） |
| 圆角半径 m | `PointFog::radius` | 0–2.5 | 1.4/0.45/0 | 外侧圆角壳厚度，0 = 硬边 |
| 衰减剖面 | `FogAttenuation` | 4 档 | 二次/指数/线性 | 圆角壳内的密度剖面 |
| 光柱相位 g | `FogParams::sun_phase_g` | 0–0.9 | 0.72 | HG 各向异性：越大越前向 |
| 光柱增益 | `FogParams::sun_gain` | 0–4 | 3.2 | 只放大太阳项（非物理旋钮） |
| z 切片 | `FogParams::nz` | 64/256 | 256 | 必须完全平方；低档更快 |
| Nxy 单元 | `FogParams::tile_px` | 8/16/32 | 16 | 每屏幕 tile 的像素边长 |
| 太阳仰角 | `SkyParams::sun_dir` | 2–60° | 14° | 低 = 长光柱 |

## ⑥ 看到 X 说明 Y

| 现象 | 原因 |
|---|---|
| 雾完全看不见 | `point_fogs` 为空；或 `tone_mapping=false`（雾在线性 HDR 域合成） |
| 雾是一块"黑墙" | σ 太大 + 没有光照进去（albedo 低、太阳被挡）；调小 σ 或加自发光 |
| 没有 god ray | 太阳仰角太高 / 雾体在阴影里；把仰角压到 10° 左右并让树挡在太阳与雾之间 |
| 圆角没效果 | `radius=0`，或者雾体尺寸远大于半径（壳太薄） |
| `CHECK` 崩：nz 不是完全平方 | 只能 64 / 256（存储按 √nz 的方阵铺砖） |
| 画面变慢 | `tile_px=8` + `nz=256` 是重档；低档用 64 / 32 |

## ⑦ 已知边界（引擎级，不是本 demo 的锅）

- 雾只支持**盒形**（可带圆角壳）；球/柱/任意 SDF 不在这一版。
- 雾不写阴影（不参与 CSM 生成），只**采样**别人的阴影。
- 雾与透明层（条带/粒子）的合成顺序固定：先不透明 → 雾 → 透明层积分。
- 本 demo 用的是**开阔场地 + 尽头雾箱**，没有设计稿里的"走廊两壁" ——
  实测在默认机位下两壁会把整个画面框死（相机离壁太近），反而看不清雾；
  走廊感由"尽头雾箱 + 树影"承担。

## ⑧ 下一课

- 粒子（发光 vs 吸收、软深度）：[`particles`](../particles/README.md)
- 水的介质与吸收：[`water`](../water/README.md)
- 设计文档：`tools/jpov/docs/jpov_froxel_design.md`

## 构建 / 运行

```bash
tools/jpov/release_demos/fog/build_demo.sh
tools/jpov/release_demos/fog/build_demo.sh --no-export

output/release_demos/fog/linux/fog_demo --capture hero.png
output/release_demos/fog/linux/fog_demo --selfcheck
```

- 资产：`tripo_oak_4k.glb`（1.2 MB）。
- 本机（llvmpipe）实测：默认档 **≈53 ms @ 1280×720**（nz=256 / tile=16）。
