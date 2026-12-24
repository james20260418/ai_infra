# JPOV CSM 精度、深度误差与 PCF 升级设计

> 2026-12-21 / 2026-12-22。范围：
> 1. CSM 两处 P0（NEAREST/有限哨兵 + 逐 tap 接收面深度外推 bias）；
> 2. 深度误差系统（`src/depth_error.h` 唯一真值源 + GTAO/CSM 消费端）；
> 3. 地面网格细分 + 深度容差增益 + 巨大三角形 `vWorldPos` 插值误差教训；
> 4. PCF 每 tap 2×2 compare-then-filter（对 visibility 双线性）+ per-draw 容差增益。
>
> 相关：`jpov_depth_precision_design.md`（reversed-Z / D32F / MRT#1，PR #323）。
>
> 状态（2026-12-24）：Danis 验收「CSM 基本稳定」；known_issue 原 §1.1 / §1.2 / §1.4
> 已移入 §14「已解决（归档）」。

## 1. CSM P0

### 1.1 采样：`GL_NEAREST` + 有限哨兵 + compare-then-filter

- 阴影图是 RGBA32F 颜色纹理（`.r` 存光空间线性深度），不是 depth attachment。
- `EnsureShadowFBO` 的 MIN/MAG 从 `GL_LINEAR` 改为 `GL_NEAREST`：PCF 必须逐 tap
  对整数 texel 取深度后做二值比较再滤波，`LINEAR` 会把每个 tap 变成对 4 个 texel
  的双线性插值（并且会沾到无遮挡哨兵，产生沿 texel 网格的亮缝）。
- 无遮挡哨兵从 `1e16` 改为有限值 **`1e5`**（米）：足够大于任何真实光空间深度，
  同时避免 `inf/nan` 级别的极端值参与后续比较/滤波。

### 1.2 Bias：逐 tap 接收面（receiver-plane）深度外推

旧公式：

```
bias = max(0.01, 1.5 * PCF_radius * texelW * tan(theta))
```

问题：把整个 PCF 足迹的最坏斜率当作全局常数扣除，且乘 PCF 半径与无界 `tan(theta)`；
在 10°/45° 柱脚 case 里 C2 的 bias 被算到 **9.9 m**，影子从脚边被推到 s≈8 m。

新公式：每个 tap 用接收面的切平面外推自己的比较深度。

```
g     = -texelW * (N·bx, N·by) / (N·bz)     // 米 / texel（shadow 空间 x/y 轴为 bx/by）
cur_i = cur + (idx + 0.5 - pos) · g         // tap 中心处的接收面深度
lit   = (cur_i <= stored_i + eps)
```

- 无 PCF 半径、无 1.5 系数、无 `tan(theta)` 乘子；`eps` 是常数兜底（见第 2 节）。
- `N` 用**几何法线**（法线贴图前的 `Ng`）：法线贴图扰动的是着色法线，不应改变
  阴影接收面的几何切平面。
- 采样用 `texelFetch`（`GL_NEAREST`），并外推到 tap 的纹素中心，避免半 texel 错位。

### 1.3 `casts_shadow`

`Object3DCommand` 新增 `bool casts_shadow = true`，`DrawObject3D` 末尾有对应参数；
`DrawShadowPass` 跳过 `casts_shadow == false` 的物体。语义是 per-object 属性
（类似 UE 的 Cast Shadow）：平面接收面（如目前 csm viewer 的 6000 m 平地）可以不写
shadow map，真实地形仍应打开。

注意：这是语义属性，**不是 acne 的遮羞布**——本 PR 的 P0 修复不依赖它（地面即使
casts_shadow=true，正确采样 + receiver-plane bias 也成立；见第 3 节的细分验证）。

## 2. 深度误差系统（`src/depth_error.h`）

### 2.1 唯一真值源

所有跨 shader 的深度误差常数不再散落在各 FS，统一在 `tools/jpov/src/depth_error.h`：

```cpp
constexpr float kSolidDepthNdcErr      = 1.5e-7f;  // NDC z 绝对误差界（实测 max 1.0e-7）
constexpr float kShadowDepthEps        = 0.01f;    // m，常数兜底
constexpr float kShadowDepthEpsRel     = 2.0e-4f;  // 相对当前线性深度
constexpr float kShadowDepthEpsTexel   = 0.01f;    // 相对阴影纹素世界尺寸
```

`JpovDepthErrorGlsl()` 用 `snprintf` 从上述 constexpr 生成 GLSL 函数片段：

- `JpovSolidDepthErrorBound(d, n, f) = E * d² * (f−n) / (n·f)`：实心 pass 深度误差界
  从 NDC z 加性误差 `E` 推导到线性视深（二次增长）。
- `JpovSolidDepthRelErrorBound(...)`：相对误差形式。
- `JpovShadowDepthCompareEps(cur, texel_w) = max(kEps, kEpsRel·|cur|, kEpsTexel·texel_w)`。

三份 PBR FS（object3d / instanced / skeleton）与 AO shader 均拼接该片段，不各自复制常数。
（维护提示：`snprintf` 格式串里的注释百分号必须写 `%%`，否则 `%g` 参数错位。）

