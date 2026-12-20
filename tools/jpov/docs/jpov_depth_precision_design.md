# JPOV 深度精度升级（Reversed-Z + D32F + MRT#1）· 设计

> 日期：2026-12-18 ｜ 状态：**已实现**（2026-12-19/20，`feature/20261219-jpov-reversed-z`）｜ 决策人：Danis
>
> 关联：`src/renderer.cc`（HDR FBO / MRT#1 / 深度缓冲）、`src/ao/ao_shader.h`、
> `src/ssr/*`、`src/water/*`、`src/fog/fog_composite_renderer.*`、`src/particles/*`、
> `src/strip/*`、`src/object3d/object3d_renderer.h`、`src/instanced/instanced_object_renderer.h`、
> `src/skeleton/skeleton_renderer.h`、`src/primitives3d/primitives3d_renderer.h`。
>
> 本 PR 只做两件事：**本文档** + `ao_shader.h` 的 `radiusPx < 4` 临时遮丑。

## 0. 一句话

JPOV 的“场景深度”目前是**标准投影下的非线性 NDC 深度**（`gl_FragCoord.z`，R32F 纹理存），
在近 0.05 / 远 12000 m 下远场精度只有 **0.1–0.5 m/ulp**，且 NVIDIA / llvmpipe 的插值舍入
差 3–6 ulp 就能造成 **0.25–1.13 m** 的视深差异。本文档定义升级为
**reversed-Z 投影 + `GL_DEPTH_COMPONENT32F` 深度缓冲 + MRT#1 R32F 存 reversed-z**，
把远场精度提到 **亚毫米** 并消除跨 GPU 差异。

## 1. 问题与实锤（2026-12-18）

现象：csm viewer（`R=900, phi=2.0°, theta=-106.875°`，fov 60，near 0.05 / far 12000）
红框内地面在 Windows NVIDIA 上有噪点/暗斑，Linux llvmpipe 没有；`radiusPx<1` 在
Linux 上够、Windows 要到 `<2~4` 才能藏住。

两边各跑一次 depth dump（`depth_dump_glz_f32.bin`，MRT#1 原始 R32F 值）逐 float 比对：

- 非天空 485,150 px 中 **476,414 px 不同**（几乎整片地面）；天空相同。
- 差值本身很小：红框内 1.8e-7~3.6e-7，**3–6 个 float32 ulp**（平均 4.4 ulp）。
- 但换算成线性视深（红框视深 192–527 m）：
  - **Windows 比 Linux 浅 0.25–1.13 m，平均 −0.456 m**；
  - 全图平均 −0.29 m，远端（接近地平线）最大 −24.9 m。
- 规律：Windows 同一行 `glz` 跨 x 恒定，Linux 随 x 微变 → 光栅化器对 `gl_FragCoord.z`
  的插值/舍入精度不同（同 API、同 shader，不是分支差异）。
- GTAO 半径恰为 **1.0 m**，与这 0.25–1.13 m 的深度差同量级 ⇒
  `dist <= uRadius`、`NormalAt` 的 ±1px 深度差、`cosH` 比较在两 GPU 上翻面 → AO 0.979 vs 1.0。

根因不是 AO 算法，而是**深度场的数值格式/精度**：标准投影的 NDC 深度在远场几乎是 1.0，
float32 在这个 binade 的 ulp 换算成世界距离就是 0.1–0.5 m。**调 `radiusPx` 阈值只是
把出问题的像素段跳过，不能修精度。**

## 2. 现状盘点

| 对象 | 现在 | 备注 |
|---|---|---|
| `scene_depth_tex_hdr_`（MRT#1） | `GL_R32F` 颜色纹理，写 `gl_FragCoord.z` | AO / SSR / 水 / 雾 / 软粒子 / 深度可视化读它 |
| `depth_tex_hdr_`（HDR FBO 深度附件） | `GL_DEPTH_COMPONENT24` | 深度测试；SSR attr pass 复用 |
| 主 FBO `depth_tex_` / pick / highlight 等 | `GL_DEPTH_COMPONENT24` | LDR 深度测试 / pick |
| 阴影 CSM | 正交投影 + RGBA32F 颜色存光空间 ndc.z | **独立**，本次可不跟着反向（见 §6） |

标准投影下：
```
ndc_z = (f+n)/(f-n) - 2fn / ((f-n) z)        // d = ndc_z*0.5+0.5 → ≈ 1 - near/z
```
z=300 m：d≈0.99983，float32 ulp=5.96e-8 ⇒ **Δz≈0.1 m/ulp**；
z=600 m ⇒ Δz≈0.43 m/ulp；再加上驱动插值差 3–6 ulp，就是实测 0.25–1.13 m。

## 3. 目标方案

### 3.1 投影：Reversed-Z（near→1，far→0）

