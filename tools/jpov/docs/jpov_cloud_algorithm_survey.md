# 云渲染：成熟算法与可复用资产调研

> 2026-12-11。目的：不自己造轮子，先看工业界/学术界已经跑通的东西能不能直接拿来用。
> 结论按「JPOV 能不能吃」排序，不按论文名气排序。

---

## 0. 结论先行

1. **算法本身没有秘密，工业界收敛到同一套**：Perlin-Worley 噪声密度 + 半分辨率 ray march +
   Beer-Lambert/Hillaire 解析积分 + Wrenninge 多散射倍频。差别只在于「云的表示」：
   2.5D 垂直剖面 / 2.5D 包络 / 体素 NVDF / 粒子 + 预计算光照。
2. **上一轮 400–700 ms 不是算法贵，是口径贵**：全分辨率 × 每步现算 fbm × 大步数。
   同样的算法按工业界口径（半/四分之一分辨率 + 烘焙 3D 噪声纹理 + 16~24 步）在 llvmpipe 上
   估算只要 **20–60 ms**。这条要先验证，因为它决定了「值不值得做」。
3. **可以直接拿的**：
   - 官方 Nubis 128³ Perlin-Worley 噪声切片（已烘焙成 TGA，128 张，可直接做 `sampler3D`）；
   - 4 个 MIT 许可的 C++/OpenGL 实现（结构、shader、调试装置可抄，但都依赖 TAA，不能直接搬成品）；
   - Nubis 2.5D 垂直剖面（**0.54 MB** 内存）与 Frostbite 16-sample 两套完整参数化配方。
4. **不要碰**：Nubis³ 体素 + SDF（25 MB 数据 + 离线建模流水线）、任何以 temporal upscaling
   为前提的方案（JPOV gold 图是单帧确定性的）。

---

## 1. JPOV 的硬约束（决定了哪些方案能落地）

| 约束 | 现状 | 影响 |
|---|---|---|
| GL 版本 | GL 3.3 core / GLSL 330（`#version 330` ×35 处） | 无 compute、无 SSBO；`sampler3D` 可用 |
| 3D 纹理 | 目前**没有**任何 `GL_TEXTURE_3D`（只有 legacy 的 2D array） | 要新增一条纹理路径（约 50 行） |
| 帧语义 | 截图/gold 是**单帧确定性**，不能靠 TAA 累积 | 所有「半分辨率 + 重投影」demo 的成品质量不可用 |
| 渲染器 | llvmpipe（软件光栅） | 成本 ≈ 像素数 × 步数，fill/采样是唯一杠杆 |
| 预算 | 现有 demo 39–75 ms；water 230 ms 已超预算 | 云 pass 目标 ≤ 40 ms（可让步到 60） |

**关键推论**：单帧 + 无 TAA ⇒ 必须靠「低分辨率 march + 空间重构（jitter + 边缘感知模糊）」，
而不是时间累积。这恰好也是 Frostbite 论文之外所有 demo 最弱的一环，需要自己补 20 行。

---

## 2. 成本拆账（为什么之前那么慢）

llvmpipe 单位成本可以从一个公开实测反推（仓库 `harkawataryan/Volumetric-Cloud-Renderer`，
C++17 + GL4.5 + 无头 EGL + llvmpipe，README 的 bench 表）：

```
640×360 全分辨率, 128 步 → cloud pass 233 ms
640×360 全分辨率,  64 步 → 128 ms
   ⇒ ≈ 7.9 ns /(pixel·step)，且该 pass 已含多散射光照
```

外推到 1280×720（921,600 px）：

| march 分辨率 | 16 步 | 32 步 | 64 步 | 128 步 |
|---|---|---|---|---|
| 全分辨率 1280×720 | 116 ms | 233 ms | 466 ms | 932 ms |
| **半分辨率 640×360** | **29 ms** | **58 ms** | 116 ms | 233 ms |
| **四分之一 320×180** | **7 ms** | **15 ms** | 29 ms | 58 ms |

> 注：该仓库在 2026-12-11 核对时已 404（作者删库），数字只作为「每步多少钱」的标尺使用，
> 不当作可直接引用的产品数据。

对照工业界：Frostbite 主视图**半分辨率 + 16 samples/pass + N=2 多散射**，Xbox One 720p 0.91 ms；
Nubis 在 PS4 上整层天空 1.2–2 ms。**没有人用 128 步全分辨率出货。**

我们之前的 400–700 ms 必然是：全分辨率 × 每像素现算多倍频 3D fbm（一次采样几十条指令）×
大步数。换成「烘焙 3D 纹理 1 次采样 + 24 步 + 半分辨率」，理论下降 **10–20×**。

---

## 3. 六条路线对照

