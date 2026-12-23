# JPOV Audio 设计（v0 · 讨论稿）

> 日期：2026-12-23（Danis 讨论 → 梳理）。
> 缘起：问「游戏音频合成是不是大坑」→ 结论是**走播放/混音路线，不做实时合成**；
> 引擎只做「收 one-shot → 求和进 channel」，**流量由用户管，槽位闸门由引擎管**。
> 本文记录对象模型、接口草案、语义细则、引擎/用户分工与分期。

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

**依赖**：miniaudio（单文件 C，0BSD/MIT）—— 解码、重采样、设备层都交给它，
不自造解码器/重采样器。

---

## 2. 命名

- **代码层叫 `audio`**：`tools/jpov/src/audio/`、`tools/jpov/interface/audio.h`、namespace `jpov::audio`。
  理由：仓库现有模块全是功能名（`skydome` / `particles` / `volume_fire` / `csm_v2`），
  没有 "XxxInitial" 式品牌缩写；再造一个缩写只会在找文件时多一层翻译。
- **JPOA** 可作为口头 / README 里的别名（"JPOV Audio"），**不进标识符**。
  "Point of Audio" 语义上不成立（POV 是"视角"，音频没有 point），
  且 "POA" 在英文里另有含义。要品牌感，README 写 `JPOV Audio (JPOA)` 足够。
- 本文档：`docs/jpov_audio_design.md`。

---

## 3. 对象模型（三层）

| 对象 | 说明 | 生命周期 |
|---|---|---|
| **Clip** | 只读 PCM（解码/重采样到 48k）。按 `ClipId` 引用，可被多个 voice 共享 | 资源层持有；可 `Preload`（常驻）或 `Stream`（流式） |
| **Voice** | 一次播放实例。固定槽位、预分配、播完回池 | 池子 / channel 负责 |
| **Channel** | 求和节点 + 槽位表 + 闸门策略 + 通道级增益/静音/暂停 | 宿主创建、长期存在 |

**Channel 把「求和总线（bus）」和「并发闸门（polyphony group）」合成了一个对象** ——
这是有意的简化（音乐 channel 只有 1 个槽位，枪声 channel 16 个）。
代价是要在头文件里把两套语义写清（§5），收益是用户只需理解一个概念。

```
Channel {
  Slot slots[max_voices]          // 定长数组（不是 hash 表）
  float gain; bool muted, paused;
  OverflowPolicy overflow;        // kKeepLoudest | kDropNewest
  Stats { dropped_limit, dropped_pool, dropped_inaudible }
}
```

槽位表用**定长数组 + free list**，索引寻址 O(1)；没有理由用字典。
按 clip 的并发统计用 `uint16_t active_count[clip_count]` 单独维护。

---

## 4. 两类播放入口

```cpp
// 第一类：one-shot —— 槽位 / 池子回收
void PlayOneShot(ChannelId ch, ClipId clip, const OneShotParams& p);

// 第二类：channel-owned —— pin，不自动回收，只由 Reset / 暂停 / 增益 操作
void PlayChannelVoice(ChannelId ch, ClipId clip, const VoiceParams& p);  // loop / 长音频
```

两者走**同一条混音路径**，差别只在「**谁负责结束**」：

- **one-shot**：播完自动置空槽位 → 归池。
- **channel voice**：`loop=true` 永不"播完"（或长音频），**pin 住，不参与自动回收、不参与 steal**，
  只能由 `ResetChannel`（或下一次 `PlayChannelVoice`）释放。
  > 不 pin 会发生什么：一帧来 20 个脚步，池子满 → 按优先级 steal → **正在放的 BGM 被挤掉**。

所以「音乐 = 特殊形式的 one-shot」在文档上成立，在实现上是**同一个 voice 结构 + `loop/pin` 标志**；
入口分开只是为了让生命周期显性。

---

## 5. 语义细则（写进头文件契约）

1. **请求生效点**：`Play*` 入队，音频线程在下一个 block 边界（256 帧 ≈ 5.33ms @48k）处理 → 延迟 ≤ 1 block。
   样本级同步起播（scheduled start）不是 v1。
