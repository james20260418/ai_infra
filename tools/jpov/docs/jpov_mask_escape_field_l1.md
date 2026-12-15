# 掩码逃逸场 L1（Escape Distance Field L1，EDF-L1）

> 一句话：用 Hillis–Steele 倍增扫描，在 GPU 上用固定 12 个全屏趟算出每个像素到
> 「mask 外」最近像素的 L1 距离，再用内接菱形把它严格换算成「沿任意方向 u 可安全走多远」的下界。

- 代码：`tools/jpov/src/escape_field/`（`MaskEscapeFieldL1` + CPU 参考 + 消费侧 GLSL 片段）
- 测试：`tools/jpov/test/escape_field/`（5 个 target，32 个用例）
- 当前状态：类与单测独立存在，**尚未接入渲染链路**（不改 draw 顺序、不改 warp、不碰 dist 公共头）

---

## 0. 解决的问题

水折射 warp 需要回答：**从像素 p 沿位移方向 u 走 |off| 像素，会不会走出 mask**。

现有实现是逐像素精确解（Amanatides–Woo 逐纹素 DDA，上限 128 步）。它是**依赖链**：
每一步都要等上一步的地址，且分支分歧 —— 在 GPU 上是最坏形状。

本模块给出一条每像素独立、无分歧的全屏趟路径：

- **fast path**：查场 + 菱形界，O(1) 判定「这个位移肯定安全」；
- **保底**：不满足时仍走逐像素 DDA，行为完全不变 ⇒ 越界率仍为 0。

场的语义只有一句：**p 到最近的「不允许扭曲」像素的曼哈顿距离**。它不回答方向问题，
方向问题由消费侧的菱形界（§4）换算。

---

## 1. 定义

```
mask(p) ∈ {0,1}          // 1 = 允许扭曲的像素（水皮覆盖 ∧ 深度通过），逐纹素
left(p)  = min{ k ≥ 0 : mask(x−k, y) = 0 }      // 沿同行向左第一次出界的步数
right(p) = min{ k ≥ 0 : mask(x+k, y) = 0 }
lr(p)    = min(left(p), right(p))                // 水平逃逸距离
d_L1(p)  = min{ |dx| + |dy| : mask(q) = 0 }      // 到 mask 外的 L1 距离
field(p) = min(d_L1(p), cap)                     // 本模块的输出
```

口径（错一条都会让消费侧越界）：

1. **非 mask 像素自己 = 0**，不是 1。
2. **出屏 = 非 mask**。屏外那一圈也是边界；贴边 mask 像素的距离是 1。
3. 单位是**像素步数**，从像素中心量到最近非 mask 像素**中心**。
   ⇒ 与 DDA 的「中心到纹素边界」相差 **0.5 px**，消费侧统一留 1 px 余量（§4）。
4. `cap` 是**低估**：真距离大于 cap 时一律存 cap。

由口径 2、4 可推出：全 mask 画面的场等于「到屏幕外环的距离」按 cap 封顶，而不是处处 cap；
只有内部像素才可能是 cap。

---

## 2. 算法

算法分三段：同行左右倍增 → 用 `lr` 播种 → 竖向 min-plus 倍增。

### 2.1 名义结构

```
Pass 0   播种：非 mask ⇒ 0；mask 内 ⇒ INF
Pass 1..N  同行 left / right 合并倍增，跳距 J = 2^(n−1)
Pass 0'  lr = min(left, right)，**全量**播种 result；竖直出屏作为额外种子
Pass N+1..N+M  竖向 min-plus 松弛，跳距 J = 2^(m−1)
收尾     result = min(result, cap)
```

K = 63 ⇒ N = M = 6（第 n 趟覆盖所有 ≤ 2^n − 1 的距离）。

### 2.2 落地为恰好 12 趟

名义结构若逐条直译是 15 个全屏趟。实现把三处折进相邻趟，**不改变任何数值**：

| 折并 | 做法 |
|---|---|
| 播种折进水平第 1 趟 | 首趟直接从 mask 求值播种，同时完成跳距 1 的松弛（覆盖 d ≤ 1） |
| `lr` 播种折进竖扫第 1 趟 | 首趟读水平场的 `.rg`，现算 `min`，并叠加竖直出屏的两条真实路径 |
| 收尾 clamp 折进竖扫第 6 趟 | 末趟写输出时同趟 `min(v, cap)` |

⇒ **水平 6 趟 + 竖扫 6 趟 = 12 个全屏 pass**。每阶段只有一份 FS 源码，
用 `uFirstPass` / `uFinalPass` 两个 uniform 切换差异。

