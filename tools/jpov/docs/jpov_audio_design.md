# JPOVAudio 设计（v0）

> 日期：2026-12-23（Danis 讨论 → 梳理）。
> 缘起：问「游戏音频合成是不是大坑」→ 结论是**走播放/混音路线，不做实时合成**；
> 引擎只做「收 one-shot → 求和进 channel」，**流量由用户管，槽位闸门由引擎管**。
> 本文记录对象模型、接口、语义细则、引擎/用户分工、底层库选型与分期。

---

## 1. 定位与边界

**做（v1）**

- 播放解码后的 clip（WAV / Ogg Vorbis）
- **one-shot**：fire-and-forget，播完自动回收
- **channel**：求和总线 + **槽位闸门**（并发上限）+ 通道级增益 / 静音 / 暂停 / 停止
- **循环音**（音乐、环境底噪）：同一 `Play` 入口 + `loop_count = -1`（永久）/ `N`（有限次）
- **常驻 voice** 的替换与交叉淡化（切歌）

**不做**

- **实时合成（DSP）**：振荡器 / 包络 / 物理建模 / modal 等一律不在这里。
  需要程序化音效 → 离线烘成 WAV 再播。
- **距离衰减 / 空间化 / panning**：引擎**不知道听者、也不知道用户的世界**（2D 游戏压根没有
  `position` 这个语义）。用户按自己的世界算好一个线性 `gain` 传进来。3D 参考公式见 §5.13。
- HRTF、遮挡/衍射、混响 zone、自适应音乐 transport（预留，不在 v1）
- 音频编辑 / 混音工程

**归属**：与 JPOV 同包发布（不是独立产物）。模块名 **JPOVAudio**。

---

## 2. 命名与代码落点

- 模块名：**JPOVAudio**（口头 / 文档 / README 用）。
- 代码：
  - 用户头文件 `tools/jpov/interface/audio.h`，类 **`jpov::Audio`**，配置 `AudioConfig`，
    句柄 `AudioClipId` / `AudioChannelId`，参数 `AudioPlayParams` 等（jpov 命名空间，类型带 `Audio` 前缀）。
  - 实现 `tools/jpov/src/audio/`（无 GL 依赖）：`audio_clip.h` / `wav_io.{h,cc}` /
    `mixer.{h,cc}`（`AudioMixer` 合成器核心）/ `audio.cc`（`jpov::Audio` 门面）。
  - 由 `JPOV::CreateAudio(config)` 创建，`std::unique_ptr<jpov::Audio>` 持有（同 CloudServer 模式）；
    也可直接 `jpov::Audio audio(config)` 构造（GL-free，单测/无窗口宿主）。
  - 文档：本文件 `docs/jpov_audio_design.md`。
- 不分拆命名（不用 `JPOA`）：仓库现有模块全是功能名（`skydome` / `particles` / `volume_fire` / `csm_v2`），
  没有 "XxxInitial" 式品牌缩写；"Point of Audio" 在英文里也不成立（POV 是"视角"）。

---

## 3. 对象模型（三层）

| 对象 | 说明 | 生命周期 |
|---|---|---|
| **Clip** | 只读 PCM（解码/重采样到 48k）。按 `AudioClipId` 引用，可被多个 voice 共享 | 资源层持有；`Preload`（常驻）或 `Stream`（流式） |
| **Voice** | 一次播放实例。固定槽位、预分配、播完回槽。`loop_count` 决定生命周期 | 池子 / channel 负责 |
| **Channel** | 求和节点 + 槽位表 + 闸门策略 + 通道级增益/静音/暂停 | 宿主创建、长期存在（无销毁接口） |

**Channel 把「求和总线（bus）」和「并发闸门（polyphony group）」合成了一个对象** ——
这是有意的简化（音乐 channel 1~2 个槽位，枪声 channel 16 个）。
代价是要在头文件里把两套语义写清（§5），收益是用户只需理解一个概念。

```
Channel {
  Slot slots[max_voices]          // 定长数组（不是 hash 表）
  float gain; bool muted, paused;
  OverflowPolicy overflow;        // kKeepLoudest | kDropNewest
  Stats { dropped_limit, dropped_queue }
}
```

