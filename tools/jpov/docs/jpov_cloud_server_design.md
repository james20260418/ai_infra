# JPOV CloudServer 设计（C2 体积云切片服务）

> 2026-12-22。用户可见接口：`interface/cloud_server.h`（Config / Input / Progress / `CloudServer` 类）；
> 内部实现：`src/skydome/cloud_server.h`、`src/skydome/cloud_server.cc`（`CloudServerImpl` + 调度器）。
> 状态：**M0 接口 + M1 CPU 调度器已落**（本阶段无 GL/shader 实现；M2 起在后续 PR 落）。
> C1/C2 预实验结论与参数见 2026-12-21 的云方案预实验记录。

## 1. 定位

- **C1**：实时 v8-like 体积云海（2D weather + 高度剖面 + 3D noise 现算密度；
  Tup/Tsun 3D 体纹理；视锥 96 步积分输出 equirect）。效果已被接受。
- **C2**：效果同 C1，开销 ≤ 一个 SSR。形态不是「更快的算法」，而是**把一次完整
  云更新切进固定步数额度的增量任务** —— 即 **CloudServer**。
- 与现有 puff `CloudRenderer`（CloudCommand / WBO 透明层）**没有关系**，后者保留不动。
- 该范式只适合**视图无关**量；云照明/云海 equirect 满足，实时 AO/SSR 之类视图相关量
  不适用（需要重投影另说）。

## 2. 计算管线（C1 回顾）与成本账

```
输入（构造期锁定，参考素材见 tools/jpov/assets/cloud_server/）:
                    2D weather RG8 (R=cover, G=type；C2 实验 tex_cover/tex_type)
                    高度剖面（解析）、3D 噪声 RGBA8 体（C2 实验 noise_vol：R/G=Perlin-Worley LF/HF，
                    B/A=Worley LF/HF；M4 对比用 256³）
每步输入（高频）:    太阳方向/颜色、天光（顶/地平）、地色、观测点（地理坐标）、时间
                     + 着色常数 amb_gain / bounce_gain / haze_scale_m（走 CloudInput）
                         │
   ┌─────────────────────┴──────────────────────┐
   │ Stage L（LUT 烘焙）                         │
   │   3D RGBA32F 256x256x32（raw Tup/Tsun）：    │
   │     R = Tup  （垂直累积透过率，与太阳无关）    │
   │     G = Tsun （沿太阳方向 16 tap x 400 m）    │
   └─────────────────────┬──────────────────────┘
                         │ 被 Stage M 采样（每 sample 一次 RG 查表，之后 **0.125）
   ┌─────────────────────┴──────────────────────┐
   │ Stage M（equirect 积分）                    │
   │   每 texel 沿视线 96 步：密度 + LUT + HG/    │
   │   ambient/bounce/haze → RGB 散射 + A 遮蔽     │
   └────────────────────────────────────────────┘
                         │
              equirect RGBA32F（默认；对外 Output）
```

量级（C1 预实验口径）：

| 项 | 量级 |
|---|---|
| LUT 单元数 | 256×256×32 = 2.1M |
| Tsun 密度采样 | 2.1M × 16 tap ≈ **34M** |
| Tup | 按列 cumsum，量级可忽略（同一份密度） |
| 720p 半分辨率（640×320）× 96 步 | ≈ **20M** 采样/次 |
| 2048×1024 全分辨率 × 96 步 | ≈ **201M** 采样/次 |

⇒ 低分辨率档下**重建一次 LUT 与积分一整张 equirect 同量级（甚至更贵）**：
640×320×96 时 36M vs 20M（约 1.8×）；2048×1024 时 36M vs 201M（约 18%）；
4096×2048 时只占约 4%。这决定了切片不能「LUT 摊到每步固定几分之一」。

## 3. 调用范式：step 域契约（不是墙钟）

宿主在 `OneIteration` 里每帧调一次 `Step(input)`（也可 0 次 / 多次）：

- 每次 `Step` 推进一个固定整数 work unit 预算：稳态 key 用
  `U_key = ceil(W_key / B)`（W_key = W_lut + W_march）；启动构造期用
  `U_boot = ceil(W_boot / boot_up_steps)`（W_boot = W_upload + W_lut + W_march），由
  `Config::boot_up_steps` 控制启动阶段每帧有多重；
