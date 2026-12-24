#include "tools/jpov/src/audio/mixer.h"

#include <glog/logging.h>

#include <algorithm>
#include <vector>

namespace jpov {
namespace audio {
namespace {

constexpr int kMaxVoicesPerChannel = 64;
constexpr size_t kMaxPendingPlays = 1024;
// jitter：pitch ±5%；gain ±2 dB 折算为线性 [10^-0.1, 10^0.1]；起播偏移 0~20 ms。
constexpr float kPitchJitter = 0.05f;
constexpr float kGainJitterMin = 0.79432823f;
constexpr float kGainJitterMax = 1.25892541f;
constexpr float kOffsetJitterSeconds = 0.02f;
constexpr float kMinFadeSeconds = 0.001f;  // fade = 0 也至少平滑 ~1 ms
constexpr float kPauseFadeSeconds = 0.005f;

float Clamp01(float v) {
    return std::max(0.0f, std::min(1.0f, v));
}

// 线性斜坡：每样本推进一次。
struct Ramp {
    float cur = 1.0f;
    float target = 1.0f;
    float step = 0.0f;
    int left = 0;
};

void RampSet(Ramp* ramp, float target, int frames) {
    ramp->target = target;
    if (frames <= 0) {
        ramp->cur = target;
        ramp->left = 0;
        ramp->step = 0.0f;
        return;
    }
    ramp->left = frames;
    ramp->step = (target - ramp->cur) / static_cast<float>(frames);
}

void RampAdvance(Ramp* ramp) {
    if (ramp->left <= 0) {
        return;
    }
    ramp->cur += ramp->step;
    --ramp->left;
    if (ramp->left == 0) {
        ramp->cur = ramp->target;
    }
}

int FadeFrames(int sample_rate, float seconds, float minimum_seconds) {
    const float s = std::max(seconds, minimum_seconds);
    const int frames = static_cast<int>(s * sample_rate + 0.5f);
    return std::max(1, frames);
}

uint64_t NextRandom(uint64_t* state) {
    *state += 0x9E3779B97F4A7C15ULL;
    uint64_t z = *state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

float Uniform01(uint64_t* state) {
    return static_cast<float>(NextRandom(state) >> 40) * (1.0f / 16777216.0f);
}

struct PendingPlay {
    int channel = 0;
    const AudioClipData* clip = nullptr;
    AudioPlayParams params;
    bool persistent = false;  // loop_count != 1 || clip->is_stream
    uint64_t seq = 0;
};

struct VoiceSlot {
    bool active = false;
    bool persistent = false;
    const AudioClipData* clip = nullptr;
    double pos = 0.0;           // 源帧坐标（可带小数 = pitch 重采样相位）
    double step = 1.0;          // 每输出帧前进的源帧数（pitch）
    double played_frames = 0.0; // 已播源帧累计（ChannelPosition）
    int loops_remaining = 1;    // 1 = 本遍播完结束；>1 还剩几遍；-1 无限
    float gain = 1.0f;
    Ramp fade{1.0f, 1.0f, 0.0f, 0};
    bool fading_out = false;
    uint64_t seq = 0;
};

struct ChannelState {
    AudioChannelDesc desc;
    Ramp gain;
    Ramp mute;       // 1 = 有声，0 = 静音
    Ramp pause_gate; // 1 = 放行，0 = 暂停
    Ramp stop;       // 1 → 0（StopChannel 淡出）
    bool paused = false;
    bool stopping = false;
    std::vector<VoiceSlot> slots;
    bool has_pending_persistent = false;
    PendingPlay pending_persistent;
};

}  // namespace

class AudioMixer::Impl {
public:
    explicit Impl(const MixerConfig& cfg) : config(cfg), rng_state(cfg.random_seed) {
        CHECK_GT(config.sample_rate, 0);
        CHECK(config.channels == 1 || config.channels == 2);
        pending.reserve(kMaxPendingPlays);
        scratch_bucket.reserve(kMaxPendingPlays);
        scratch_order.reserve(kMaxPendingPlays);
    }

