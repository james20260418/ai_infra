// 场景 2：大量随机开火的滑膛枪声（有远有近），含同 block 齐射触发槽位闸门。
// 纯 CPU / GL-free。跑法：bazel run //tools/jpov/test/audio:scene_musket
// 产物：output/audio_scenes/scene2_musket_volley.wav（48k / 16-bit stereo）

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

// 反距离衰减：d <= d0 为 1，远处按 d0 / d 衰减（d0 = 18 m）。
float DistanceGain(float distance) {
    constexpr float kD0 = 18.0f;
    return kD0 / std::max(kD0, distance);
}

}  // namespace

int main() {
    const std::string assets = scene::AssetDir();
    jpov::audio::AudioClipData musket;
    CHECK(jpov::audio::LoadWavFile(assets + "/musket_shot.wav", kSampleRate, &musket))
        << "load musket failed";

    jpov::audio::AudioMixer mixer(
        jpov::audio::MixerConfig{kSampleRate, /*channels=*/2, /*seed=*/424242});
    const int ch_gun = mixer.CreateChannel(
        jpov::AudioChannelDesc{/*max_voices=*/16, /*gain=*/0.15f,
                               jpov::AudioOverflow::kKeepLoudest});

    const int total_frames = static_cast<int>(kDurationSeconds * kSampleRate);
    std::vector<float> pcm(static_cast<size_t>(total_frames) * 2, 0.0f);

    uint64_t rng = 0xBADC0DEULL;
    double next_shot_time = 0.3;
    double burst_times[4] = {4.5, 9.0, 13.5, 17.0};
    int next_burst = 0;
    int shots_played = 0;
    int rendered = 0;
    while (rendered < total_frames) {
        const int block_frames = std::min(kBlockFrames, total_frames - rendered);
        const double now = static_cast<double>(rendered) / kSampleRate;
        const double block_end =
            now + static_cast<double>(block_frames) / kSampleRate;

        while (next_shot_time < block_end) {
            const float distance = 3.0f + 300.0f * Uniform(&rng, 0.0f, 1.0f) *
                                              Uniform(&rng, 0.0f, 1.0f);
            jpov::AudioPlayParams p;
            p.gain = DistanceGain(distance);
            p.pitch = 1.0f;
            p.loop_count = 1;
            p.jitter = true;
            CHECK(mixer.Play(ch_gun, &musket, p));
            ++shots_played;
            next_shot_time += Uniform(&rng, 0.04f, 0.30f);
        }
        if (next_burst < 4 && burst_times[next_burst] < block_end) {
            for (int i = 0; i < 24; ++i) {
                jpov::AudioPlayParams p;
                p.gain = Uniform(&rng, 0.05f, 1.0f);
                p.loop_count = 1;
                p.jitter = true;
                CHECK(mixer.Play(ch_gun, &musket, p));
                ++shots_played;
            }
            ++next_burst;
        }
        mixer.ProcessBlock(pcm.data() + static_cast<size_t>(rendered) * 2, block_frames);
        rendered += block_frames;
    }

    const std::string out_dir = scene::EnsureOutputDir();
    const std::string out_path = out_dir + "/scene2_musket_volley.wav";
    CHECK(jpov::audio::WriteWav16File(out_path, pcm, /*channels=*/2, kSampleRate))
        << "write wav failed: " << out_path;

    const jpov::AudioStats stats = mixer.Stats();
    LOG(INFO) << "scene2: shots=" << shots_played << " played=" << stats.played
              << " dropped_limit=" << stats.dropped_limit << " -> " << out_path;
    CHECK_GT(stats.dropped_limit, 0u) << "齐射应该触发 top-k 丢弃";
    return 0;
}