- 投影矩阵翻转深度映射：near 映射到 NDC **+1**，far 映射到 **−1**（窗口深度 near=1, far=0）。
- 深度状态配套：
  - `glClearDepth(0.0)` / MRT#1 清 **0.0**（背景 = 远 = 0）；
  - `glDepthFunc(GL_GREATER)`；
  - Sky/背景 shader 的 `FragSceneDepth` 写 **0.0**（原 1.0）；
  - 各 shader 的“背景深度 sentinel”从 `>=0.99999` 改为 `<= 1e-6`（或 `== 0`）。
- 公式（有限 far；与现相机 near/far 不变量兼容）：
  - `d = (1 - ndc_std)/2`（reversed window depth）
  - 线性视深：`z = n*f / (d*(f-n) + n)`
    - 校验：d=1 → z=n；d=0 → z=f。
  - 无限远变体（f→∞）`z = n/d` 可作为后续优化；本设计保留有限 far，公式统一。

### 3.2 深度缓冲：D32F

- `depth_tex_hdr_`（及主 FBO / SSR attr pass 复用的深度）改 `GL_DEPTH_COMPONENT32F`
  （`GL_DEPTH_COMPONENT, GL_FLOAT`），不再用 24-bit 定点。
- 目的：深度测试 / early-Z 同样受益于 reversed-Z，并避免 24-bit 定点深度在近平面附近浪费精度。
- `GL_DEPTH_COMPONENT24` 的旧 FBO 逐个核对（主 FBO、pick、highlight、shadow 等，见 §6）。

### 3.3 MRT#1（`scene_depth_tex_hdr_`）

- 仍是 **R32F** 颜色纹理、由 PBR/sky shader 写 `gl_FragCoord.z`；但投影已 reversed，
  所以写入值 `z_rev ≈ near/z`（不是再手动 `1-d`）。
- 精度：z=300 m 时 `z_rev≈1.7e-4`，float32 ulp≈1.4e-11 ⇒ **Δz≈z·2⁻²³≈0.035 mm**；
  z=1000 m ⇒ ≈0.12 mm。驱动间 3–6 ulp 差换算后 <0.2 mm，**远小于 1 m AO 半径**。
- 为什么不能“标准投影下存 1/z”：
  - `gl_FragCoord.z` 在标准投影下已在 ~0.99983 处量化（ulp=0.1 m@300m），
    先量化再取倒数/`1-d` 会有灾难性抵消，救不了；
  - 必须在**光栅化投影**阶段就产生小数值（reversed-Z），或在 shader 用世界/视空间位置
    算 `viewZ` 再写 `1/viewZ`（备选方案 B，见 §7）。

## 4. 消费方清单（都要改口径）

MRT#1 / 深度纹理消费者（由 `grep scene_depth_tex_hdr_ / depth_tex_hdr_ / gl_FragCoord.z` 列出）：

1. **写 MRT#1 的 shader**：
   - `object3d/object3d_renderer.h`、`instanced/instanced_object_renderer.h`、
     `skeleton/skeleton_renderer.h`、`primitives3d/primitives3d_renderer.h`：`FragSceneDepth = gl_FragCoord.z`
     （值自动变 reversed；不用改表达式）。
   - `skydome/sky_renderer.h`：`FragSceneDepth = 1.0` → **0.0**。
   - `renderer.cc` HDR FBO 的 MRT#1 清值：`1.0` → **0.0**。
2. **AO**（`src/ao/ao_shader.h`）：
   - GTAO / upsample / blur 的 `LinearDepth(d)`：换 reversed 公式 `n*f/(d*(f-n)+n)`；
   - `kBgDepth` 判据：`d >= 0.99999` → `d <= 1e-6`（背景 = 0）；
   - `WAt` 用 `1/z`，z 正值语义不变；`ReconstructNormal` 方向不变；
   - 完成后删掉 `radiusPx < 4` 遮丑阈值。
3. **SSR**：`src/ssr/`（`ssr_math.h` 的窗口深度→视距、`ssr_chain.cc`、`ssr_opaque_reflection.*`、
   `ssr_composite.*`、`ssr_v3/*`）——所有线性化/sentinel 改 reversed；SSR attr pass 深度附件改 D32F。
4. **水 / 折射**：`water_skin_shader.h`、`water_skin_v2_shader.h`、`water_skin_renderer.cc`、
   `water_skin_v2_renderer.cc`、`water_refraction_warp*.cc`、水皮 SSR 相关。
5. **软粒子 / 条带软深度**：`particles/particle_renderer.*`、`strip/strip_renderer.*`
   （`ZView(gl_FragCoord.z)` 与 scene_depth 采样）。
6. **雾合成**：`fog/fog_composite_renderer.*` 的深度比较/线性化。
7. **Tonemap 深度可视化**：`renderer.cc` 里 `uVisualizeSceneDepth` 的 `LinearDepth` 公式。
8. **其它深度 FBO / 深度测试状态**：主 FBO `depth_tex_`（`DEPTH_COMPONENT24`）、
   `fbo_3d_`、pick/highlight FBO 的深度附件、`glDepthFunc` 全局设置点、`glClear` 深度清值、
   `glPolygonOffset`（若反向后符号/单位需核对）。
