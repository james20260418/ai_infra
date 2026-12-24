#include "tools/jpov/interface/audio.h"

#include <glog/logging.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "tools/jpov/src/audio/audio_clip.h"
#include "tools/jpov/src/audio/mixer.h"
#include "tools/jpov/src/audio/wav_io.h"

namespace jpov {
namespace {

uint32_t FloatToBits(float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

float BitsToFloat(uint32_t bits) {
    float v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}

uint64_t PackFloats(float a, float b) {
    return (static_cast<uint64_t>(FloatToBits(a)) << 32) |
           static_cast<uint64_t>(FloatToBits(b));
}

void UnpackFloats(uint64_t packed, float* a, float* b) {
    *a = BitsToFloat(static_cast<uint32_t>(packed >> 32));
    *b = BitsToFloat(static_cast<uint32_t>(packed & 0xFFFFFFFFULL));
}

uint64_t PackU32Float(uint32_t a, float b) {
    return (static_cast<uint64_t>(a) << 32) |
           static_cast<uint64_t>(FloatToBits(b));
}

void UnpackU32Float(uint64_t packed, uint32_t* a, float* b) {
    *a = static_cast<uint32_t>(packed >> 32);
    *b = BitsToFloat(static_cast<uint32_t>(packed & 0xFFFFFFFFULL));
}

// 有界 MPSC 队列（Vyukov 算法），只有 Play 命令进环；满则由调用方计入 dropped_queue。
class PlayRing {
public:
    struct Cmd {
        int channel = 0;
        const audio::AudioClipData* clip = nullptr;
        AudioPlayParams params;
    };

    explicit PlayRing(size_t capacity) : buffer_(capacity) {
        CHECK_GT(capacity, 0u);
        CHECK_EQ(capacity & (capacity - 1), 0u);  // 2 的幂
        mask_ = capacity - 1;
        for (size_t i = 0; i < capacity; ++i) {
            buffer_[i].seq.store(i, std::memory_order_relaxed);
        }
    }

    bool Push(const Cmd& cmd) {
        size_t pos = enqueue_pos_.load(std::memory_order_relaxed);
        for (;;) {
            Cell& cell = buffer_[pos & mask_];
            const size_t seq = cell.seq.load(std::memory_order_acquire);
            const intptr_t dif = static_cast<intptr_t>(seq) -
                                 static_cast<intptr_t>(pos);
            if (dif == 0) {
                if (enqueue_pos_.compare_exchange_weak(
                        pos, pos + 1, std::memory_order_relaxed)) {
                    cell.data = cmd;
                    cell.seq.store(pos + 1, std::memory_order_release);
                    return true;
                }
            } else if (dif < 0) {
                return false;
            } else {
                pos = enqueue_pos_.load(std::memory_order_relaxed);
            }
        }
    }

    bool Pop(Cmd* out) {
        size_t pos = dequeue_pos_.load(std::memory_order_relaxed);
        for (;;) {
            Cell& cell = buffer_[pos & mask_];
            const size_t seq = cell.seq.load(std::memory_order_acquire);
            const intptr_t dif = static_cast<intptr_t>(seq) -
                                 static_cast<intptr_t>(pos + 1);
            if (dif == 0) {
                if (dequeue_pos_.compare_exchange_weak(
                        pos, pos + 1, std::memory_order_relaxed)) {
                    *out = cell.data;
                    cell.seq.store(pos + mask_ + 1, std::memory_order_release);
                    return true;
                }
            } else if (dif < 0) {
                return false;
            } else {
                pos = dequeue_pos_.load(std::memory_order_relaxed);
            }
        }
    }

private:
    struct Cell {
        std::atomic<size_t> seq{0};
        Cmd data;
    };
    std::vector<Cell> buffer_;
    size_t mask_ = 0;
    std::atomic<size_t> enqueue_pos_{0};
    std::atomic<size_t> dequeue_pos_{0};
};

struct Mailbox {
    // gain: 低 32 = float bits(gain)，高 32 = float bits(fade_seconds)
    std::atomic<uint64_t> gain{0};
    // mute: 低 32 = float bits(0/1)，高 32 = float bits(fade_seconds)
    std::atomic<uint64_t> mute{0};
    std::atomic<bool> paused{false};
    // stop: 低 32 = epoch（自增），高 32 = float bits(fade_seconds)
    std::atomic<uint64_t> stop{0};
};

struct AppliedMailbox {
    uint64_t gain = 0;
    uint64_t mute = 0;
    bool paused = false;
    uint64_t stop = 0;
};

}  // namespace

class Audio::Impl {
public:
    explicit Impl(const AudioConfig& cfg) : config(cfg) {
        mixer = std::make_unique<audio::AudioMixer>(
            audio::MixerConfig{static_cast<int>(config.sample_rate), /*channels=*/2,
                               config.random_seed});
        ring = std::make_unique<PlayRing>(kRingCapacity);
        mailboxes.reset(new Mailbox[config.max_channels]);
        applied.resize(config.max_channels);
        scratch.resize(static_cast<size_t>(config.block_frames) * 2);
    }

    static constexpr size_t kRingCapacity = 1024;