- 稳态下一个 **key** 固定占 `B` 步（`B = steps_per_key`，默认 10）完成一次 equirect 更新；
  边界由 Server 决定，**用户不知道也不关心某一步是不是边界**；边界处对最近一次
  `input` 做快照；
- 全部进度以 Step 次数计。Server 不读墙钟、不假设 60Hz、不假设「一帧 = 60 步」；
- 输出 `Output() -> std::optional<uint32_t>`，`nullopt` 表示暂时没有可用输出
  （构造中 / 已 Invalidate）。没有哨兵 id，调用方必须显式处理空。
- **启动进度条**：`BuildProgress() -> {completed_units, total_units}`（确定性整数，
  `1 unit = 1 次等效 3D 密度采样`）。分母 = 噪声上传 + 初始 LUT 烘培 + 首个 key 的
  确定总工作量；`completed_units == total_units` 与 `Output()` 变非空在同一步发生。
  进度只随 Step 推进（每步固定预算），不读墙钟：跳帧只变慢，不倒退；正常在
  `boot_up_steps` 步处到 100% 并与 `Output()` 变非空同时发生。未 Init / 已 Finalize
  返回 `{0,0}`；`Invalidate()` 后从 0 重新计到下一次可用输出。

**step 域保证**（B = `steps_per_key`）：

- **延迟**：输出使用 `[t-B, t-2B]` 内某个 key 快照的插值，延迟 ∈ [B, 2B] 步，
  上限 **2B = 20 步**；
- **settle**：若输入在最近 **3B 步**内恒为 `x*`，输出必等于 `f(x*)`
  （最坏：错过边界等 ≤B + 写 key B + 插值过渡 B）；
- **跳帧退化**（与设计一致）：墙钟延迟 = `(B..2B) / 实际 Step 频率`，与跳帧比例线性
  相关；B 步跨过的游戏时间变长 ⇒ 线性插值误差 ≈ `(1/8)|x''|Δ²` 随比例平方增大；
  所有共用该输出的 pass 共享低刷新频率感；
- **输入跳变**（拨时间 / 传送 / 换天气）：宿主调用 `Invalidate()`，Server **复位到
  Init 刚完成的初始状态（boot 起点）**：ready / ping-pong state / LUT / 上传进度全清，
  `Output()` 回 `nullopt`、`BuildProgress()` 回到 `{0, W_boot}`，需重新走完 boot
  （噪声→LUT→首个 key）；不靠时间阈值猜。

## 4. 对应性：LUT 与积分不错位（结构保证）

- **LUT 是 Server 私有资源，从不对外发布**；对外只发布 equirect 结果。没有「全局最新
  LUT」这种可被误读的状态。
- 每个 key 持有一份不可变 `KeySnapshot`（量化太阳/密度版本/内部 LUT 句柄），
  积分 kernel 的参数只来自该 snapshot。同一 key 内 LUT 与积分同源。
- 跨 snapshot 时只呈现为「旧」（被允许的滞后），不会呈现为「错」。
- 复用 LUT（省重烘）时：对太阳/密度做量化后共享同一 LUT 句柄（引用计数，最后一个 key
  用完再重用/释放）；切换快照时在两个已发布 output 之间 lerp，两边仍各自内部一致。
- **Tup/Tsun 可分开脏**：Tup 只随密度/roll 变，Tsun 随太阳/密度变。R/G 通道可分开重烘
  （省约一半常见开销），密度变才 R/G 一起。
- **LUT 懒更新 + 太阳量化**：key 的 snapshot 用**量化后的 sun**（例如 0.25°/0.5° 格），
  LUT 绑定同一量化 sun；同一格内的多个 key 直接复用 LUT，跨格才重建。收益：步数契约
  不变（仍 B 步/key），但多数 key 的每步工作量降为 `W_march/B`（少了 LUT 重烘）；
  跨格那一步的 key 单步会重一些（固定 B 下的尖峰）。量化误差就是「云光照允许滞后」
  的旋钮。

## 5. 资源清单：向 TextureManager 申请几张？（答案：7 张自有 + 1 张借用 + 2 张内部 carry）

