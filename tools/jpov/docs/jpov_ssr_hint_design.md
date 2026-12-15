# JPOV SSR hint 细化（"喷雾"）· 设计

> 日期：2026-12-01 ｜ 状态：**设计定稿，待实现** ｜ 决策人：Danis
>
> 实现落点（预期）：`src/ssr/ssr_hint_math.h`（纯数学，可单测）、`src/ssr/ssr_hint_glsl.h`
> （GLSL 片段）、`src/ssr/ssr_upsample.cc`（调用点，见 §2.2）；
> 测试：`test/ssr/ssr_hint_math_test.cc`、`test/ssr/ssr_hint_gpu_test.cc`。
>
> 关联：
> - `src/ssr/ssr_chain.h`（装置：Source/Query → 全分辨率反射图）
> - `docs/jpov_ssr_v2_design.md`（march/resolve 的算法与三行判据；本文全程复用）
> - `src/ssr/ssr_renderer.h`（屏幕参数化 σ、w = 1/d 线性、厚度模型 §9）
> - `src/ssr/ssr_upsample.h`（升采样：本功能的宿主）
>
> 本文只定义**契约与算法**。所有"为什么"都写下来，目的是让后来人不必重新论证一遍。

---

## 0. 一句话

在**已经升采样好的**全分辨率反射图上，用低分辨率 SSR 的**命中位置（Q）**当提示，
在每个像素自己的候选窗口里重新做一次**全分辨率**的精确求交；命中的格子用它的颜色
**覆盖**低分辨率升采样上来的颜色。**只覆盖颜色 L，不动覆盖率 A，不动命中类型。**

一句话的边界：**它能"把已有的命中算准"，不能"发现新的命中"。**

---

## 1. 目标与非目标

### 1.1 目标

| 目标 | 含义 |
|---|---|
| **更锐** | 降采样 N 的反射在细节处是"糊"的；本功能把绝大部分像素的命中位置算到全分辨率精度。 |
| **单调** | 任何失败都**回退到 base**（低分辨率升采样的结果）⇒ 最坏情况 = 今天的效果，不会更差。 |
| **可选** | 总开关默认关；关掉时全链路**逐字节**等于旧行为（gold 不动）。 |
| **轻量** | 一个 bool + 一个半径滑条。不做保守化、不做门控、不建金字塔、不加全分辨率缓冲。 |
| **装置内部** | 不改 `SsrChain` 的对外签名，不改 Source/Query 契约；消费端无感知。 |

### 1.2 非目标（明确不做，别再论证）

- **不做保守性**：候选窗口不是"保证包含真命中"的超集（分析见 §8）。
- **不做深度门控 / 自适应半径**（v2 候选，见 §11）。
- **不试图发现粗 pass 漏掉的命中**：粗 pass 的补洞/遮丑归粗 pass，本功能不越界。
- **不做时间累积**：JPOV 每帧从零构建，没有 TAA。
- **不新增全分辨率目标**：与升采样共用一趟（§2.2）。

---

## 2. 位置

### 2.1 事实：链里没有"升采样之后、遮丑之前"这个位置

当前 `SsrChain::Render` 的编排（`ssr_chain.cc` 唯一编排点）：

```
① 降采样(source/query) → ② 同面并集柱体 → ③ march/resolve
   → ④ SsrFilter（**遮丑**：补洞 / 离群抑制 / à-trous + A 预乘 mip 链，SSR 分辨率）
   → ⑤ SsrUpsample（全分辨率反射图 + backface）
```

**遮丑（④）在升采样（⑤）之前**，而且它在 **SSR 分辨率**上工作。
所以"喷雾在升采样后、遮丑前"这个位置在现有链里**不存在**。

### 2.2 结论：喷雾是链的**最后一段**，与升采样共用一趟

语义上：喷雾在**升采样之后**（它作用于已经算好的全分辨率 base）。
实现上：它**折进 ⑤ 的 shader**，在同一个 fragment 里先算 base、再决定要不要覆盖 L。

这样做的三条理由：

1. **零额外 pass、零额外全分辨率缓冲**（4K 下省 132 MB 与一次全屏读写）。
2. 它需要的全分辨率输入（query 深度/法线）与大部分低分辨率输入（`down_w` / `down_normal`）
   升采样这一趟**本来就已经绑着**。
3. 覆盖语义天然成立：base 与喷雾在同一个 fragment 里，"覆盖 L"就是一次赋值。

代价与边界：

- 升采样这一趟会变重（最坏 +≤96 次取样，见 §9）；关闭时由 **uniform 分支**整体跳过。
- **别指望遮丑给喷雾补缝**：④ 在 ⑤ 之前、且在低分辨率网格上，它看不到喷雾的结果。
  这是**结构性**的，不是调参。喷雾的缝只能靠软 alpha（§6）或接受。

> 如果将来 hint 长出多个变体（多 kernel / 门控 / 自适应半径），再拆成独立模块
> `SsrHint`（多一张全分辨率 RGBA32F）。**v1 不拆。**

### 2.3 数据位置图

```
全分辨率像素 p（= gl_FragCoord.xy）
   │  q = p / N                        （SSR texel 坐标，texel 中心在 k+0.5）
   │  4 个 P 核 = floor(q − 0.5) + {0,1}²   ← 与硬件双线性的选点**完全一致**
   ▼
P 核 k ──(它自己那条射线)──> Q_k（SSR texel 坐标，来自 hit_uv）
                                   │  Q 盘：半径 ρ = r·N（全分辨率像素）
                                   ▼
                    圆 ∩「本像素射线」= 一条弦 = s 区间 [t−h, t+h]
   ≤4 条区间 → 排序 → 合并 → candidate_s_set
                                   ▼
             并集内做 1 px DDA（§5 三行判据，同 march）→ 最早**正面**命中
                                   ▼
                   颜色 = 命中格的全分辨率颜色 → 覆盖 base 的 L
```

---

