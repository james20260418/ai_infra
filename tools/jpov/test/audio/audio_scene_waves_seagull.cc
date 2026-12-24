// 场景 1 试听产物：周期性海浪拍岸 + 随机海鸥叫声（通道 1）；持续空旷风声（通道 2）。
// 跑法：bazel run //tools/jpov/test/audio:scene_waves_seagull
// 产物：output/audio_scenes/scene1_waves_seagull.wav（48k / 16-bit stereo）

#include <glog/logging.h>

#include <string>
#include <vector>

#include "tools/jpov/src/audio/wav_io.h"
#include "tools/jpov/test/audio/scene_common.h"
#include "tools/jpov/test/audio/scene_scripts.h"

int main() {
    scene_scripts::SceneCounts counts;
    const std::vector<float> pcm =
        scene_scripts::RenderWavesSeagull(scene::AssetDir(), /*seconds=*/30.0f, &counts);
    CHECK_GT(counts.events, 0);
    CHECK_GT(counts.extras, 0);
    CHECK_EQ(counts.stats.dropped_limit, 0u) << "通道 1 有 8 槽，不应触发丢弃";

    const std::string out_path =
        scene::EnsureOutputDir() + "/scene1_waves_seagull.wav";
    CHECK(jpov::audio::WriteWav16File(out_path, pcm, /*channels=*/2, /*sample_rate=*/48000))
        << "write wav failed: " << out_path;
    LOG(INFO) << "scene1: waves=" << counts.events << " gulls=" << counts.extras
              << " played=" << counts.stats.played
              << " dropped_limit=" << counts.stats.dropped_limit << " -> " << out_path;
    return 0;
}