### 2.2 GTAO 消费深度误差

`ao_shader.h` 的 GTAO main：

- `depthErr = JpovSolidDepthErrorBound(-P.z, uNear, uFar)`；
- `depthErr >= 0.5 * uRadius` 时直接返回无遮蔽（误差与 AO 半径同量级，AO 已无意义）；
- 中心 `P.z += depthErr`（前移，抑制自遮挡）；
- 输出按 `conf = 1 - clamp(depthErr / (0.5 * uRadius), 0, 1)` 在 1.0 与 ao 之间线性淡出。

背景：实测 Windows/Linux 的实心深度跨平台差异 mean 0.83 m（rel 6.6e-4）、
max 0.40%（13.4 m @ 3.3 km），1.5 km 处约 1 m，与 1 m AO 半径同量级 → GTAO 远景脏。
XeGTAO 的 fp32 固定 `0.99999` 只覆盖 ~1e-5，不够，故改为按误差界自适应。

### 2.3 CSM 容差 eps

`pcfTapShadow` 的比较容差：

```
eps = max(kEps, kEpsRel * |cur_tap|, kEpsTexel * texelW) * uShadowDepthTolGain
```

- 相对项：实测 Windows/Linux shadow map caster 深度差 mean 6.7 mm、max 21 mm
  （相对 222 m 约 7e-5）；`2e-4` 留约 3× 余量。修掉远处柱面整面发黑。
- 纹素项：实测 |Δdepth| 近似与 cur 无关、约为 `0.4% · texelW`，取 `0.01 · texelW`
  覆盖 C4（texel 5.43 m → 0.054 m）。
- 常数项：`0.01 m` 是浮点兜底，不压曲率/真自遮挡。
- **有符号偏差不能用 eps 兜**：eps 只对无符号、小而散的误差有效；系统性 signed bias
  会把影子单向推移，加大 eps 只会让影子更淡/更偏（见第 3 节）。

### 2.4 cascade 选级与淡出统一按视深

`frag_dist` 从径向 `length(uCameraPos - vWorldPos)` 改为
`dot(vWorldPos - uCameraPos, uCameraFwd)`（新增 `uCameraFwd` uniform）。
`cascade_ranges` 的切片口径是视深，径向距离会在画幅边缘错级/出现双影。
fade 同步按视深。

### 2.5 `shadow_depth_tol_gain`

`RenderCommandList::shadow_depth_tol_gain`（默认 1.0）只乘 `eps`，不动 receiver-plane
bias / PCF 核；csm viewer 面板永久保留「深度容差增益 ×」滑条（0–100，默认 1.0），
用于现场判断一个异常是否属于容差问题。

## 3. 教训：巨大三角形的 `vWorldPos` 插值误差

### 3.1 现象与复现

- csm viewer，相机 R=4.97184457179365、phi=24°、theta=45°（x=z）、太阳 38°/53°、
  GTAO on、地面显示 on、地面投影 on、gain=1.0。
- 屏幕上半影子正确、下半影子整体错位并伴随一条水平硬边；实心着色正常。
- 现象是**闪的**：不是连续偏移，只在某些很精细的相机角度/相位出现。

### 3.2 排查死路（已排除）

- 不是 shadow map 内容：dump 对比 C1–C3 max ≤ 9 mm，C4 仅 1 texel 占用差异；
  C0 的 119/136 个超差 texel 是叶卡 vs 地球剪影的 coverage tie（±米级），且与硬边
  位置不重合。
- 不是资源踩踏、不是级联上下两半错位、不是 eps 不够（拉大容差无效）。
- 不是实心 pass 整体深度（MRT#1 与 GL depth 逐 bit 一致）。

### 3.3 实锤方法

FS 末尾把两个量编码进 PNG（`debug_view.png`）：
`R = shadow factor`，`G/B = 16-bit cur = (uShadowDepthVP[0]·vec4(vWorldPos,1)).z`，
范围 `[-10,10]` m；tonemap shader 直接原样输出 `clamp(hdr, 0, 1)` 绕过色彩处理。
Linux/Windows 同一机位对比 + 与解析地面平面 `ld·P` 比对：

- Linux 上下半屏 `cur` 与解析值差 ≤1e-4 m。
- Windows 远三角 (v0,v2,v3) 与解析一致，但近三角 (v0,v1,v2) 的 `cur` 系统偏 **−0.0177 m**
  （std 2.4 mm）；例 (1150,450)：解析 −1.3807 / Linux −1.3808 / Win −1.3991。
- 分界线正是地面 quad 剖分对角线 `x=−z`（theta=45° 时投影成屏幕 y=360 水平线），
  不是屏幕分块、不是资源问题。

### 3.4 根因

GPU 光栅化前会把顶点屏幕坐标量化到亚像素格（典型 1/256 px）。6000 m 地面三角形
在屏幕上跨几百 px；1 个 subpixel 吸附步进 ≈ `6000 / 500 / 256 ≈ 0.047 m` 世界坐标。
相机微动 → 顶点 snap 相位跳格 → 插值出的 `vWorldPos`（以及由它推的 `cur`）离散跳
0/2/4 cm…。只有误差超过 `eps`（1 cm）的相位才翻转阴影比较 → 偶发闪烁；这是
**signed（方向固定）** 偏置，加大 eps 只会让影子更偏/更淡，不能修正错位。
Linux(llvmpipe) 的亚像素/插值实现不同，所以同机位精确。

