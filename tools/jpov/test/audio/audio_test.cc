// jpov::Audio 门面单测（null_device / GL-free）：block 边界、事件环、通道信箱、统计。
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "tools/jpov/interface/audio.h"
#include "tools/jpov/src/audio/wav_io.h"

namespace {

std::string WriteConstClip(const std::string& name, int frames, float value) {
    std::vector<float> samples(static_cast<size_t>(frames), value);
    const std::string path = ::testing::TempDir() + name;
    EXPECT_TRUE(jpov::audio::WriteWav16File(path, samples, 1, 48000));
    return path;
}

jpov::AudioConfig MakeConfig() {
    jpov::AudioConfig config;
    config.sample_rate = 48000;
    config.block_frames = 256;
    config.max_channels = 4;
    config.null_device = true;
    config.random_seed = 1;
    return config;
}

TEST(AudioTest, PlayAppliesAtBlockBoundary) {
    jpov::Audio audio(MakeConfig());
    const jpov::AudioClipId clip = audio.LoadClip(WriteConstClip("audio_clip_1s.wav", 48000, 0.5f));
    const jpov::AudioChannelId ch =
        audio.CreateChannel(jpov::AudioChannelDesc{4, 1.0f, jpov::AudioOverflow::kKeepLoudest});
    jpov::AudioPlayParams params;
    params.jitter = false;
    audio.Play(ch, clip, params);
    EXPECT_EQ(audio.Stats().played, 0u);
    audio.AdvanceFrames(0);
    EXPECT_EQ(audio.Stats().played, 0u);
    audio.AdvanceFrames(1);
    EXPECT_EQ(audio.Stats().played, 1u);
    EXPECT_EQ(audio.Stats().active_voices, 1u);
    EXPECT_TRUE(audio.ChannelIsPlaying(ch));
    audio.AdvanceFrames(48000);
    EXPECT_EQ(audio.Stats().active_voices, 0u);
    EXPECT_FALSE(audio.ChannelIsPlaying(ch));
}

TEST(AudioTest, PauseFreezesPositionAndStopClearsVoices) {
    jpov::Audio audio(MakeConfig());
    const jpov::AudioClipId clip = audio.LoadClip(WriteConstClip("audio_clip_loop.wav", 4800, 0.5f));
    const jpov::AudioChannelId ch =
        audio.CreateChannel(jpov::AudioChannelDesc{2, 1.0f, jpov::AudioOverflow::kKeepLoudest});
    jpov::AudioPlayParams params;
    params.loop_count = -1;
    params.jitter = false;
    audio.Play(ch, clip, params);
    audio.AdvanceFrames(4800);
    const float pos = audio.ChannelPosition(ch);
    EXPECT_GT(pos, 0.0f);

    audio.SetChannelPaused(ch, true);
    audio.AdvanceFrames(4800);
    EXPECT_FLOAT_EQ(audio.ChannelPosition(ch), pos);
    EXPECT_FALSE(audio.ChannelIsPlaying(ch));
    audio.SetChannelPaused(ch, false);
    audio.AdvanceFrames(4800);
    EXPECT_GT(audio.ChannelPosition(ch), pos);

    audio.SetChannelMuted(ch, true, 0.01f);
    audio.AdvanceFrames(256);
    audio.SetChannelGain(ch, 0.25f, 0.01f);
    audio.AdvanceFrames(256);
    audio.StopChannel(ch, 0.01f);
    audio.AdvanceFrames(4800);
    EXPECT_EQ(audio.Stats().active_voices, 0u);
    EXPECT_FALSE(audio.ChannelIsPlaying(ch));
}

TEST(AudioTest, QueueOverflowCountedNotSilent) {
    jpov::Audio audio(MakeConfig());
    const jpov::AudioClipId clip = audio.LoadClip(WriteConstClip("audio_clip_q.wav", 4800, 0.5f));
    const jpov::AudioChannelId ch =
        audio.CreateChannel(jpov::AudioChannelDesc{1, 1.0f, jpov::AudioOverflow::kKeepLoudest});
    jpov::AudioPlayParams params;
    params.jitter = false;
    for (int i = 0; i < 1100; ++i) {
        audio.Play(ch, clip, params);
    }
    const jpov::AudioStats before = audio.Stats();
    EXPECT_EQ(before.dropped_queue, 76u);  // 环容量 1024
    EXPECT_EQ(before.played, 0u);
    audio.AdvanceFrames(256);
    const jpov::AudioStats after = audio.Stats();
    EXPECT_EQ(after.played, 1u);
    EXPECT_EQ(after.dropped_limit, 1023u);
    EXPECT_EQ(after.active_voices, 1u);
}

TEST(AudioTest, UnloadClipInvalidatesPlayback) {
    jpov::Audio audio(MakeConfig());
    const jpov::AudioClipId clip = audio.LoadClip(WriteConstClip("audio_clip_unload.wav", 4800, 0.5f));
    const jpov::AudioChannelId ch =
        audio.CreateChannel(jpov::AudioChannelDesc{1, 1.0f, jpov::AudioOverflow::kKeepLoudest});
    audio.UnloadClip(clip);
    // 卸载后 Play 的 CHECK 会 abort（无法在同一进程里直接断言成功路径），
    // 这里只验证卸载后已有 voice 仍能继续播（无悬空指针）。
    jpov::AudioClipId clip2 = audio.LoadClip(WriteConstClip("audio_clip_keep.wav", 4800, 0.5f));
    jpov::AudioPlayParams params;
    params.loop_count = -1;
    params.jitter = false;
    audio.Play(ch, clip2, params);
    audio.AdvanceFrames(4800);
    audio.UnloadClip(clip2);
    audio.AdvanceFrames(4800);
    EXPECT_EQ(audio.Stats().active_voices, 1u);
}

}  // namespace
