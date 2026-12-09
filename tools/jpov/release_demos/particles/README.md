# particles — 发光求和 vs 吸收覆盖

> **一句话**：一批已经解算好的广告牌粒子，怎么分成「发光体」和「吸收体」两条路画。

**前置 / 下一课**：`lighting` → **particles** → `fog`（待补）。

---

## ① 这个 demo 回答什么

`ParticleRenderCommand` 只描述「这批面片怎么画」，四层粒子共用同一套渲染，
差别只有四个字段：

- `emissive`：`true` = 加法集（求和、不遮挡背景）；`false` = 覆盖集（加权平均、遮挡背景）。
- `align`：`kVertical`（火苗永远朝上）/ `kVelocity`（火星沿速度）/ `kView`。
- `stretched`：沿速度拉伸成短线。
- `soft_depth_m`：贴近地面时线性淡出，消除硬切边。

## ② 画面里有什么（演员表）

| 元素 | 作用 |
|---|---|
| 火塘石圈 + 交叉木柴 | 给火一个「燃料源」，也让软深度有东西可测 |
| 火焰 | `emissive=true` + `kView` + **V7.1 F5** 图集（12×6 成对形变）+ Cinematic 温度调色；发射逻辑与参数 = particle viewer 同源（`viewer_particles.h`） |
| 炭床 | 贴地的自发光几何（不是粒子）：火要有「燃料源」 |
| 火星 | 小尺寸、`kVelocity`、受重力回落（viewer 默认数量/尺寸） |
| 烟 | 火焰死亡点 spawn、`emissive=false`：走覆盖集，会遮挡天空（danis S5 柔边，alpha×0.56） |
| 水花喷泉 | 地面低水盆；水柱核心 + 顶点水花两层，共用 S5 FLOW 图集（12×6），与 particle viewer 同款 |
| 暖色点光 | 火光把地面和石圈照亮（与 `lighting` 同一套 PointLight） |

## ③ 核心 20 行在哪

`particles_demo.cc`，搜索 `★ 本 demo 的核心就这三条命令`（`DrawFire` 开头）：

```cpp
jpov::ParticleRenderCommand pc;
pc.particles = std::move(fire);         // 发射器解算出的面片（particle viewer 同源）
pc.texture_id = fire_tex_;
pc.tiles_x = 12;  pc.tiles_y = 6;  pc.flipbook = true;
pc.align = jpov::AlignMode::kView;      // 面向相机（俯瞰不穿帮）
pc.emissive = true;                     // ★ 发光体：加法集
pc.soft_depth_m = state_.soft_depth;    // ★ 贴地淡出（默认 0.08）
cmds->DrawParticles(std::move(pc));
```

**烟的那份命令只改一行**：`cmd.emissive = false;` —— 从「不遮挡背景的光」变成
「会遮挡背景的介质」。这一行就是本课最值钱的地方。

## ④ 动手改一改（改一行 → 看什么）

1. 把烟的 `emissive` 改成 `true` → 烟变成一团**不遮挡背景的发光霾**，
   天空从烟里透出来，体积感消失。
2. 把火的 `align` 改成 `kVertical` → 相机绕到俯视时，火苗变成一条扁线
   （所以火用 `kView`）。
3. 把 `soft_depth` 拉到 0.02 → 水花落到地面时出现一刀切的硬边；
   拉回 0.08 硬边消失（代价是粒子在近地面整体变淡）。

## ⑤ 参数表

| 面板标签 | 物理含义 | 范围 | 默认 |
|---|---|---|---|
| 火焰 / 余烬 / 烟 / 水花 | 单层开关（教学必须能单看） | on/off | 全开 |
| 粒子数 | 火焰目标存活粒子数（= viewer 同名滑条） | 1–100 | 80 |
| 火焰尺寸 | 火焰单粒子世界尺寸（米） | 0.05–0.5 | 0.18 |
| 时间快慢 | 发射/上浮整体时间缩放 | 0.2–2 | 1.0 |
| 软深度 | 与不透明场景的淡出距离 | 0.02–1 m | 0.08 |

快捷键：`1/2/3/4` = 单看火 / 余烬 / 烟 / 水花（再按一次恢复全部）。

## ⑥ 看到 X 说明 Y

| 看到 | 说明 |
|---|---|
| 烟像「发光霾」，不遮挡天空 | `emissive` 忘了设 false（最常见错误） |
| 粒子贴地一刀切 | 没给 `soft_depth_m`（`nullopt` = 关闭软深度） |
| 火苗随相机倒向 | `align = kView`，应改 `kVertical` |
| 火星没有拖尾 | `stretched=false` 或 `stretch_scale` 太小；`stretched` 只对 `kVelocity` 有意义 |
| flipbook 逐帧跳动 | `frame_blend=false`；默认 true 会做相邻帧交叉混合 |
| 粒子是白方块 | 贴图没加载（检查 exe 同级 `assets/`），`texture_id=0` 时回退纯色 |

## ⑦ 已知边界

- **模拟与渲染分离**：`ParticleRenderCommand` 只负责画。火/烟/火星的发射器
  （`viewer_particles.h`，与 `src/particles/particle_system` 同源）+ 固定种子 +
  240 帧预演保证截图可复现；水花仍是解析式。
- 粒子不写深度、不参与阴影；它们排序在「不透明之后、半透明之前」。
- 环境雾/远火属于 `fog`（froxel），不是粒子命令 —— 分工见设计文档。

## ⑧ 构建 / 运行 / 下一课

```bash
tools/jpov/release_demos/particles/build_demo.sh            # 出包 + 双平台
tools/jpov/release_demos/particles/build_demo.sh --no-export # 只编

output/release_demos/particles/linux/particles_demo
output/release_demos/particles/linux/particles_demo --capture hero.png
output\release_demos\particles\windows\particles_demo.exe    # 双击
```

资产：`flames_pairs_v71_12x6.png`（1.0 MB，与 particle viewer 的 V7.1 F5 同款）+ `danis_smoke_s5orig_soft_12x6.png`
（1.6 MB，particle viewer 的「S5 柔边」）+ `water_s5_flow_12x6.png`（2.1 MB，水花）+ `ember_soft_dot.png`（约 4.8 MB 合计），随 `build_demo.sh` 拷到 exe 同级 `assets/`。

**本机（llvmpipe）实测**：**≈44 ms @1280×720**、**≈34 ms @960×540**（波动 ±15%）。

### 下一课

`fog`（第二批）—— 环境介质走 froxel，不走广告牌粒子。
