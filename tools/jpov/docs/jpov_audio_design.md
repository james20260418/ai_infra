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
- **channel**：求和总线 + **槽位闸门**（并发上限）+ 通道级增益 / 静音 / 暂停
- **循环音**（音乐、环境底噪）：channel-owned、**pin**、不自动回收
- 3D 距离衰减（可选）

**不做**

- **实时合成（DSP）**：振荡器 / 包络 / 物理建模 / modal 等一律不在这里。
  需要程序化音效 → 离线烘成 WAV 再播。
- HRTF、遮挡/衍射、混响 zone、自适应音乐 transport（预留，不在 v1）
- 音频编辑 / 混音工程

**归属**：与 JPOV 同包发布（不是独立产物）。模块名 **JPOVAudio**。

---

## 2. 命名与代码落点

- 模块名：**JPOVAudio**（口头 / 文档 / README 用）。
- 代码：
  - 用户头文件 `tools/jpov/interface/audio.h`，类 **`jpov::Audio`**，配置 `AudioConfig`，
    句柄 `AudioClipId` / `AudioChannelId`，参数 `AudioOneShotParams` 等（jpov 命名空间，类型带 `Audio` 前缀）。
  - 实现 `tools/jpov/src/audio/`（无 GL 依赖）。
  - 由 `JPOV::CreateAudio(config)` 创建，`std::unique_ptr<jpov::Audio>` 持有（同 CloudServer 模式）。
  - 文档：本文件 `docs/jpov_audio_design.md`。
- 不分拆命名（不用 `JPOA`）：仓库现有模块全是功能名（`skydome` / `particles` / `volume_fire` / `csm_v2`），
  没有 "XxxInitial" 式品牌缩写；"Point of Audio" 在英文里也不成立（POV 是"视角"）。

---

## 3. 对象模型（三层）

| 对象 | 说明 | 生命周期 |
|---|---|---|
| **Clip** | 只读 PCM（解码/重采样到 48k）。按 `AudioClipId` 引用，可被多个 voice 共享 | 资源层持有；`Preload`（常驻）或 `Stream`（流式） |
| **Voice** | 一次播放实例。固定槽位、预分配、播完回槽 | 池子 / channel 负责 |
| **Channel** | 求和节点 + 槽位表 + 闸门策略 + 通道级增益/静音/暂停 | 宿主创建、长期存在（无销毁接口） |

**Channel 把「求和总线（bus）」和「并发闸门（polyphony group）」合成了一个对象** ——
这是有意的简化（音乐 channel 1~2 个槽位，枪声 channel 16 个）。
代价是要在头文件里把两套语义写清（§5），收益是用户只需理解一个概念。

```
Channel {
  Slot slots[max_voices]          // 定长数组（不是 hash 表）
  float gain; bool muted, paused;
  OverflowPolicy overflow;        // kKeepLoudest | kDropNewest
  Stats { dropped_limit, dropped_inaudible }
}
```

- 槽位表用**定长数组 + free list**，索引寻址 O(1)；没有理由用字典。
- **没有全局 voice 池**：总 voice 数 = Σ 各通道 `max_voices`，`CreateChannel` 时静态定死，不动态扩容。
  一个 channel 自己的槽位就是它唯一的资源上限。
- 通道**没有销毁接口**（v1）：创建即长期存在 → `AudioChannelId` 不会悬空（省掉 generation 那套）。

---

## 4. 两类播放入口

```cpp
// 第一类：one-shot —— 槽位自动回收
void PlayOneShot(AudioChannelId ch, AudioClipId clip, const AudioOneShotParams& p);

// 第二类：channel-owned —— pin，不自动回收，只由 Reset / 替换 / 暂停 / 增益 操作
void PlayChannelVoice(AudioChannelId ch, AudioClipId clip, const AudioChannelVoiceParams& p);
```

两者走**同一条混音路径**，差别只在「**谁负责结束**」：

- **one-shot**：播完自动置空槽位。用户拿不到句柄（不能停、不能改）。
- **channel voice**：`loop=true` 永不"播完"（或长音频），**pin 住，不参与自动回收、不参与 top-k 替换**，
  只能由 `ResetChannel`（或下一次 `PlayChannelVoice`）释放。
  > 不 pin 会发生什么：一帧来 20 个脚步，槽位满 → 按 top-k 替换 → **正在放的 BGM 被挤掉**。

所以「音乐 = 特殊形式的 one-shot」在文档上成立，在实现上是**同一个 voice 结构 + `loop/pin` 标志**；
入口分开只是为了让生命周期显性。

---

## 5. 语义细则（已写进 `interface/audio.h` 契约）

1. **请求生效点**：`Play*` 入队，音频线程在下一个 block 边界（256 帧 ≈ 5.33ms @48k）处理 → 延迟 ≤ 1 block。
   样本级同步起播（scheduled start）不是 v1。