9. **阴影 CSM**：自带正交投影与 RGBA32F 光空间深度（`DrawShadowPass`、`csm_shadow_glsl.h`），
   不依赖相机投影；本次可不动（若要统一，另立小项）。
10. **测试 / gold**：深度相关 gold（SSR/水皮/雾/软粒子/AO/物体 gold）需重跑；
    若有字节级 gold 且边缘深度有 1LSB 变化，按既有做法更新或显式锁旧路径。

## 5. 分步落地建议

- **Step 1（核心，先可跑）**：集中投影矩阵构建处翻深度符号；HDR FBO `depth_tex_hdr_` 改 D32F、
  `glDepthFunc(GL_GREATER)`、清深度 0、MRT#1 清 0、sky 写 0；AO 的 `LinearDepth/kBgDepth` 改 reversed。
  此时先让 csm viewer 能出正确画面（AO 正确，无远场暗斑）。
- **Step 2（消费者）**：按 §4 顺序改 SSR → 水/折射 → 粒子/条带 → 雾 → 深度可视化 → 其它 FBO；
  每改一处跑对应 gold/截图对照。
- **Step 3（收尾）**：删 `radiusPx < 4` 遮丑；跑全量 tests + gold；Windows/Linux 各跑
  depth dump 对比验收（§6）；更新 known_issue / user docs。

## 6. 验收标准

1. **depth dump 跨 GPU**（同机位 22:19 那两份）：红框内 `glz` 差 ≤1–2 ulp；换算线性视深差
   **< 0.01 m**（目标 <0.001 m），且不再出现整行恒定 vs 随 x 变化的插值差异模式。
2. **AO 红框**：Windows/Linux 的 AO 原值/变暗量一致（差 ≤0.5 LSB）；`GTAO 开/关` 在
   radiusPx 1–4 区间不再出现暗斑；删除 `radiusPx<4` 后仍干净。
3. **画质回归**：既有 screenshots/gold 除深度边缘 1 LSB 级别外无可见变化；SSR/水皮/雾/软粒子/
   pick/highlight 全部回归通过；sky/背景深度可视化正常。
4. 深度测试精度：远距离斜平面 z-fighting 改善（可用深景 demo 目视）；无 early-Z/裁剪异常。

## 7. 备选方案与取舍

- **方案 B：直接存线性视深 / 1/z（标准投影不变）**：在 PBR shader 用世界坐标差算
  `viewZ = dot(worldPos-camPos, camForward)`，写 `1/viewZ` 到 R32F。
  - 好处：不动投影与深度测试、改动集中在 MRT#1 写入与消费者；
  - 代价：`gl_FragCoord.z` 深度测试本身仍用标准 D24（z-fighting 不改善）；其它直接依赖
    `gl_FragCoord.z` 的 shader（particles/strip 的 `ZView`）要另改；不如 reversed-Z 统一。
- **方案 A（本设计）：Reversed-Z + D32F + MRT#1 R32F**：业界标准、同时提升深度测试与
  采样深度精度；代价是投影/深度状态/所有消费者要一次改齐。
- 不建议：仅在 shader 里 `1 - gl_FragCoord.z` 或 `1/gl_FragCoord.z`（抵消误差保留旧精度）。

## 8. 风险 / 待定

- `glDepthFunc(GL_GREATER)` / 清深度 0 / polygon offset 符号：逐 pass 核对，漏改会整屏遮挡错误。
- 背景 sentinel：AO/SSR/水/雾里散落的 `0.99999`、`1.0` 判据必须全部搜出来（grep 清单见 §4）。
- `far=12000` 有限远公式 vs 无限远投影：先保持有限 far 便于兼容；无限远作为后续优化。
- SSR V3 有自己的深度链（`ssr_v3/`），确认是否复用 MRT#1 或自建 depth（§4 待逐文件核对）。
- 阴影 CSM 是否也要 reversed 可另议（正交深度分布与透视不同，价值/风险另评）。
- 性能：reversed-Z 本身零成本；D32F 带宽略增（24→32 bit depth）。

---
**临时措施**：本 PR 把 GTAO 的远场早退从 `radiusPx < 2` 提到 `< 4`（覆盖 csm viewer
1.66–3.25 px 的残留区间），仅用于发版前遮丑；本设计落地后删除该阈值。

---

**落地记录（2026-12-19/20）**：已按本文实施 reversed-Z 投影 + D32F + MRT#1 口径统一
（投影/深度状态/各消费者/测试），并把上面的 `radiusPx < 4` 遮丑阈值恢复为 `< 1.0`。
深度附件：HDR/3D 深度纹理 + SSR attr pass（复用 HDR 深度）+ pick FBO 的深度 renderbuffer 均为 D32F；
仅阴影 CSM 的深度 renderbuffer 仍为 D24（正交投影，不在本次范围）。