### 2.3 水平 6 趟（left / right 同趟合并）

纹理格式 RG16F：`.r = left`，`.g = right`；每趟读上一趟（双缓冲），两个 tap。

```
if (prev_side(p) 有限) 直接搬运                          // 有限值必为精确值，见 §3.1
else:
    b = p ± J
    if (b 越界)  side = p.x + 1 或 w − p.x               // 屏外就是出口，距离 = 到边界外一列
    else if (prev_side(b) 有限) side = J + prev_side(b)
    else                        side = INF
```

`J` 依次为 1, 2, 4, 8, 16, 32。

### 2.4 竖扫 6 趟（min-plus，只 relax，不 early-out）

首趟（`uFirstPass`）：

```
v = min( left(p), right(p), y + 1, h − y )      // 水平出口 + 竖直出屏，全部是真实路径
```

其余趟：`v = min(v, v(p − J) + J, v(p + J) + J)`，`J` 依次 2, 4, 8, 16, 32。

规则：

- **不 early-out**：经上方/下方中继绕行可能比当前值更短；`min` 只会变小，不会挤掉最优解。
- 每趟读**上一趟**的纹理；同一趟读写同一张纹理是 UB。
- 末趟写 R16F 输出并 clamp 到 cap；INF 也映射成 cap。

### 2.5 一趟的着色器约定

- 全屏三角形 `kFogVs`（`gl_VertexID`，无 VAO/VBO），GLSL 330 core；每趟 1 个 primitive
  ⇒ `GL_PRIMITIVES_GENERATED` 可直接数趟数。
- 统一 uniform：`uSource` / `uSize` / `uJump` / `uFirstPass` / `uInf` / `uCap` / `uFinalPass`。
- **出屏判定在着色器里显式做**（`texelFetch` 前判 `p.x/p.y` 范围），不依赖 wrap 模式；
  纹理仍设 `CLAMP_TO_EDGE` 只作兜底。

---

## 3. 正确性

### 3.1 left / right 精确（归纳）

- 基：非 mask 自己 = 0，覆盖 `d ≤ 2^0 − 1 = 0`。
- 归纳：设第 n−1 趟后所有 `d ≤ 2^(n−1) − 1` 已精确。取真距离
  `d ∈ [2^(n−1), 2^n − 1]` 的 p，桥 `b = p − 2^(n−1)·x̂`。同一行左侧图案完全相同，
  所以 `left(b) = d − 2^(n−1) ∈ [0, 2^(n−1) − 1]`，已精确
  ⇒ 第 n 趟写入 `2^(n−1) + (d − 2^(n−1)) = d`。∎

另一个方向：**任何被赋的值都是一条真实路径的长度**（p 左走 J 到 b，再左走 k 出界）
⇒ 永远 ≥ 真距离。上下界夹住 ⇒ 精确。这同时说明「有限值必精确 ⇒ early-out 安全」。

### 3.2 竖向 min-plus 给出精确 L1

记 D 为真 L1 距离，q = (x′, y′) 为最近的非 mask 点。

- **上界**：DP 的每条路由都是真实路径 ⇒ `result ≥ D`。
- **下界**：从 p **竖直**走到 `(x, y′)`。
  - 若中途撞到非 mask ⇒ 存在更短路径（cost < |dy| ≤ D），矛盾 ⇒ 竖直段全程在 mask 内；
  - 到达 `(x, y′)` 后，该行 `lr ≤ |dx|`（q 就在同一行、距离 |dx|）；
  - 于是 DP 能得到 `≤ |dy| + |dx| = D`。
  ∎

**推论**：竖扫 + 落地行的 `lr` **恰好等于 L1 距离**，不需要四方向，也不需要任意 dy 组合。
单通道就够。

### 3.3 两条容易踩的推论

1. **`lr` 必须全量播种**。只播 `lr == 0` 时，整行都是 mask 的画面（横向铺满的水面就是常态）
   一个种子都没有 ⇒ 该行下面的竖扫永远拿不到起点 ⇒ 全 INF。必须对**所有像素**用 `lr` 播种。
2. **不能拿出口坐标反算距离**。DP 走的是路径长度，可能出现「上 J 再折回」的锯齿路由，
   `result ≠ |p − esc|₂`；用坐标反算得到的是「到某个真实非 mask 像素的欧氏距离」，
   是真欧氏距离的**上界** —— 拿来截断就是放行越界。因此输出**只存标量**，不存 escape 坐标。

---

## 4. 从 L1 到「沿方向的安全长度」：菱形界

**核心不等式**：`d_L1 ≥ d_L2`（L1 是**高估**，对角线方向最多 +41.4%）
⇒ 直接把场值当步长用会越界。统一除以 √2 安全但白扔 29%。

