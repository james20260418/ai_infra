// 场景 2：大量随机开火的滑膛枪声（有远有近）+ 背景风声。
// 纯 CPU / GL-free。跑法：bazel run //tools/jpov/test/audio:scene_musket
// 产物：output/audio_scenes/scene2_musket_volley.wav（48k / 16-bit stereo）
//
// 用现有 M1 能力近似「逼真枪声场景」：
//   · 不同射手：6 个射手各带 pitch/gain 偏置（模拟枪管/弹药/位置差异）
//   · 远处音色：按距离选预先低通过的 clip（空气吸收 / 地面效应 → 高频衰减）
//   · 回声：每次开枪后再按随机延迟触发 1~4 个短促低增益反射（早期多径反射）
//   · 背景：持续的风声垫底

#include <glog/logging.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "tools/jpov/interface/audio.h"
#include "tools/jpov/src/audio/mixer.h"
#include "tools/jpov/src/audio/wav_io.h"
#include "tools/jpov/test/audio/scene_common.h"

namespace {

constexpr int kSampleRate = 48000;
constexpr int kBlockFrames = 256;
constexpr float kDurationSeconds = 20.0f;

uint64_t NextRandom(uint64_t* state) {
    *state += 0x9E3779B97F4A7C15ULL;
    uint64_t z = *state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

float Uniform(uint64_t* state, float lo, float hi) {
    const float u = static_cast<float>(NextRandom(state) >> 40) * (1.0f / 16777216.0f);
    return lo + (hi - lo) * u;
}

// 单极点低通：模拟空气吸收 / 距离造成的音色变暗（一阶 6 dB/oct，够做演示）。
jpov::audio::AudioClipData LowPassClip(const jpov::audio::AudioClipData& src,
                                       float cutoff_hz) {
    jpov::audio::AudioClipData out = src;
    const double a = 1.0 - std::exp(-2.0 * 3.141592653589793 * cutoff_hz / kSampleRate);
    for (int c = 0; c < out.channels; ++c) {
        double y = 0.0;
        for (int i = 0; i < out.frame_count(); ++i) {
            const size_t idx = static_cast<size_t>(i) * out.channels + c;
            y += a * (static_cast<double>(src.samples[idx]) - y);
            out.samples[idx] = static_cast<float>(y);
        }
    }
    return out;
}

// 回声用的短 clip：截取起声后 0.45 s，尾部 80 ms 淡出。
jpov::audio::AudioClipData MakeEchoClip(const jpov::audio::AudioClipData& src) {
    const int frames =
        std::min(src.frame_count(), static_cast<int>(0.45f * kSampleRate));
    jpov::audio::AudioClipData out;
    out.sample_rate = src.sample_rate;
    out.channels = src.channels;
    out.samples.assign(src.samples.begin(),
                       src.samples.begin() + static_cast<size_t>(frames) * src.channels);
    const int fade_frames = static_cast<int>(0.08f * kSampleRate);
    for (int i = 0; i < frames; ++i) {
        if (i < frames - fade_frames) {
            continue;
        }
        const float g = static_cast<float>(frames - 1 - i) /
                        static_cast<float>(fade_frames);
        for (int c = 0; c < src.channels; ++c) {
            out.samples[static_cast<size_t>(i) * src.channels + c] *= g;
        }
    }
    return out;
}

struct Shooter {
    float pitch_offset;
    float gain_scale;
};

struct ScheduledPlay {
    double time = 0.0;
    const jpov::audio::AudioClipData* clip = nullptr;
    jpov::AudioPlayParams params;
};

}  // namespace

int main() {
    const std::string assets = scene::AssetDir();
    jpov::audio::AudioClipData musket;
    jpov::audio::AudioClipData wind;
    CHECK(jpov::audio::LoadWavFile(assets + "/musket_shot.wav", kSampleRate, &musket))
        << "load musket failed";
    CHECK(jpov::audio::LoadWavFile(assets + "/wind_loop_15s.wav", kSampleRate, &wind))
        << "load wind failed";

    // 距离分档的低通版本（近→远）。
    const jpov::audio::AudioClipData lp_mid = LowPassClip(musket, 2500.0f);
    const jpov::audio::AudioClipData lp_far = LowPassClip(musket, 1200.0f);
    const jpov::audio::AudioClipData lp_far2 = LowPassClip(musket, 600.0f);
    // 回声片段（比主枪声短，带低通）。
    const jpov::audio::AudioClipData echo_near = LowPassClip(MakeEchoClip(musket), 3000.0f);
    const jpov::audio::AudioClipData echo_far = LowPassClip(MakeEchoClip(musket), 900.0f);

    jpov::audio::AudioMixer mixer(
        jpov::audio::MixerConfig{kSampleRate, /*channels=*/2, /*seed=*/424242});
    const int ch_gun = mixer.CreateChannel(
        jpov::AudioChannelDesc{/*max_voices=*/16, /*gain=*/0.16f,
                               jpov::AudioOverflow::kKeepLoudest});
    const int ch_echo = mixer.CreateChannel(
        jpov::AudioChannelDesc{/*max_voices=*/16, /*gain=*/1.0f,
                               jpov::AudioOverflow::kKeepLoudest});
    const int ch_wind = mixer.CreateChannel(
        jpov::AudioChannelDesc{/*max_voices=*/1, /*gain=*/0.07f,
                               jpov::AudioOverflow::kKeepLoudest});

    jpov::AudioPlayParams wind_params;
    wind_params.gain = 1.0f;
    wind_params.loop_count = -1;
    wind_params.fade_in_seconds = 0.8f;
    wind_params.jitter = false;
    CHECK(mixer.Play(ch_wind, &wind, wind_params));

    // 6 个「射手」：各自有微小 pitch / 响度特征。
    const Shooter shooters[6] = {
        {0.00f, 1.00f}, {-0.025f, 0.92f}, {0.020f, 1.06f},
        {-0.010f, 0.97f}, {0.030f, 0.90f}, {-0.018f, 1.03f},
    };

    const int total_frames = static_cast<int>(kDurationSeconds * kSampleRate);
    std::vector<float> pcm(static_cast<size_t>(total_frames) * 2, 0.0f);

    uint64_t rng = 0xBADC0DEULL;
    double next_shot_time = 0.3;
    double burst_times[3] = {5.0, 11.0, 16.5};
    int next_burst = 0;
    int shots_played = 0;
    int echoes_played = 0;
    std::vector<ScheduledPlay> scheduled;

    auto fire = [&](double when) {
        const float distance = 3.0f + 320.0f * Uniform(&rng, 0.0f, 1.0f) *
                                            Uniform(&rng, 0.0f, 1.0f);
        const float direct_gain =
            std::max(0.06f, std::min(1.0f, 18.0f / std::max(18.0f, distance)));
        const Shooter& shooter = shooters[NextRandom(&rng) % 6];
        const float pitch = 1.0f + shooter.pitch_offset + Uniform(&rng, -0.015f, 0.015f);

        const jpov::audio::AudioClipData* direct_clip = &musket;
        if (distance > 180.0f) {
            direct_clip = &lp_far2;
        } else if (distance > 100.0f) {
            direct_clip = &lp_far;
        } else if (distance > 45.0f) {
            direct_clip = &lp_mid;
        }
        jpov::AudioPlayParams p;
        p.gain = direct_gain * shooter.gain_scale * Uniform(&rng, 0.85f, 1.18f);
        p.pitch = pitch;
        p.loop_count = 1;
        p.jitter = false;
        CHECK(mixer.Play(ch_gun, direct_clip, p));
        ++shots_played;

        // 多径反射：近处 1~2 个、远处 2~4 个（远处直达声弱，反射占比更高、延迟更长）。
        const int echo_count = distance > 100.0f
                                   ? 2 + (Uniform(&rng, 0.0f, 1.0f) < 0.5f ? 1 : 0)
                                   : 1 + (Uniform(&rng, 0.0f, 1.0f) < 0.4f ? 1 : 0);
        for (int i = 0; i < echo_count; ++i) {
            ScheduledPlay ev;
            ev.time = when + Uniform(&rng, 0.06f, 0.45f) *
                                 (distance > 100.0f ? 1.5f : 1.0f);
            ev.clip = (distance > 100.0f) ? &echo_far : &echo_near;
            ev.params.gain = std::min(
                1.0f, p.gain * (distance > 100.0f ? Uniform(&rng, 0.25f, 0.55f)
                                                  : Uniform(&rng, 0.10f, 0.28f)));
            ev.params.pitch = pitch * Uniform(&rng, 0.92f, 1.04f);
            ev.params.loop_count = 1;
            ev.params.jitter = false;
            scheduled.push_back(ev);
        }
    };

    int rendered = 0;
    while (rendered < total_frames) {
        const int block_frames = std::min(kBlockFrames, total_frames - rendered);
        const double now = static_cast<double>(rendered) / kSampleRate;
        const double block_end =
            now + static_cast<double>(block_frames) / kSampleRate;

        while (next_shot_time < block_end) {
            fire(next_shot_time);
            next_shot_time += Uniform(&rng, 0.08f, 0.45f);
        }
        if (next_burst < 3 && burst_times[next_burst] < block_end) {
            for (int i = 0; i < 20; ++i) {
                fire(now);
            }
            ++next_burst;
        }
        // 触发到期的回声（按时间提前处理，保证顺序确定）。
        for (;;) {
            int best = -1;
            for (size_t i = 0; i < scheduled.size(); ++i) {
                if (scheduled[i].time < block_end &&
                    (best < 0 || scheduled[i].time < scheduled[static_cast<size_t>(best)].time)) {
                    best = static_cast<int>(i);
                }
            }
            if (best < 0) {
                break;
            }
            ScheduledPlay ev = scheduled[static_cast<size_t>(best)];
            scheduled.erase(scheduled.begin() + best);
            CHECK(mixer.Play(ch_echo, ev.clip, ev.params));
            ++echoes_played;
        }
        mixer.ProcessBlock(pcm.data() + static_cast<size_t>(rendered) * 2, block_frames);
        rendered += block_frames;
    }

    const std::string out_dir = scene::EnsureOutputDir();
    const std::string out_path = out_dir + "/scene2_musket_volley.wav";
    CHECK(jpov::audio::WriteWav16File(out_path, pcm, /*channels=*/2, kSampleRate))
        << "write wav failed: " << out_path;

    const jpov::AudioStats stats = mixer.Stats();
    LOG(INFO) << "scene2: shots=" << shots_played << " echoes=" << echoes_played
              << " played=" << stats.played << " dropped_limit=" << stats.dropped_limit
              << " -> " << out_path;
    CHECK_GT(stats.dropped_limit, 0u) << "齐射应该触发 top-k 丢弃";
    return 0;
}