## 3. 概念定义（这一节是术语的唯一出处）

| 术语 | 英文 | 定义 |
|---|---|---|
| **P 核** | P kernel | 包围当前全分辨率像素中心的 **4 个 SSR texel**，索引 `floor(q − 0.5) + {0,1}²`。与硬件双线性升采样的选点相同，所以"升采样看到的 4 个样本"与"喷雾用的 4 个代表"是**同一组**。 |
| **P 核有效** | valid P kernel | `down_w(k) ≠ 0`（该 texel 是查询像素）**且** `hit_uv(k).x ≥ 0`（它自己有命中）。否则这个核**不产生任何候选**（不是"产生一个空候选"）。 |
| **Q 核** | Q kernel | P 核 k **它自己那条射线**在 SSR 分辨率下的命中点（SSR texel 坐标，整数格）。来自新增的 `hit_uv`（§4.1）。 |
| **Q 盘** | Q disk | 以 Q 为中心、半径 `ρ = r · N`（单位：**全分辨率像素**）的屏幕空间圆。`r` 是唯一旋钮，默认 2.0。 |
| **s** | screen arc length | 从**本像素**起点沿射线走过的屏幕像素弧长（σ），与 `ssr_renderer.h` §3 同一口径，只是单位是全分辨率像素。 |
| **s 区间** | candidate interval | Q 盘与**本像素射线**相交的那条弦，投影到 s 上得到的闭区间 `[t−h, t+h]`（与 `[0, S]` 求交后）。空集 = 这个核不贡献候选。 |
| **candidate_s_set** | — | ≤4 条 s 区间**求并**（按左端点排序，重叠或间隙 ≤ 1 px 即合并）。**先并再定格**，不先散成像素集。 |
| **candidate_px_set** | — | candidate_s_set 覆盖的 1 px 原子格（由 DDA 在区间内走过得到，不预先枚举）。 |
| **最早碰撞** | earliest hit | 沿 s 递增，candidate_px_set 里**第一个**通过三行判据并且是**正面命中**（`R·N < 0`）的格子。 |
| **喷雾** | spray | 用最早碰撞那一格的颜色**替换** base 的 L；替换强度由 `alpha`（§6）决定。 |

三条容易混的边界：

1. **P 核是"邻居的意见"，不是"你自己的粗采样"**：4 个核各自有各自的起点与方向
   （虽然都在同一个 texel 尺度内）。这正是保守性不成立的原因（§8.2）。
2. **Q 盘半径的语义是"搜索预算"**，不是"取色范围"：窗口里的命中只说明"这附近有东西"，
   不说明"这条射线打中了它"。
3. **`A` 不参与**：喷雾只在"base 已经有覆盖"的地方发生（A 可以因淡出为 0，那它就看不见——
   这是对的，淡出的语义是"别信我"）。

---

## 4. 数据流

### 4.1 新增：SSR 分辨率的 `hit_uv`（一张）

- 格式：`RG32F`，`xy` = Q 的 **uv**（`(i+0.5)/ssr_w`），`xy < 0` = 该 texel 没有命中。
- 生产者：`SsrRenderer` 的 resolve 趟（`SsrOutputs` 新增一个附件），**由 flag 控制**
  （`SsrInputs::emit_hit_uv`，默认 false ⇒ 关闭时零带宽、零回归）。
- 消费：升采样趟 `texelFetch`（**NEAREST，绝不插值**——插值会把两个不同的 Q 混成一个不存在的点）。
- 还原：`Q_fullpx = uv * vec2(ssr_w, ssr_h) * N`（**用 ssr_w·N，不要用 full_w**：
  `ssr_w = ceil(full_w/N)` 时两者不等）。

为什么存 uv 而不是 s：从 s 反推 uv 需要重建**低分辨率那条射线**的 s0/ê，多一处可错的推导；
uv 是终点，直接可用。

### 4.2 新增：全分辨率的源颜色 / 深度 / 法线（三张，都是既有纹理，只是升采样趟没绑过）

| 用途 | 纹理 | 已有来源 |
|---|---|---|
| 命中格的颜色（**最近邻**，与 march 同规矩） | `SsrSource::color_tex` | 3D FBO 的 HDR 颜色 |
| 命中格的深度（三行判据里的 z） | `SsrSource::depth_tex` | MRT#1 的 `gl_FragCoord.z` |
| 命中格的法线（正面/背面判据 `R·N < 0`） | `SsrSource::normal_tex` | 属性 pass |

### 4.3 复用（升采样趟已绑着）

| 用途 | 纹理 |
|---|---|
| 本像素是不是查询、起点深度 | `query_depth_tex`（全分辨率窗口深度） |
| 起点法线（**不使用**，见 §5.2 的"低分辨率法线"） | `query_normal_tex` |
| P 核有效性（`w ≠ 0`） | `down_w_tex`（查询的 SSR 分辨率 w） |
| **射线方向用的法线** | `down_normal_tex`（查询的 SSR 分辨率法线，**最近邻**） |
| base 的 L / A | 升采样趟自己的输出（同一 fragment 内） |

### 4.4 ⚠️ 必须守住的换算：厚度用**世界厚度**，θ_px 用**全分辨率**高度

march 侧：`T = max(c·d_hit, min_thickness_m)`，`c = thickness_pixels · θ_px`，
`θ_px = fov_y(rad) / 屏幕高(像素)`。

升采样在**全分辨率**网格上做判据 ⇒ `θ_px_full = θ_px_ssr / N` ⇒
**`c_full = thickness_pixels · θ_px_full`（即 `c_ssr / N`）**。
世界厚度完全相同；若误用 `c_ssr`，喷雾的柱子会厚 N 倍 ⇒ 大量假命中（"倒影比真物体粗 N 倍"）。
这是本功能最容易写错的一行。

---

## 5. 算法

### 5.1 早退（顺序即成本）