正确做法是**内接菱形**：若 `d = d_L1(p)`，则**严格开**菱形 `{|dx| + |dy| < d}` 整个落在 mask 内
（否则 d 会更小）；恰好等于 `d` 的壳上可以有最近的非 mask 像素，所以不能按闭集口径说。
沿单位方向 u 射到开菱形边界的长度：

```
s_safe(u) = max(0, min(d, cap) / (|u.x| + |u.y|) − margin_px)
```

- 这是**严格下界**：任何 `|off| ≤ s_safe(u)` 的采样点必在 mask 内。`margin_px ≥ 1`
  同时覆盖两层误差：0.5 px 的中心/边界口径差，以及「恰好等于 d 的壳可能落在非 mask 像素上」。
- u 沿轴 ⇒ 退回 `d`（最紧）；u 对角 ⇒ `d/√2`（最松）。
- 场值是「中心到中心」，DDA 是「中心到纹素边界」，相邻非 mask 差 0.5 px
  ⇒ `margin_px ≥ 1` 与既有边界余量同口径。
- 场没 clamp 也不会出错：消费侧再压一次 `min(d, cap)`（封顶是低估，方向安全）。
- `uv` 落在场外 ⇒ 返回 0（屏外没有可走的路）；方向退化（`|u| < 1e-6`）⇒ 返回 0，不猜。

已知代价（如实记录）：与墙**平行**的方向会被砍。墙在上方 3 px 时 `u = x̂` 得到 3，
而真实出口可能有几百 px。这是各向同性场的固有代价，观感上是「边界带内位移淡出」；
要真正沿墙不砍只有逐像素 DDA —— 这也是保底路径必须留着的原因。

可选的收紧手段（当前不做）：在 45° 旋转坐标系 `(x+y, x−y)` 再算一张 L1 场取两者 max
⇒ 内接八边形，最坏浪费从 41% 降到 8.2%（`1/cos 22.5°`）。三张场降至 3.5%，不值。

---

## 5. 工程约束

1. **必须双缓冲**。同一趟读写同一张纹素是 UB；水平 early-out 也只在双缓冲下成立
   （单缓冲顺序扫描是 CPU 语义）。
2. **封顶 K = 63（6 + 6 趟）**。warp 只需 `|off| ≤ max_offset_px(32)` 内的值；
   `min(d, 63)` 仍安全，且把保守性局部化：只有边界 ~40 px 带会被夹，内部像素不夹。
   K = 1023 需要 10 + 10 趟，纯属浪费。
3. **出屏 = 非 mask**。否则画面边缘的水会以为「离边界很远」。
4. **降采样必须 min-pool**（2×2 全 1 才为 1）；**上采样必须取 min，绝不能 bilinear**
   （bilinear 会高估 ⇒ 越界）。当前实现是全分辨率，不做降采样；将来引入时必须遵守此条。
5. **精度**：cap 63 以内都是整数，R16F（11 bit 尾数，到 2048 精确）足够。
   INF 哨兵取 **1e4**：fp16 上限 65504 装不下 1e20，而有限距离有硬上界 ——
   到最近非 mask 的 L1 距离 ≤ `⌈w/2⌉ + ⌈h/2⌉`（最坏在画面正中、四周都是 mask），松弛时
   最多再加一个跳距（≤ 63）；判定一律用 `>=`，保证「没找到出口」不会漂成有限值。
   `Ensure` 按这个上界兜底。fp16 在 2048 以上不再逐格精确，但那一档的值一律被 clamp 到
   cap（≤ 63，fp16 精确），不进入最终结果。
6. **确定性**：给定 mask 唯一解，无 JFA 那种次序/近似抖动 ⇒ 时序稳定。
7. **R16F 可作颜色附件**（GL3.0 起 color-renderable），无需 R32F；单测在 llvmpipe 上验证。

---

## 6. API 与契约

### 6.1 类

```cpp
class MaskEscapeFieldL1 {
public:
    static constexpr int kCapMax = 63;
    static constexpr int kHorizontalPasses = 6;
    static constexpr int kVerticalPasses = 6;
    static constexpr int kTotalPasses = 12;

    void Init(ShaderManager*);                    // 编译 2 份 program；GL context 需已激活
    void Finalize();                              // 释放 FBO/纹理；必须在 context 存活时调用
    void Draw(unsigned int mask_tex, int w, int h, int cap);   // 幂等：尺寸/cap 不变不重建
    unsigned int field_tex() const;               // R16F，NEAREST
};
```