- 槽位表用**定长数组 + free list**，索引寻址 O(1)；没有理由用字典。
- **没有全局 voice 池**：总 voice 数 = Σ 各通道 `max_voices`，`CreateChannel` 时静态定死，不动态扩容。
  一个 channel 自己的槽位就是它唯一的资源上限。
- 通道**没有销毁接口**（v1）：创建即长期存在 → `AudioChannelId` 不会悬空（省掉 generation 那套）。

---

## 4. 播放入口（一个入口 + `loop_count`）

```cpp
void Play(AudioChannelId ch, AudioClipId clip,
          const AudioPlayParams& p = AudioPlayParams{});   // p.loop_count: 1 / N / -1
```

**只有一个入口**（原来的 `PlayOneShot` / `PlayChannelVoice` 合成 `Play`），语义按 `loop_count` 与
加载策略分两支，差别只在「**谁负责结束**」：

| 路径 | 触发条件 | 生命周期 | 槽位 |
|---|---|---|---|
| **一次性 one-shot** | `loop_count == 1` 且 `kPreload` | 播完自动回收，用户拿不到句柄（不能停、不能改） | 参与 top-k 准入（每 block 批量） |
| **常驻 voice** | `loop_count != 1`（N>1 / -1）或 `kStream` | 每通道最多 1 个；`N>1` 播完 N 遍回收，`-1` 永不结束；只由 `StopChannel` / 下一次常驻请求释放 | 不参与自动回收 / top-k |

- 「循环 = 一次性 + 循环次数」成立：两者就是**同一个 voice 结构 + `loop_count`**；
  `loop_count == -1` 只是永远不触发「播完回收」。
- **不需要 `pin` 标志**：正在播的 voice 本来就不会被抢占（§5.6 top-k 只在**到达的请求**之间抢空槽），
  常驻 voice 的唯一特殊性是「每通道 1 个 + 新请求替换旧的」。
- **替换（切歌）**：通道上已有常驻 voice 时再发常驻请求 → 旧的按 `fade_in_seconds` 淡出、新的淡入；
  重叠需 `max_voices >= 2`，1 槽通道退化为「先淡出、后起播」。
- `kStream` 不允许走一次性路径（流式长音频一律是常驻 voice）。
- 为什么不保留独立的 channel-voice 入口：语义差异只在于「谁负责结束」，拆成两个函数后
  `loop/pin/替换` 要在两处重复解释；合成 `loop_count` 后接口少一半。

---

## 5. 语义细则（已写进 `interface/audio.h` 契约）

1. **请求生效点**：`Play` 入队，音频线程在下一个 block 边界（256 帧 ≈ 5.33ms @48k）处理 → 延迟 ≤ 1 block。
   样本级同步起播（scheduled start）不是 v1。
2. **静音 / 暂停 / 停止 是三件事**：

   | 操作 | 时间轴 | 资源 |
   |---|---|---|
   | `SetChannelGain(ch, 0, fade)` / `SetChannelMuted` | 继续走 | 还在 |
   | `SetChannelPaused(ch, true)` | 冻结 | 还在 |
   | `StopChannel(ch, fade)` | 停 | 释放槽位 |

   「关闭音乐」= 音量清零**不等于**停止；**暂停必须单独有**，否则暂停时音乐还在往前走，恢复就跳了 3 分钟。
3. **一切增益变更带 fade**：`SetChannelGain / SetChannelMuted / StopChannel` 都接受 `fade_seconds`
   （默认 0.05，音乐可 0.3）。内部平滑；硬切 = click。`fade = 0` 也至少平滑 ~1ms。
   `SetChannelGain` 的语义是 **target + 时长**，不是瞬时值。
4. **`StopChannel` 语义**：释放该 channel 上所有 voice（含循环 / 常驻的），**不动 `gain` / `muted` / `paused`**
   （否则切歌后音量自己跳回 1.0，很意外）。
5. **常驻 voice（loop / 流式）**：每通道最多 1 个；不参与 auto-recycle、不参与 top-k；
   只由 `StopChannel` / 下一次常驻 `Play` 替换。**一次性请求不能挤掉常驻 voice**（正在播的不被抢占）。