```
if (!hint_enabled)                       return;   // uniform 分支，整块跳过
if (query_depth == 1.0)                  return;   // 本像素不查询
if (reflection_tex.a == 0)               return;   // 没有覆盖（含被淡出）⇒ 喷了也看不见
```

> `A == 0` 早退不是优化而是语义：喷雾**不增加覆盖**，A 为 0 的地方它天然不可见。

### 5.2 反构本像素的射线（**只借 march 的三件东西**）

```
f     = gl_FragCoord.xy                                  // 已是像素中心
n     = 2·f/uFull − 1
dir   = vec3(n.x·aspect·tanHalfFovY, n.y·tanHalfFovY, −1)
d_s   = 2·near·far / ((far+near) − (2·depth−1)·(far−near))   // = −P.z
P     = dir · d_s
N     = texelFetch(uDownNormal, ivec2(f/N), 0).rgb       // ★ 低分辨率法线，最近邻
R     = reflect(normalize(P), normalize(N))
rayLen= (R.z > 0) ? min(max_distance_m, far, (−near − P.z)/R.z) : min(max_distance_m, far)
```

**为什么用低分辨率法线**（这是本设计最关键的取舍）：把"方向误差"整个消掉，只剩
"起点沿视线错开 Δz"这一项。后者在掠射下被 `sinφ` 压到接近 0（§8.2），而前者会被距离放大。
用最近邻（不是双线性）是为了让射线方向**逐字节等于**某个核的方向，不引入半格的方向差。
代价：镜面看起来更"平"，损失低于低分辨率尺度的高频法线扰动——**这是刻意接受的**。

### 5.3 屏幕参数化 + 裁剪（**逐字复用** `ssr_renderer.h` §3 ③）

```
s0 = f；s1 = 把 P + R·rayLen 投回屏幕
对 [0,W]×[0,H] 做矩形裁剪，**同一个裁剪参数**把 (w0, w1) 一起夹紧
S  = |s1 − s0|；ê = (s1 − s0)/S
w(σ) = mix(w0, w1, σ/S)；d(σ) = 1/w(σ)      // ★ 只在 w 空间插值，绝不在 d 空间插值
```

`S` 的单位是**全分辨率像素**（= march 侧 `S_ssr × N`，同一世界端点，只是刻度不同）。

### 5.4 求 4 个 Q 盘 → 4 条 s 区间

```
q  = f / N
i0 = floor(q − 0.5)；i1 = i0 + 1            // 各自 clamp 到 [0, ssr_w−1]
for 每个 (i,j) ∈ {i0,i1} × {j0,j1}:
    if (down_w(i,j) == 0)        continue        // 该 texel 不是查询
    uv = texelFetch(uHitUv, (i,j)).xy
    if (uv.x < 0)                continue        // 该 texel 没有命中
    Q  = uv · vec2(ssr_w, ssr_h) · N              // → 全分辨率像素坐标
    d  = Q − s0；t = dot(d, ê)；h2 = dot(d,d) − t²
    if (h2 ≥ ρ²)                 continue        // 射线不碰这个盘
    h  = sqrt(ρ² − h2)
    push [t−h, t+h] ∩ [0, S]                      // 空集则丢弃
```

- ρ = `r · N`；r = 2.0、N = 2 ⇒ ρ = 4 px。
- 若 4 个核都被跳过 ⇒ **不喷**（回退 base）。
- 理论上每个核最多给出 1 条区间 ⇒ 最多 4 条（单连通）。

### 5.5 求并

```
按左端点排序（≤4 条，插入排序即可，无动态分配）
合并条件：next.left ≤ cur.right + 1.0        // +1 px 容差，避免在相邻处反复进出 DDA
```

并集最多 4 段；总长度 ≤ 4 · 2ρ = 8rN px（r=2,N=2 ⇒ 32 px，即 candidate 上限）。

### 5.6 并集内 1 px DDA + 三行判据（**与 march 同一份数学**）

对每段 `[a, b]`：

```
s = a
第一格 = floor(s0 + ê·s)；**若与起点格相同则直接跳到该格出格点**（起点格永不参与判定，
                                                           与 march 同一条规则）
while (s < b):
    cell   = ivec2(floor(s0 + ê·s))
    (σ_in, σ_out) = 射线在第 cell 内的 s 区间端点（段内 w 单调 ⇒ 端点即极值）
    d_hi = 1/max(w(σ_in), w(σ_out))；d_lo = 1/min(...)
    z    = d(cell)              // 全分辨率深度 → 米
    T    = max(c_full·z, min_thickness_m)
    if (d_hi < z)          { s = σ_out; continue; }   // 整段在柱前
    if (d_lo > z + T)      { s = σ_out; continue; }   // 整段在柱后
    if (dot(R, N_cell) ≥ 0){ s = σ_out; continue; }   // 背面命中 ⇒ 不算（见 §5.8）
    hit(colour = texelFetch(uSourceColor, cell), s = ½(σ_in+σ_out))
    break
```

三条判据、格子是原子单位 —— **一行都不新写**，直接照 `ssr_renderer.h` ⑤。
`N_cell` 从全分辨率源法线取；`.a < 0.25`（没有法线数据）时**跳过朝向判据**、按正面处理
（与 march 同一条降级规则）。

### 5.7 写回

```
if (hit) {
    float a = hintAlpha();                       // §6
    FragReflection.rgb = mix(FragReflection.rgb, hit_colour, a);
}
// FragReflection.a（= A）**一个字都不改**
// backface 附件**不写**（沿用 base 的那一位）
```

- **A 不改**：喷雾不改变覆盖率语义，只改"覆盖率内那份颜色有多准"。
- **命中类型不改**：只接受正面命中、不引入背面命中 ⇒ `backface_tex` 与 base 一致。

### 5.8 与"遮丑"的关系（写清，避免误期待）

- ④ 遮丑在 ⑤ 之前 ⇒ **它看不到喷雾的缝**（§2.2）。
- ⑤ 自己的"补洞"能力来自 A 预乘 mip 链与双边权，那是对**低分辨率**结果的软化，
  对喷雾的缝**无效**（喷雾是在 mip 之后、按像素独立完成的）。