2. **静音 / 暂停 / 停止 是三件事**：

   | 操作 | 时间轴 | 资源 |
   |---|---|---|
   | `SetChannelGain(ch, 0, fade)`（或 `SetChannelMuted`） | 继续走 | 还在 |
   | `SetChannelPaused(ch, true)` | 冻结 | 还在 |
   | `ResetChannel(ch, fade)` | 停 | 释放槽位 |

   「关闭音乐」= 音量清零**不等于**停止；**暂停必须单独有**，否则暂停时音乐还在往前走，恢复就跳了 3 分钟。
3. **一切增益变更带 fade**：`SetChannelGain / SetChannelMuted / ResetChannel` 都接受 `fade_seconds`
   （默认 0.05，音乐可 0.3）。内部一阶平滑；硬切 = click。
   `SetChannelGain` 的语义是 **target + 时长**，不是瞬时值。
4. **`ResetChannel` 语义**：释放该 channel 上所有 voice，**不动 `gain` / `muted` / `paused`**
   （否则切歌后音量自己跳回 1.0，很意外）。
5. **loop voice 的 pin**：不参与 auto-recycle、不参与池满 steal；只由 `ResetChannel` /
   下一次 `PlayChannelVoice` 替换。
6. **溢出策略（top-k 批量接纳）**：
   槽位满时，**每帧批量**收集本帧请求，按 `(衰减后有效增益, 优先级, seq)` 降序接纳前 `k` 个
   （`k` = 空槽数），其余计入 `dropped_limit`。
   - **不做先到先得**（会让贴脸枪声被远处枪声挤掉）
   - **不抢占正在播的 voice**（one-shot 中途掐断听感很差）
   - tie-break 必须固定（`seq`）→ 保证确定性
7. **同帧同 clip 叠加要错开**：同一 block 到达的多份会**同一样本起播** → 相位叠加（+6dB、发空）。
   引擎提供**可选 jitter**：pitch ±5%、gain ±2dB、起始偏移 0–20ms；用自有 PRNG + seed
   （`SetRandomSeed`），默认开、可关。
8. **可听性裁剪**：3D 请求先算衰减后增益，`< min_gain`（默认 0.003 ≈ −50dB）**不创建 voice**，
   计入 `dropped_inaudible`（与 `dropped_limit` / `dropped_pool` 分开统计）。
9. **浮点累加、不 clip**：混音全程 float32，末级到设备才转换；总线上留 headroom，master 挂 limiter
   （v1 可先 soft-clip，标 TODO）。缓冲累加 = HDR，限幅 = tone map。
10. **线程**：游戏线程只入队（无锁队列、预分配）；音频线程/回调**零 malloc、零锁、零 IO、零日志**。
    `ma_sound` 结束回调跑在**音频线程** → 只允许写事件/标志，不能直接改 channel 槽位
    （下一帧主线程处理）。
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
| 槽位数与通道划分（枪声 16、音乐 1） | 用户（`CreateChannel`） |

一句话：**用户管「该不该发」，引擎管「发进来的怎么排队、怎么混」。**

---

## 7. Clip 格式与加载策略

| 用途 | 格式 | 加载 |
|---|---|---|
| 短音效 | 16-bit PCM **WAV** | `Preload`（常驻）— 循环点精确、无解码延迟 |
| 音乐 / 环境长音 | **Ogg Vorbis** | `Stream`（独立解码线程） |

- **不用 MP3**：编码器 delay/padding 约 1100 样本 → **无缝循环天生做不到**。
- **3D 音源必须是单声道 clip**（立体声没法空间化）；音乐 / UI 才用立体声。
- 采样率统一 48k。
- 解码：miniaudio 内置（wav/flac/mp3/ogg-vorbis）。

---

## 8. 接口草案（`interface/audio.h`）

