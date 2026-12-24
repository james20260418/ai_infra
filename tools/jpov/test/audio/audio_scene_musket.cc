// 场景 2 试听产物：大量随机开火的滑膛枪声（有远有近）+ 背景风声。
// 跑法：bazel run //tools/jpov/test/audio:scene_musket
// 产物：output/audio_scenes/scene2_musket_volley.wav（48k / 16-bit stereo）

#include <glog/logging.h>

#include <string>
#include <vector>

#include "tools/jpov/src/audio/wav_io.h"
#include "tools/jpov/test/audio/scene_common.h"
#include "tools/jpov/test/audio/scene_scripts.h"

int main() {
    scene_scripts::SceneCounts counts;
    const std::vector<float> pcm =
        scene_scripts::RenderMusketVolley(scene::AssetDir(), /*seconds=*/20.0f, &counts);
    CHECK_GT(counts.events, 0);
    CHECK_GT(counts.extras, 0);
    CHECK_GT(counts.stats.dropped_limit, 0u) << "齐射应该触发 top-k 丢弃";

    const std::string out_path = scene::EnsureOutputDir() + "/scene2_musket_volley.wav";
    CHECK(jpov::audio::WriteWav16File(out_path, pcm, /*channels=*/2, /*sample_rate=*/48000))
        << "write wav failed: " << out_path;
    LOG(INFO) << "scene2: shots=" << counts.events << " echoes=" << counts.extras
              << " played=" << counts.stats.played
              << " dropped_limit=" << counts.stats.dropped_limit << " -> " << out_path;
    return 0;
}
