// JPOVAudio —— 播放 / 混音 / 通道级控制（用户可见接口）
//
// 定位：只做「把解码好的 clip 播出来、按通道求和、通道级增益 / 静音 / 暂停 / 停止」。
//   **不做实时合成（DSP）**，也不做 HRTF / 遮挡 / 混响 zone / 距离衰减 / panning
//   （音频引擎不知道听者与世界；用户按自己的世界算好线性增益传 gain）。
//   设计（对象模型、语义细则、引擎/用户分工）见 docs/jpov_audio_design.md。
//
// 三层对象：
//   Clip    —— 只读 PCM 资源（AudioClipId）。WAV 预载 / Ogg 流式；可被多个 voice 共享。
//   Voice   —— 一次播放实例。槽位固定、预分配，播完回槽。
//   Channel —— **求和总线 + 槽位闸门（并发上限）+ 通道级增益 / 静音 / 暂停**。
//              把 bus 与 polyphony group 合成一个对象（有意简化）：音乐通道 1~2 槽，
//              枪声通道 16 槽。
//
// 一个播放入口 Play()，用 loop_count 区分生命周期（没有单独的 channel-voice 入口）：
//   loop_count == 1            —— fire-and-forget：播完自动回收；槽位满按 overflow top-k 拒。
//                                 用户拿不到句柄（不能停、不能改）。
//   loop_count != 1（N > 1 或 -1 = 无限循环）
//                              —— 常驻 voice：**每通道最多 1 个**，不参与自动回收 / top-k；
//                                 再次发同类请求 = 替换（旧的淡出、新的淡入）；只由
//                                 StopChannel() 或下一次替换释放。kStream clip 一律走这条。
//   （正在播的 voice 永不被打断 / 抢占——top-k 只在「本 block 到达的请求」之间抢空槽。）
//
// 分工：用户管「该不该发、发多少个、多响（含自身世界的距离衰减）」；引擎管
//   「发进来的怎么排队、怎么混」。
// 并发上限：单通道 = max_voices；全部通道之和 = Σ max_voices，CreateChannel 时静态
//   定死，**不动态扩容**（没有全局池）。
//
// 时间：用户侧一律**秒**（gain 线性、时间秒——同 OpenAL / Web Audio 的惯例；不暴露帧），
//   内部统一按 sample_rate 量化到整数 PCM 帧；引擎时钟是**设备时钟**，不从 FrameTime 取，
//   宿主不需要每帧 tick audio。
//   确定性：只有 null_device + AdvanceFrames（离线混音）可逐样本复现；真机路径受设备时钟 /
//   缓冲抖动影响**不做闭环逐样本测试**（见设计文档 §5.11）。
//
// 线程：
//   · Play / Set* / Stop*：任意线程可调（内部入队，下一个 block 边界生效，
//     延迟 <= 1 block）。音频线程独立运行，**宿主不需要每帧 tick**。
//   · LoadClip / UnloadClip：可能阻塞（读盘 / 解码），建议在与加载同期的非热路径调。
//   · 需要跟帧对齐时查 ChannelPosition()。
//
// 单位：增益 = 线性 [0, 1]（不是 dB）；时间 = 秒；内部时钟 = 帧（不暴露）。
//
// 线程/初始化安全：Audio 由 JPOV::CreateAudio() 创建（unique_ptr 持有；M1 接入 jpov.h），
//   析构自动 Shutdown。

#ifndef JPOV_INTERFACE_AUDIO_H_
#define JPOV_INTERFACE_AUDIO_H_

#include <cstdint>
#include <memory>
#include <string>

#include "tools/jpov/interface/geom.h"

class JPOV;

namespace jpov {

// ==================== 句柄 ====================

using AudioClipId = uint32_t;
using AudioChannelId = uint32_t;

inline constexpr AudioClipId kInvalidAudioClip = 0;
inline constexpr AudioChannelId kInvalidAudioChannel = 0;

// ==================== 配置 ====================

// 构造期锁定的配置（此后不可变）。非法值（如 sample_rate / block_frames = 0）
// 在 CreateAudio 时 CHECK 失败。
struct AudioConfig {
    // 内部采样率；所有 clip 解码后重采样到它。设备不是这个值时在设备端重采样（不改数据）。
    uint32_t sample_rate = 48000;

    // 音频 block 帧数（48k 下 256 帧 = 5.33 ms）。请求生效延迟 <= 1 block。
    uint32_t block_frames = 256;

