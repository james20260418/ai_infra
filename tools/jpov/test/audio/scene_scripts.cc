#include "tools/jpov/test/audio/scene_scripts.h"

#include <glog/logging.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "tools/jpov/src/audio/mixer.h"
#include "tools/jpov/src/audio/wav_io.h"

namespace scene_scripts {
namespace {

constexpr int kSampleRate = 48000;
constexpr int kBlockFrames = 256;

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

// 线性重采样做音高变体（rate > 1 = 更短更高；< 1 = 更长更低）。
jpov::audio::AudioClipData PitchVariant(const jpov::audio::AudioClipData& src,
                                        double rate) {
    jpov::audio::AudioClipData out;
    out.sample_rate = src.sample_rate;
    out.channels = src.channels;
    const int dst_frames = static_cast<int>(src.frame_count() / rate);
    out.samples.resize(static_cast<size_t>(dst_frames) * src.channels);
    for (int i = 0; i < dst_frames; ++i) {
        const double pos = i * rate;
        const int i0 = static_cast<int>(pos);
        const int i1 = std::min(i0 + 1, src.frame_count() - 1);
        const float frac = static_cast<float>(pos - i0);
        for (int c = 0; c < src.channels; ++c) {
            const float a = src.samples[static_cast<size_t>(i0) * src.channels + c];
            const float b = src.samples[static_cast<size_t>(i1) * src.channels + c];
            out.samples[static_cast<size_t>(i) * src.channels + c] =
                a + (b - a) * frac;
        }
    }
    return out;
}

// 单极点低通：近似空气吸收 / 距离造成的音色变暗（一阶 6 dB/oct）。
jpov::audio::AudioClipData LowPassClip(const jpov::audio::AudioClipData& src,
                                       float cutoff_hz) {
    jpov::audio::AudioClipData out = src;
    const double a =
        1.0 - std::exp(-2.0 * 3.141592653589793 * cutoff_hz / kSampleRate);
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

// 回声用短 clip：起声后 0.45 s，尾部 80 ms 淡出。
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
        const float g =
            static_cast<float>(frames - 1 - i) / static_cast<float>(fade_frames);
        for (int c = 0; c < src.channels; ++c) {
            out.samples[static_cast<size_t>(i) * src.channels + c] *= g;
        }
    }
    return out;
}

jpov::audio::AudioClipData LoadClipOrDie(const std::string& path) {
    jpov::audio::AudioClipData clip;
    CHECK(jpov::audio::LoadWavFile(path, kSampleRate, &clip))
        << "load clip failed: " << path;
    return clip;
}

}  // namespace

std::vector<float> RenderWavesSeagull(const std::string& asset_dir, float seconds,
                                      SceneCounts* counts /*output*/) {
    const jpov::audio::AudioClipData wave =
        LoadClipOrDie(asset_dir + "/wave_crash_beach.wav");
    const jpov::audio::AudioClipData gull =
        LoadClipOrDie(asset_dir + "/seagull_call.wav");
    const jpov::audio::AudioClipData wind =
        LoadClipOrDie(asset_dir + "/wind_loop_15s.wav");

    // 变体：海浪 3 个音高版本；海鸥 4 个音高版本（模拟不同个体/位置）。
    const jpov::audio::AudioClipData wave_variants[3] = {
        PitchVariant(wave, 0.94), wave, PitchVariant(wave, 1.07),
    };
    const jpov::audio::AudioClipData gull_variants[4] = {
        PitchVariant(gull, 0.90), PitchVariant(gull, 0.97),
        PitchVariant(gull, 1.03), PitchVariant(gull, 1.10),
    };

    jpov::audio::AudioMixer mixer(
        jpov::audio::MixerConfig{kSampleRate, /*channels=*/2, /*seed=*/20261224});
    const int ch_wave = mixer.CreateChannel(
        jpov::AudioChannelDesc{/*max_voices=*/8, /*gain=*/1.0f,
                               jpov::AudioOverflow::kKeepLoudest});
    const int ch_wind = mixer.CreateChannel(
        jpov::AudioChannelDesc{/*max_voices=*/1, /*gain=*/0.28f,
                               jpov::AudioOverflow::kKeepLoudest});

    // 通道 2：持续风声（无限循环，0.5s 淡入起步）。
    jpov::AudioPlayParams wind_params;
    wind_params.gain = 1.0f;
    wind_params.loop_count = -1;
    wind_params.fade_in_seconds = 0.5f;
    wind_params.jitter = false;
    CHECK(mixer.Play(ch_wind, &wind, wind_params));

    const int total_frames = static_cast<int>(seconds * kSampleRate);
    std::vector<float> pcm(static_cast<size_t>(total_frames) * 2, 0.0f);

    uint64_t rng = 0xC0FFEEULL;
    double next_wave_time = 0.6;
    double next_gull_time = 2.5;
    int waves_played = 0;
    int gulls_played = 0;
    int rendered = 0;
    while (rendered < total_frames) {
        const int block_frames = std::min(kBlockFrames, total_frames - rendered);
        const double now = static_cast<double>(rendered) / kSampleRate;
        const double block_end =
            now + static_cast<double>(block_frames) / kSampleRate;

        while (next_wave_time < block_end) {
            jpov::AudioPlayParams p;
            p.gain = 0.9f + Uniform(&rng, -0.05f, 0.05f);
            p.pitch = 1.0f + Uniform(&rng, -0.02f, 0.02f);
            p.loop_count = 1;
            p.fade_in_seconds = 0.02f;
            p.jitter = false;
            const jpov::audio::AudioClipData& wclip =
                wave_variants[NextRandom(&rng) % 3u];
            CHECK(mixer.Play(ch_wave, &wclip, p));
            ++waves_played;
            next_wave_time += 5.0;
        }
        while (next_gull_time < block_end) {
            jpov::AudioPlayParams p;
            p.gain = Uniform(&rng, 0.12f, 0.30f);
            p.pitch = 1.0f + Uniform(&rng, -0.02f, 0.02f);
            p.loop_count = 1;
            p.fade_in_seconds = 0.01f;
            p.jitter = false;
            const jpov::audio::AudioClipData& g1 =
                gull_variants[NextRandom(&rng) % 4u];
            CHECK(mixer.Play(ch_wave, &g1, p));
            ++gulls_played;
            next_gull_time += Uniform(&rng, 3.0f, 7.5f);
            if (Uniform(&rng, 0.0f, 1.0f) < 0.15f) {
                // 偶发两声连叫（换一个音高变体）。
                jpov::AudioPlayParams q = p;
                q.gain = p.gain * 0.8f;
                const jpov::audio::AudioClipData& g2 =
                    gull_variants[(NextRandom(&rng) + 2) % 4u];
                CHECK(mixer.Play(ch_wave, &g2, q));
                ++gulls_played;
            }
        }
        mixer.ProcessBlock(pcm.data() + static_cast<size_t>(rendered) * 2, block_frames);
        rendered += block_frames;
    }

    if (counts != nullptr) {
        counts->events = waves_played;
        counts->extras = gulls_played;
        counts->stats = mixer.Stats();
    }
    return pcm;
}

