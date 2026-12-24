// JPOVAudio —— 播放 / 混音 / 通道级控制（用户可见接口）
//
// 做：把解码好的 clip 播出来、按通道求和、通道级增益/静音/暂停/停止。
// 不做：实时合成(DSP)、距离衰减/空间化（用户按自己的世界算好线性 gain 传进来）、HRTF/混响。
// 设计（对象模型、语义、分工）见 docs/jpov_audio_design.md。
//
// 三层对象：Clip（只读 PCM）/ Voice（一次播放实例，固定槽位）/ Channel（求和总线 + 槽位闸门）。
// 单入口 Play：loop_count == 1 为一次性（播完回收）；!= 1（N 次 / -1 无限）或 kStream 为常驻
//   voice（每通道最多 1 个；新请求替换旧的并交叉淡化；不被一次性请求挤掉）。
// 并发上限：单通道 max_voices，总和 Σ max_voices，CreateChannel 时定死（无全局池）。
//
// 时间：用户侧一律秒（内部按 sample_rate 量化成整数帧）；时钟是设备时钟，不从 FrameTime 取，
//   宿主无需每帧 tick。null_device + AdvanceFrames 可离线确定性复现；真机路径不做闭环测试。
// 线程：Play / Set* / Stop* 任意线程可调（入队，下一 block 生效，延迟 <= 1 block）；
//   LoadClip / UnloadClip 可能阻塞，放加载期调。
// 单位：gain 线性 [0,1]；时间秒。
//
// 可直接 Audio(config) 构造（GL-free），或由 JPOV::CreateAudio(config) 创建；析构自动 Shutdown。
// M1 仅 null_device 后端（设备后端后续接入）；kStream 尚未实现。

#ifndef JPOV_INTERFACE_AUDIO_H_
#define JPOV_INTERFACE_AUDIO_H_

#include <cstdint>
#include <memory>
#include <string>


namespace jpov {

// ==================== 句柄 ====================

using AudioClipId = uint32_t;
using AudioChannelId = uint32_t;

inline constexpr AudioClipId kInvalidAudioClip = 0;
inline constexpr AudioChannelId kInvalidAudioChannel = 0;

// ==================== 配置 ====================

// 构造期锁定（不可变）。非法值（sample_rate/block_frames = 0 等）CreateAudio 时 CHECK。
struct AudioConfig {
    uint32_t sample_rate = 48000;   // 内部采样率；clip 解码后重采样到它
    uint32_t block_frames = 256;    // 音频 block 帧数（48k 下 5.33ms）；请求延迟 <= 1 block
    uint32_t max_channels = 16;     // CreateChannel 上限
    bool null_device = false;       // true = 无设备后端，时间由 AdvanceFrames 推进（headless/单测）
    uint64_t random_seed = 1;       // jitter PRNG 种子（确定性）
};

// ==================== Clip ====================

enum class AudioLoadPolicy : uint8_t {
    kPreload = 0,  // 全部解码常驻内存（短音效）
    kStream = 1,   // 流式（音乐/长环境），独立解码线程；只能走常驻 voice
};

// ==================== 通道 ====================

enum class AudioOverflow : uint8_t {
    kKeepLoudest = 0,  // 每 block 批量接纳：本 block 到达的一次性请求按 gain 降序取前 k 个（k = 空槽数）
    kDropNewest = 1,   // 按到达顺序接满为止
};

struct AudioChannelDesc {
    int max_voices = 1;      // 并发槽位 [1, 64]；越界 CreateChannel 时 CHECK 失败
    float gain = 1.0f;       // 初值（线性，clamp 到 [0,1]）
    AudioOverflow overflow = AudioOverflow::kKeepLoudest;
};

// ==================== 播放参数 ====================

struct AudioPlayParams {
    float gain = 1.0f;        // 线性 [0,1]
    float pitch = 1.0f;       // (0, 8]；1.0 = 原速
    int loop_count = 1;       // 1 一次性；N>1 播 N 遍；-1 无限循环
    float fade_in_seconds = 0.0f;  // 起播淡入；替换时也用作旧 voice 淡出时长
    bool jitter = true;       // 仅一次性（loop_count==1 且 kPreload）：同 block 同 clip 错开起播
};

// ==================== 统计 ====================

struct AudioStats {
    uint32_t active_voices = 0;    // 存活 voice 数（全部通道）
    uint64_t played = 0;           // 成功创建 voice 次数
    uint64_t dropped_limit = 0;    // 槽位满被 top-k 拒掉
    uint64_t dropped_queue = 0;    // 请求队列满被丢
};

// ==================== Audio ====================

class Audio {
public:
    // Pre-condition: sample_rate / block_frames / max_channels > 0；M1 要求 null_device = true。
    explicit Audio(const AudioConfig& config);
    ~Audio();