> 状态续算方案（§7.3）需要 ping-pong 对；相较旧的 3 槽 ring 多 1 张 equirect。
> equirect 格式：**默认 RGBA32F**（跨步 accumulated 状态精度优先）；RGBA16F 省显存版
> 记为 TODO，待效果对比后再切（§11）。

### 自有（Init 申请、Finalize 归还）

| # | 资源 | 格式（默认） | 尺寸 | 显存 | 说明 |
|---|---|---|---|---|---|
| 1 | `noise_tex` | RGBA8 3D | noise_resolution³（C2 实验 256³） | 64 MiB @256³ | 周期 3D 噪声（C2 4 通道体；数据由 config.noise_voxels 提供，Init 拷贝、boot 按 z 带上传） |
| 2 | `lut_tex` | RGBA32F 3D | 256×256×32 | 32 MiB | R=Tup, G=Tsun（raw，采样后 **0.125；RG8 精度不够） |
| 3 | `ready0` | RGBA32F 2D | equirect | 32 MiB (@2048×1024) | ring：ready key |
| 4 | `ready1` | RGBA32F 2D | equirect | 32 MiB | ring：ready key |
| 5 | `state0` | RGBA32F 2D | equirect | 32 MiB | ping-pong 状态 A |
| 6 | `state1` | RGBA32F 2D | equirect | 32 MiB | ping-pong 状态 B |
| 7 | `b_out` | RGBA32F 2D | equirect | 32 MiB | 对外唯一 Output（两 ready 的插值结果） |

> 另有 2 张**内部 carry scratch**（`256×256 RGBA32F`，乒乓缓冲），用于 LUT 烘焙时把
> Tup 的跨层 cumsum 光深 τ 从上一层带到下一层（见 §7.2 / M2 实现）。约 2×1 MiB，
> 不计入对外资源契约、也不随 equirect 分辨率变化。

- 2048×1024 @32F：输出 5×32 = **160 MiB**，+ LUT 32 MiB，总计 **≈ 194 MiB**（256³ RGBA8 噪声体再 +64 MiB）。
- 4096×2048 @32F：输出 5×128 = **640 MiB**，总计 **≈ 646 MiB**。
- 若切 RGBA16F（TODO）：2048×1024 输出 80 MiB（总 ≈86 MiB）；4096×2048 输出
  320 MiB（总 ≈326 MiB）。
- 形式（与状态布局一致）：`RGB = 预乘内散射 S`，`A = transmittance T`；输出可直接
  供天球做 `S + T * sky`（输出通道固定为 T/transmittance，不用 opacity）。
- 采样：equirect clamp + linear、无 mip；LUT xz repeat、高度（w）在 shader 里 clamp 到层中心 + linear；noise repeat + linear。

### 借用（调用方注册，Server 不申请也不释放）

| 资源 | 格式 | 说明 |
|---|---|---|
| `weather_tex_id`（Config 传入） | RG8 2D | R=cover, G=type；用户 JPG/PNG 打包或生成后经 TM 注册 |

### 为什么是 4 槽 ring + b_out

- `state0/state1` ping-pong：GL 禁止同时采样与渲染同一张纹理；每步读一张写另一张。
- 一张 key 完成时，结果所在槽转正为 ready；最老的 ready 槽 + 另一 state 槽组成下个
  key 的 ping-pong 对（4 槽自洽，不需要额外分配）。
- `b_out` 独立 = 对外 Output 始终是一张**确定、完整**的纹理；天球 pass 一次采样即可。
  代价是每步一次全屏 blend（读 2 写 1）；若后续证明不划算，可改「输出两个 ready 句柄，
  由天球采样时插值」（§11 待拍板）。

## 6. 生命周期与 Init 语义

```
CloudServer cfg  ──构造──▶ (纯 CPU 校验，无 GL)
       │  Init(TextureManager&)   ← 只调一次：申请 7 张空纹理（+2 张内部 carry）；不传数据、不烘焙、不画
       ▼
   Constructing ──(Step)──▶ 噪声上传切片 → 初始 LUT 烘焙切片 → 首个 key
       │
       ▼
   Ready ──(Step)──▶ 稳态 key 循环（LUT 脏则先 LUT 后积分）+ b_out 插值更新
       │  Invalidate()   → 复位到 boot 起点（清 ready/state/LUT/上传进度）；重新 boot
       │  Finalize()     → tm.Release(7 张自有纹理)，复位；幂等
       ▼
   Uninitialized（TM 必须先存活）
```