    // CreateChannel 的上限（通道数；每通道的槽位数由 AudioChannelDesc.max_voices 定）。
    uint32_t max_channels = 16;

    // true = 无设备后端：不开声卡，时间只由 AdvanceFrames() 推进（headless / 单测）。
    bool null_device = false;

    // 同帧抖动的 PRNG 种子（确定性：同 seed + 同调用序列 => 同输出）。
    uint64_t random_seed = 1;
};

// ==================== Clip ====================

enum class AudioLoadPolicy : uint8_t {
    // 全部解码常驻内存（短音效）。无解码延迟，可精确循环。
    kPreload = 0,
    // 流式（音乐 / 长环境），独立解码线程。v1 只允许走常驻 voice 路径（见 Play）。
    kStream = 1,
};

struct AudioClipDesc {
    AudioLoadPolicy load = AudioLoadPolicy::kPreload;
};

// ==================== 通道 ====================

enum class AudioOverflow : uint8_t {
    // 每 block 批量接纳：本 block 内到达的 one-shot 按「增益」降序取前 k 个
    // （k = 空槽数）。**不是先到先得**。
    kKeepLoudest = 0,
    // 按到达顺序纳接到满为止（想省事时用）。
    kDropNewest = 1,
};

struct AudioChannelDesc {
    // 并发槽位数：[1, 64]。音乐 1~2；枪声 16；脚步 8~12。
    // 越界在 CreateChannel 时 CHECK 失败。
    int max_voices = 1;

    // 通道初始增益（线性，clamp 到 [0, 1]，同 SetChannelGain）。
    float gain = 1.0f;

    // 槽位满时的接纳策略。
    AudioOverflow overflow = AudioOverflow::kKeepLoudest;
};

// ==================== 播放参数 ====================

struct AudioPlayParams {
    float gain = 1.0f;       // 线性 [0, 1]（用户已算好距离衰减 / 自身世界的任何衰减）
    float pitch = 1.0f;      // 1.0 = 原速；必须 > 0（<= 0 CHECK 失败）
    // 播放次数：1 = 一次性（默认，播完自动回收）；N > 1 = 播 N 遍后回收；
    //   -1 = 无限循环。!= 1 时按「常驻 voice」处理（每通道最多 1 个，替换语义见 Play）。
    int loop_count = 1;
    // 起播淡入（替换时也用作旧 voice 的淡出时长），秒。
    float fade_in_seconds = 0.0f;
    // 仅「一次性 one-shot」（loop_count == 1 且 kPreload）生效：同 block 同 clip
    // 多份请求自动错开（pitch ±5% / gain ±2 dB（折算为线性增益）/ 起播偏移 0-20 ms），
    // 避免相位叠加。循环 / 长音不做 jitter。
    bool jitter = true;
};

// ==================== 统计 ====================

struct AudioStats {
    uint32_t active_voices = 0;    // 当前存活 voice 数（全部通道）
    uint64_t played = 0;           // 成功创建 voice 的次数
    uint64_t dropped_limit = 0;    // 因通道槽位满被 top-k 拒掉
    uint64_t dropped_queue = 0;    // 因内部请求队列满被丢（不静默：应调大队列或降频）
};

// ==================== Audio ====================

// 由 JPOV::CreateAudio(config) 创建（unique_ptr 持有；析构时自动 Shutdown）。
// 实现进度：本文件是 v0 接口（M0）。实现分期见 docs/jpov_audio_design.md §11。
class Audio {
public:
    using Config = AudioConfig;

    ~Audio();

    Audio(const Audio&) = delete;
    Audio& operator=(const Audio&) = delete;
    Audio(Audio&&) = delete;
    Audio& operator=(Audio&&) = delete;

    // ---------------- 资源 ----------------

    // LoadClip：从文件加载 clip 并注册，返回 id（失败 CHECK）。
    //   Preload：同步解码 + 重采样到 sample_rate 并常驻；
    //   Stream ：登记流式源（不预解码），只能走常驻 voice 路径（见 Play）。
    // 可能阻塞（读盘 / 解码）；建议在加载期调用，不要放在每帧热路径。
    AudioClipId LoadClip(const std::string& path,
                         const AudioClipDesc& desc = AudioClipDesc{});

    // UnloadClip：注销 clip，id 立即失效（再用于 Play 会 CHECK 失败）。
    // 已在发声的 voice 不受影响（内部持有引用）；底层数据在最后一个引用结束时释放。
    void UnloadClip(AudioClipId clip);

    // ---------------- 通道 ----------------