2. **静音 / 暂停 / 停止 是三件事**：

   | 操作 | 时间轴 | 资源 |
   |---|---|---|
   | `SetChannelGain(ch, 0, fade)` / `SetChannelMuted` | 继续走 | 还在 |
   | `SetChannelPaused(ch, true)` | 冻结 | 还在 |
   | `ResetChannel(ch, fade)` | 停 | 释放槽位 |

   「关闭音乐」= 音量清零**不等于**停止；**暂停必须单独有**，否则暂停时音乐还在往前走，恢复就跳了 3 分钟。
3. **一切增益变更带 fade**：`SetChannelGain / SetChannelMuted / ResetChannel` 都接受 `fade_seconds`
   （默认 0.05，音乐可 0.3）。内部平滑；硬切 = click。`fade = 0` 也至少平滑 ~1ms。
   `SetChannelGain` 的语义是 **target + 时长**，不是瞬时值。
4. **`ResetChannel` 语义**：释放该 channel 上所有 voice（含 pin 的），**不动 `gain` / `muted` / `paused`**
   （否则切歌后音量自己跳回 1.0，很意外）。
5. **loop voice 的 pin**：不参与 auto-recycle、不参与 top-k；只由 `ResetChannel` / 下一次
   `PlayChannelVoice` 替换。**one-shot 不能挤掉 pin 的 voice**。
6. **溢出策略（top-k 批量接纳）**：
   槽位满时，**每 block 批量**收集本 block 到达的请求，按 `(衰减后有效增益, seq)` 降序接纳前 `k` 个
   （`k` = 空槽数），其余计入 `dropped_limit`。
   - **不做先到先得**（会让贴脸枪声被远处枪声挤掉）
   - **不抢占正在播的 voice**（one-shot 中途掐断听感很差）
   - tie-break 固定为到达序号 `seq` → 保证确定性
   - 优先级不设独立字段（v1）：要「谁更该响」就分通道（枪声 / 脚步各自一个 channel）
7. **同帧同 clip 叠加要错开**：同一 block 到达的多份会**同一样本起播** → 相位叠加（+6dB、发空）。
   引擎提供**可选 jitter**：pitch ±5%、gain ±2dB（折算为线性增益）、起始偏移 0–20ms；自有 PRNG + `random_seed`，
   默认开、可关。
8. **可听性裁剪**：3D 请求先算衰减后增益，`< min_gain`（默认 0.003 ≈ −50dB）**不创建 voice**，
   计入 `dropped_inaudible`（与 `dropped_limit` 分开统计）。
9. **浮点累加、不 clip**：混音全程 float32，末级到设备才转换；总线上留 headroom，master 挂 limiter
   （v1 可先 soft-clip，标 TODO）。缓冲累加 = HDR，限幅 = tone map。
10. **线程**：游戏线程只入队（无锁队列、预分配）；音频线程/回调**零 malloc、零锁、零 IO、零日志**。
    结束回调跑在**音频线程** → 只允许写事件/标志，不能直接改 channel 槽位（下一帧主线程处理）。
11. **确定性**：固定槽位顺序求和；jitter 由 seed 决定；block 大小固定 → 同输入同输出，可出 gold。
12. **采样率**：内部统一 48k；设备不是 48k 时在设备端重采样，不改 clip 数据。

---

## 6. 引擎 / 用户 分工

| 事 | 谁 |
|---|---|
| 收 one-shot、求和进 channel | 引擎 |
| channel 槽位上限 + top-k 接纳 | 引擎 |
| 3D 衰减 + 可听性裁剪（给了 spatial 参数时） | 引擎 |
| 同帧 jitter | 引擎（可关） |
| **不要在多帧重复发射同一事件**（脚步只在触地帧发） | 用户 |
| 事件语义（该不该发、发多少个） | 用户 |
| 通道增益 / 静音 / 暂停 / 切歌 | 用户（调引擎接口） |
| 槽位数与通道划分（枪声 16、音乐 2） | 用户（`CreateChannel`） |

一句话：**用户管「该不该发」，引擎管「发进来的怎么排队、怎么混」。**

---

## 7. Clip 格式与加载策略

| 用途 | 格式 | 加载 |
|---|---|---|
| 短音效 | 16-bit PCM **WAV** | `Preload`（常驻）— 循环点精确、无解码延迟 |
| 音乐 / 环境长音 | **Ogg Vorbis** | `Stream`（独立解码线程；v1 仅 `PlayChannelVoice`） |

- **不用 MP3**：编码器 delay/padding 约 1100 样本 → **无缝循环天生做不到**。
- **3D 音源必须是单声道 clip**（立体声没法空间化）；音乐 / UI 才用立体声。
- 采样率统一 48k。
- 解码：miniaudio 内置（wav/flac/mp3/ogg-vorbis）。

---

## 8. 接口

**已落头文件**：`tools/jpov/interface/audio.h`（v0 设计，M0；`JPOV::CreateAudio` 随 M1 接入 `jpov.h`）。

