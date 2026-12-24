// JPOVAudio 内部：JPOV 的合成器核心（确定性 block 混音器）。
//
// 职责：槽位表 / 通道闸门（每 block 批量 top-k）/ 求和 / fade / pitch 插值 / loop 计数 /
//   暂停 / 静音 / 停止 / jitter / 统计。
// 约束：纯 CPU、GL-free、不依赖 miniaudio、不创建线程；ProcessBlock 内不做内存分配。
// 时钟：每次 ProcessBlock(frames) 推进 frames 帧；确定性（固定槽位顺序累加 + fixed PRNG）。
//
// 门面（jpov::Audio）负责线程安全（事件环 + 通道信箱）与 Clip 生命周期；
// 本类只吃「已经到达 block 边界的命令」，因此可以直接被单测/场景脚本驱动。

#ifndef JPOV_SRC_AUDIO_MIXER_H_
#define JPOV_SRC_AUDIO_MIXER_H_

#include <cstdint>
#include <memory>

#include "tools/jpov/interface/audio.h"
#include "tools/jpov/src/audio/audio_clip.h"

namespace jpov {
namespace audio {

struct MixerConfig {
    int sample_rate = 48000;
    int channels = 2;  // 输出声道数：1 或 2
    uint64_t random_seed = 1;
};

class AudioMixer {
public:
    explicit AudioMixer(const MixerConfig& config);
    ~AudioMixer();

    AudioMixer(const AudioMixer&) = delete;
    AudioMixer& operator=(const AudioMixer&) = delete;

    // 分配通道（槽位数 = desc.max_voices），返回 Mixer 内部通道下标 [0, channel_count())。
    int CreateChannel(const AudioChannelDesc& desc);

    // 通道控制（立即改变目标/斜坡；在下一个 ProcessBlock 生效）。
    void SetChannelGain(int channel, float gain, float fade_seconds);
    void SetChannelMuted(int channel, bool muted, float fade_seconds);
    void SetChannelPaused(int channel, bool paused);
    void StopChannel(int channel, float fade_seconds);

    // 入队一个播放请求（下一个 ProcessBlock 开头批量接纳）。队列满返回 false。
    // Pre-condition: channel 有效；clip 非空且 frame_count() > 0；loop_count == -1 或 >= 1。
    bool Play(int channel, const AudioClipData* clip, const AudioPlayParams& params);

    // 混出一个 block：out 为 interleaved float32（channels() × frames，调用方分配）。
    void ProcessBlock(float* out /*output*/, int frames);

    float ChannelPosition(int channel) const;
    bool ChannelIsPlaying(int channel) const;
    AudioStats Stats() const;

    int channel_count() const;
    int sample_rate() const;
    int channels() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace audio
}  // namespace jpov

#endif  // JPOV_SRC_AUDIO_MIXER_H_