| # | 路线 | 代表 | 云表示 / 内存 | 典型成本 | 单帧可用？ | 许可/代码 | 适配 JPOV |
|---|---|---|---|---|---|---|---|
| A | **Nubis 2.5D 垂直剖面** | Schneider 2015/2017 | 2D weather + profile LUT，**0.54 MB** | PS4 ~1–2 ms 全天空 | ✅ 不依赖 TAA | 论文 + 官方噪声资产 | ★★★★★ 只做天空云时最优 |
| B | **Frostbite 16-sample** | Hillaire 2016 / Högfeldt 2016 硕士论文 | weather 1024² + shape 128×32×128 + detail 32³，**13.5 MB** | XB1 720p 半分辨率 0.91 ms | ✅（论文版不用 TAA，可选 EMA） | 论文 + 完整论文级实现描述 | ★★★★★ 最小可跑通 |
| C | **Nubis³ 体素 NVDF + SDF** | Schneider 2023 | 512×512×64 NVDF 16.8 MB + SDF | 1080p 无时域上采样可跑 | ✅ | 官方 pack 含 `VoxelCloudSampler.cg` | ★★ 数据/工具链过重 |
| D | **Yusov 粒子 + 预计算光照 LUT** | Yusov HPG 2014 | 单参考粒子 + LUT | GTX680 1080p 5.5–15.5 ms；Iris 720p 16–36 ms | ✅ 无 march | 论文（无代码） | ★★★☆ 补我们上一轮的三个缺口 |
| E | **billboard / impostor 环** | Harris 2001、Wang 2003（MSFS） | 8 向 impostor | 733 MHz 上 10 ms | ✅ | 论文（无代码） | ★★ 云体积感差，适合远景 |
| F | **structured volume sampling** | Bowles 2015（`huwb/volsample`） | 采样点钉在体积里 | 与步数同阶 | ✅ | **MIT**，Unity 工程 | ★★ 只借「1/z 分布 + 钉采样」思想 |

### A. Nubis 2.5D 垂直剖面 —— 首选（天空云）

管线只有三步，全部可离线烘焙：

```
weatherMap(2D) → profile = verticalProfile(bottomType, topType, heightFraction) × coverage
                → up-rez：用 3D 噪声侵蚀 profile（这一步决定"棉絮感"）
                → 沿视线在 [minH, maxH] 板层内 march，每步只查 1 次 3D 噪声
```

- 为什么适合 JPOV：demo 里的云**永远够不到**（相机在地面/水面），2.5D 的「不能穿云」缺点不成立；
  0.54 MB 内存 + 1 张 2D 天气图，没有任何离线建模流水线。
- 可复用：Guerrilla 官方 2017 deck 给了完整的 profile 公式、噪声配比和光照参数；
  `pmndrs/clouds` 把 194 页 Nubis³ deck 逐页摘成了公式（带 slide 号，见 §4）。

### B. Frostbite 16-sample —— 最快出图（推荐先做这个）

参数化配方（Hillaire 2016 §5 + Högfeldt 2016 硕士论文，后者把实现细节写全了）：

| 项 | 值 |
|---|---|
| 视角采样 | **16 步**，Van der Corput 抖动，步长随距离放大 |
| 光照 | 每步 2–3 次向太阳的短 march |
| 积分 | **Hillaire 解析积分**（能量守恒，步长无关），不是线性 alpha |
| 多散射 | Wrenninge 倍频，`σs·aⁿ / σe·bⁿ / p(θ·cⁿ)`，**N=2** 出货 |
| 提前退出 | transmittance < 0.01 |
| 分辨率 | 主视图半分辨率，反射 1/4 |
| 纹理 | shape 128×32×128（Y 轴 1/4）、detail 32³、weather 1024² |

- 比 A 更简单：没有 profile LUT、没有天气模拟，就是「3 张纹理 + 一个 march」。
- 这正是 `OfenPower/RealtimeVolumetricCloudRenderer`（14★，无 LICENSE 文件，仅供参考结构）
  和 `Depersonalizc/volumetric-clouds`（MIT，但用 compute 生成噪声 → 我们要离线烘焙）
  做的事情；区别是它们都抄了 Schneider，没抄 Hillaire 的解析积分和多散射。

### C. Nubis³ —— 不做

`VoxelCloudSampler.cg` 是出货代码（官方 pack 里），但配套是 512×512×64 NVDF + 独立 SDF +
流体模拟建模。给 JPOV 一个 demo 用这个，等于把「渲染」换成「资产管线」，与「简单可靠」取向冲突。

### D. Yusov 粒子 —— 上一轮失败的真正原因可能不在这条路线

我们做的是「旋转缩放的参考团 + instanced 包围盒 + 解析 ray-ellipsoid」，省掉了 Yusov 论文的两件核心：

1. **预计算光照 LUT**（每个粒子、每个相机方向/光方向的单次+多次散射表）→ 运行时零 march；
2. **volume-aware blending**（按体积交叠合成，而非 alpha 混合）——论文明确说这是消除
   「粒子重排闪烁 / 团块感」的关键；我们上一轮的「台球串」正是缺这个。

如果之后想救粒子路线，缺口是明确的两个，不是「玄学不好看」。

### E/F —— 只借思想

impostor 环（MSFS）成本极低但只有远景；`volsample` 的 1/z 采样分布与「采样钉在体积里」
对「相机在云内」的稳定性有用，可选择性吸收，不做主方案。

---

## 4. 可直接拿来用的资产（2026-12-11 逐个核对过）

