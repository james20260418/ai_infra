# JPOV CSM V2 — 独立阴影实现（Part 1：基本结构）

2026-12-23。**Part 1 = 结构**（新布局/新参数/新采样/两条链路共存）；**Part 2 = 逐级联剔除**
（draw-call 优化）单独做。

## 1. 思路：隔离

旧 CSM（`ShadowConfig` / `DrawShadowPass` / `csm_shadow_glsl.h`）原样保留；CSM V2 是
**新类、新配置、新 GLSL chunk、新纹理布局**，不依赖旧类/旧链路。两者由
`RenderCommandList::use_csm_v2` 每帧二选一：

- `use_csm_v2 == false`（默认）⇒ 旧链路，零回归；
- `use_csm_v2 == true` ⇒ V2 生效，旧 shadow pass 整条旁路。

过渡期消费端 shader 同时含两套采样（`uUseCsmV2` uniform 选路），切完可整体删旧的。

## 2. 参数（4 个）

```cpp
struct CsmV2Config {              // interface/csm_v2.h
    float first_distance = 24.0f; // 首级远端 = 整套阶梯的距离缩放因子
    int   cascade_count  = 4;     // 1..8
    int   resolution     = 2048;  // 每级纹素边长；RGBA32F 通道打包
    float fade_fraction  = 0.1f;  // 最后这一比例的距离上淡出；fade_start = far·(1−f)
};
```

写死（不暴露）：级联带宽增长倍率 `q = 3`（`far_i = first_distance·3^i`）、
级联间混合带宽 `0.2`、PCF 核（12 点黄金角螺旋 R=2 纹素，2×2 compare-then-filter）、
receiver-plane bias + `depth_error.h` 的 eps、无遮挡哨兵 `1e5`。

语义（调参手册）：

- **cascade_count ↑**：外扩一档（最远 ×3），各级清晰度不变；代价 +1 趟 shadow pass。
- **resolution ↑**：范围不变，所有级联一起变细（屏足迹 px ∝ 1/res）。
- **first_distance ↑**：整套阶梯在距离轴上整体缩放（最远与纹素世界尺寸同比放大；
  同一距离处屏幕 px 同比例变粗）。
- **fade_fraction**：末段淡出占比（0,1]，0 非法。

推导量：`far = first_distance·3^(cascade_count−1)`、`fade_end = far`、`fade_start = far·(1−f)`。

默认 4 级 / 首级 24 m ⇒ 覆盖 **0–648 m**（要 2000 m 用 N=5 → 1944 m）。

## 3. 纹理布局（槽位 2）

- 每级联一张 `resolution²` **RGBA32F**，**4 个级联塞进同一张纹理的 R/G/B/A 通道**
  （map0 = 级联 0..3，map1 = 级联 4..7）。so cascade_count ≤ 8。
- 级联数 ≤4 只用 map0（一张纹理）；5..8 两张。**纹理单元固定 2 个**
  （`kTexUnitCsmV2Map0/1 = 7/8`，复用旧 shadow map 的前两个槽，v1/v2 每帧二选一故不冲突）。
- 显存：4 级/2048 ⇒ 1×2048²×16B = **67 MB**（旧 viewer 配置 290 MB、旧默认 120 MB）。
- 渲染：一张纹理一个 FBO + 一个深度 renderbuffer；每帧 BeginFrame 清空整张
  （颜色 = 哨兵 1e5），逐级联 `glColorMask` 只放行目标通道 + 清深度后画 caster。
  caster 的 FS 把深度写进 **vec4 四通道**（`FragColor = vec4(vShadowDepth)`），掩码
  只放行目标通道时正好落进目标通道。

### 踩坑记录（实现时真踩到的）

1. **FS 只写 `.r`**：mask 放行 G 通道时写进去的是 vec4.g = 0 → 级联 1.. 全是 0 深度。
   修：FS 写 `vec4(vShadowDepth)`（v1 只读 .r，不回归）。