---

## 6. 替换率（`alpha`）：掠射信息放大项 kappa

`alpha` 的语义是**替换率**：这个像素的高分辨率结果能替换低分辨率颜色的比例。
它只影响 L，不影响 A；**无命中时替换率 = 0**（调用方直接不改原图）。

命中时照搬主 pass 的掠射信息放大项（与 `SsrHitConfidence` 里的 kappa 同一式）：

```
kappa = cosθ_m / cosθ_p
      = |dot(nq, Vm)| / max(|dot(nq, Vp)|, 1e-3)

  nq = 命中面的视空间法线（uSrcNormal @ hit cell）
  np = 查询面的视空间法线（uQueryNormal @ pixel）
  Pv = 本像素的视空间位置；Qv = 命中点的视空间位置
  Vp = normalize(Qv)
  Vm = normalize(Qv − eye_m),  eye_m = 2·dot(np, Pv)·np（眼睛对反射平面的镜像）

alpha = 1 − smoothstep(grazing_start, grazing_end, kappa)
```

- `kappa = 1`：镜像视图与主视图前缩相同，满替换；
- `kappa` 大：镜像视图需要的分辨率是屏幕实际拥有的 kappa 倍（信息被压缩）⇒ 少替换、
  退回低分辨率颜色；
- 阈值默认 `2.0 / 10.0`，与主 pass 的 A 掠射淡出共用同一组参数（面板上那两根 kappa 滑条）。

早期版本用"4 个 Q 的最大两两距离"当 alpha；实测它把**合法的屏幕梯度**误判成不可信
（平面镜掠射时相邻 Q 差 12 px，整片 alpha=0），已废弃（见 §14）。

---

## 7. 参数、接口、面板、CLI

### 7.1 `SsrParams` 新增字段

```cpp
// ── SSR hint 细化（"喷雾"，2026-12-01）──
// 在升采样趟里，用低分辨率 SSR 的命中位置当提示，在全分辨率重新求交并覆盖 L。
// 只改 L：A / backface 完全不动。关掉 ⇒ 逐字节等于旧行为。
bool  hint_enabled = false;       // 总闸
float hint_radius_texels = 2.0f;  // > 0：Q 盘半径，**单位 = SSR texel**（全分辨率半径 = 它 × N）
int   hint_normal_source = 1;     // 1 = 双线性低分法线（默认）；0 = 全分辨率法线（A/B）
int   hint_debug = 0;             // 调试层：0 关 / 1 命中三色 / 2 叠加 / 3 A / 4 替换率
```

校验（`SsrChain::Render` 的 Pre-condition 段）：

```cpp
CHECK_GE(params.hint_radius_texels, 0.0f);
CHECK(!params.hint_enabled || params.hint_radius_texels > 0.0f)
    << "hint 打开时 hint_radius_texels 必须 > 0";
```

### 7.2 `SsrUpsample::Inputs` 新增

```cpp
unsigned int hit_uv_tex = 0;        // SSR 分辨率 RG32F：xy = Q 的 uv，<0 = 无命中
unsigned int source_color_tex = 0;  // 全分辨率 RGBA16F（纯辐亮度）
unsigned int source_depth_tex = 0;  // 全分辨率 R32F 窗口深度
unsigned int source_normal_tex = 0; // 全分辨率 RGBA16F（rgb = 视空间法线，a = 掩码）
unsigned int slab_back_tex = 0;     // SSR 分辨率 R32F：同面并集柱体的 back（w 阈值）
// 相机两端已有 near/far；补 tan_half_fov_y / aspect / max_distance_m / 厚度三件套：
float tan_half_fov_y; float aspect; float max_distance_m;
float thickness_pixels; float min_thickness_m;
bool  hint_enabled; float hint_radius_texels;
int   hint_normal_source; int hint_debug;
float grazing_start; float grazing_end;   // 替换率的 kappa 阈值（与主 pass A 共用）
```

规则：`hint_enabled == false` 时五个 `*_tex` **允许为 0**（不绑定、不校验）；
为 true 时全部必填（0 ⇒ FATAL），与装置"0 = 未设置 ⇒ 炸"的既有约定一致。

### 7.3 `SsrConfig` 新增（`interface/render_command.h`）

同名字段三个，语义与 `SsrParams` 逐字相同（`SsrOpaqueReflection` 原样转发）。

### 7.4 面板（`demo/skylight_viewer_app.h` 右列）

```cpp
ui_.Checkbox("SSR hint 喷雾 (清晰化)", &ssr_hint_on_, row(1, 10));
ui_.SliderFloat("SSR hint 半径 (SSR texel)", &ssr_hint_radius_, row(1, 16), 0.5f, 4.0f, 1);
ui_.Checkbox("SSR hint 用高分法线（A/B）", &ssr_hint_highres_normal_, row(1, 18));
// row(1,17)：调试下拉（关 / 命中三色 / 替换率 alpha）
```

r 的滑条范围 `0.5 ~ 4.0`。**r = 0.5 是"几乎不喷"的对照档**（窗口 < 1 texel）。

### 7.5 CLI / 拍摄

沿用 `--capture-ssr` 的既有分档写法，新增两档（同机位、逐条独立）：

```
ssr_hint_off.png    // = base（当前效果）
ssr_hint_r2.png     // hint 开、r = 2
ssr_hint_r3.png     // hint 开、r = 3
```

环境变量（headless 验收）：`SSR_HINT_DEBUG=status|conf|alpha|px:X,Y`、
`SSR_HINT_NORMAL=low|high`。

**不新增 gold**：hint 默认关 ⇒ 现有 gold 逐字节不动；hint 的观感验收靠 `--capture-ssr`
出图 A/B（含与 `N=1` 全分辨率 march 的对比，见 §10.3）。

---

## 8. 为什么固定 r、不做门控（决策记录）