| 资产 | 内容 | 许可 | 状态 |
|---|---|---|---|
| **Nubis 128³ 噪声切片** `pmndrs/clouds` → `assets/nubis-voxel-clouds/Noise/Examples/TGA/` | 128 张 65,682 B 的 z-up RGBA8 切片 = 128³ Perlin-Worley | pack 本身**无 license 文件**，pmndrs 按 MIT 非商用处理 | ✅ 在库（8.4 MB 原始） |
| **Nubis 出货采样器** 同 pack `Code Fragments/VoxelCloudSampler.cg` | Nubis³ 的 up-rez + 采样 + 光照 helper | 同上 | ✅ 在库 |
| **官方噪声生成器** `guerrilla-games.com/.../nubis_noise_generator.zip` | **只有 1 个 Houdini HDA**（60 KB），无烘焙数据 | 免费下载 | ✅ 可下，但需 Houdini |
| **Nubis 2017 deck** | profile 公式、Perlin-Worley 生成、天气、光照、优化分档 | 公开 | ✅ PDF/PPT |
| **Nubis³ 2023 deck** | 体素路线全部细节 + 性能分解 | 公开 | ✅ PDF/PPT |
| **Frostbite 2016 notes** | 16-sample、解析积分、多散射、aerial perspective | 公开 | ✅ PDF + .nb |
| **Högfeldt 2016 硕士论文** | Frostbite 云的**实现级**描述（参数、分辨率、资源表 13.5 MB、early-exit 细节） | 公开 | ✅ PDF |
| **`huwb/volsample`** | Structured Volume Sampling | **MIT** | ✅ 657★ |
| **`Depersonalizc/volumetric-clouds`** | GL4.3 + Qt6，Worley + 自适应步长 + 回退 | **MIT** | ✅ 33★ |
| **`erickTornero/realtime-volumetric-cloudscapes`** | Schneider GPU Pro 7 的直译实现，GL3.4 | **MIT** | ✅ |
| **`AmanSachan1/Meteoros`** | Vulkan Nubis，含 reprojection + TXAA + god rays | **MIT** | ✅ 234★，结构最完整 |
| **`pmndrs/clouds`** | WebGPU Nubis³ + **逐页公式笔记**（`docs/research/*.md`） | MIT | ✅ 公式可当 spec 用 |

**许可提醒**：Nubis pack 官方没放 license。内部 demo/研究可以用；如果云要进 JPOV 发版产物，
Perlin-Worley 按公开描述自己生成（约 100 行，噪声本身不是专利客体），只把 pack 当原型期的对照。

---

## 5. 建议：先做一个 1 天的「口径验证」实验

不写新渲染器，只回答一个问题：**同样一套算法，按工业界口径在 llvmpipe 上到底多少 ms。**

最小实验（复用现有 `cloud_layout` 分支代码）：

1. 把每步的解析 fbm 换成**离线烘焙的 128³ 3D 纹理**（用 §4 的 TGA，或自己生成 64³ 也够）；
2. march 改到**半分辨率 FBO**，步数固定 24，光照 3 tap；
3. 输出用 **jitter + 4-tap 边缘感知模糊**上采样（不需 TAA）；
4. 只测 3 个机位 × 2 个分辨率，记录 cloud pass 的 `glFinish` 计时。

验收判据（客观、可写进报告）：

- cloud pass **≤ 60 ms @1280×720**（目标 40）；若 >100 ms，说明瓶颈不在分辨率，需回头查采样；
- 与「全分辨率 128 步」参考图做**结构相似度 + 边缘像素差**，确认降采样没有吃掉云的轮廓；
- 单帧重复渲染 **md5 一致**（确定性与抖动种子固定）。

如果这步过，再决定走 A（天空云，0.54 MB）还是 B（Frostbite 16-sample，13.5 MB）。
如果这步不过，粒子 + Yusov LUT 是唯一还有性价比的备选。

---

## 6. 坑（提前记下来）

1. **所有开源 demo 的好看截图都含 TAA**。`OfenPower` 明确说它砍了 reprojection 改用 4×4 块放大
   （"结果有点糊但效果很好"）；`harkawataryan` 的 quarter-res 32 ms 也是 temporal 的功劳。
   我们是单帧，必须按「无 TAA」重新配步数：**大致要把它们的步数 ×2**。
2. **`sampler3D` 在 GLSL 330 下可用，但 JPOV 现在没有任何 3D 纹理路径**，`glTexImage3D` 只在
   legacy volume_fire 里出现过（还是 2D array）。新增时要处理 `GL_MAX_3D_TEXTURE_SIZE` 与 mip。
3. **Nubis 噪声生成器是 Houdini HDA**，不是独立工具；不想买 Houdini 就用已烘焙的 TGA。
4. **Nubis pack 无 license 文件**，发版前要换成自生成噪声（见 §4）。
5. **别再用「全分辨率 + 现算 fbm」做基准**，会把结论带偏一个数量级。
6. **2.5D 的前提是相机到不了云**。JPOV 若以后要做「穿云」机位，A 路线直接失效，得转 C/D。