- `cap ∈ [1, 63]`，只影响 uniform，不触发资源重建；尺寸变化 ⇒ 内部资源按新尺寸重建。
- `mask_tex` 不能是本类自己的纹理（同一趟读写同一张纹理是 UB），由 `CHECK` 拦住。
- `Draw` 内部保存并恢复：draw/read FBO、viewport、当前 program、纹理单元 0..3 的绑定、
  active texture、blend / depth / cull / scissor 开关、color mask。
  draw buffers 是 per-FBO 状态，只在本类自己的 FBO 上设置一次，不触碰调用方状态。

### 6.2 契约表

| 项 | 内容 |
|---|---|
| 输入 | `mask`：R16F 二值纹理（> 0.5 视为 mask 内），尺寸必须**恰好** `w × h`（不符即崩，避免整幅读成非 mask） |
| 输出 | `field_tex()`：R16F，值 = `min(d_L1, cap)` |
| 单位 | 像素步数，像素中心到像素中心 |
| 边界 | 出屏 = 非 mask（贴边 mask 像素 = 1） |
| 精确性 | cap 内**精确**（不是近似 EDT）；超出 cap 一律存 cap（低估） |
| 成本 | 恰好 12 个全屏趟；每趟 2~3 次 `texelFetch`；10 B/texel 内部缓冲 |
| 资源 | 3 张纹理（RG16F × 2 ping-pong + R16F 输出）+ 3 个 FBO；720p ≈ 9.2 MB |
| 过滤 | 场纹理必须 NEAREST（插值距离无意义且会高估） |
| 回读 | 运行时**零 CPU 回读**：纹理进、纹理出 |

### 6.3 消费侧

`escape_field_glsl.h` 提供 `EscapeFieldL1SafePx(field, uv, dir_px, cap, margin_px)`，
拼进自己的 FS（位置在 `#version` 之后）。前置条件：

- `field` 必须是 **NEAREST** R16F；
- `dir_px` 是像素空间的**单位**方向（dx/dy 轴，不是 uv 轴）；
- `margin_px ≥ 1`。

---

## 7. 验证

### 7.1 CPU 参考

`ComputeEscapeFieldL1Cpu(mask, {width, height, cap})` 是 GL-free 的 oracle，
与 GPU 侧口径逐字一致（非 mask = 0、出屏 = 非 mask、中心到中心、`min(d, cap)`）。
另有 `RayExitDistancePx(...)` 沿方向做 Amanatides–Woo 步进，供菱形界性质测试用；
它量到**像素边界**（相邻非 mask = 0.5），与场的半步差由消费侧 1 px 余量吸收。

CPU 测试的真值有三层互不依赖的来源：暴力 O(N²)、4 邻域多源 BFS（图上最短路 = 精确 L1，
屏外作源点）、解析式。另有一条自检：把真值改一格 +1，比较器必须正好报 1 处 ——
保证「0 错」不是空转。

### 7.2 用例

| target | 覆盖 |
|---|---|
| `mask_escape_field_l1_cpu_test` | 15 例：全 mask（四边 = 1、内部 = cap）、单洞、全宽条带、出屏、1x1、单行/单列、1 px 细条、孤立 0、棋盘、5 档随机密度 × 尺寸 × 种子、cap 1/2/7/63、17x13 / 256x256 / 1280x720、非法参数必崩 |
| `mask_escape_field_l1_gpu_test` | 8 例：产出非空 R16F 且无 GL 错误、纹理契约与尺寸跟踪、`GL_PRIMITIVES_GENERATED == 12`、Draw 前后 GL 状态逐项原样（含调用方 active 单元在 4 以上时的绑定）、尺寸重建不复活调用方绑定的旧场纹理、`Finalize` 后重新 `Init` 复现同一张场、单洞/洞上方/四边语义 |
| `mask_escape_field_l1_cpu_gpu_test` | 6 例：尺寸 1x1 / 17x13 / 256x256 / 1280x720 × 图案矩阵；随机密度 0.2/0.4/0.6/0.8/0.95（固定种子）；cap 1/2/7/32/63；倍增覆盖边界 d = 1…64 的解析值；同一实例尺寸来回切换；比较器负向对照。失败打印前 10 个不一致坐标 |
| `escape_field_glsl_test` | 4 例：2000 组 `s_safe ≤ 射线出口` 性质（0 越界）、出屏/退化方向、cap 二次压制、场纹理必须 NEAREST |
| `mask_escape_field_l1_gpu_bench` | 720p × 100 帧耗时（只记录，不断言阈值） |

全部固定种子，不用 `time` / `random_device`；5 个 target 合计 34 例。

