// WAV 读写（CPU）单测：PCM16 往返、线性重采样、坏文件返回 false。
#include <gtest/gtest.h>

#include <cmath>
#include <string>
#include <vector>

#include "tools/jpov/src/audio/wav_io.h"

namespace {

using jpov::audio::AudioClipData;

std::string TempPath(const std::string& name) {
    return ::testing::TempDir() + name;
}

TEST(WavIoTest, RoundTripPcm16) {
    std::vector<float> src(480 * 2);
    for (int i = 0; i < 480; ++i) {
        src[static_cast<size_t>(i) * 2] = 0.5f * std::sin(2.0f * 3.1415926f * 440.0f * i / 48000.0f);
        src[static_cast<size_t>(i) * 2 + 1] = -0.25f;
    }
    const std::string path = TempPath("wav_io_roundtrip.wav");
    ASSERT_TRUE(jpov::audio::WriteWav16File(path, src, 2, 48000));

    AudioClipData clip;
    ASSERT_TRUE(jpov::audio::LoadWavFile(path, 48000, &clip));
    EXPECT_EQ(clip.sample_rate, 48000);
    EXPECT_EQ(clip.channels, 2);
    EXPECT_EQ(clip.frame_count(), 480);
    float max_err = 0.0f;
    for (size_t i = 0; i < src.size(); ++i) {
        max_err = std::max(max_err, std::fabs(src[i] - clip.samples[i]));
    }
    EXPECT_LT(max_err, 1e-3f);
}

TEST(WavIoTest, ResamplesLinearlyToTargetRate) {
    const std::vector<float> src(1000, 0.25f);
    const std::string path = TempPath("wav_io_24k.wav");
    ASSERT_TRUE(jpov::audio::WriteWav16File(path, src, 1, 24000));
    AudioClipData clip;
    ASSERT_TRUE(jpov::audio::LoadWavFile(path, 48000, &clip));
    EXPECT_EQ(clip.sample_rate, 48000);
    EXPECT_EQ(clip.frame_count(), 2000);
    for (float v : clip.samples) {
        EXPECT_NEAR(v, 0.25f, 1e-3f);
    }
}

TEST(WavIoTest, MissingFileReturnsFalse) {
    AudioClipData clip;
    EXPECT_FALSE(jpov::audio::LoadWavFile(TempPath("definitely_missing.wav"), 48000, &clip));
}

}  // namespace