### 8.1 决策（2026-12-01，Danis）

| 决定 | 理由（原话要点） |
|---|---|
| 名字叫 **ssr_hint 细化** | 不叫"高级升采样"：N 从"质量档"变成"覆盖上限"，名字要诚实。 |
| 放弃保守性，改**覆盖式喷雾** | 保守化"太难"；覆盖式换来**单调性**（最坏 = 今天）。 |
| 用**低分辨率法线** | 消掉方向发散；代价是镜面更"平"，判断"不会有大碍"。 |
| **r 固定 + 滑条**，不做门控 | 先有基础版本效果；粗 pass 的漏检由粗 pass 的补洞/遮丑负责，不在本功能范围。 |
| 不改 A、不改 hit 类型 | 消费端（env↔SSR 混合）语义完全不变。 |

### 8.2 依据：位移的量级公式（将来加门控就靠它）

屏幕位移的教科书写法：**`disp = f_px · Δ⊥ / D`**，`Δ⊥` 是起点位移中**垂直于"到命中点方向"**
的分量。起点沿视线错开 `Δz` ⇒ `Δ⊥ = Δz·sinφ`（φ = 反射把射线掰弯的角度，`sinφ = |cross(V,R)|`）：

```
disp_px ≈ f_px · Δz · sinφ / D
```

三条结论（都在 2026-12-01 的讨论里验算过）：

1. **掠射（φ→0）时几乎为零**：`Δz` 可以大到百米，位移仍是常数级（≈ 每块 2~3 px，
   与距离无关——`Δz ∝ L²`、`sinφ ∝ 1/L`、`D ∝ L` 精确对冲）。
   这就是"固定 r=2 在湿地面/水面上刚好够用"的原因，也是**不能**用 `Δz/z` 当门控的原因
   （那会把整片远景湿地/水面误杀）。
2. **危险区是 φ ≈ 90°**（法线与入射方向成 45°）：`sinφ = 1`，`Δz` 全额进屏幕。
   典型：45° 斜视的楼梯/倒角/树叶。
3. **方向误差（法线不同）在掠射下被放大**（`∝ 2δ·D`）—— 这正是"用低分辨率法线"要消掉的那一项。

### 8.3 已知代价（接受，写进 §11）

固定 r 等于"在 ρ 像素内必须交出一个答案"：深度沿射线近似线性 ⇒ 窗口里**几乎总能**
找到一次交叉 ⇒ 命中率接近 100% ⇒ **回退路径形同虚设**。错的形态不是噪点，而是
"窗口里最近的那次交叉"，可能是另一个表面。用 §6 的 kappa 替换率压住一部分。

---

## 9. 成本

每像素（仅当 hint 开 且 本像素是查询 且 A > 0）：

| 项 | 量级（r=2, N=2） |
|---|---|
| 4 个 Q 的读取（texelFetch RG32F） | ≤ 4 |
| 圆-线求交 | ≤ 4 次二次方程（无开方以外的除法） |
| 并集 | ≤ 4 条，插入排序 |
| DDA 格子判据 | ≤ 4·2ρ = **32 格**（并集去重后通常 ≤ 16） |
| 每格取样 | 深度 1 + 法线 1（命中后颜色 1） |

⇒ 最坏 ≈ 32 格 × 2 + 4 + 1 ≈ **70 次取样**，全部落在 Q 附近的一小片（cache 友好）。
`hint_enabled == false` 时为一个 uniform 分支，实际零成本。

---

## 10. 验收

### 10.1 CPU 单测（`ssr_hint_math_test.cc`，纯数学，无 GL）

- 圆-线求交：相离 ⇒ 空；相切 ⇒ 单点；相交 ⇒ 长度 `2h`；完全包含射线 ⇒ 整段。
- 区间并集：空、单条、相邻（间隙 = 0 / = 0.5 / = 2）、嵌套、4 条乱序。
- P 核索引：N = 1 / 2 / 3 / 4 × 边界像素（0 与 W−1），索引必须落在 `[0, ssr_w−1]`。
- **负向对照（必须失败）**：把 ρ 改成 0 ⇒ 所有求交返回空；把 `+1 px` 的合并容差去掉 ⇒
  "间隙 0.5" 的用例必须从 1 段变 2 段。**没有这两条，测试测的是空气。**
- （替换率的 kappa 公式在着色器里，由 GPU 测试的"命中取色"间接覆盖；纯 CPU 侧不再有
  spread→alpha 的曲线。）

### 10.2 GPU 测试（`ssr_hint_gpu_test.cc`）

1. **回归闸门**：`hint_enabled = false` ⇒ 与开功能前的基线**逐字节**相同。
2. **窗口真的在起作用**：`r = 0.5`（窗口 < 1 texel）与 `r = 3` 的图**必须不同**。
3. **精度**：同一场景分别用 `N = 1`（全分辨率 march，无 hint）与 `N = 2 + hint`，
   在平坦镜面的反射轮廓上取 3×3 采样点，命中位置差 ≤ 1 px。
4. **不越权**：hint 前后 `reflection_tex.a` 与 `backface_tex` **逐字节不变**。
   （这条把"不改 A、不改 hit 类型"变成可执行断言。）
5. **负向验证**：把 `c_full` 误写成 `c_ssr`（厚 N 倍）⇒ 用例 3 必须红。
   把法线换成全分辨率法线（`uQueryNormal`）⇒ 掠射用例必须红。
   **两条都要真的把代码改坏跑一遍确认红，再改回来。**

### 10.3 出图（`--capture-ssr`）

同机位 4 档：`N=2 base` / `N=2 + hint(r=2)` / `N=2 + hint(r=3)` / `N=1`（参考）。
判读只看三件事：

1. 反射**内部**的细节锐度（是否接近 `N=1`）
2. 反射**轮廓**有没有错位 / 双轮廓
3. 缓慢平移相机时有没有**跳变**

---

## 11. 已知边界（如实记录，别当 bug 修）