    AudioConfig config;
    std::unique_ptr<audio::AudioMixer> mixer;
    std::unique_ptr<PlayRing> ring;
    std::unique_ptr<Mailbox[]> mailboxes;
    std::vector<AppliedMailbox> applied;
    std::mutex clips_mutex;  // 只保护 Load/Unload/Play 的查表；音频线程（AdvanceFrames）不加锁
    std::vector<std::unique_ptr<audio::AudioClipData>> clips;
    std::vector<bool> clip_loaded;
    uint32_t next_clip_id = 1;
    int channel_count = 0;
    std::atomic<uint64_t> dropped_queue{0};
    std::vector<float> scratch;

    void ApplyMailboxes() {
        for (int i = 0; i < channel_count; ++i) {
            Mailbox& mb = mailboxes[static_cast<size_t>(i)];
            AppliedMailbox& ap = applied[static_cast<size_t>(i)];
            const uint64_t gain = mb.gain.load(std::memory_order_acquire);
            if (gain != ap.gain) {
                float g = 0.0f;
                float fade = 0.0f;
                UnpackFloats(gain, &g, &fade);
                mixer->SetChannelGain(i, g, fade);
                ap.gain = gain;
            }
            const uint64_t mute = mb.mute.load(std::memory_order_acquire);
            if (mute != ap.mute) {
                float m = 1.0f;
                float fade = 0.0f;
                UnpackFloats(mute, &m, &fade);
                mixer->SetChannelMuted(i, m < 0.5f, fade);
                ap.mute = mute;
            }
            const bool paused = mb.paused.load(std::memory_order_acquire);
            if (paused != ap.paused) {
                mixer->SetChannelPaused(i, paused);
                ap.paused = paused;
            }
            const uint64_t stop = mb.stop.load(std::memory_order_acquire);
            if (stop != ap.stop) {
                uint32_t epoch = 0;
                float fade = 0.0f;
                UnpackU32Float(stop, &epoch, &fade);
                mixer->StopChannel(i, fade);
                ap.stop = stop;
            }
        }
    }
};

Audio::Audio(const AudioConfig& config) {
    CHECK_GT(config.sample_rate, 0u) << "sample_rate 必须 > 0";
    CHECK_GT(config.block_frames, 0u) << "block_frames 必须 > 0";
    CHECK_LE(config.block_frames, 65536u) << "block_frames 过大（上限 65536）";
    CHECK_GT(config.max_channels, 0u) << "max_channels 必须 > 0";
    CHECK(config.null_device)
        << "M1 只实现 null_device 后端；设备后端（miniaudio）尚未接入";
    impl_.reset(new Impl(config));
}

Audio::~Audio() {
    Shutdown();
}

AudioClipId Audio::LoadClip(const std::string& path, AudioLoadPolicy load) {
    CHECK(impl_ != nullptr) << "Audio 已 Shutdown";
    CHECK(load == AudioLoadPolicy::kPreload)
        << "kStream 尚未实现（M4）；请用 kPreload";
    std::unique_ptr<audio::AudioClipData> clip(new audio::AudioClipData());
    CHECK(audio::LoadWavFile(path, static_cast<int>(impl_->config.sample_rate),
                             clip.get()))
        << "LoadClip 失败: " << path;
    std::lock_guard<std::mutex> lock(impl_->clips_mutex);
    const AudioClipId id = impl_->next_clip_id++;
    impl_->clips.push_back(std::move(clip));
    impl_->clip_loaded.push_back(true);
    return id;
}

void Audio::UnloadClip(AudioClipId clip) {
    CHECK(impl_ != nullptr) << "Audio 已 Shutdown";
    std::lock_guard<std::mutex> lock(impl_->clips_mutex);
    CHECK_GE(clip, 1u);
    CHECK_LT(static_cast<size_t>(clip - 1), impl_->clips.size());
    CHECK(impl_->clip_loaded[clip - 1]) << "clip 已卸载: " << clip;
    // 数据不立即释放（活跃 voice 仍持指针），Shutdown 时统一回收。
    impl_->clip_loaded[clip - 1] = false;
}

AudioChannelId Audio::CreateChannel(const AudioChannelDesc& desc) {
    CHECK(impl_ != nullptr) << "Audio 已 Shutdown";
    Impl* m = impl_.get();
    CHECK_LT(m->channel_count, static_cast<int>(m->config.max_channels))
        << "通道数超过 AudioConfig.max_channels";
    const int idx = m->mixer->CreateChannel(desc);
    CHECK_EQ(idx, m->channel_count);
    const float gain = std::max(0.0f, std::min(1.0f, desc.gain));
    m->mailboxes[static_cast<size_t>(idx)].gain.store(PackFloats(gain, 0.0f));
    m->mailboxes[static_cast<size_t>(idx)].mute.store(PackFloats(1.0f, 0.0f));
    m->mailboxes[static_cast<size_t>(idx)].paused.store(false);
    m->mailboxes[static_cast<size_t>(idx)].stop.store(PackU32Float(0, 0.05f));
    m->applied[static_cast<size_t>(idx)].gain = PackFloats(gain, 0.0f);
    m->applied[static_cast<size_t>(idx)].mute = PackFloats(1.0f, 0.0f);
    m->applied[static_cast<size_t>(idx)].paused = false;
    m->applied[static_cast<size_t>(idx)].stop = PackU32Float(0, 0.05f);
    ++m->channel_count;
    return static_cast<AudioChannelId>(idx + 1);
}

void Audio::SetChannelGain(AudioChannelId ch, float gain, float fade_seconds) {
    CHECK(impl_ != nullptr) << "Audio 已 Shutdown";
    const int idx = ChannelIndex(ch);
    impl_->mailboxes[static_cast<size_t>(idx)].gain.store(
        PackFloats(std::max(0.0f, std::min(1.0f, gain)), fade_seconds),
        std::memory_order_release);
}

void Audio::SetChannelMuted(AudioChannelId ch, bool muted, float fade_seconds) {
    CHECK(impl_ != nullptr) << "Audio 已 Shutdown";
    const int idx = ChannelIndex(ch);
    impl_->mailboxes[static_cast<size_t>(idx)].mute.store(
        PackFloats(muted ? 0.0f : 1.0f, fade_seconds),
        std::memory_order_release);
}

void Audio::SetChannelPaused(AudioChannelId ch, bool paused) {
    CHECK(impl_ != nullptr) << "Audio 已 Shutdown";
    const int idx = ChannelIndex(ch);
    impl_->mailboxes[static_cast<size_t>(idx)].paused.store(
        paused, std::memory_order_release);
}

void Audio::StopChannel(AudioChannelId ch, float fade_seconds) {
    CHECK(impl_ != nullptr) << "Audio 已 Shutdown";
    const int idx = ChannelIndex(ch);
    Mailbox& mb = impl_->mailboxes[static_cast<size_t>(idx)];
    uint32_t epoch = 0;
    float old_fade = 0.0f;
    UnpackU32Float(mb.stop.load(std::memory_order_acquire), &epoch, &old_fade);
    mb.stop.store(PackU32Float(epoch + 1, fade_seconds),
                  std::memory_order_release);
}

void Audio::Play(AudioChannelId ch, AudioClipId clip,
                 const AudioPlayParams& params) {
    CHECK(impl_ != nullptr) << "Audio 已 Shutdown";
    Impl* m = impl_.get();
    const int idx = ChannelIndex(ch);
    CHECK(params.loop_count == -1 || params.loop_count >= 1);
    CHECK_GT(params.pitch, 0.0f);
    CHECK_LE(params.pitch, 8.0f);
    PlayRing::Cmd cmd;
    cmd.channel = idx;
    {
        std::lock_guard<std::mutex> lock(m->clips_mutex);
        CHECK_GE(clip, 1u);
        CHECK_LT(static_cast<size_t>(clip - 1), m->clips.size());
        CHECK(m->clip_loaded[clip - 1]) << "clip 已卸载: " << clip;
        cmd.clip = m->clips[clip - 1].get();
    }
    cmd.params = params;
    if (!m->ring->Push(cmd)) {
        m->dropped_queue.fetch_add(1, std::memory_order_relaxed);
    }
}

float Audio::ChannelPosition(AudioChannelId ch) const {
    CHECK(impl_ != nullptr) << "Audio 已 Shutdown";
    return impl_->mixer->ChannelPosition(ChannelIndex(ch));
}

bool Audio::ChannelIsPlaying(AudioChannelId ch) const {
    CHECK(impl_ != nullptr) << "Audio 已 Shutdown";
    return impl_->mixer->ChannelIsPlaying(ChannelIndex(ch));
}

AudioStats Audio::Stats() const {
    CHECK(impl_ != nullptr) << "Audio 已 Shutdown";
    AudioStats stats = impl_->mixer->Stats();
    stats.dropped_queue = impl_->dropped_queue.load(std::memory_order_relaxed);
    return stats;
}

void Audio::AdvanceFrames(uint32_t frames) {
    CHECK(impl_ != nullptr) << "Audio 已 Shutdown";
    Impl* m = impl_.get();
    CHECK(m->config.null_device) << "AdvanceFrames 仅 null_device 可用";
    uint32_t remaining = frames;
    while (remaining > 0) {
        const uint32_t chunk = std::min(remaining, m->config.block_frames);
        PlayRing::Cmd cmd;
        while (m->ring->Pop(&cmd)) {
            if (!m->mixer->Play(cmd.channel, cmd.clip, cmd.params)) {
                m->dropped_queue.fetch_add(1, std::memory_order_relaxed);
            }
        }
        m->ApplyMailboxes();
        m->mixer->ProcessBlock(m->scratch.data(), static_cast<int>(chunk));
        remaining -= chunk;
    }
}

void Audio::Shutdown() {
    if (impl_ == nullptr) {
        return;
    }
    impl_.reset();
}

int Audio::ChannelIndex(AudioChannelId ch) const {
    CHECK_GE(ch, 1u);
    CHECK_LE(static_cast<int>(ch), impl_->channel_count)
        << "无效通道 id: " << ch;
    return static_cast<int>(ch) - 1;
}

}  // namespace jpov