**为什么不「多帧调用 Init 进行自我构造」**：

1. Init 是**资源申请边界**，语义必须单一（"已经建好并绑定 TM"）。把进度混进 Init 会让
   「Init 返回」有两种含义（已申请 vs 已就绪），也破坏 Init/Finalize 的对称生命周期；
2. 切片属于 `Step`：把构造期做成状态机首段（上传噪声 3D 切片、初始 LUT 烘焙切片），
   与稳态共用同一套步预算，不另开第二套进度接口；
3. 一次性分配 7 张（+2 张内部 carry）空存储是常数次 GL 对象操作，不是逐像素
   工作量；切片收益小、反而让「显存什么时候变」不可预期。**Init 之后显存不再变化**：
   后续 Step 只是往既有存储里写 / 在既有纹理上画，不分配、不释放、无 GPU→CPU 回读。
4. `Finalize()` 把 7 张自有纹理 `tm.Release`（TM 的 `owned=true` 路径负责 `glDeleteTextures`）；
   **借用的 weather 纹理不释放**。析构函数自动调 `Finalize()`；TM 必须比 Server 活得久。
5. **线程 / GL 安全**：Init / Step / Invalidate / Finalize 必须在同一个 GL context 的
   渲染线程调用（不跨线程/不跨 context）；Step 只提交命令，不读回、不 glFinish/sync；
   context 必须比 Server 活得久（Finalize/析构时仍有效）。

> 约定：头文件里已把 `Init` 写成「一次性 + 空存储申请」，`Step` 承担全部进度。
> 若之后发现大纹理在某个驱动上分配确实卡顿，再考虑把 7 张分配也摊到构造期步里，
> 但那是实现细节，不改接口语义。

## 7. 切片：LUT 与 96 步积分怎么切成 10 步

### 7.1 工作单位

- 统一 `work unit = 1 次等效 3D 密度采样`（整数、确定性；不用实测耗时定阈值）。
- 稳态每步预算 **U_key = ceil(W_key / B)**（W_key = W_lut + W_march），由 Server
  从配置确定性算出；启动阶段单独用 `U_boot = ceil(W_boot / boot_up_steps)`，
  用户只需说「启动打算用多少步」就能控制启动每帧成本；都不是耗时阈值；
- **稳态 key 固定占用 B 步**（到第 B 步边界发布；工作没做完=配置错了，不是“再等一等”；B ≥ 2、boot 的 N ≥ 3，见 §7.4）。
  这样 `b_out` 的插值 `α` 可以严格用「当前 key 已走步数 / B」，与跳帧无关。
  步内工作按 §7.3 的分配公式切给 LUT 层带与 ray slices。

### 7.2 key 内工作清单（顺序即依赖）

```
key.work = [ (dirty? LUT 层带 b_lut 步 : 空) ] + [ ray slices b_march 步 ]
```

- 积分切法：**§7.3 的沿射线步续算**（每步全 texel 推进一段，状态接力）。
- **LUT 切法**：整 z 层带或 xy 列带（band 内全量循环），不做 per-cell 队列；Tup 按列
  cumsum、Tsun 每 cell 独立。实现上 LUT layer 0 = 云顶、逐层向下烘：每层 attach
  `LUT layer z` + `carry_out` 两个颜色附件（MRT），`carry_in → carry_out` 乒乓传递
  累积光深 τ，跨层 cumsum 无需回读。
- **顺序依赖**：若本 key 要产新 LUT，LUT 层带必须全于 ray slices（积分要读对应
  snapshot 的 LUT）；同一 key 内串行提交，GL 顺序保证读后写正确。
- LUT **不每 key 都重建**：按「sun 量化 / 密度版本」判定 dirty；未 dirty 的 key 只做
  ray slices。dirty key 固定 B 步内按 §7.3 的 `b_lut / b_march` 分配（单步略重，
  见 §4 的懒更新说明）；对外的「不错位」仍由 snapshot 保证。

### 7.3 切片：沿射线步续算（状态接力）与子任务接口（已选方案）

积分不必按像素带切：把 96 步沿视线方向切成若干段，**每步让所有 equirect texel 一起
前进一段**，中间结果存状态纹理，下个 Step 从中间状态接着算。