6. **溢出策略（top-k 批量接纳）**：
   槽位满时，**每 block 批量**收集本 block 到达的一次性请求，按 `(增益, seq)` 降序接纳前 `k` 个
   （`k` = 空槽数），其余计入 `dropped_limit`。
   - **不做先到先得**（会让响的枪声被远处细小声音挤掉；这里只比 `gain`，衰减已在用户侧算完）
   - **不抢占正在播的 voice**（one-shot 中途掐断听感很差）
   - tie-break 固定为到达序号 `seq` → 保证确定性
   - 优先级不设独立字段（v1）：要「谁更该响」就分通道（枪声 / 脚步各自一个 channel）
7. **同 block 同 clip 叠加要错开**：同一 block 到达的多份会**同一样本起播** → 相位叠加（+6dB、发空）。
   引擎提供**可选 jitter**：pitch ±5%、gain ±2dB（折算为线性增益）、起始偏移 0–20ms；自有 PRNG + `random_seed`，
   默认开、可关。**仅一次性 one-shot**（`loop_count == 1` 且 `kPreload`）生效；循环 / 长音不做。
8. **可听性裁剪不做（归用户）**：距离衰减已移出引擎（§1），引擎没有「衰减后增益」这个概念，
   也不设 `min_gain` / `dropped_inaudible`。用户觉得不值得发就别调 `Play`（或传 `gain = 0`）。
9. **浮点累加、不 clip**：混音全程 float32，末级到设备才转换；总线上留 headroom，master 挂 limiter
   （v1 可先 soft-clip，标 TODO）。缓冲累加 = HDR，限幅 = tone map。
10. **线程**：游戏线程只入队（无锁队列、预分配）；音频线程/回调**零 malloc、零锁、零 IO、零日志**。
    结束回调跑在**音频线程** → 只允许写事件/标志，不能直接改 channel 槽位（下一帧主线程处理）。
11. **确定性（重要：只限离线路径）**：
    用户接口一律**秒**（同 OpenAL / Web Audio 的惯例；低层回调才用帧），进引擎后按 `sample_rate`
    量化成整数帧（舍入规则固定）——同一份「请求时间轴」在 `null_device + AdvanceFrames` 下
    **逐样本可复现**（固定槽位求和顺序 + 固定 block + seed 决定 jitter）→ 可出 gold。
    **真机路径不可复现**：输出挂在设备时钟上，缓冲块大小 / 时钟漂移 / 设备端重采样都是外部变量；
    所以真实声卡路径**不做逐样本闭环测试**（只做冒烟：不崩、能出声、计数对）。
12. **采样率**：内部统一 48k；设备不是 48k 时在设备端重采样，不改 clip 数据。
13. **3D 衰减参考公式（用户侧，引擎不实现）**：`gain = clamp(d0 / max(d0, dist), 0, 1) * ...`，
    `dist = |position - listener|`；2D 游戏直接把「离屏幕中心的距离」套同一个 `gain` 传进来即可。
    参考实现可以以后当上层 helper（不进口 `interface/audio.h`）。

---

## 6. 引擎 / 用户 分工

| 事 | 谁 |
|---|---|
| 收一次性 / 循环请求、求和进 channel | 引擎 |
| channel 槽位上限 + top-k 接纳 | 引擎 |
| 同 block jitter（仅一次性 one-shot，可关） | 引擎 |
| 距离衰减 / panning（按自己的世界算 `gain`） | 用户 |
| **不要在多帧重复发射同一事件**（脚步只在触地帧发） | 用户 |
| 事件语义（该不该发、发多少个） | 用户 |
| 通道增益 / 静音 / 暂停 / 切歌（`StopChannel` / 替换） | 用户（调引擎接口） |
| 槽位数与通道划分（枪声 16、音乐 2） | 用户（`CreateChannel`） |

一句话：**用户管「该不该发」，引擎管「发进来的怎么排队、怎么混」。**

---

## 7. Clip 格式与加载策略

| 用途 | 格式 | 加载 |
|---|---|---|
| 短音效 | 16-bit PCM **WAV** | `Preload`（常驻）— 循环点精确、无解码延迟 |
| 音乐 / 环境长音 | **Ogg Vorbis** | `Stream`（独立解码线程；v1 只能走常驻 voice 路径） |

