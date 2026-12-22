# JPOV CSM 精度与深度误差设计（Part 1）

> 2026-12-21。范围：
> 1. CSM 两处 P0（NEAREST/有限哨兵 + 逐 tap 接收面深度外推 bias）；
> 2. 深度误差系统（`src/depth_error.h` 唯一真值源 + GTAO/CSM 消费端）；
> 3. 地面网格细分 + 深度容差增益滑条 + 巨大三角形 `vWorldPos` 插值误差教训。
>
> 相关：`jpov_depth_precision_design.md`（reversed-Z / D32F / MRT#1，PR #323）。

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

## 4. Part 2（明天）

- 统一 `CsmSingleTap` 旧路径（fog / strip / water 仍是 `texture()` 单 tap + 旧 bias + 径向 dist）。
- 全套 gold 受本 PR 影响的重出与检查（object3d / ssr / strip / vegetation 等）。
- 近景蓝人块状自阴影 / 凹角曲面 bias 栈 / 跨 GPU 常数再标定 / known_issue §1.1、§1.2 复验。


## 5. Part 2 已实现：实心阴影的屏幕空间遮丑（2026-12-22）

背景：NEAREST + 真 PCF 之后，阴影边界露出阴影图纹素网格的台阶/脏边。实心 PBR 链路
改成「光照分层 + 遮蔽标量后处理模糊」：PCF/采样逻辑完全不动。

### 5.1 实心 pass 的 5 个 MRT 输出

| 附件 | 格式 | 内容 |
|---|---|---|
| 0 | RGBA16F | other = 点光 + 环境镜面×材质AO + 自发光 |
| 1 | R32F | 场景深度 `gl_FragCoord.z`（不变） |
| 2 | RGBA16F | ambient（不变，仍含材质AO） |
| 3 | RGBA16F | **sun_unshadowed** = 太阳直射 diffuse+specular（**不乘 shadow**） |
| 4 | R16F | **csm_shadow** 标量（1=受照；clear/无太阳/NdotL<=0 恒 1） |

- `object3d` / `instanced` / `skeleton` 三份 PBR FS 同步拆分：太阳项单独攒到
  `sun_diffuse/sun_specular`，点光源仍走 `total_*`；`FragSun`/`FragShadow` 只写对应层。
- `sky` / `primitives3d` 也声明并写 `FragSun=0` / `FragShadow=1`，避免 5 附件下
  MRT 输出未定义。
- **不能把 shadow 塞进 sun 附件的 alpha**：3D pass 全局开着
  `GL_SRC_ALPHA/ONE_MINUS_SRC_ALPHA` 混合，现有附件全靠 alpha=1 才等价覆盖。
- 帧首显式 `glDrawBuffers(5)` 恢复完整 MRT（帧尾雾/合成会把 fbo_hdr_ 的 draw
  buffers 收窄并跨帧保留；不恢复会让下一帧的 2..4 层写不进去——修复后 csm viewer
  的 02 蓝人机位（紧跟水皮帧）才正常）。

### 5.2 后处理：同面双边模糊 + 三色合成（`src/shadow_blur/`）

- `ShadowBlurRenderer`：对 MRT#4 的遮蔽标量做可分离 5-tap 同面双边（H→V，迭代 N 遍；
  开关/遍数 = `RenderCommandList::shadow_blur`，默认 `enabled=true, iterations=3`）。
  同面判定直接复用 GTAO 降噪口径：`w=1/z` 仿射预测残差 + 法线夹角软权 + 跨深度壁垒
  硬拒；背景不参与模糊。模糊只作用于遮蔽标量，不动光照颜色。
- 合成从 `AoRenderer` 拆出成常驻的 `lighting_composite` pass（AO 只管算 AO）：
  `final = other + ambient×AO + sun_unshadowed×blurredShadow`；AO 关闭时 `uHasAo=0`。
  管线位置不变：不透明 3D 之后、SSR 之前（SSR 反射到的场景颜色自带 AO/阴影）。
- 读 FBO 附件又写回附件0 的反馈环：沿用 bgcopy 方案，附件 0/2/3/4 一起 blit 到
  bgcopy 四张副本后再合成。
- `AoRenderer` 接口 `Render(inputs, dst_fbo)` → `ComputeAo(inputs) returns AO 纹理`，
  删除 `kAoCompositeFs`。

### 5.3 验收

- csm viewer 面板新增「阴影遮丑（同面模糊）」开关与「遮丑模糊遍数」滑条（1..6，默认 3），
  可直接 A/B 不同程度。
- 关闭遮丑（enabled=false）与 Part1 基线逐像素基本一致（非水皮帧 mean ≤0.011、
  max ≤1/255；水皮后接的蓝人机位因修复上述 draw buffers 残留 bug 而恢复正确）。
- 全套受影响 gold 重出（见 PR）。