- 状态纹理（与输出同格式，**默认 RGBA32F**；16F 为省显存 TODO）：
  `RGB = 预乘内散射累加 S`，`A = transmittance T`；首片（`ray_begin == 0`）
  由 kernel 自己初始化 (S=0,T=1)；
  输出通道定为 `T`（不用 opacity）：`RGB = S`、`A = T`，天球直接用 `S + T * sky`；
  b_out 的跨 key 插值对 S、T 分别线性 lerp，先按此试。
- 好处：没有像素带/瓦片划分，每步是一个统一的全屏 pass（只带 `ray_begin/ray_end`）；
  调度退化成「第 i 步跑哪段射线」；96 不能被 B 整除也没关系
  （`ray_begin = floor(i*96/b_march)`，9/10 步交替）。
- 代价：
  - GL 禁止读+写同一纹理 ⇒ 状态要 **ping-pong 一对**。ring 4 槽（2 ready +
    2 ping-pong state；最后一片所在槽直接转正为 ready，另一个槽+最老的 ready 槽
    做下一 key 的 scratch），再加 `b_out` 共 **5 张 equirect**。
  - 默认 RGBA32F：2048×1024 输出 160 MiB、总计 ≈166 MiB（4096×2048 输出 640 MiB、
    总计 ≈646 MiB）；TODO 对比 RGBA16F（半显存：80/86 MiB）。
  - 每步每个 texel 多一次状态读+写（RGBA32F ×2）。
  - **无抖动（no jitter）**：v8 没有 jitter，96 步固定相位采样；状态接力每片延续
    同一相位，不存在跨步换采样点导致闪烁的问题（以后若加 jitter，必须按
    `(pixel, key_generation)` 固定、跨片不变）。
- LUT 仍然是 3D 纹理、仍要分步建，但切片退化成**整层/层带**（或 xy 列带）：
  不需要 per-cell 工作队列。噪声上传也可按 z 层带切。

**子任务 kernel 接口（草案；所有 kernel 只吃 key 的 snapshot，不吃"最新" input）**

> 注意：`CloudInput` 只有在 key 边界被采样进 snapshot。若某一步用「最新 input」而
> LUT 还是旧 snapshot 的，就会出现 LUT↔积分错位——所以子任务签名里必须是 snapshot。

```cpp
struct KeySnapshot { CloudInput input; uint32_t lut_id; /* 密度版本等 */ };

// 构造期：噪声 3D 上传（z 层带）
void UploadNoiseBand(TextureManager& tm, uint32_t noise_id, int z_begin, int z_end);

// key 内：LUT 3D 烘培（连续 z 层或 xy 列带，band 内全量循环）
void BakeLutBand(const KeySnapshot& snap, uint32_t lut_id, int z_begin, int z_end);

// key 内：所有 equirect texel 一起推进 [ray_begin, ray_end) 段；in/out 不可同一张
void MarchRayBand(const KeySnapshot& snap, uint32_t state_in, uint32_t state_out,
                  int ray_begin, int ray_end);

// 输出：b_out = lerp(old_key, new_key, alpha)
void BlendKeys(uint32_t old_key, uint32_t new_key, float alpha, uint32_t out_tex);
```

Step 调度（key 内，固定 B 步）：

```
W_lut = lut_w*lut_h*lut_d*(1+sun_taps)      W_march = w*h*max_march_steps
dirty LUT: b_lut 在 [1, B-1] 中取使单步峰值最小（见 §7.4），b_march = B - b_lut
clean LUT: b_lut = 0，b_march = B
第 i 个 march 步：ray_begin = floor(i*S/b_march)，ray_end = floor((i+1)*S/b_march)
```

`b_out` 插值的 alpha 仍按「当前 key 已走步数 / B」；boot 期按
`W_upload / W_lut / W_march` 比例把 `boot_up_steps` 分给 upload / LUT / 首 key
（每阶段至少 1 步，完整取整公式见 §7.4）。

### 7.4 自动划分公式（按阶段取步，平摊单步峰值）

权重模型（确定性整数，只由配置决定；不需要实测耗时）：