- **不用 MP3**：编码器 delay/padding 约 1100 样本 → **无缝循环天生做不到**。
- 立体声 / 单声道都行（引擎不做空间化 / panning；要单声道由用户自己选素材）。
- 采样率统一 48k。
- 解码：miniaudio 内置（wav/flac/mp3/ogg-vorbis）。

---

## 8. 接口

**已落头文件**：`tools/jpov/interface/audio.h`（v0 设计，M0；`JPOV::CreateAudio` 随 M1 接入 `jpov.h`）。

要点：

- `AudioConfig`：`sample_rate` (48k) / `block_frames` (256) / `max_channels` (16) /
  `null_device` / `random_seed`。
- `LoadClip(path, load = kPreload)`：`kPreload` 同步解码；`kStream` 登记流式源。
- `CreateChannel({max_voices, gain, overflow})`：分配槽位。
- `SetChannelGain(ch, gain, fade)` / `SetChannelMuted(ch, muted, fade)` /
  `SetChannelPaused(ch, paused)` / `StopChannel(ch, fade)`。
- `Play(ch, clip, {gain, pitch, loop_count, fade_in_seconds, jitter})`：**唯一入口**。
  `loop_count = 1` = 一次性；`N > 1` / `-1`（无限循环）= 常驻 voice；`kStream` 只能走常驻路径。
  替换语义：已有常驻 voice 时旧的按 `fade_in_seconds` 淡出（交叉淡化需 `max_voices >= 2`；
  1 槽通道退化为先淡出后起播）。切歌就走这条。
- `ChannelPosition(ch)` / `ChannelIsPlaying(ch)` / `Stats()`。
- `AdvanceFrames(n)`：仅 `null_device`（headless 确定性推进）。
- 单位：一律**线性 gain + 秒**；dB 只在 UI 层。

---

## 9. 与 JPOV 的集成

- 位置：`tools/jpov/interface/audio.h`（独立 `cc_library` `audio`）+ `tools/jpov/src/audio/`。
- `jpov.h` 暴露（M1 已接入）：`std::unique_ptr<jpov::Audio> CreateAudio(const AudioConfig&)`
  （同 `CreateCloudServer` 模式）。
- 宿主**每帧不需要 tick audio**（音频线程自走）；要跟帧对齐查 `ChannelPosition()` 或本帧发请求。
- **无设备后端**（`null_device`）：按 block 推进样本时钟、**真跑混音** → headless/CI 可测，
  可出 gold（master 输出写 WAV，比 RMS / 峰值 / dropped 计数）。这是 JPOV「可自测」哲学的直接要求。
  确定性只存在于这条路径（同请求时间轴 + 同 block + 同 seed ⇒ 逐样本一致）；真机路径不做闭环测试（§5.11）。
- 时间单位：用户侧一律**秒**（专业底层库的惯例：OpenAL / Web Audio 用秒，Wwise / FMOD 用毫秒；
  低层设备回调才用 PCM 帧，如 miniaudio 的 `ma_device` 按帧要数据）；
  引擎内部按 `sample_rate` 量化成整数帧。
- 时间源：**不接 `FrameTime`**（音频时钟是设备时钟）；Init 后单调向前。
- 隔离：不做声学 DSP，不碰渲染管线；与现有模块互不影响（GL-free，可脱离 GL context 单测）。

---

## 10. 底层库选型：**miniaudio**

需求（Danis）：和 OpenGL 差不多 level、跨平台友好、长期有效。

**结论：miniaudio（vendoring 进 `third_party/miniaudio-static/`，同 ufbx 模式）**，
并且我们只让它当「后端」——`interface/audio.h` 是稳定 API（类似 GL API），miniaudio 是实现细节（类似 ANGLE），可替换。
**具体分工：`ma_device` 设备 I/O + 解码器（wav/ogg → PCM）归 miniaudio；
槽位/闸门/求和/fade/pitch 重采样归我们自己的 block mixer**（理由：可测试性，见 §12）。