### 7.3 结果

- **CPU vs GPU 逐格 0 容差**：1x1 / 17x13 / 256x256 / 1280x720（921,600 格）全部 0 错；
  尺寸来回切换后仍 0 错。
- **趟数**：`GL_PRIMITIVES_GENERATED == 12`。
- **菱形界性质**：2000 组 0 次越界（容差 1e-3 px）；基线 `ratio` 中位数 0.439、p05 0.195，
  CPU 与 GPU 换算侧逐位相同。反向对照 `margin = 0` ⇒ 195 次越界，证明比较器不是恒通过。
- **状态恢复**：预置非默认 FBO / viewport / program / 纹理单元 / 开关，Draw 后逐项原样。
- **耗时（llvmpipe 1280×720）**：100 帧 mean 14.7 ms / median 14.6 / p95 16.5
  （12 趟 ≈ 1.2 ms/趟）。只作基线，不设阈值。
- **零回读**：生产文件 grep `glReadPixels|glGetTexImage|glTexSubImage|glMapBuffer|
  glFinish|glClientWaitSync` 0 命中；回读只出现在 `test/` 的夹具里。
- **构建**：Linux 全树绿；Windows 交叉编译（CI 的 `.exe` 清单 + 本模块 target）绿。

### 7.4 跑法

```bash
# CPU + GPU 全部（GPU 需要 headless GL）
xvfb-run -a bazel test //tools/jpov/test/escape_field:all \
  --test_strategy=standalone --test_env=DISPLAY --test_env=XAUTHORITY
```

---

## 8. 已知限制与后续

- **不接线**：本模块不改变渲染顺序、不改 `water_refraction_warp.*`；接入是独立的一步。
- 不做 GPU 精确 EDT（欧氏）：需要精确 L2 时用 PBA 类算法，不要自研。
- 不做半分辨率场：会引入 2× 量化 + 额外的 3 px 余量，当前分辨率下收益不足。
- 不做 45° 第二张场（八边形）。
- 与墙平行的方向偏保守（§4），靠 fallback DDA 补。
- 接入时的验收口径：
  - 越界率必须仍为 **0**（沿用逐像素独立 DDA 对账，不抽查）；
  - 差异必须全部落在边界带内；
  - **时序**：mask 在 2 cm 裕度圈可能帧间翻转，孤立 0 像素会在场里挖 1 px 坑，
    因此要连拍多帧看边界带内 `s_safe` 有无跳变；
  - 掩码降采样（若引入）必须 min-pool，上采样必须取 min。

---

## 9. 相关算法与引用

| 部件 | 出处 | 与本文关系 |
|---|---|---|
| city-block / d4 距离变换 | Rosenfeld & Pfaltz 1966 | 本模块算的度量；他们的是顺序两趟版 |
| Hillis–Steele 扫描 / recursive doubling | Hillis & Steele 1986；GPU Gems 3 ch.39 | 借用的并行化手段（log 趟） |
| chamfer 3-4 | Borgefors 1986 | 对自身度量精确，但对欧氏双向偏差 −5.7%~+5.4% ⇒ 不能当截断阈值 |
| JFA | Rong & Tan 2006 | 最像的近亲，但其结果是近似；本模块对 L1 精确 |
| PBA / PBA+ | Cao et al. 2010 | 需要精确欧氏 EDT 时用它，不自研 |
| signed distance bound | Hart 1996 | 菱形界的理论出处：按对偶范数把 L1 场膨胀成欧氏下界 |

组合是本模块的要点：**L1 场 → 对偶范数换算 → 沿任意方向的安全步长**，
在屏幕空间折射里没有先行做法；引擎常见实现只做屏幕边框淡出 + 逐采样深度拒绝。

---

## 10. 一页速记

```
名字:   掩码逃逸场 L1（Escape Distance Field L1, EDF-L1）
算法:   Hillis–Steele 倍增扫描（left/right 同行合并 → lr 全量播种 → 竖向 min-plus）
输出:   field(p) = min(d_L1(p), 63)      [像素，中心到中心]
换算:   s_safe(u) = max(0, d/(|ux|+|uy|) − 1)    ← 菱形界，严格下界
趟数:   6 水平 + 6 竖向 = 12 个全屏 pass（播种与 clamp 折进首末趟）
正确:   left/right 精确（归纳）；result = L1 精确（竖直优先分解）
坑:     必须全量 lr 播种；不得用出口坐标反算距离；不得 bilinear 上采样；场必须 NEAREST
定位:   标量场，替代 DDA 的 fast path；超出 s_safe 仍走 DDA ⇒ 越界率 0 不变
```