```
w_cell   = 1 + sun_taps          // LUT 单元：1 次节点密度 + Tsun 各 tap（Tup 复用同一列，≈0）
w_texel  = max_march_steps       // 输出 texel：96 步（LUT 查表/着色折算进等效密度采样）

W_upload = noise_resolution^3                                // 128^3 = 2.1M
W_lut    = lut_w * lut_h * lut_d * w_cell                    // 2K 配置 = 2.1M×17 = 35.7M
W_march  = equirect_w * equirect_h * max_march_steps         // 2K 配置 = 2.1M×96 = 201M
W_boot   = W_upload + W_lut + W_march
W_key    = W_lut + W_march

U_boot   = ceil(W_boot / boot_up_steps)
U_key    = ceil(W_key  / steps_per_key)                      // 按最坏 key（脏 LUT）算
```

阶段步数（整数步；每个阶段至少 1 步，因此 `boot_up_steps >= 3`、`steps_per_key >= 2`）：

```
boot（N = boot_up_steps）：
  b_upload = clamp(ceil(N * W_upload / W_boot), 1, N - 2)
  b_lut    = clamp(ceil((N - b_upload) * W_lut / W_key), 1, N - b_upload - 1)
  b_march  = N - b_upload - b_lut

稳态 dirty key（B = steps_per_key）：
  w_lut_layer = lut_w * lut_h * (1 + sun_taps)     // 单个 LUT z 层
  w_march_ray = equirect_w * equirect_h            // 单条射线
  b_lut = argmin_{1 <= b <= B-1} max(
      ceil(lut_depth / b)         * w_lut_layer,
      ceil(max_march_steps / (B-b)) * w_march_ray)
  b_march = B - b_lut
  // 平局取较小的 b_lut；用 ceil 是因为 floor 划分下每步最多 ceil(len/steps) 条带

稳态 clean key：
  b_lut = 0，b_march = B
```

阶段内第 i 步（0 ≤ i < b）的带区间（len = 噪声 z 层数 / LUT z 层数 / max_march_steps）：

```
band_begin = floor(i * len / b)，band_end = floor((i + 1) * len / b)
```

每条带互不重叠且覆盖 `[0, len)`；`len < b` 时会出现空带（该步仍然计入步数）。
按此规则总步数恰为 N（boot）/ B（稳态 key），没有相位绑定、配置一变分割点自动跟着变。

`U_boot` / `U_key` 是每步预算的参考值（按最坏情况均摊）；因为阶段步数要取整，单步实际
工作量会在 U 附近小幅波动（2K、B=10 的 dirty key：LUT 2 步各 ≈17.8M，积分 8 步各
≈25.2M，参考 `U_key ≈ 23.7M`）。`b_out` 插值的 alpha 仍按「当前 key 已走步数 / B」。

### 7.5 示例与配参指南（B = 10）

量级估算（1 unit ≈ 1 次等效密度采样）：

```
W_march = equirect_w × equirect_h × max_march_steps
W_lut   = lut_w × lut_h × lut_d × (1 + sun_taps)
W_boot  = W_upload + W_lut + W_march
U_key   = ceil(W_key / B)       （W_key = W_lut + W_march）
U_boot  = ceil(W_boot / boot_up_steps)
```

| 档位 | W_march | W_lut | W_boot | U_key（B=10） | U_boot（boot=10） | U_boot（boot=60） |
|---|---|---|---|---|---|---|
| 720p 半分辨率（640×320） | ~19.7M | 35.7M | ~57.4M | ~5.5M/步 | ~5.7M/步 | ~0.96M/步 |
| 1024×512 | ~50.3M | 35.7M | ~88.1M | ~8.6M/步 | ~8.8M/步 | ~1.5M/步 |
| 2048×1024 | ~201.3M | 35.7M | ~239.1M | ~23.7M/步 | ~23.9M/步 | ~4.0M/步 |
| 4096×2048 | ~805.3M | 35.7M | ~843.1M | ~84.1M/步 | ~84.3M/步 | ~14.1M/步 |

配参口径（假设健康 60fps、每帧调 1 次 Step；跳帧则墙钟线性变长）：

- **`boot_up_steps = steps_per_key`（默认）**：启动每帧成本 ≈ 稳态每帧成本，最省心；
  启动墙钟 = `boot_up_steps / 60` s（10 步 → 0.17 s；60 步 → 1 s）。