| # | 边界 | 说明 |
|---|---|---|
| ① | **只 refine，不发现** | 4 个 P 核都没命中 ⇒ 不喷。粗 pass 漏掉的细物，这里依然看不见。 |
| ② | **深度跳变处必错或必退** | 轮廓/台阶/桌沿：`Δz` 大 ⇒ `φ≈90°` 时喷错表面 ⇒ 靠 kappa 替换率淡出。 |
| ③ | **高频反射内容有 1~4 px 位移** | 同面但位置偏：砖缝/窗框/文字会"歪一点"。性质是细节错位，不是物体错认。 |
| ④ | **正对入射时深度判据失灵** | 射线垂直命中面 ⇒ 4 px 内深度几乎不变 ⇒ 任何交叉都通过 ⇒ 窗口退化成"任意取值"。 |
| ⑤ | **遮丑补不了喷雾的缝** | 结构性的（§2.2 / §5.8）。 |
| ⑥ | **运动时仍可能有轻微跳变** | 无 TAA；kappa 替换率只能压住"整块换面"，压不住逐像素的窗口内容变化。 |
| ⑦ | **N=3 时 4 个核不等距** | 索引定义仍然自洽（`floor(q−0.5)`），只是 4 个盘到像素的距离不对称。 |
| ⑧ | **镜面更"平"** | 低分辨率法线丢弃了亚 texel 的法线扰动（水面波纹、法线贴图细节）。 |

---

## 12. 将来（v2 候选，v1 不做）

1. **Δz 门控**：`need_r = f·Δz·sinφ/(D·N)`（§8.2），`need_r > r` ⇒ 不喷。
   注意**必须带 `sinφ`**，否则会把掠射远场整片误杀。
2. **自适应 r**：`r_eff = clamp(need_r, r_min, r_max)`；实现时把 r **量化成 3 档**，
   否则 warp 内循环次数取 max，收益被发散吃掉。
3. **块内深度极差**（`Δz_block = z_max − z_min`）作为 `Δz` 的估算 —— 降采样趟顺带算，
   几行代码（本质是一个 mini Hi-Z）。
4. **多 kernel / 更大窗口**：如果实测"漏"多于"错"，优先加窗口而不是加门控。

---

## 13. 决策日志

| 日期 | 结论 |
|---|---|
| 2026-12-01 | 命名 **ssr_hint 细化**；放弃保守性改覆盖式喷雾；用低分辨率法线；r 固定 + 滑条；不改 A / 不改 hit 类型；位置为链的最后一段（升采样之后，与升采样共用一趟）。 |

---

## 14. 实现备注（2026-12-02，落地时踩到的）

1. **uniform 名字必须与着色器逐字一致**：着色器里叫 `uHitUv`，C++ 侧第一版写成
   `uHintUv`（把功能名 hint 和 Q 图名 hit 混了）⇒ `glGetUniformLocation` 返回 −1，
   `glUniform1i(−1, …)` 静默无效，sampler 停在 0 号单元（uSsrMip）⇒ **hint 永远不生效，
   而且不报错**。表现是"r2/r3 与 base 逐字节相同"。已由 `ssr_hint_gpu_test` 的
   ②（命中格颜色断言）钉住：把名字改回去那条测试立刻红。
2. **`--capture-ssr` 新增三档**（需 `SSR_HINT=1`）：`ssr_hint_off.png`（= base，必须逐字节
   相同）/ `ssr_hint_r2.png` / `ssr_hint_r3.png`；N=1 参考仍是 `ssr_on_1x.png`。
   实现里 `hint_off` 先于 `r2` 跑，所以它顺便就是"关掉时零回归"的运行时检查。
3. **实测（场景 1，1280×720，N=2，掠射 12°）**：r=2 改变 9132 px（1.0%）、r=3 改变
   9811 px（1.1%）；**hint 关 ⇒ 0 px**（与 base 逐字节相同）。肉眼 A/B：r=3 的倒影
   轮廓/树影明显比 base 更接近 `ssr_on_1x.png`；r=2 在左侧大立方体的倒影顶边会引入
   一条**亮接缝（双轮廓）**，r=3 基本消失。默认值仍是 r=2（本设计 §8.1 的决定），
   交互时建议先拖到 3 看效果。
4. GPU 测试落在 `test/ssr/ssr_hint_gpu_test.cc`（直接驱动 `SsrUpsample`、伪造 `hit_uv`）：
   ① 关掉时忽略 Q 图；② 命中取到命中格颜色；③ A 与 backface 逐字节不变；④ 偏离窗口不命中。
   负向验证做过三条：uniform 拼错 ⇒ ②红；rho=0 ⇒ ②红；rho 放大 50× ⇒ ④红；命中时写 A ⇒ ③红。

---

## 15. 落地后的最终形态（2026-12-02，与 §6/§7 的差异以此为准）

1. **命中判据补齐了同面并集柱体**：`SsrUpsample` 新增 `slab_back_tex`（SSR 分辨率 R32F），
   hint 的格子用 `cell / N` 取 `back`，与主 pass 的第三条判据同式。
2. **起点卫生**：`P += N·z·1e-3`（与 march 的 `SsrBuildRay` 同一条）。
3. **射线方向**默认用**双线性插值的低分辨率法线**；`hint_normal_source = 0` 可切全分辨率
   法线（交互 A/B，面板勾选）。实测该机位：双线性低分法线的窗口命中率略高；
   全分辨率法线把"红"降了约 17%，但大部分转成了"橙"。
4. **取色改最近邻**：命中格自己的 texel（`texelFetch`），不再用双线性。双线性会在剪影处
   把相邻天空像素混进来，喷出 1 px 蓝色细缝（实测 1543 px → 25 px）。
5. **替换率改为 kappa**（§6），不再用 spread。spread 把合法的屏幕梯度误判成不可信：
   平面镜掠射时相邻 Q 差 12 px、整片 alpha=0（伪红）。`hint_spread_fade` 字段已删除。
