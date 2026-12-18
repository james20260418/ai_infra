# JPOV 水下焦散 — 设计记录（2026-12-18）

> **状态：JPOV 1.0 只保留设计文档，不把本实验实现合入 main。**
> 实现快照存于 backup 分支 `backup/20261218-jpov-underwater-caustics`；
> 不建 PR、不合并，后续需要时再回到这条分支取代码/图。

## 1. 目标

水下平行光（太阳/月亮）经波动水面折射后，在水下物体和海底形成焦散纹路。
当前先做「昂贵版」验证物理形态，不追求实时性能；JPOV 1.0 阶段仅记录方案。

约束：

- 只影响水下片元的**直射太阳项**；环境光、点光源不乘焦散。
- 不改变水皮几何（水皮仍由主波高度场求交/求法线）。
- 不改 CSM 的语义：CSM 只负责阴影可见性，不承载焦散。
- 默认关闭（`WaterCommand::caustics = false`），避免改变既有场景/gold。

## 2. 物理模型

设水面高度场 `h(x,z,t)`，单位法线：

```
N = normalize(-h_x, 1, -h_z)
```

太阳光传播方向 `s`（朝下，单位向量），水折射率 `n`，空气→水：

```
c_i = -s·N
c_t = sqrt(1 - (1 - c_i²)/n²)
T   = s/n + (c_i/n - c_t) N
```

水面点 `x` 到接收平面 `y = receiver_y` 的落点：

```
t(x) = (receiver_y - (level_y + h(x))) / T_y
q(x) = x + t(x) · T_h(x)
```

落点映射的 2×2 雅可比：

```
J = ∂q/∂x
detJ = J_xx·J_zz - J_xz·J_zx
```

相对平坦水面的直射倍率：

```
G = [ c_i (1 - R_local) / (N_y |detJ|) ] /
    [ c_i0 (1 - R_flat) ]
```

只把 `G` 乘到 `out_sun`。`R` 是空气→水菲涅尔；`N_y` 是水面法线竖直分量；
平坦水面 `detJ = 1`、`G = 1`。

正午、小斜率近似：

```
B = d · (1 - 1/n)
J ≈ I + B · Hessian(h)
focus = B · A · k²
```

`focus = 1` 是单条波第一次折叠深度等于接收深度的条件。

## 3. 实验实现（backup 分支）

### 3.1 数据通路

```
RenderCommand { WaterWaves, sun, water.level_y, water.ior, medium }
        │
        ▼
PBR 片元 wp（object3d / instanced / skinned）
        │
        ├─ depth = level_y - wp.y
        ├─ WaveSampleAt(主波) + WaveDetailSampleAt(细节波)
        ├─ 逐 detail 波 focus 截断 + footprint 谱截断
        ├─ q(x±ε), J = ∂q/∂x, detJ
        ├─ WaterCausticGain(wp)
        └─ w_sun_atten *= gain
        │
        ▼
sun_radiance = sun_color * sun_intensity * CSM_shadow * w_sun_atten
```

当前**没有全局焦散管理器/caustic map**；焦散是逐片元解析求值。
CSM 仅提供 `CSM_shadow`，不参与焦散计算。

### 3.2 细节波参与

- 主波（默认风海谱）波长约 12–59m；在 3.5m 水深处 `focus` 远小于 1，
  主波-only 几乎看不到焦散（实测 off/on 差异最大约 2/255）。
- 浅水焦散主要由短波曲率产生，因此实验版把 detail waves 也作为焦散源高度场；
  detail waves 仍**不参与水皮求交/几何**（仍只进法线），这是近似。
- `WaterCausticWaveAt` 同时累加主波与 detail 的高度/梯度。

### 3.3 截断与数值稳定

1. **第一次折叠截断（per-detail wave）**

```
B = max(depth, 0) * max(1 - 1/ior, 0)
focus = B * A * k²
amp *= 1 - smoothstep(0.35, 0.50, focus)
```

目的：detail 波若在到达接收面前已多次折叠，单根反解 `1/|detJ|` 不再可靠
（真实解需要多根累加），直接压掉，避免高频摩尔纹与帧间闪烁。

2. **footprint 谱截断**

```
footprint = max(length(fwidth(wp.xz)), 1e-4)
```

