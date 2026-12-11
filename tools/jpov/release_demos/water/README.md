# water — 全局水：一片海是怎么"配置"出来的

> 前置：[`lighting`](../lighting/README.md) · [`skylight`](../skylight/README.md)（天光）  
> 下一课：[`ssr-mirror`](../ssr-mirror/README.md)（屏幕空间反射）· [`fog`](../fog/README.md)（介质吸收）

## ① 这个 demo 回答什么问题

海面没有"水面网格"：水是**整个世界的一份属性**（波浪谱 + 介质 + 界面层），
视线与水面解析求交。这个 demo 用一份 `WaterConfig` 调出波浪、水色、水下视角，
并把物理量（Hs / Tp / 波长 / 坡度）直接显示在面板上。

## ② 画面里有什么

| 演员 | 为什么这么摆 |
|---|---|
| 海面（全局） | 不是 mesh：无限平面的解析高度场；风 8 m/s、涌 0.4 m / 8 s |
| 荷兰帆船（60–90 m） | 水上反射源 + 尺度参照；按桅顶 24 m 归一、吃水 1.6 m |
| 木码头 + 蓝人 | 近景尺度参照；同时验证"水面之上的物体不被水皮遮挡" |
| 沙质海底 + 碎石 | 水下机位的视差线索（吸收让远处只剩蓝） |
| 低太阳（9°） | 水面 glitter 路径 + 纵向拉长的反射 |

三个机位互相隔离（`1` / `2` / `3`）：**水上** / **水下** / **近景**。

## ③ 核心 20 行在哪

`OneIteration` 的 `★ 本 demo 的核心就这 20 行`：

```cpp
jpov::WaterCommand w;
w.level_y  = state_.level_y;             // 水位（切换水下水上）
w.depth_m  = state_.depth_m;             // 平底深度（影响浅水色散）
w.ior      = 1.333f;
w.skin     = true;                       // 界面层：反射 / 折射 / 高光
w.time_s   = GetJPOVTime().elapsed_seconds;   // **唯一的时间入口**
w.medium.enabled = true;                 // 介质：吸收 + 单次散射
w.medium.sigma_a = {...};                // 逐通道吸收 = 水色
w.medium.sigma_s = {...};                // 灰散射 = 浑浊
w.attenuate_ambient = true;              // 水下照明衰减（直射/环境两项独立）
w.attenuate_sun     = true;
w.waves = waves_;                        // BuildWater() 缓存好的谱（8 主波 + 64 细节）
w.ssr   = jpov::DefaultWaterSsrConfig(); // 水皮自己的 SSR（与 cmds.ssr 独立）
cmds->water = w;
```

`RebuildWater()`（面板改动时才跑）把 `WaterConfig` 翻译成谱：

```cpp
jpov::water::BuildWater(water_cfg_, water_quality_, &waves_, &readout_);
waves_.v2 = true;                        // 水皮固定走 V2
waves_.v2_sample_count = state_.v2_samples;
```

## ④ 动手改一改

1. **把「水位」从 0 拖到 3 m**：整个海面升起来，码头/人被淹 —— 同一份场景、
   不换布局，这是"水是世界属性"最直接的证据。
2. **把「吸收 R」从 0.50 拖到 0.05**：水下不再只剩蓝色，红光也能穿透 —— 水色是
   **逐通道吸收**的结果，不是染了一层蓝。
3. **把「涌 波高」从 0.4 拖到 0**：只剩风海（短而碎），波形立刻变"乱"；
   拖到 1.2 时是长而整齐的涌。面板上的 `Hs / Tp / λp` 会同步变化。
4. **切到「水下」机位（2）**：看到 Snell 窗（头顶亮圈）+ 全反射（边缘发暗）+
   海底随距离变蓝变暗。

## ⑤ 参数表