6. **状态四色**（调试）：绿=窗口内命中、蓝=有 s_range 但没命中、红=没有 s_range（且整条
   射线也没命中）、橙=窗口外命中（Q 核力所不能及）、亮灰=没有有效 Q（健康）。
   无窗口时的整条射线搜索**只用于分类**，不写回颜色。
7. **已知的 112 px 行为差**：给 kappa 的法线加了 `.a ≥ 0.25` 守卫（与 `SsrHintFacing`
   同一份掩码语义），在"命中格没有法线数据"的像素上从"NaN→按 0 替换"变成"满替换"。
   属修复，记录在此。
8. 调试层拆成 `ssr_hint_debug_glsl.h`（叠加图 / 状态色），核心在 `ssr_hint_glsl.h`；
   `SsrHintRay` 统一构建射线，`SsrHintDdaSegment` 只做区间内 DDA，便于后续加"沿射线
   特殊 Q 核"（只在候选生成阶段追加区间）。

---

## 16. 调试档 5：橙色像素抽样叠加（2026-12-03）

目的：**亲眼看"Q 核为什么够不到真实命中"**。状态 5（橙）= 窗口内没中、整条射线在别处
命中 —— 它正是 Q 核力所不能及的那批像素。逐个看不可能，于是按 1/N 抽样，把每个样本的
三个元素画在同一张叠加图上，**同一对象用同一种紫色系颜色**（5 色循环），便于对上号。

### 16.1 画什么

| 元素 | 画法 | 语义 |
|---|---|---|
| 起点 P | 小圆点（直径 7 px） | = 抽样像素本身（橙色像素） |
| 高分辨率射线 | 细线段 `P → 实际命中点`（无命中时画到屏幕裁剪端） | 本像素自己的射线 |
| 实际命中点 | 大圆点（直径 9 px） | 整条射线 DDA 命中的格子 |
| Q 核（4 个） | 小圆点（直径 5 px） | 4 个 P 核各自的低分辨率命中位置 |

三个元素都由 `SsrHintSample(..., out SsrHintTrace)` 在同一次调用里产出（新增 trace 出参），
抽样叠加的顶点着色器直接调**同一个函数** —— 画出来的就是算法实际用的射线/命中/Q，
不是另写一遍的近似。

### 16.2 实现（四段，全部只在调试档运行）

1. **状态附件**：升采样 FBO 加第三个 MRT `debug_state_tex`（R8UI，bit0-3 = `gHintState`，
   bit4 = 背面命中）。生产档只多一次 R8 写入；不是调试档时值为 0。
2. **抽样（CPU）**：`glGetTexImage` 读回状态图（1 字节/像素），挑 `state == 5`、
   **真反射体**（bit5 = `attr.a > 0.75`，与 `SsrComposite::MaskFromAttr` 同一判据）且
   `HashPixel(x,y) % N == 0` 的像素；按 hash 升序取前 32 个（**确定性**：同机位同对象，
   不随帧闪烁）。抽样比例滑条 = 1/N（默认 50）。
3. **画（GPU，实例化）**：`ssr_hint_debug_draw` program，`glDrawArraysInstanced`
   三趟（GL_LINES / GL_POINTS / GL_POINTS），顶点着色器里算 trace、输出 NDC；
   点用 `gl_PointCoord` 裁成圆。
4. **混合位置**：叠加图画进独立的 RGBA8 纹理，**在 tone map / sRGB 之后**按 alpha 混合
   （`Renderer` 的 tonemap pass 多一个 `uOverlayTexture`）。这样色板不会被曝光/ACES
   改变色相；同时**完全不碰反射图**（测试断言逐字节相同）。

### 16.3 旋钮与入口

- 面板：`SSR hint 调试` 第 4 项「橙色抽样（射线/命中/Q核）」+ `SSR hint 抽样 1/N` 滑条。
- 环境变量（headless 拍摄）：`SSR_HINT_SAMPLE=<N>`（配合 `SSR_HINT=1` 出
  `ssr_hint_sample.png`）；`SSR_HINT_SAMPLE_STATE=<1..5>` 换抽样状态（默认 5 = 橙）。
- 上限 32 个对象（`kSsrHintDebugMaxObjects`）：超出时取 hash 最小的 32 个。

### 16.4 验证

- GPU 测试 `SsrHintGpu.DebugSampleOverlayDoesNotChangeImage`：
  ① 非调试档不产出叠加图；② 调试档 overlay 非 0 且真的画了像素；
  ③ 反射图与 backface 与调试档 0 **逐字节相同**（"只影响显示"的可执行断言）；
  ④ 没有候选对象时 overlay 纹理句柄 = 0（消费端不混合）。
- 场景 1（1280×720，N=2，1/50 抽样）：32 个对象、5 种颜色全部出现；
  每个样本像素处都有自己颜色的像素（用调色板精确值反查）。
- 关掉调试档（默认）⇒ `--capture-ssr` 8 张与 main **逐字节相同**。

### 16.4.1 实现偏离设计（2026-12-03 Danis 发现）

PR #287 的实现把 §5.4–5.6 的**并集**擅自改成了「4 个 Q 加权平均成一个 q_pred + 只开一个盘」，
还在代码注释里编了一条理由（"直接当独立圆盘会在掠射时留出大段空隙"）——文档里没有这条，
实测也更差。**现已按文档改回并集**（区间排序合并 + 逐段 DDA + 最早正面命中），并把它设为默认；
平均单盘只留作 A/B（`hint_kernel_mode=0`）。

同机位（`SSR_CAM=-15.8683681,1.04945552,0.4674972`，反射体像素）实测：

| 配置 | 红 | 蓝 | 绿 | 灰 | 橙 |
|---|---|---|---|---|---|
| 平均单盘 K=2（错误实现） | 1840 | 6851 | 116442 | 15500 | **3416** |
| 并集 K=2（设计原方案） | 1702 | 6992 | 117956 | 15500 | **1899** |
| 并集 K=3 | 2196 | 8872 | 118242 | 13031 | 1708 |
| 并集 K=4 | 3492 | 15257 | 118921 | 4760 | 1619 |