- **不想启动卡 / 要进度条顺滑**：`boot_up_steps` 取 `2B~6B`（如 2K 档 20~60 步，
  每步 4M~12M 采样，启动 0.33~1 s）。
- **想秒开**：`boot_up_steps` 取 `B/2` 左右、最低 3（每步成本 ×2，启动 ~0.08 s@2K）。
- 表里的 unit 只是相对配比；LUT 查表/着色与密度采样成本不完全相同，真实耗时以本地
  实测为准（但预算本身是确定性的，不会因机器快慢改变切片点）。

未 dirty 的 key 比 worst key 少掉 `W_lut`（2K 下约 15%，低分辨率占比更高），这是固定
cadence 的代价；替代方案（dirty key 变长，延迟上界随 `W_key` 走）见 §11.2。

## 8. 输出与 ring 状态机（草案）

- 首 key 未完成：`Output() == nullopt`。
- 首个 key 完成：`b_out = K0`，`Output()` 返回 `b_out` 的纹理 id（**草案选 1 key 就出图**；
  之前讨论过「2 key 才出图」的 warm-up，若有需要再改，见 §11）。
- 之后：写 `K_{i+1}` 期间，ready = `{K_{i-1}, K_i}`，`b_out = lerp(K_{i-1}, K_i, α)`；
  `α` 用**步数进度**（当前 key 已走步数 / B，clamp [0,1]）计算，不用墙钟。新 key
  完成时 ready 集合滚动；`K_{i+1}` 写完后下一个 key 再把 `b_out` 推向它。
- ring 4 槽（2 ready + 2 ping-pong state）：最后一片所在槽转正为 ready，最老的 ready
  槽与另一 state 槽组成下一 key 的 ping-pong 对；正在写的槽永不被采样。
- `Invalidate()`：复位到 Init 刚完成的初始状态（所有 ready/state/LUT/上传进度全清），
  `Output()` 回 `nullopt`、BuildProgress 回 `{0,total}`，需重新走 boot。
- **equirect 约定**（输出纹理与采样统一）：2:1 整球；`u=(col+0.5)/W`、`φ=(u−0.5)·2π`
  （u=0.5 → +X）；纹理 `v=(row+0.5)/H`、`elev=(0.5−v)·π`（v=0 = 天顶、v=1 = 天底）；
  `dir=(cos(elev)·cosφ, sin(elev), cos(elev)·sinφ)`。GL 纹理 row0 = 天顶（FBO 底行）。

## 9. TextureManager 需要补的原语（✅ M2 已实现）

现状 TextureManager 只有「2D RGBA8 上传 + Register 外部 GL 纹理」，C2 需要：

1. **自有 2D 渲染目标**：`CreateRenderTarget2D(w, h, 格式)`（RGBA32F / RGBA16F），返回 id，TM
   `owned=true`、`Release` 时 `glDeleteTextures`；采样参数固定 clamp/linear/无 mip；✅
2. **自有 3D 纹理**：`CreateTexture3D(w, h, d, 格式)`（R8 / RG8 / RGBA8 / RGBA16F / RGBA32F），空存储返回 id；✅
3. **3D 切片上传**：`UploadTexture3DRegion(id, z_begin, z_end, data)`（噪声按 z 层带上传；
   LUT 在 GPU 上烘，不需要 CPU 上传）；✅
4. `Entry` 记录 `format` / `depth` / `is_3d` / 维度。✅
5. 渲染到 TM 纹理：CloudServer 用 `tm.GetGLTexture(id)` 取 GL 名挂 FBO；LUT 层经
   `glFramebufferTexture3D` 挂颜色附件；不新增 TM 渲染 API。✅

## 10. 实施路线

- ✅ **M0**（PR #325）：设计文档 + 头文件/框架（构造校验 / Init / Finalize 幂等骨架）。
- ✅ **M1**：CPU 调度器（`CloudWorkUnits` / `CloudStepPlan` / `CloudScheduler`，纯 CPU、无 GL）
  + 单测 `tools/jpov/test/cloud_scheduler_test.cc`。
- ✅ **M2**：TextureManager 原语（3D R8/RG8 + RGBA16F/32F 渲染目标 + 3D 层带上传）
  + CloudServerImpl 自有纹理申请 + 噪声上传切片 + LUT 逐层烘焙（Tup carry 乒乓）+ 测试
  `tools/jpov/test/texture/texture_3d_rt_test.cc`、`tools/jpov/test/cloud/cloud_server_test.cc`。