std::vector<float> RenderMusketVolley(const std::string& asset_dir, float seconds,
                                     SceneCounts* counts /*output*/) {
    const jpov::audio::AudioClipData musket =
        LoadClipOrDie(asset_dir + "/musket_shot.wav");
    const jpov::audio::AudioClipData wind =
        LoadClipOrDie(asset_dir + "/wind_loop_15s.wav");

    // 距离分档的低通版本（近→远）。
    const jpov::audio::AudioClipData lp_mid = LowPassClip(musket, 2500.0f);
    const jpov::audio::AudioClipData lp_far = LowPassClip(musket, 1200.0f);
    const jpov::audio::AudioClipData lp_far2 = LowPassClip(musket, 600.0f);
    // 回声片段（比主枪声短，带低通）。
    const jpov::audio::AudioClipData echo_near =
        LowPassClip(MakeEchoClip(musket), 3000.0f);
    const jpov::audio::AudioClipData echo_far =
        LowPassClip(MakeEchoClip(musket), 900.0f);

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
    struct Shooter {
        float pitch_offset;
        float gain_scale;
    };
    const Shooter shooters[6] = {
        {0.00f, 1.00f}, {-0.025f, 0.92f}, {0.020f, 1.06f},
        {-0.010f, 0.97f}, {0.030f, 0.90f}, {-0.018f, 1.03f},
    };

    const int total_frames = static_cast<int>(seconds * kSampleRate);
    std::vector<float> pcm(static_cast<size_t>(total_frames) * 2, 0.0f);

    uint64_t rng = 0xBADC0DEULL;
    double next_shot_time = 0.3;
    double burst_times[3] = {5.0, 11.0, 16.5};
    int next_burst = 0;
    int shots_played = 0;
    int echoes_played = 0;
    struct ScheduledPlay {
        double time = 0.0;
        const jpov::audio::AudioClipData* clip = nullptr;
        jpov::AudioPlayParams params;
    };
    std::vector<ScheduledPlay> scheduled;

    auto fire = [&](double when) {
        const float distance = 3.0f + 320.0f * Uniform(&rng, 0.0f, 1.0f) *
                                            Uniform(&rng, 0.0f, 1.0f);
        const float direct_gain =
            std::max(0.06f, std::min(1.0f, 18.0f / std::max(18.0f, distance)));
        const Shooter& shooter = shooters[NextRandom(&rng) % 6];
        const float pitch =
            1.0f + shooter.pitch_offset + Uniform(&rng, -0.015f, 0.015f);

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

        // 多径反射：近处 1~2 个、远处 2~3 个（远处直达声弱，反射占比更高、延迟更长）。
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
        // 触发到期的回声（按时间序，结果确定）。
        for (;;) {
            int best = -1;
            for (size_t i = 0; i < scheduled.size(); ++i) {
                if (scheduled[i].time < block_end &&
                    (best < 0 ||
                     scheduled[i].time < scheduled[static_cast<size_t>(best)].time)) {
                    best = static_cast<int>(i);
                }
            }
            if (best < 0) {
                break;
            }
            const ScheduledPlay ev = scheduled[static_cast<size_t>(best)];
            scheduled.erase(scheduled.begin() + best);
            CHECK(mixer.Play(ch_echo, ev.clip, ev.params));
            ++echoes_played;
        }
        mixer.ProcessBlock(pcm.data() + static_cast<size_t>(rendered) * 2, block_frames);
        rendered += block_frames;
    }

    if (counts != nullptr) {
        counts->events = shots_played;
        counts->extras = echoes_played;
        counts->stats = mixer.Stats();
    }
    return pcm;
}

}  // namespace scene_scripts