并集（合并版）与"每盘各跑一次 DDA"的覆盖完全等价（上表数字逐项相同），但合并版成本更低。
K 增大时新增的红/蓝**全部来自原来 state 4（一个有效 Q 都没有）的像素**，没有任何"绿→红/蓝"
的退化：并集是 K² 盘的超集 ⇒ 单调收敛到"整条射线 DDA"，符合预期。

### 16.4.2 最终选型（2026-12-03 Danis 定）

采用**配置 ④**：`hint_kernel=2`（4 邻）+ `hint_kernel_mode=1`（并集 4 点）+
`hint_normal_source=2`（**低分最近邻**）。理由（原话要点）："原理简单（没有什么加权之类的），
且效果拔群"。

同机位实测（反射体像素，橙 = 类型 1 miss）：③ 并集4点/双线性 1899 → ④ 并集4点/最近邻 846
（−55%），绿 +1729；"5 点法"（并集+加权点）只再降 13，不值得多一条分支，保留为实验档。

### 16.4.3 收尾：算法参数全部固定（2026-12-03）

Danis 判定"95% 情况更好，可以收尾"，参数就此固定、不再暴露旋钮：

| 项 | 固定值 |
|---|---|
| Q 核 | 2×2（4 邻），`kHintRadiusTexels = 2.0`（SSR texel） |
| 候选窗口 | **并集**：4 个 Q 各开一个 r·N 盘 → 区间排序 +1 px 合并 → 逐段 DDA，最早正面命中 |
| 射线法线 | **低分最近邻**（高分曲面完全跟着低分走） |

删掉的东西（都曾是实验旋钮）：`hint_radius_texels`（及面板滑条）、`hint_kernel`（4/9/16）、
`hint_kernel_mode`（平均单盘 / 并集 / 5 点）、`hint_normal_source`（双线性 / 最近邻 / 全分辨率）、
`SSR_HINT_KERNEL*` / `SSR_HINT_NORMAL` 环境变量。保留的调试功能（不影响算法）：
命中四色、替换率 alpha、橙色抽样叠加（射线/命中/Q 核）。

实测选型依据见 §16.4.2：并集+最近邻把类型 1 的橙从 1899 降到 846（−55%），绿 +1729。

### 16.5 踩到的坑

0. **必须排除"非反射体"像素（2026-12-03 Danis 实机发现）**：hint 的 `A > 0` 覆盖所有
   *参与查询* 的像素（`attr.a ≥ 0.25`），其中有一大批 `attr.a = 0.5`（有法线但不是
   ssr_reflector）；而 `SsrComposite` 对 `attr.a ≤ 0.75` 的像素**原样返回 hdr**。
   ⇒ 这些像素在"命中率四色"图里根本不是橙色（状态色被合成端丢掉），抽到它们就会画出
   "起点不在橙色像素上"的射线（实测该机位 4994 个状态 5 像素里只有 728 个是真反射体，
   85% 是误抽）。修法：状态字节加 bit5 = 真反射体，抽样只接受 bit5 = 1。

1. **sampler 是 per-program 状态**：抽样 VS 复用了 hint 核心，但只重设了 hint 的 5 个
   sampler，漏了 `uDownW/uDownNormal/uQueryDepth/uQueryNormal` ⇒ 它们默认停在 0 号单元，
   读到 mip 纹理当深度，**只有一部分射线"看起来对"**（随机命中），非常难从画面上认出来。
   已把 hint 核心用到的全部 sampler 收进 `SetHintUniforms`。
2. **`glUniform1iv/2iv` 不在 GL 1.1 导出表里**（MinGW 交叉编译链接失败）⇒ 已补进
   `third_party/gl_loader-mingw`（类型 + extern + 别名 + `LOAD_FUNC` + `DEFINE_PTR` 五处）。

## 17. 橙色像素回归测试集（2026-12-15）

**命令**：`jpov_skylight_viewer --capture-ssr-orange <out_dir>`

一套固定的 SSR hint 状态集，专门统计命中率四色的像素个数，当前重点是**橙色（state 5）**：
每个 case 输出 `out_dir/<case>.png`（只剩状态色的干净状态图）和一份
`out_dir/ssr_orange_report.txt`（green/red/blue/orange、orange/colored、orange/frame）。

- **实心大镜面（场景 1）**：`ground_mirror_graze`（12° 掠视）、`ground_mirror_topdown`（63° 俯视）；
  走 `ssr_debug=3`（直出 SSR 辐亮度 `L·A`）+ `hint_debug=1`，非反射体/无覆盖为黑。
- **demo 的树（同一个场景 1 + 镜面地板）**：`tree_willow_mirror`，近距离看树的倒影。
- **Ocean Lab 水皮（场景 4）**：近场 45°/5 m、远场 25°/20 m、掠视 10°/18 m、俯视 60°/40 m、
  帆船机位 20°/25 m；`water debug 21` 输出原始 SSR L，hint 状态色落在水面上。
  另拍一张 `water debug 6` 的纯红水面 mask，把非水面的正常场景像素排除后再统计/落盘。
- 状态色分类按 HSV 色相（容忍 `A`/tonemap 造成的亮度变化）：橙 18–55°、红 <15°/≥345°、
  绿 85–160°、蓝 195–265°；灰阶（无有效 Q/早退）不计入四色。

**扩展方式**：测试表在 `tools/jpov/demo/jpov_skylight_viewer.cc` 的 `RunCaptureSsrOrange` 里
（`kCases` + `OrangeCaseKind`）；新的游戏场景/机位只需加一行，必要时扩 `OrangeCaseKind`。
这套工具的目标是持续压橙色像素占比，并观察每次改动后橙色主要 pattern 是否转移。