    MixerConfig config;
    std::vector<ChannelState> channels_;
    std::vector<PendingPlay> pending;
    std::vector<PendingPlay> scratch_bucket;
    std::vector<int> scratch_order;
    uint64_t next_seq = 0;
    uint64_t rng_state = 1;
    uint64_t played = 0;
    uint64_t dropped_limit = 0;

    // ---- 内部工具 ----

    ChannelState& Channel(int channel) {
        CHECK_GE(channel, 0);
        CHECK_LT(channel, static_cast<int>(channels_.size()));
        return channels_[static_cast<size_t>(channel)];
    }

    const ChannelState& Channel(int channel) const {
        CHECK_GE(channel, 0);
        CHECK_LT(channel, static_cast<int>(channels_.size()));
        return channels_[static_cast<size_t>(channel)];
    }

    int CountFreeSlots(const ChannelState& ch) const {
        int n = 0;
        for (const VoiceSlot& slot : ch.slots) {
            if (!slot.active) {
                ++n;
            }
        }
        return n;
    }

    int FindFreeSlot(ChannelState* ch) const {
        for (size_t i = 0; i < ch->slots.size(); ++i) {
            if (!ch->slots[i].active) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    void StartVoice(ChannelState* ch, VoiceSlot* slot, const PendingPlay& req) {
        const AudioClipData* clip = req.clip;
        CHECK(clip != nullptr);
        CHECK_GT(clip->frame_count(), 0);

        const float in_gain = Clamp01(req.params.gain);
        float gain = in_gain;
        double pitch = static_cast<double>(req.params.pitch);
        int start_offset = 0;

        if (!req.persistent && req.params.jitter) {
            pitch *= 1.0 + (Uniform01(&rng_state) * 2.0f - 1.0f) * kPitchJitter;
            gain *= kGainJitterMin +
                    Uniform01(&rng_state) * (kGainJitterMax - kGainJitterMin);
            const int max_offset = static_cast<int>(
                kOffsetJitterSeconds * static_cast<float>(config.sample_rate));
            start_offset = static_cast<int>(
                Uniform01(&rng_state) * static_cast<float>(max_offset + 1));
            start_offset = std::min(start_offset, max_offset);
            if (start_offset >= clip->frame_count()) {
                start_offset = 0;
            }
        }

        slot->active = true;
        slot->persistent = req.persistent;
        slot->clip = clip;
        slot->pos = static_cast<double>(start_offset);
        slot->step = pitch;
        slot->played_frames = 0.0;
        slot->loops_remaining = req.params.loop_count;
        slot->gain = gain;
        slot->fade = Ramp{1.0f, 1.0f, 0.0f, 0};
        slot->fading_out = false;
        slot->seq = req.seq;
        const float fade_seconds =
            std::min(std::max(0.0f, req.params.fade_in_seconds), 3600.0f);
        const int fade_in_frames =
            static_cast<int>(fade_seconds * config.sample_rate + 0.5f);
        if (fade_in_frames > 0) {
            slot->fade.cur = 0.0f;
            RampSet(&slot->fade, 1.0f, fade_in_frames);
        }
        ++played;
    }

    // 常驻 voice 的替换：旧的在播 voice 淡出；有空槽就立刻起新的，否则保留 pending。
    void ApplyPendingPersistent(ChannelState* ch) {
        if (!ch->has_pending_persistent) {
            return;
        }
        const PendingPlay req = ch->pending_persistent;
        for (VoiceSlot& slot : ch->slots) {
            if (slot.active && slot.persistent && !slot.fading_out) {
                const int fade_frames = FadeFrames(
                    config.sample_rate, req.params.fade_in_seconds, kMinFadeSeconds);
                RampSet(&slot.fade, 0.0f, fade_frames);
                slot.fading_out = true;
                break;
            }
        }
        const int free_slot = FindFreeSlot(ch);
        if (free_slot < 0) {
            return;  // 等旧 voice 淡完腾槽（下个 block 再试）
        }
        StartVoice(ch, &ch->slots[static_cast<size_t>(free_slot)], req);
        ch->has_pending_persistent = false;
    }

    void AdmitOneShots(ChannelState* ch) {
        // scratch_bucket 已由 ApplyPending 填好本通道的一次性请求（按 seq 升序）。
        const int n = static_cast<int>(scratch_bucket.size());
        if (n == 0) {
            return;
        }
        int free_slots = CountFreeSlots(*ch);
        if (free_slots <= 0) {
            dropped_limit += static_cast<uint64_t>(n);
            return;
        }
        const int keep = std::min(n, free_slots);
        scratch_order.resize(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) {
            scratch_order[static_cast<size_t>(i)] = i;
        }
        if (keep < n) {
            if (ch->desc.overflow == AudioOverflow::kKeepLoudest) {
                std::partial_sort(
                    scratch_order.begin(), scratch_order.begin() + keep,
                    scratch_order.end(), [this](int a, int b) {
                        const PendingPlay& pa = scratch_bucket[static_cast<size_t>(a)];
                        const PendingPlay& pb = scratch_bucket[static_cast<size_t>(b)];
                        const float ga = Clamp01(pa.params.gain);
                        const float gb = Clamp01(pb.params.gain);
                        if (ga != gb) {
                            return ga > gb;
                        }
                        return pa.seq < pb.seq;
                    });
            }
            dropped_limit += static_cast<uint64_t>(n - keep);
        }
        std::sort(scratch_order.begin(), scratch_order.begin() + keep,
                  [this](int a, int b) {
                      return scratch_bucket[static_cast<size_t>(a)].seq <
                             scratch_bucket[static_cast<size_t>(b)].seq;
                  });
        for (int i = 0; i < keep; ++i) {
            const int idx = scratch_order[static_cast<size_t>(i)];
            const int free_slot = FindFreeSlot(ch);
            CHECK_GE(free_slot, 0);
            StartVoice(ch, &ch->slots[static_cast<size_t>(free_slot)],
                       scratch_bucket[static_cast<size_t>(idx)]);
        }
    }

    void ApplyPending() {
        if (!pending.empty()) {
            // 1) 常驻请求：每通道只留最新一条；停通道一律丢弃。
            for (const PendingPlay& req : pending) {
                ChannelState& ch = Channel(req.channel);
                if (ch.stopping) {
                    ++dropped_limit;
                    continue;
                }
                if (req.persistent) {
                    ch.pending_persistent = req;
                    ch.has_pending_persistent = true;
                }
            }
            // 2) 逐通道：先常驻替换，再批量接纳一次性请求（按 (gain, seq) top-k）。
            for (int c = 0; c < static_cast<int>(channels_.size()); ++c) {
                ChannelState& ch = channels_[static_cast<size_t>(c)];
                if (ch.has_pending_persistent && !ch.stopping) {
                    ApplyPendingPersistent(&ch);
                }
                scratch_bucket.clear();
                for (const PendingPlay& req : pending) {
                    if (!req.persistent && req.channel == c && !ch.stopping) {
                        scratch_bucket.push_back(req);
                    }
                }
                AdmitOneShots(&ch);
            }
            pending.clear();
        }
        // 3) 单槽通道等旧 voice 淡完后，下个 block 重试被保留的常驻请求。
        for (ChannelState& ch : channels_) {
            if (ch.has_pending_persistent && !ch.stopping) {
                ApplyPendingPersistent(&ch);
            }
        }
    }

    static void FetchSample(const VoiceSlot& slot, float* left, float* right) {
        const AudioClipData* clip = slot.clip;
        const int n = clip->frame_count();
        int i = static_cast<int>(slot.pos);
        if (i < 0) {
            i = 0;
        }
        if (i >= n) {
            i = n - 1;
        }
        const int i1 = (i + 1 < n) ? (i + 1) : i;
        const float frac = static_cast<float>(slot.pos - static_cast<double>(i));
        if (clip->channels == 1) {
            const float a = clip->samples[static_cast<size_t>(i)];
            const float b = clip->samples[static_cast<size_t>(i1)];
            const float s = a + (b - a) * frac;
            *left = s;
            *right = s;
        } else {
            const float a0 = clip->samples[static_cast<size_t>(i) * 2];
            const float b0 = clip->samples[static_cast<size_t>(i1) * 2];
            const float a1 = clip->samples[static_cast<size_t>(i) * 2 + 1];
            const float b1 = clip->samples[static_cast<size_t>(i1) * 2 + 1];
            *left = a0 + (b0 - a0) * frac;
            *right = a1 + (b1 - a1) * frac;
        }
    }
};

AudioMixer::AudioMixer(const MixerConfig& config) : impl_(new Impl(config)) {}

AudioMixer::~AudioMixer() = default;

int AudioMixer::CreateChannel(const AudioChannelDesc& desc) {
    CHECK_GE(desc.max_voices, 1);
    CHECK_LE(desc.max_voices, kMaxVoicesPerChannel);
    CHECK(desc.overflow == AudioOverflow::kKeepLoudest ||
          desc.overflow == AudioOverflow::kDropNewest);
    ChannelState ch;
    ch.desc = desc;
    const float gain = Clamp01(desc.gain);
    ch.gain = Ramp{gain, gain, 0.0f, 0};
    ch.mute = Ramp{1.0f, 1.0f, 0.0f, 0};
    ch.pause_gate = Ramp{1.0f, 1.0f, 0.0f, 0};
    ch.stop = Ramp{1.0f, 1.0f, 0.0f, 0};
    ch.slots.resize(static_cast<size_t>(desc.max_voices));
    impl_->channels_.push_back(ch);
    return static_cast<int>(impl_->channels_.size()) - 1;
}

void AudioMixer::SetChannelGain(int channel, float gain, float fade_seconds) {
    ChannelState& ch = impl_->Channel(channel);
    const int frames =
        FadeFrames(impl_->config.sample_rate, fade_seconds, kMinFadeSeconds);
    RampSet(&ch.gain, Clamp01(gain), frames);
}

void AudioMixer::SetChannelMuted(int channel, bool muted, float fade_seconds) {
    ChannelState& ch = impl_->Channel(channel);
    const int frames =
        FadeFrames(impl_->config.sample_rate, fade_seconds, kMinFadeSeconds);
    RampSet(&ch.mute, muted ? 0.0f : 1.0f, frames);
}

void AudioMixer::SetChannelPaused(int channel, bool paused) {
    ChannelState& ch = impl_->Channel(channel);
    ch.paused = paused;
    const int frames = FadeFrames(impl_->config.sample_rate, kPauseFadeSeconds,
                                  kPauseFadeSeconds);
    RampSet(&ch.pause_gate, paused ? 0.0f : 1.0f, frames);
}

void AudioMixer::StopChannel(int channel, float fade_seconds) {
    ChannelState& ch = impl_->Channel(channel);
    ch.stopping = true;
    ch.has_pending_persistent = false;
    const int frames =
        FadeFrames(impl_->config.sample_rate, fade_seconds, kMinFadeSeconds);
    RampSet(&ch.stop, 0.0f, frames);
}

bool AudioMixer::Play(int channel, const AudioClipData* clip,
                      const AudioPlayParams& params) {
    CHECK(clip != nullptr);
    CHECK_GT(clip->frame_count(), 0);
    CHECK(params.loop_count == -1 || params.loop_count >= 1);
    CHECK_GT(params.pitch, 0.0f);
    CHECK_LE(params.pitch, 8.0f) << "pitch 过大（> 8）会退化成无效循环保护";
    impl_->Channel(channel);
    if (impl_->pending.size() >= kMaxPendingPlays) {
        return false;
    }
    PendingPlay req;
    req.channel = channel;
    req.clip = clip;
    req.params = params;
    req.persistent = params.loop_count != 1 || clip->is_stream;
    req.seq = impl_->next_seq++;
    impl_->pending.push_back(req);
    return true;
}

void AudioMixer::ProcessBlock(float* out /*output*/, int frames) {
    CHECK_GE(frames, 0);
    CHECK(out != nullptr || frames == 0);
    Impl* m = impl_.get();
    m->ApplyPending();
    const int out_channels = m->config.channels;
    for (int i = 0; i < frames * out_channels; ++i) {
        out[i] = 0.0f;
    }
    for (int f = 0; f < frames; ++f) {
        float mix_left = 0.0f;
        float mix_right = 0.0f;
        for (ChannelState& ch : m->channels_) {
            RampAdvance(&ch.gain);
            RampAdvance(&ch.mute);
            RampAdvance(&ch.pause_gate);
            RampAdvance(&ch.stop);
            const float channel_gain =
                ch.gain.cur * ch.mute.cur * ch.stop.cur * ch.pause_gate.cur;
            float sum_left = 0.0f;
            float sum_right = 0.0f;
            for (VoiceSlot& slot : ch.slots) {
                if (!slot.active) {
                    continue;
                }
                float left = 0.0f;
                float right = 0.0f;
                Impl::FetchSample(slot, &left, &right);
                const float gain = slot.gain * slot.fade.cur;
                sum_left += left * gain;
                sum_right += right * gain;
                RampAdvance(&slot.fade);
                if (slot.fading_out && slot.fade.left == 0) {
                    slot.active = false;
                    continue;
                }
                if (ch.paused) {
                    continue;  // 时间轴冻结
                }
                slot.pos += slot.step;
                slot.played_frames += slot.step;
                const int clip_frames = slot.clip->frame_count();
                while (slot.pos >= static_cast<double>(clip_frames)) {
                    if (slot.loops_remaining == 1) {
                        slot.active = false;
                        break;
                    }
                    if (slot.loops_remaining > 1) {
                        slot.loops_remaining -= 1;
                    }
                    slot.pos -= static_cast<double>(clip_frames);
                }
            }
            mix_left += sum_left * channel_gain;
            mix_right += sum_right * channel_gain;
            if (ch.stopping && ch.stop.left == 0) {
                for (VoiceSlot& slot : ch.slots) {
                    slot.active = false;
                }
                ch.stopping = false;
                ch.stop = Ramp{1.0f, 1.0f, 0.0f, 0};
            }
        }
        out[f * out_channels] = mix_left;
        if (out_channels == 2) {
            out[f * out_channels + 1] = mix_right;
        }
    }
}

float AudioMixer::ChannelPosition(int channel) const {
    const ChannelState& ch = impl_->Channel(channel);
    const VoiceSlot* newest = nullptr;
    for (const VoiceSlot& slot : ch.slots) {
        if (slot.active && (newest == nullptr || slot.seq > newest->seq)) {
            newest = &slot;
        }
    }
    if (newest == nullptr) {
        return 0.0f;
    }
    return static_cast<float>(newest->played_frames) / impl_->config.sample_rate;
}

bool AudioMixer::ChannelIsPlaying(int channel) const {
    const ChannelState& ch = impl_->Channel(channel);
    if (ch.paused) {
        return false;
    }
    for (const VoiceSlot& slot : ch.slots) {
        if (slot.active) {
            return true;
        }
    }
    return false;
}

AudioStats AudioMixer::Stats() const {
    AudioStats stats;
    uint32_t active = 0;
    for (const ChannelState& ch : impl_->channels_) {
        for (const VoiceSlot& slot : ch.slots) {
            if (slot.active) {
                ++active;
            }
        }
    }
    stats.active_voices = active;
    stats.played = impl_->played;
    stats.dropped_limit = impl_->dropped_limit;
    return stats;
}

int AudioMixer::channel_count() const {
    return static_cast<int>(impl_->channels_.size());
}

int AudioMixer::sample_rate() const { return impl_->config.sample_rate; }

int AudioMixer::channels() const { return impl_->config.channels; }

}  // namespace audio
}  // namespace jpov