    Audio(const Audio&) = delete;
    Audio& operator=(const Audio&) = delete;
    Audio(Audio&&) = delete;
    Audio& operator=(Audio&&) = delete;

    // ---------------- 资源 ----------------

    // 注册 clip，返回 id（失败 CHECK）。Preload 同步解码+重采样常驻；Stream 登记流式源。
    // 可能阻塞，放加载期调用。
    AudioClipId LoadClip(const std::string& path,
                         AudioLoadPolicy load = AudioLoadPolicy::kPreload);

    // 注销 clip，id 立即失效；已在发声的 voice 不受影响（内部持引用）。
    void UnloadClip(AudioClipId clip);

    // ---------------- 通道 ----------------

    // 分配通道与槽位；通道数超 AudioConfig.max_channels 时 CHECK 失败。通道无销毁接口（v1）。
    AudioChannelId CreateChannel(const AudioChannelDesc& desc);

    // 设置通道增益目标 + fade 秒数（clamp 到 [0,1]；内部平滑，fade=0 也至少 ~1ms 平滑）。
    void SetChannelGain(AudioChannelId ch, float gain, float fade_seconds = 0.05f);

    // 静音（时间轴继续走，资源不动）。与 Pause 是两件事。
    void SetChannelMuted(AudioChannelId ch, bool muted, float fade_seconds = 0.05f);

    // 暂停/恢复：时间轴冻结，输出静音；下一 block 边界生效（内部 ~5ms 平滑）。
    void SetChannelPaused(AudioChannelId ch, bool paused);

    // 淡出并释放该通道上全部 voice（含常驻）；不动 gain/muted/paused；淡完前不接新请求。
    void StopChannel(AudioChannelId ch, float fade_seconds = 0.05f);

    // ---------------- 播放 ----------------

    // 唯一播放入口。一次性（loop_count==1 且 kPreload）：播完自动回收，不能停/改；
    //   槽位满按 overflow 策略在「本 block 到达的请求」间批量 top-k；不抢占正在播的 voice。
    // 常驻（loop_count!=1 或 kStream）：每通道最多 1 个，不参与回收/top-k；只由 StopChannel
    //   或再次常驻 Play 替换（旧的按 fade_in_seconds 淡出，需 max_voices>=2 才重叠）。
    // 任意线程可调；ch/clip 无效或 kStream 走一次性路径 → CHECK 失败。
    void Play(AudioChannelId ch, AudioClipId clip,
              const AudioPlayParams& params = AudioPlayParams{});

    // ---------------- 查询 ----------------

    // 通道「最近启动且仍存活」voice 的已播秒数；空通道 0；暂停不前进；循环不回绕。
    float ChannelPosition(AudioChannelId ch) const;

    // 通道上有存活 voice 且未暂停。
    bool ChannelIsPlaying(AudioChannelId ch) const;

    // 累计计数（诊断用）。
    AudioStats Stats() const;

    // ---------------- 无设备后端 ----------------

    // 仅 null_device：推进 n 帧（真跑混音，不出声）；非 null_device 调用 CHECK 失败。
    void AdvanceFrames(uint32_t frames);

    // ---------------- 生命周期 ----------------

    // 停止设备、释放全部资源；幂等。析构自动调用。
    void Shutdown();

private:
    int ChannelIndex(AudioChannelId ch) const;

    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace jpov

#endif  // JPOV_INTERFACE_AUDIO_H_