| 候选 | 许可证 | 结论 |
|---|---|---|
| **miniaudio** | 0BSD / MIT-0（无署名要求），单文件 C，**0 依赖** | ✅ 选它 |
| OpenAL Soft | LGPL-2.0+；Apple 自 10.15 弃用 OpenAL API | ❌ 静态发布包要背 LGPL 重链接义务；macOS 长期风险 |
| SDL3 audio | zlib | 要为音频拖进整个 SDL；JPOV 用 GLFW，不搭 |
| SoLoud | zlib/MIT | 单人维护、社区小；长期性不如 |
| libsoundio | MIT | 2016 后基本停更 ❌ |
| FMOD / Wwise | 商业 | 中间件级别（带管线/编辑器），不是「OpenGL level」 |

miniaudio 对本设计的适配点：

- 平台：WASAPI（Win）/ CoreAudio（macOS）/ ALSA·PulseAudio·JACK（Linux）/ AAudio（Android）/
  Web Audio；**GLFW 已是这套平台抽象，miniaudio 的粒度与之相当**。
- 自带：解码（WAV/FLAC/MP3/Vorbis）、重采样、混音（`ma_engine` / 节点图）、3D 距离衰减、
  结束回调、PCM 帧级调度（`ma_sound_set_start_time_in_pcm_frames`）。
- **长期有效性**：单文件 vendoring，源码就在我们仓库里（同 ufbx / stb / glfw-static）。
  上游停止也不会「失效」——你拥有副本，可以只修自己用的那一小段。
  「有标准委员会背书」在音频领域没有 OpenGL 那样统一的东西，OpenAL 是最接近的但上面已否。
- 我们的槽位 / 闸门 / top-k / 统计 / 无设备后端 **全在 `src/audio/` 这层**，不依赖 miniaudio 的高层策略。

**不做的事**：不用 `ma_engine` 的高层策略（虚拟化 / 节点图 / 自带 fade / 求和）——
那些行为不可见、计数不可断言（见 §12）；我们用 `ma_device` 回调自己填 buffer，
block mixer 就写在 `src/audio/` 里（接口不变，§3 的槽位模型本来就按这个写）。

---

## 11. 分期

| 期 | 内容 |
|---|---|
| M0 | 本文 + `interface/audio.h`（✅ 本 PR） |
| M1 | **核心 + null_device 已实现（2026-12-24 本 PR）**：WAV 解码、`AudioMixer`（槽位/闸门/fade/loop/pause/stop/jitter/替换）、`jpov::Audio` 门面（事件环 + 通道信箱 + `AdvanceFrames`）。**未做**：miniaudio `ma_device` 真机后端、`kStream` 流式 |
| M2 | 槽位闸门 + top-k + stats；`loop_count`（N / -1）+ 替换/交叉淡化 + Stop/Pause + 静音三态 |
| M3 | jitter（同 block 同 clip 错开）；距离衰减已移出引擎（用户算 gain） |
| M4 | Stream（ogg 解码 + 流式 voice） |
| M5 | null_device 后端 + 单测 + gold |

---

## 12. 测试策略（单测覆盖到哪一层）

问题：混音若交给第三方库（`ma_engine`），求和/重采样/淡化都不可见、也难断言，
「gold 混音结果」成了第三方内部实现的指纹。

**结论：把需要断言的东西全部握在自己手里。**

- miniaudio 只做 **设备 I/O**（`ma_device` 回调，由我们填 buffer）与**解码器**（wav/ogg → PCM）。
- **槽位 / 闸门 / 求和 / fade / pitch 重采样 / loop 计数是我们自己的 block mixer**（`src/audio/`）：
  固定槽位顺序 float32 累加、固定公式。→ 可见、可控、跨版本稳定。
- `null_device + AdvanceFrames` 走同一个 mixer（只是不推给声卡）：
  同请求时间轴 + 同 seed ⇒ **float 输出逐样本一致**；没有外部噪声源。

分四层，单测覆盖 L1–L3，L4 只做冒烟：