要点：

- `AudioConfig`：`sample_rate` (48k) / `block_frames` (256) / `max_channels` (16) /
  `null_device` / `random_seed`。
- `LoadClip(path, {load})`：`kPreload` 同步解码；`kStream` 登记流式源。
- `CreateChannel({max_voices, gain, overflow})`：分配槽位。
- `SetChannelGain(ch, gain, fade)` / `SetChannelMuted(ch, muted, fade)` /
  `SetChannelPaused(ch, paused)` / `ResetChannel(ch, fade)`。
- `PlayOneShot(ch, clip, {gain, pitch, spatial, position, min_gain, jitter})`。
- `PlayChannelVoice(ch, clip, {gain, fade_in_seconds, loop, spatial, position})`；
  **替换语义**：已有 voice 时旧的按同长度淡出（交叉淡化需通道 `max_voices >= 2`；
  1 槽通道退化为先淡出后起播）。切歌就走这条。
- `ChannelPosition(ch)` / `ChannelIsPlaying(ch)` / `Stats()`。
- `AdvanceFrames(n)`：仅 `null_device`（headless 确定性推进）。
- 单位：一律**线性 gain + 秒**；dB 只在 UI 层。

---

## 9. 与 JPOV 的集成

- 位置：`tools/jpov/interface/audio.h`（独立 `cc_library` `audio`）+ `tools/jpov/src/audio/`。
- `jpov.h` 暴露（**M1 接入**，M0 只有 `interface/audio.h` 头文件）：
  `std::unique_ptr<jpov::Audio> CreateAudio(const AudioConfig&)`（同 `CreateCloudServer` 模式）。
- 宿主**每帧不需要 tick audio**（音频线程自走）；要跟帧对齐查 `ChannelPosition()` 或本帧发请求。
- **无设备后端**（`null_device`）：按 block 推进样本时钟、**真跑混音** → headless/CI 可测，
  可出 gold（master 输出写 WAV，比 RMS / 峰值 / dropped 计数）。这是 JPOV「可自测」哲学的直接要求。
- 时间源：**不接 `FrameTime`**（音频时钟是设备时钟）；Init 后单调向前。
- 隔离：不做声学 DSP，不碰渲染管线；与现有模块互不影响（GL-free，可脱离 GL context 单测）。

---

## 10. 底层库选型：**miniaudio**

需求（Danis）：和 OpenGL 差不多 level、跨平台友好、长期有效。

**结论：miniaudio（vendoring 进 `third_party/miniaudio-static/`，同 ufbx 模式）**，
并且我们只让它当「后端」——`interface/audio.h` 是稳定 API（类似 GL API），miniaudio 是实现细节（类似 ANGLE），可替换。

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
- 我们的槽位 / 闸门 / pin / top-k / 统计 / 无设备后端 **全在 `src/audio/` 这层**，不依赖 miniaudio 的高层策略。

**不做的事**：不在 miniaudio 之上做「自持 mixer」重写；`ma_engine` 负责设备 + 解码 + 重采样 + 求和，
我们只管准入与通道状态。若撞到 `ma_engine` 的限制（如 pin/替换粒度不够），退路是 `ma_device` 回调 + 自己的
block mixer（接口不变，§3 的槽位模型本来就按这个写）。

---

## 11. 分期

| 期 | 内容 |
|---|---|
| M0 | 本文 + `interface/audio.h`（✅ 本 PR） |
| M1 | miniaudio vendoring + 设备 + Clip(Preload) + Channel + one-shot 求和 + 通道增益/fade |
| M2 | 槽位闸门 + top-k + stats；loop/pin + Reset/Pause + 静音三态 |
| M3 | 3D 衰减 + 可听性裁剪 + jitter |
| M4 | Stream（ogg）+ `PlayChannelVoice` 替换/交叉淡化 |
| M5 | null_device 后端 + 单测 + gold |

---

## 12. 待拍板（本草案的开放项）

1. **scheduled start**（音游 / 踩点）——v1 不做，接口预留。
2. **3D 衰减模型**：先做 inverse distance + clamp；min/max 距离由谁定（clip 元数据 or 参数）。
3. **master limiter 形态**：v1 先 soft-clip？
4. **`min_gain` / `jitter` 的默认值**：头文件暂定 0.003 / ±5%±2dB·0–20ms，待实测调。
5. **采样率**：48k 固定够不够（某些素材 44.1k → 重采样有没有质量投诉）。
6. **`Audio` 是否需要 `ChannelCount()` / 通道枚举**：v1 先不做，id 由 Create 返回。

**已定**（原开放项）：命名 `JPOVAudio` / 与 JPOV 同包（§2）；无全局池（§3）；通道无销毁接口（§3）；
切歌 = `PlayChannelVoice` 替换语义 + `max_voices >= 2`（§8）；底层库 miniaudio（§10）。