### 3.5 修法与验证

- 把地面 `MakeGroundQuad` 从 2 个三角形改为 **16×16 细分网格**（单三角 375 m，
  289 verts / 512 tris）。
- 验证（同机位、同 debug 编码、ground casts_shadow=true）：Windows vs Linux
  下半屏 `cur` mean diff −2e-6 m、std 2.8e-5 m、max **0.3 mm**（原 −17.7 mm）；
  (1150,450) Win = −1.3808（解析 −1.3807）；shadow factor 99.2% 像素逐值相同，
  半屏错位/硬边消失。

### 3.6 通用教训

1. 大跨度网格（顶点世界坐标 x/z 达 km 级）上，**插值出的世界坐标不是解析值**；
   把 `vWorldPos` 当精确几何位置去做敏感深度比较（CSM / 阴影）会放大插值误差。
2. 深度的「误差」至少有两种：无符号、小而散的（可用 eps 兜）和 signed、随
   subpixel 相位跳变（必须从数据源修：细分、相对坐标、或 VS 传同口径量）。
3. 不要用「加大容差」去掩盖一切；它会把真阴影一起抹平（peter-pan），并且对 signed
   bias 方向相反。
4. 排查时要 dump 中间量（如把 `cur` 编码进 PNG）再猜，不要只对比最终图像。

## 4. PCF 2×2 compare-then-filter + per-draw 容差增益

### 4.1 采样：对 visibility 做双线性（而不是对深度插值）

- `pcfTapShadow`（object3d / instanced / skeleton 三份 PBR FS 同步）：每个 tap 的连续纹素坐标
  `p = pos + offset`，取包围它的 2×2 texel 四角；每角各自按自己的纹素中心做 receiver-plane
  深度外推（`cur_i = cur + dot(center_i - pos, slope)`）+ 二值比较，再按 `u = p - 0.5` 的
  小数权重双线性加权。默认仍黄金角螺旋 12 tap / R=2（每 tap 4 次 texelFetch）。
- 为什么不能回到 `GL_LINEAR` 采深度：深度在遮挡边界不连续，双线性会把哨兵（1e16/1e5）
  混进邻域并插出不存在的中间深度 → 亮缝/漏光；对 comparison 结果双线性才是硬件
  shadow sampler 的语义，能把「1 个阴影纹素的硬边」变成跨 1 纹素宽的平滑过渡。
- 阴影图存储保持 RGBA32F（`GL_NEAREST`）；没有做 2×2 邻域预存 pack 性能优化。

### 4.2 容差增益：帧级 × per-draw（默认均 1.0）

- `ShadowConfig` 之外，`Object3DCommand` / `InstancedObjectCommand` /
  `SkinnedMeshCommand` 新增 `shadow_depth_tol_gain`（默认 1.0）；`RenderCommandList::
  shadow_depth_tol_gain` 作为帧级全局倍率，最终
  `eps = JpovShadowDepthCompareEps(...) × frame_gain × draw_gain`。
- 三个 `DrawObject3D` / `DrawInstancedObject` / `DrawMeshWithSkeleton` 末尾有可选参数
  `shadow_depth_tol_gain = 1.0f`；三大 PBR renderer 在 `glUseProgram` 后逐 draw 上传
  `uShadowDepthTolGain`。
- 语义：调大 → 更少 self-shadow acne，但影子边缘更易收缩/peter-pan；调小反之。
  实测 `human_skeleton_gold_t_rest` 的蓝人体表：帧级 gain 1→2 改善最明显，2→3 次级，
  3–5 基本饱和（4/5 已基本看不到脏影子）。只乘容差，不动 PCF 核 / receiver-plane bias。

### 4.3 验收与 gold

- 66 张实心 pass 相关 gold 已按「main 源码实际渲染（旧 GL_LINEAR+旧 bias）vs 本 PR 源码渲染」
  做 7 批对照，人工验收通过（见 `output/csm_gold_review/`）；随后重出受影响 gold。
- `ShadowDepthTolGain` 默认 1.0；csm viewer 面板提供帧级「深度容差增益 ×」（0–100）与
  per-draw「蓝人容差增益 ×」（1–8，只作用于蒙皮蓝人）滑条。

### 4.4 仍未做（后续）

- 统一 `CsmSingleTap` 旧路径（fog / strip / water 仍是单 tap + 旧 bias + 径向 dist）——
  独立 TODO（非本 PR）。
- 级联剔除性能优化（每帧 N 级全场景重画）——已由 CSM V2 Part 2 完成（见
  `jpov_csm_v2_design.md` Part 2）；v1 默认链路（`use_csm_v2=false`）仍未做，待 V2 切默认。
- 2×2 邻域预存 pack（把每像素 2×2 邻域写进 RGBA，省 4× TF）——暂不做。