| 层 | 测什么 | 怎么测 |
|---|---|---|
| **L1 纯逻辑**（不碰音频数据） | top-k 接纳、槽位/free list、`loop_count` 计数与回收、jitter（seed 决定）、替换/交叉淡化状态、pause/mute/gain 目标、`Stats` | 直接断言状态 / 事件表；不跑 mixer |
| **L2 引擎 block mixer**（离线） | 同 block 同 clip 叠加、fade 无 click、gain 乘、loop 接缝、pitch 量化边界 | `null_device + AdvanceFrames` → float/WAV：同平台逐样本 hash 或 block RMS/peak gold（容差），配关键事件断言 |
| **L3 用户业务逻辑**（如 3D 枪声合并） | 「世界状态 → `Play` 请求」的合并 / 去重 / 衰减 / gain | 业务逻辑写成**纯函数**：输出 `PlayRequest` 列表；用 recording/fake `Audio` 断言请求（次数 / channel / clip / gain 范围 / 是否被闸门丢）。不开设备、不赌波形 |
| **L4 真机** | 不崩、出声、计数对 | 冒烟测试；不做闭环 / 不做 gold（§5.11） |

**「3D 枪声合并」具体怎么测**：

1. 合并逻辑做成不依赖 `Audio` 的纯函数：`(帧事件, 听者, 表) → vector<PlayRequest>`。
   单测断言「一帧 23 个枪声事件 → 合并成 4 条；channel=gun（16 槽）；gain 按距离降序…」。
   这是最值钱、全确定性的那层——**不需要音频库、不需要 gold 波形**。
2. 想端到端：`null_device` 建 `Audio`，把纯函数输出逐条 `Play`，`AdvanceFrames` 跑 N 个 block，
   断言 `Stats()`（played / dropped_limit / active_voices）与 `ChannelPosition()`。
3. 需要波形才做 L2 gold。**不要**断言「3D 场景的波形听起来对」——听感靠素材验收。

**为什么不用第三方输出做 gold**：miniaudio 的 pitch/重采样/求和随版本、SIMD、平台变；
跨平台比波形必炸，同平台同版本也只是偶然。自己 mixer 数学固定（插值/累加顺序写死），gold 才站得住。

**算力预算（自持 mixer 吃不吃紧）**：

- 一个 voice 一个 block（256 帧，48k 下 5.33 ms）：采样取值 + 线性插值（pitch）+ 乘 gain + 累加
  ≈ 256 × ~10 flops ≈ **3k flops**。
- 满配 64 voice：≈ 200k flops/block ≈ **37 MFLOP/s**（单核标量 2–10 GFLOP/s → 约 0.5–1% 一个核）；
  内存读 ≈ 64 × 48k × 4 B ≈ 12 MB/s。升到 4-tap cubic（更好 pitch 质量）也只是倍量级。
- fade/gain 平滑：每 block 一次（或每样本一个乘加），忽略不计。
- 结论：**算力不是瓶颈，也不是需要专业第三方算法的环节**——求和 + 增益斜坡 + 插值重采样都是教科书 DSP，
  自己写几十行；真正该交第三方的只有 **解码器**（ogg/vorbis）与 **设备 I/O / 设备端采样率转换**
  （miniaudio 的 `ma_device` + `ma_resampler`）。
- 实现注意：固定累加顺序（逐槽位、float32）保确定性；pitch 插值公式写死（先线性，质量不够再换固定 4-tap cubic）；
  fade 到 0 时开 FTZ / 加极小值防 denormal；不需要 SIMD（真要加也是后面的事）。

### 12.1 输出音频格式（gold 用什么存）

**gold 存裸 float32 PCM（`.f32`，小端，头文件无）**，不要拿 WAV/OGG/16-bit 做 gold：

- 裸 float32 = mixer 的原样输出：可直接 `memcmp` / 逐样本求最大误差，不用解析容器。
- WAV （哪怕 32-bit float WAV）：容器头会随写法、`fmt` 扩展、padding 变；只作为**人听/调试**的导出格式。
- 16-bit PCM：量化会丢精度，还引入舍入/dither 选择（gold 变脆），只用于最终出货/设备。
- 不要 OGG/MP3/FLAC：有损、编解码器版本相关，压根不可做逐样本 gold。
- 不用 `.npy`：拉 numpy/平台字节序变数；裸 little-endian f32 最简单。

约定：

- 文件：`<name>.f32`（interleaved float32，声道数由 sidecar 定；单测首选 **mono**，减少格式变数），
  旁边 `<name>.json` 记 `sample_rate / channels / frames / seed / script（或 script 的 hash）`。