2. **GL_BLEND 没关**：`Render()` 入口开着 `SRC_ALPHA/ONE_MINUS_SRC_ALPHA`；FS 的 alpha
   不再是 1 时深度被当 alpha 混掉（读到 -1e6 级垃圾）。修：两套 shadow pass 都
   `glDisable(GL_BLEND)`（V2 由 push/pop 自动恢复；旧 pass 显式恢复）。
3. **textureGather 分量顺序**：GLSL 4.00 规定返回 `(T_i0_j1, T_i1_j1, T_i1_j0, T_i0_j0)`；
   翻回 `(d00,d10,d01,d11)` 要 `.wzxy`。错成 `.wzyx` 时会在有深度梯度的面上出现
   **棋盘格 acne**。
4. **GLSL 330 只有 2 参 textureGather**（不能选通道，只能取 .r）——选通道版要 4.00。
   处理：三份 PBR 片元的 `#version` 头**运行期决定**（`shader_manager.cc` 的
   `PbrShaderVersionDirective()`：`glGetString(GL_VERSION)` 主版本 >=4 → `#version 400 core`
   → 走 textureGather；否则 `#version 330 core` → chunk 的 `#if __VERSION__ >= 400` 自动
   回退 4×texelFetch，两条路已验逐像素相等）。**发版产物自带两条路，3.3 驱动照常跑**，
   不牺牲兼容性。fog/strip/water 固定 330（只走单次采样）。

## 4. 类与文件

- `interface/csm_v2.h` — `CsmV2Config` + `CsmV2ShadowData`（消费端只读快照，POD）。
- `src/csm_v2/csm_v2.{h,cc}` — `CsmV2`：资源/矩阵/通道状态；`UploadCsmV2ShadowUniforms()`。
  API：`BeginFrame(cfg, camera, sun)` 算各级联 VP/depth_vp/texel 并清通道；
  `BeginCascade(c)` 绑 FBO+通道掩码+viewport 清深度设状态；`EndFrame()` 恢复状态。
  级联几何数学（视锥切片包围球 + texel snapping）在本文件内私有实现
  （从旧路径抄来后独立持有，避免两边漂移相互拖累）。
- `src/csm_v2/csm_v2_shadow_glsl.h` — 三段 GLSL：
  `kCsmV2CommonGlsl`（uniform + 通道掩码 + `csm2Gather4`：≥400 用 textureGather，
  <400 回退 4×texelFetch，两者已验逐位等价）、`kCsmV2PcfGlsl`（PBR：12 tap PCF +
  级联混合 + fade，入口 `Csm2ShadowPcf`）、`kCsmV2SingleTapGlsl`（fog/strip/water：
  入口 `Csm2ShadowOneTap`，偏置口径与旧 `CsmTap` 相同）。
- `Renderer`：`csm_v2_`（懒建）+ `csm_v2_data_`（本帧快照，valid=false ⇒ 消费端走旧路）；
  `DrawShadowPassV2()` 与 `DrawShadowPass()` 二选一。
- 消费端：三份 PBR FS（object3d/instanced/skeleton）在 `computeSunShadow` 顶部
  `if (uUseCsmV2 != 0) return Csm2ShadowPcf(...)`；fog/strip/water 各自单次采样处同款分支；
  三份 UploadSunData + fog/strip/water 的 CSM 上传处统一走 `UploadCsmV2ShadowUniforms`
  （`data == nullptr` ⇒ 只写 `uUseCsmV2=0`）。
- csm viewer：面板 checkbox「CSM V2」切换 + 滑条「V2 级联数 N」「V2 首级距离 m」；
  headless `--csm-v2` + `--csm-v2-n N` + `--csm-v2-first X`。

## 5. 本 PR 不做（Part 2 / 后续）

- 逐级联 culling（每物体 2~3 draw call）、纹素尺寸 culling、uniform/state 缓存 → **Part 2**。
- 硬件 compare sampler（sampler2DShadow，受 llvmpipe depth 纹理采样坑限制）。
- PCF 循环不变量上提（`pos/size/eps` 等）；`uShadowDepthVP` → 点积形式。
- fog/strip/water 与 PBR 的级联混合宽度一致性：V2 里 PBR 用混合带 0.2，单次采样端
  无混合（与旧口径一致，原样保留）。
