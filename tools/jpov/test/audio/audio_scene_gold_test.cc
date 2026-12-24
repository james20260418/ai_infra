// 两个音频场景的 gold 测试（GL-free）：脚本化渲染前 6 秒 → 对比裸 float32 gold。
// gold 由 scene_gold_gen 生成；容差 1e-4（防编译器 FMA / 平台差异）。
#include <gtest/gtest.h>

#include <cmath>
#include <fstream>
#include <string>
#include <vector>

#include "tools/jpov/test/audio/scene_scripts.h"

namespace {

constexpr int kSampleRate = 48000;
constexpr int kChannels = 2;
constexpr float kGoldSeconds = 6.0f;
constexpr float kTolerance = 1e-4f;
const std::string kAssetDir = "tools/jpov/test/audio/assets";

std::vector<float> LoadGold(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    EXPECT_TRUE(f.is_open()) << path;
    f.seekg(0, std::ios::end);
    const std::streamoff bytes = f.tellg();
    f.seekg(0, std::ios::beg);
    EXPECT_EQ(bytes % static_cast<std::streamoff>(sizeof(float)), 0);
    std::vector<float> out(static_cast<size_t>(bytes) / sizeof(float));
    f.read(reinterpret_cast<char*>(out.data()), bytes);
    EXPECT_TRUE(f.good() || f.eof()) << path;
    return out;
}

void CompareWithGold(const std::vector<float>& pcm, const std::string& name) {
    const std::string path = kAssetDir + "/" + name;
    const std::vector<float> gold = LoadGold(path);
    const int expected_frames = static_cast<int>(kGoldSeconds * kSampleRate);
    ASSERT_EQ(static_cast<int>(pcm.size()),
              expected_frames * kChannels)
        << "rendered frames mismatch";
    ASSERT_EQ(gold.size(), pcm.size()) << "gold size mismatch: " << path;
    float max_diff = 0.0f;
    size_t worst = 0;
    for (size_t i = 0; i < gold.size(); ++i) {
        const float d = std::fabs(pcm[i] - gold[i]);
        if (d > max_diff) {
            max_diff = d;
            worst = i;
        }
    }
    EXPECT_LE(max_diff, kTolerance)
        << name << " max_diff=" << max_diff << " at sample " << worst;
}

TEST(SceneGoldTest, WavesSeagullGold) {
    scene_scripts::SceneCounts counts;
    const std::vector<float> pcm =
        scene_scripts::RenderWavesSeagull(kAssetDir, kGoldSeconds, &counts);
    EXPECT_GT(counts.events, 0);
    EXPECT_GT(counts.extras, 0);
    CompareWithGold(pcm, "scene1_gold_6s.f32");
}

TEST(SceneGoldTest, MusketVolleyGold) {
    scene_scripts::SceneCounts counts;
    const std::vector<float> pcm =
        scene_scripts::RenderMusketVolley(kAssetDir, kGoldSeconds, &counts);
    EXPECT_GT(counts.events, 0);
    EXPECT_GT(counts.extras, 0);
    CompareWithGold(pcm, "scene2_gold_6s.f32");
}

}  // namespace