- gold 文件小而少（0.1–0.5 s/例，只留最关键的几个情形），不要往仓库塞几 MB 音频。
- 比对：主判 **逐样本容差**（`max|a-b| <= eps`，eps 固定写成常量，如 1e-5；同机应能 bit-exact，容差只是防编译器 FMA / 平台差）
  + 关键指标（峰值、RMS、dropped 计数、事件时刻）。测试失败时先比峰值/RMS 定位大致错在哪段，再拉波形。
- 人听用导出：同一个 f32 buffer 再包一层 WAV（32-bit float 或 16-bit）写 `output/`，不参与断言。

### 12.2 类的划分：Mixer 是独立的多帧生命周期对象

**是** —— 「多帧持久状态」正好是 Mixer 的本体，不是一个函数能能装下的：

```cpp
// src/audio/mixer.{h,cc}（无 GL、无 miniaudio、单线程、无分配）
class AudioMixer {
 public:
  AudioMixer(int sample_rate, int channels, uint64_t seed);

  // 每个 block 边界调用一次：应用本 block 到达的命令（由 Audio 从队列弹出或测试直接喂）
  void BeginBlock(std::span<const AudioCommand> cmds);
  // 推进一个 block，写出 interleaved float32（channels × frames）
  void ProcessBlock(float* out, int frames);

  const AudioStats& stats() const;
  const MixerState& state() const;
};
```

- **持久状态全在这里**：槽位表/free list、每 voice 的播放位置 / `loop_count` 剩余 / fade 当前值 / 替换中旧 voice、
  每通道 gain / muted / paused / 停淡出中、PRNG 状态（jitter）、统计。
- **无时间参数**：每次 `ProcessBlock(frames)` 就推进一个 block（确定性时钟）；`null_device` 就是循环调它，
  真机是设备回调调它。
- **`Audio`（门面）不碰 DSP**：`jpov::Audio` 只做 id / ClipStore / 线程安全命令队列 / 设备
  （`Audio` 拥有一个 `AudioMixer`，在 block 边界把队列弹空调 `BeginBlock`，再 `ProcessBlock`）。
- 所以单测可以**完全不碰 `Audio` 门面和 miniaudio**：直接 `AudioMixer` + 脚本化的命令时间轴
  → 输出 f32 → 对 gold。`Audio` 门面自己只测「队列/ID/生命周期耦合」（可用 null_device）。

**分层收束**：`Audio`（门面/线程/资源） → `AudioMixer`（确定性多帧混音） → 纯数据（voice 槽 / 通道 / 命令）。
每一层都能单独构造测试，用户业务（3D 枪声合并）接在 `Audio` 外面当纯函数。

### 12.3 `Audio`（门面）↔ `AudioMixer` 的配合机制

两条路径穿过门面/Mixer 边界，**全都定长、无分配、音频线程无锁**：

| 路径 | 内容 | 谁写 | 谁读 | 复杂度 |
|---|---|---|---|---|
| **事件环**（MPSC，预分配） | 只有 `Play` 命令（POD：ch / clip / params / seq） | 任意线程 `Audio::Play` | 音频线程在 block 边界一次性弹空 | O(1) push/pop；满了丢并计 `dropped_queue` |
| **通道信箱**（每通道几个 atomic 字段） | `gain_target` / `fade_frames` / `muted` / `paused` / `stop_epoch` | 任意线程 `Set*` / `StopChannel` | 音频线程每个 block 边界采样并与本地镜像 diff | O(max_channels)；后写覆盖前写，天然合并 |

- **控制不排队用**：`SetChannelGain` 调 100 次只是 100 次写同一个 atomic，block 边界只读一次 → 不可能堆栈/×
  不存在「控制命令把事件环挤爆」。`StopChannel` = `stop_epoch++`；音频线程发现 epoch 变化就拉一个
  `stop_mult` 1→0 的淡出，淡完释放该通道全部 voice；**不动**用户 gain/mute/pause。
- **Clip 生命周期**：`LoadClip/UnloadClip` 在非音频线程；voice 持有 clip 的原子引用；
  音频线程最后一个引用释放时**不释放内存**，只把 clip 放进 retire 表，由非音频线程回收
  （音频线程零 free）。