```cpp
namespace jpov::audio {

using ClipId = uint32_t;
using ChannelId = uint32_t;   // 或 index+generation，见 §11.1

struct InitDesc {
  uint32_t sample_rate  = 48000;
  uint32_t block_frames = 256;
  int      max_channels = 16;
  bool     null_device  = false;   // 无设备后端：测试/CI（§9）
  uint64_t seed         = 1;
};

struct OneShotParams {
  float gain    = 1.0f;            // 线性
  float pitch   = 1.0f;
  bool  spatial = false;
  Vec3  position{};
  bool  jitter  = true;
};

struct ChannelDesc {
  int            max_voices = 1;   // 音乐 = 1，枪声 = 16
  float          gain       = 1.0f;
  OverflowPolicy overflow   = OverflowPolicy::kKeepLoudest;
};

class Audio {
 public:
  bool Init(const InitDesc&);
  void Shutdown();

  ClipId LoadClip(const std::string& path, ClipLoadDesc);
  void   UnloadClip(ClipId);

  ChannelId CreateChannel(const ChannelDesc&);
  void SetChannelGain(ChannelId, float target, float fade_seconds);
  void SetChannelMuted(ChannelId, bool, float fade_seconds);
  void SetChannelPaused(ChannelId, bool);
  void ResetChannel(ChannelId, float fade_seconds);

  void PlayOneShot(ChannelId, ClipId, const OneShotParams&);
  void PlayChannelVoice(ChannelId, ClipId, const VoiceParams&);  // loop/长音频，pin
  void CrossfadeChannel(ChannelId, ClipId, float seconds);       // 可选（§11.2）

  float ChannelPosition(ChannelId);   // 秒；进度条 / 同步触发
  bool  ChannelIsPlaying(ChannelId);
  Stats GetStats();                   // dropped_limit / dropped_pool / dropped_inaudible / active_voices
};

}  // namespace jpov::audio
```

- 单位：接口一律**线性 gain（0..1）+ 秒**；dB 只在 UI 层。
- `SetChannelGain` 是 target + 时长，不是瞬时值。

---

## 9. 与 JPOV 的集成

- 位置：`tools/jpov/interface/audio.h`（独立 `cc_library` `audio`）+ `tools/jpov/src/audio/`
  （miniaudio 封装、channel/slot/mixer）。
- `jpov.h` 暴露：`CreateAudio(InitDesc)` / `DestroyAudio`。宿主**每帧不需要 tick audio**
  （音频线程自走），可提供 diagnostics 接口。
- **无设备后端**（`null_device`）：按 block 推进样本时钟、**真跑混音** → headless/CI 可测，
  可出 gold（master 输出写 WAV，比 RMS / 峰值 / dropped 计数）。这是 JPOV「可自测」哲学的直接要求。
- 线程：音频线程独立，与渲染帧（60Hz）解耦；需要跟帧对齐的东西用 `ChannelPosition` 或本帧发请求。
- 时间源：**不接 `FrameTime`**（音频时钟是设备时钟）；Init 后单调向前。
- 隔离：不做声学 DSP，不碰渲染管线；与现有模块互不影响。

---

## 10. 分期

| 期 | 内容 |
|---|---|
| M0 | 本文 |
| M1 | miniaudio 设备 + Clip(Preload) + Channel + one-shot 求和 + 通道增益/fade |
| M2 | 槽位闸门 + top-k + stats；loop/pin + Reset/Pause + 静音三态 |
| M3 | 3D 衰减 + 可听性裁剪 + jitter |
| M4 | Stream（ogg）+ Crossfade / A-B + scheduled start（可选） |
| M5 | null_device 后端 + 单测 + gold |

---

## 11. 待拍板（开放项）

1. **通道数与 id**：`max_channels` 16 够吗？`ChannelId` 要不要 generation 防悬空？
2. **切歌形态**：A/B 两个 music channel 轮换，还是 `CrossfadeChannel` 内部短暂并存？
   （真·crossfade 需要旧曲淡出 + 新曲淡入重叠 300ms，单 slot 装不下。）
3. **`PlayChannelVoice` 替换策略**：已有 voice 时替换（带短 fade）还是报错？建议替换。
4. **scheduled start**（音游 / 踩点）——v1 先不做，接口预留。
5. **3D 衰减模型**：先做 inverse distance + clamp；min/max 距离由谁定（clip 元数据 or 参数）。
6. **`Audio` 的宿主形态**：塞进 `JPOV` 主类（按其他 manager 的样式）还是独立实例。
7. **自持 mixer vs 直接用 `ma_engine`**：建议用 `ma_engine` 的 device / decoder / resample，
   但**槽位、闸门、pin、top-k 全在我们这层**。
8. **master limiter 形态**：v1 先 soft-clip？