- ✅ **M3（本 PR）**：首个 key 视线积分（equirect 全屏 per-slice 推进）、稳态 key 状态续算
  （state 乒乓 + ready 轮转）、b_out 按步数进度对 S/T lerp、Output() 首个 key 后返回 RGBA32F
  equirect（RGB=S, A=T）、`KeySnapshot` 在 key 边界锁存。
- ✅ **M4（本 PR）**：离线 equirect 导出工具 `test/cloud/cloud_server_equirect_dump` +
  `output/cloud_server_m4/` 对比脚本；**改用 C2 预实验原版密度公式 + C2 4 通道 3D 噪声体**
  （`noise_vol` 256³ RGBA8）+ 原版 weather（tex_cover/tex_type），对齐 `C1_config_sunset_4k_s96.png`
  做 4K 相机投影对比（形状/透明度/颜色一致）。密度标定 `cloudBaseDensity * 0.125` 与 C1
  `factors=0.125` 对齐；新增 `CloudServerConfig::max_dist_m`（默认 60000）与
  `noise_voxels`（RGBA8 体数据，Init 拷贝、boot 按 z 带上传）。
- 后续阶段（分步实施）：
  1. **M5**：交互式 viewer / 天球采样接入。
- 验收按阶段：M1 单测；M4 图像对比（32F vs 16F 也在此阶段 TODO 对比）。

## 11. 待拍板（本草案的开放项）

1. **`b_out` 是否值得**：保留 = 天球一次采样、但每步一次全屏 blend（读 2 写 1）；
   省掉 = 4 张 equirect、天球 shader 里做两纹理 lerp。当前先保留。
2. **dirty key 策略**：当前：稳态 key 固定 B 步；LUT 懒更新（§4）使多数 key 只做
   `W_march`、单步轻，跨量化格那个 key 单步尖峰（固定 B）。另一种是 dirty key 变长
   （每次 step 成本平、墙钟延迟上跳）—— 留待实测决定。
3. **LUT 量化阈值**（sun 角步长，如 0.25°/0.5°）与是否首版就做按通道脏（Tup vs Tsun）。
4. **首 key 出图 vs 2 key warm-up**。
5. **天气输入形态**：RG8 打包一张（当前草案）还是 cover/type 两张；weather 生命周期内
   不可变（换天气走 Invalidate 或重建 Server）。
6. **TODO：equirect/状态纹理 RGBA32F vs RGBA16F 对比** —— 当前默认 32F（精度优先）；
   16F 显存减半（2K 输出 160→80 MiB），待实测跨步累积精度与画面差异后决定。
7. C2 的实际默认档位（equirect 尺寸 / 半分辨率 / 步数 / 预算），对应「≤ 一个 SSR」
   的验收口径。

## 12. 用户可见接口速览（`interface/cloud_server.h` + `jpov.h`）

```cpp
// 在 JPOV::Init() 之后创建一次（unique_ptr 持有；析构自动 Finalize）：
auto cloud = CreateCloudServer(cfg);   // JPOV::CreateCloudServer：申请 7 张自有纹理 + 借用 weather

// 每帧 OneIteration 内：
cloud->Step(input);                    // 1 个 step；0/1/N 次均合法
std::optional<uint32_t> out = cloud->Output();
if (out) {
    // 把 *out 交给天球 pass 采样（默认 RGBA32F equirect）
} else {
    // 加载/启动画面可用进度条：
    jpov::CloudBuildProgress p = cloud->BuildProgress();
    // 进度 = 100 * p.completed_units / p.total_units（total_units > 0 时分母有效）
}

// 参数跳变：
cloud->Invalidate();                   // 复位到 boot 起点；Output() 回 nullopt，BuildProgress=0

// 销毁（析构也会调）：
cloud->Finalize();                     // 归还 7 张自有纹理；weather 纹理不释放
```

内部实现类 `CloudServerImpl`（`src/skydome/`）不对外；`CloudServer` 只做 pimpl 转发。
`CloudServerConfig` / `CloudInput` / `CloudBuildProgress` 定义都在 `interface/cloud_server.h`。
