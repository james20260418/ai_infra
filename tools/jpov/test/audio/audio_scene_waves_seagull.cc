// 场景 1：周期性海浪拍岸 + 随机海鸥叫声（通道 1）；持续空旷风声（通道 2）。
// 纯 CPU / GL-free。跑法：bazel run //tools/jpov/test/audio:scene_waves_seagull
// 产物：output/audio_scenes/scene1_waves_seagull.wav（48k / 16-bit stereo，可循环听）

#include <glog/logging.h>

#include <algorithm>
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
constexpr float kDurationSeconds = 30.0f;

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
    const int dst_frames =
        static_cast<int>(static_cast<double>(src.frame_count()) / rate);
    out.samples.resize(static_cast<size_t>(dst_frames) * src.channels);
    for (int i = 0; i < dst_frames; ++i) {
        const double pos = i * rate;
        const int i0 = static_cast<int>(pos);
        const int i1 = std::min(i0 + 1, src.frame_count() - 1);
        const float frac = static_cast<float>(pos - i0);
        for (int c = 0; c < src.channels; ++c) {
            const float a = src.samples[static_cast<size_t>(i0) * src.channels + c];
            const float b = src.samples[static_cast<size_t>(i1) * src.channels + c];
            out.samples[static_cast<size_t>(i) * src.channels + c] = a + (b - a) * frac;
        }
    }
    return out;
}

}  // namespace

int main() {
    const std::string assets = scene::AssetDir();
    jpov::audio::AudioClipData wave;
    jpov::audio::AudioClipData gull;
    jpov::audio::AudioClipData wind;
    CHECK(jpov::audio::LoadWavFile(assets + "/wave_crash_beach.wav", kSampleRate, &wave))
        << "load wave failed";
    CHECK(jpov::audio::LoadWavFile(assets + "/seagull_call.wav", kSampleRate, &gull))
        << "load seagull failed";
    CHECK(jpov::audio::LoadWavFile(assets + "/wind_loop_15s.wav", kSampleRate, &wind))
        << "load wind failed";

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

    const int total_frames = static_cast<int>(kDurationSeconds * kSampleRate);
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

        while (next_wave_time < now + static_cast<double>(block_frames) / kSampleRate) {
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
        while (next_gull_time < now + static_cast<double>(block_frames) / kSampleRate) {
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

    const std::string out_dir = scene::EnsureOutputDir();
    const std::string out_path = out_dir + "/scene1_waves_seagull.wav";
    CHECK(jpov::audio::WriteWav16File(out_path, pcm, /*channels=*/2, kSampleRate))
        << "write wav failed: " << out_path;

    CHECK_GT(waves_played, 0);
    CHECK_GT(gulls_played, 0);
    const jpov::AudioStats stats = mixer.Stats();
    CHECK_EQ(stats.dropped_limit, 0u) << "通道 1 有 8 槽，不应触发丢弃";
    LOG(INFO) << "scene1: waves=" << waves_played << " gulls=" << gulls_played
              << " played=" << stats.played << " dropped_limit=" << stats.dropped_limit
              << " -> " << out_path;
    return 0;
}