| 面板名 | 实现字段 | 范围 | 默认 | 物理含义 |
|---|---|---|---|---|
| 风速 m/s | `WaterConfig::SetWind` | 0–16 | 8 | 10 m 高处风速；Hs ∝ U² |
| 风向 ° | 同上 | 0–360 | 34 | **吹向**（不是气象"来向"） |
| 涌 波高 m | `swell.height_m` | 0–1.5 | 0.4 | 0 = 无涌（只有风海） |
| 涌 周期 s | `swell.period_s` | 4–16 | 8 | 长周期 = 长波（λ = 1.56 T²） |
| 水位 m | `WaterCommand::level_y` | −2–3 | 0 | 世界水面高度 |
| 吸收 R/G | `medium.sigma_a` | 0–1.5 / 0–0.4 | 0.50 / 0.054 | 1/m；红光最先消失 |
| 浑浊 σs | `medium.sigma_s` | 0–0.5 | 0.04 | 1/m；越大越浑（散射） |
| 机位 | — | 3 档 | 水上 | 单课隔离（水上/水下/近景） |
| 质量档 | `WaterQuality` + `waves.v2_sample_count` + `ssr.resolution_scale` | 低/中/高 | 中 | 低=1 采样/1÷3；中=2/1÷2；高=4/1÷1 |
| 曝光 EV | `RenderCommandList::exposure` | −3–2 | 0 | 2^EV |

## ⑥ 看到 X 说明 Y

| 现象 | 原因 |
|---|---|
| 水面全黑 | 相机在水上但没有 `env_specular`（水面唯一反射源是天光探针） |
| 水下是一个黑环 | 相机在水下但 `medium.enabled=false`（S_P(∞)=0，环外 α=1） |
| `CHECK` 崩：sigma 全 0 | 要关介质请用 `medium.enabled=false`，不要用 σ=0 |
| `CHECK` 崩：没有 sky | 水下的 Snell 窗内容来自天空 pass 的折射天球，必须有 `cmds.sky` |
| 没有倒影 | 水皮 SSR 只在 `waves.v2=true` **且相机在水上**时生效 |
| 海面不"蓝" | 那是吸收不是染色：看水下物体/海底变蓝，水面颜色来自反射与散射 |

## ⑦ 已知边界（引擎级，不是本 demo 的锅）

- 谱是**纯高度场**（无水平位移/choppy）：求交必须单值。
- 波浪只改界面几何；介质仍按 `level_y` 的半空间积分（波浪化介质未做）。
- 水皮 SSR 的反射源只含不透明 3D（不含条带/粒子/水皮自己）。
- 本 demo 没接 flow map（`BuildWater` 默认 `flow_strength=0`，均匀流视觉上不可见），
  资产预算从 8 MB 降到 5.3 MB。
- 预算：设计目标 ≤200 ms @1280×720；本机 llvmpipe 实测 **≈230 ms**（超 15%），
  960×540 为 **≈146 ms**。重档是介质体积积分与水皮着色，不是 SSR。

## ⑧ 下一课

- 屏幕空间反射的边界：[`ssr-mirror`](../ssr-mirror/README.md)
- 介质吸收的另一种形态：[`fog`](../fog/README.md)
- 设计文档：`tools/jpov/docs/jpov_water_skin_v2_design.md`、`jpov_water_farfield_design.md`

## 构建 / 运行

```bash
tools/jpov/release_demos/water/build_demo.sh
tools/jpov/release_demos/water/build_demo.sh --no-export

output/release_demos/water/linux/water_demo --capture hero.png
output/release_demos/water/linux/water_demo --view 1 --capture underwater.png
output/release_demos/water/linux/water_demo --selfcheck
```

- 资产：`dutch_ship.glb` 4.4 MB + `mixamo_male.glb` 0.9 MB = 5.3 MB（≤8 MB）。
- 本机（llvmpipe）实测：**≈230 ms @ 1280×720** / **≈146 ms @ 960×540**。
