// 重新生成两个场景的 gold（.f32 + .json），供 audio_scene_gold_test 对比。
// 跑法：bazel run //tools/jpov/test/audio:scene_gold_gen
// 默认写到 <workspace>/tools/jpov/test/audio/assets/（可用 -- <dir> 覆盖）。

#include <glog/logging.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "tools/jpov/test/audio/scene_scripts.h"

namespace {

constexpr int kSampleRate = 48000;
constexpr int kChannels = 2;
constexpr float kGoldSeconds = 6.0f;

void WriteF32(const std::string& path, const std::vector<float>& samples) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    CHECK(f.is_open()) << "open failed: " << path;
    f.write(reinterpret_cast<const char*>(samples.data()),
            static_cast<std::streamsize>(samples.size() * sizeof(float)));
    CHECK(f.good()) << "write failed: " << path;
}

void WriteSidecar(const std::string& path, int seed, const char* script) {
    const int frames = static_cast<int>(kGoldSeconds * kSampleRate);
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    CHECK(f.is_open()) << "open failed: " << path;
    f << "{\"sample_rate\": " << kSampleRate << ", \"channels\": " << kChannels
      << ", \"frames\": " << frames << ", \"seconds\": " << kGoldSeconds
      << ", \"seed\": " << seed << ", \"script\": \"" << script
      << "\", \"tolerance\": 0.0001}\n";
    CHECK(f.good()) << "write failed: " << path;
}

std::string DefaultAssetDir() {
    const char* ws = std::getenv("BUILD_WORKSPACE_DIRECTORY");
    if (ws != nullptr && ws[0] != '\0') {
        return std::string(ws) + "/tools/jpov/test/audio/assets";
    }
    return "tools/jpov/test/audio/assets";
}

}  // namespace

int main(int argc, char** argv) {
    const std::string dir = (argc > 1) ? argv[1] : DefaultAssetDir();

    const std::vector<float> pcm1 = scene_scripts::RenderWavesSeagull(
        dir, kGoldSeconds, /*counts=*/nullptr);
    WriteF32(dir + "/scene1_gold_6s.f32", pcm1);
    WriteSidecar(dir + "/scene1_gold_6s.json", 20261224, "RenderWavesSeagull");

    const std::vector<float> pcm2 = scene_scripts::RenderMusketVolley(
        dir, kGoldSeconds, /*counts=*/nullptr);
    WriteF32(dir + "/scene2_gold_6s.f32", pcm2);
    WriteSidecar(dir + "/scene2_gold_6s.json", 424242, "RenderMusketVolley");

    LOG(INFO) << "gold written to " << dir << " ("
              << pcm1.size() * sizeof(float) + pcm2.size() * sizeof(float) << " bytes)";
    return 0;
}