    // CreateChannel：分配通道与槽位（槽位数 = desc.max_voices）。通道数超过
    //   AudioConfig.max_channels 时 CHECK 失败。
    // 通道**没有销毁接口**（v1）：创建即长期存在，避免悬空 AudioChannelId。
    AudioChannelId CreateChannel(const AudioChannelDesc& desc);

    // SetChannelGain：设置通道增益**目标值** + fade 秒数（不是瞬时值）。
    //   target clamp 到 [0, 1]；内部线性平滑（fade = 0 也至少平滑 ~1 ms，不产生 click）。
    //   语义：乘在该通道求和结果上。静音用 SetChannelMuted（或 gain = 0）。
    void SetChannelGain(AudioChannelId ch, float gain, float fade_seconds = 0.05f);

    // SetChannelMuted：通道静音（时间轴继续走，资源不动）。与 Pause 是两件事。
    void SetChannelMuted(AudioChannelId ch, bool muted, float fade_seconds = 0.05f);

    // SetChannelPaused：暂停 / 恢复（时间轴冻结；资源不动）。
    //   与静音不同：暂停后恢复，播放位置接着走。下一个 block 边界生效
    //   （内部 ~5 ms 增益平滑，不产生 click）。
    void SetChannelPaused(AudioChannelId ch, bool paused);

    // StopChannel：释放该通道上**全部** voice（含循环 / 常驻的），
    //   以 fade_seconds 淡出后再释放（"切歌 / 清空"按钮）。
    //   **不动 gain / muted / paused**（否则切歌后音量会自己跳回 1.0）。
    //   fade 结束后槽位才可用；期间该通道不接纳新请求。
    void StopChannel(AudioChannelId ch, float fade_seconds = 0.05f);

    // ---------------- 播放 ----------------

    // Play：唯一的播放入口。语义按 loop_count / clip 加载策略分两支：
    //
    //   · 一次性（loop_count == 1 且 kPreload）：
    //       fire-and-forget，播完自动回收；用户拿不到句柄（不能停、不能改）。
    //       槽位满：按通道的 overflow 策略处理（见 AudioOverflow）；不抢占正在播的 voice。
    //       同 block 到达的多个请求按「批量 top-k」接纳（不是先到先得）。
    //       jitter = true 时引擎自动错开（同 clip 同 block 多份）。
    //
    //   · 常驻（loop_count != 1；或 clip 是 kStream，kStream 不允许走一次性路径）：
    //       每通道最多 1 个；不参与自动回收 / top-k。N > 1 播完 N 遍自动回收，
    //       -1 永不结束。若通道上已有常驻 voice：旧的以 fade_in_seconds 淡出、
    //       新的淡入（交叉淡化）；重叠期需要 2 个槽位 → max_voices >= 2，
    //       max_voices == 1 时退化为「先淡出、后起播」（无重叠）。
    //       只由 StopChannel() 或本函数的「替换」释放。
    //
    // 任意线程可调；预条件：ch / clip 有效，且 kStream clip 只能用于常驻路径（否则 CHECK 失败）。
    void Play(AudioChannelId ch, AudioClipId clip,
              const AudioPlayParams& params = AudioPlayParams{});

    // ---------------- 查询 ----------------

    // ChannelPosition：该通道「最近启动且仍存活」的 voice 的已播秒数。
    //   累计值（循环超过一圈不回绕）；空通道返回 0；暂停期间不前进。
    //   单槽音乐通道 = 曲目进度；多槽通道只作粗参考。
    float ChannelPosition(AudioChannelId ch) const;

    // ChannelIsPlaying：通道上是否有存活 voice 且未暂停。
    bool ChannelIsPlaying(AudioChannelId ch) const;

    // Stats：累计计数（诊断用：给 top-k / 槽位调参，不要静默丢）。
    AudioStats Stats() const;

    // ---------------- 无设备后端 ----------------

    // AdvanceFrames：仅 null_device 模式：把音频时钟推进 n 帧（真跑混音，只是不出声）。
    //   与音频线程等价的确定性推进，用于 headless / 单测 / gold。
    //   非 null_device 调用 → CHECK 失败。
    void AdvanceFrames(uint32_t frames);

    // ---------------- 生命周期 ----------------

    // Shutdown：停止设备、释放全部资源；幂等。析构自动调用，一般无需手动调。
    void Shutdown();

private:
    friend class ::JPOV;

    explicit Audio(const AudioConfig& config);
    void Init();

    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace jpov

#endif  // JPOV_INTERFACE_AUDIO_H_