通过 `WaveLodAmp(k, footprint, T)` 过滤；主波/细节波都用 `T = 1`（3–8 px 线）。
`fwidth(wp.xz)` 是接收面像素足迹的近似（不是严格水面投影）。

3. **中心差分步长 ε**

```
ε = WaterCommand::caustic_eps_m（默认 0.05m）
J 用 q(x±ε) 中心差分
```

`ε` 是数值微分/曲率低通尺度（约 `2ε`），不是物理参数；小则保留短波折叠，
大则平滑/滤掉短波。当前场景默认 0.05m。

4. **奇点兜底**

```
det_abs = max(abs(detJ), 0.05)
gain = min(gain, 20)
```

几何光学在 `detJ = 0` 处发散，这里是数值兜底，不是物理衍射/有限太阳角模型。

### 3.4 UI / 调试

水下场景面板（scene 5）：

- `平行光焦散（水下）` 开关：`row(1,11)`
- `焦散 ε m`：`row(1,12)`，0.01–0.5
- `主波幅度 ×（焦散调试）`：`row(1,9)`，0–10，只放大主波，不改 detail；
  用来观察主波何时开始产生折叠。
- 海底 gain 只读文本仍在 `row(0,9)`（不要和左列控件放同一行）。

headless A/B：

```
--capture-underwater-caustics <out_dir>
  caustic_off.png
  caustic_on_eps005.png
  caustic_on_eps010.png
  caustic_on_eps025.png
```

## 4. 已知限制 / 未解决

1. **单根近似**：`1/|detJ|` 只在落点映射单值（无多根）时成立；当前不累加所有
   水面分支。超过第一次折叠的 detail 波被截断，这是对近似的妥协，不是完整物理。
2. **detail 波作为高度源**：detail waves 在水皮里只进法线、不改几何；焦散里当作
   高度场用，属于近似。严格做法需要让它们进入几何，或单独建短波高度场。
3. **footprint 近似**：`fwidth(wp.xz)` 是接收面足迹近似，未做严格的屏幕→水面
   雅可比；斜面/竖直面/掠射会有误差。
4. **fold 判据是逐波近似**：总场的 `detJ` 可能因为多波叠加跨 0；单波 `focus`
   只是保守预筛，不是总场多根判据。
5. **仅 PBR 直射项**：条带、粒子、雾等其它太阳消费者尚未接焦散。
6. **CSM 不参与焦散**：CSM 仍是纯阴影；若做光空间焦散图，应独立于 CSM。
7. **无时域滤波**：短波截断降低了高频闪烁，但没有做 temporal accumulation；
   高帧率下仍可能有真实波动 shimmer。
8. **没有全局 caustic manager**：逐片元 7 次波浪求值（主波+detail）是昂贵版；
   未做缓存、caustic map、cascade 或深度分层。

## 5. 后续方向（1.0 之后）

- **多根/前向 splatting**：在接收面（或接收深度层）累加所有落到同一片元的水面
  分支；可参考 Cem Yuksel, *Real-time Caustics from Height Fields* 的两趟/区域求和。
- **独立的 caustic map / cascade**：按接收深度分层，从光空间或世界空间投影；
  不能直接塞进 CSM（语义、分辨率、深度依赖都不匹配）。
- **细节波几何化**：若需要 detail 波既产生真实水皮几何又产生严格焦散，需把短波
  提升为主波几何或单独建短波高度场，而不是 normal-only。
- **有限太阳角/波动光学**：用太阳角半径或预滤波替代简单 `det` floor/cap。
- **footprint 精确化**：屏幕像素 → 水面的投影雅可比；按接收面面积积分/预滤波。

## 6. 验证记录

- 默认场景（`--underwater`，3.5m 水深，主波 λ 12–59m）：主波-only 焦散
  off/on 差异最大约 2/255，说明长波单独不产生可见焦散；数学上符合
  `d_fold ≈ 1/[(1-1/n)A k²]` 远大于 3.5m。
- detail 恢复 + `focus 0.35–0.5` 截断后：海底/方块顶面出现连续焦散网络；
  高频颗粒/摩尔纹显著减少。
- `ε=0.5` 更锐，`ε=1.0` 偏软；默认 `ε=0.05`。
- Windows 交叉编译产物：`output/jpov_skylight_viewer/jpov_skylight_viewer.exe`。