- **`null_device` 与真机走同一条路**：真机是设备回调里 `BeginBlock + ProcessBlock`；
  `AdvanceFrames(n)` 就是循环调它（n 帧按 `block_frames` 切片，最后一片可小于 block）。

**一个 block 里发生的事（顺序固定）**：

```
BeginBlock(cmds):
  1. 弹空事件环（按到达 seq 排序），O(n)
  2. 逐通道读信箱 diff，更新本地目标/淡出状态，O(C)
  3. 逐通道接纳：
     · 一次性：k = 空槽数；n <= k 全接；n > k → 按 (gain, seq) 取 top-k
       （小顶堆 / nth_element，O(n log k)，k <= 64；**不是全排序**）
     · 常驻：每通道最多 1 个；新请求 → 旧的进淡出槽、新的淡入；
       max_voices == 1 时进 pending（只留最新一个）
ProcessBlock(out, frames):
  4. 逐通道、逐槽位（**固定下标顺序**）累加 float32：
     读 pos → 线性插值(pitch) → loop 回绕（比较+减法，不用 %）→ 逐样本线性 ramp（voice fade × channel gain × mute × stop × pause 门）
  5. 释放结束的槽位（O(1) 回 free list）；更新 stats
```

**复杂度上界**（V = 当前存活 voice 数 ≤ Σ max_voices，C ≤ 16）：

- 每个 block：O(n log k + C + V × frames)，每样本每 voice 约 10 flops。
- 内层循环**无分配、无锁、无 hash、无除法**（`1/fade_frames`、`1/sample_rate` 在 block 外预计算），
  只有乘加、比较、加减。
- V 是构造期定死的（无全局池、不动态扩容）→ 最坏情况早已知；n 有事件环容量上界，丢了也有计数。

**容易出坑的地方（已逐一堵上）**：

1. **top-k**：不做全排序（n 大时 n log n 不可控）→ 小顶堆 O(n log k)，k 小；tie-break 用 seq 保确定性。
2. **控制命令膨胀**：不排队，用通道信箱合并（上表）。
3. **loop 回绕的 %**：内层循环不能有除法 → 比较减；pitch 上限小，最多 while 两次。
4. **音频线程里 free**：Clip 退役走 retire 表（非音频线程回收）；voice 槽位预分配不 free。
5. **淡入淡出用 exp/pow 平滑**：库函数随实现/平台变 → 用**逐样本线性 ramp**（纯四则），既确定又不 click。
6. **暂停语义**：暂停 = 时间轴冻结 + 输出门控到 0（带 ramp），不是「重复输出当前样本」；恢复后位置接着走。
7. **流式（kStream）**：单独解码线程 + 每流一个环形缓冲；音频线程只负责「下一帧从哪拉」，
   欠载就出静音 + 置标志（不阻塞不等待）——混音器本身完全不感知解码。
8. **跨淡替换**：重槽最多 2 个（old fade-out / new fade-in），1 槽通道用一个 pending 槽（后来者覆盖）。

---

---

## 13. 待拍板（本草案的开放项）

1. **scheduled start**（音游 / 踩点）——v1 不做，接口预留。
2. **距离衰减 / 空间化**：已移出引擎（§1 / §5.13）——用户按自己的世界（2D 或 3D）算好 `gain` 传入。
   以后顶多加不进 `interface/audio.h` 的上层 helper。
3. **master limiter 形态**：v1 先 soft-clip？
4. **`jitter` 的默认值**：头文件暂定 ±5% pitch / ±2dB / 0–20ms，待实测调。
5. **采样率**：48k 固定够不够（某些素材 44.1k → 重采样有没有质量投诉）。
6. **`Audio` 是否需要 `ChannelCount()` / 通道枚举**：v1 先不做，id 由 Create 返回。

**已定**（原开放项）：命名 `JPOVAudio` / 与 JPOV 同包（§2）；无全局池（§3）；通道无销毁接口（§3）；
单入口 `Play` + `loop_count`（§4）；引擎不做距离衰减 / 空间化（§1）；
切歌 = 常驻 voice 替换语义 + `max_voices >= 2`（§4/§8）；底层库 miniaudio（§10）。
