// JPOVAudio 合成器核心（AudioMixer）GL-free 单测。
// 覆盖：loop_count / 槽位闸门 top-k / overflow / 通道增益/静音/暂停/停止 /
//       常驻 voice 替换与 1 槽 pending / jitter 确定性 / ChannelPosition。
#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <vector>

#include "tools/jpov/src/audio/mixer.h"

namespace {

using jpov::AudioChannelDesc;
using jpov::AudioOverflow;
using jpov::AudioPlayParams;
using jpov::AudioStats;
using jpov::audio::AudioClipData;
using jpov::audio::AudioMixer;
using jpov::audio::MixerConfig;

constexpr int kSampleRate = 48000;

AudioClipData MakeConstClip(int frames, float value, int channels = 1) {
    AudioClipData clip;
    clip.sample_rate = kSampleRate;
    clip.channels = channels;
    clip.samples.assign(static_cast<size_t>(frames) * channels, value);
    return clip;
}

std::vector<float> Render(AudioMixer* mixer, int frames) {
    std::vector<float> out(static_cast<size_t>(frames) * mixer->channels(), 0.0f);
    mixer->ProcessBlock(out.data(), frames);
    return out;
}

float MaxAbs(const std::vector<float>& v) {
    float m = 0.0f;
    for (float x : v) {
        m = std::max(m, std::fabs(x));
    }
    return m;
}

AudioMixer MakeMixer(uint64_t seed = 1) {
    return AudioMixer(MixerConfig{kSampleRate, 2, seed});
}

AudioPlayParams NoJitterParams(float gain = 1.0f) {
    AudioPlayParams p;
    p.gain = gain;
    p.jitter = false;
    return p;
}

TEST(MixerTest, OneShotPlaysOnceAndRecycles) {
    AudioMixer mixer = MakeMixer();
    const int ch = mixer.CreateChannel(AudioChannelDesc{4, 1.0f, AudioOverflow::kKeepLoudest});
    AudioClipData clip = MakeConstClip(300, 0.5f);
    ASSERT_TRUE(mixer.Play(ch, &clip, NoJitterParams()));
    std::vector<float> out = Render(&mixer, 256);
    EXPECT_GT(MaxAbs(out), 0.4f);
    EXPECT_EQ(mixer.Stats().active_voices, 1u);
    Render(&mixer, 256);  // 播完自动回收
    EXPECT_EQ(mixer.Stats().active_voices, 0u);
    EXPECT_EQ(mixer.Stats().played, 1u);
    EXPECT_FALSE(mixer.ChannelIsPlaying(ch));
}

TEST(MixerTest, LoopCountFiniteAndInfinite) {
    AudioMixer mixer = MakeMixer();
    const int ch = mixer.CreateChannel(AudioChannelDesc{1, 1.0f, AudioOverflow::kKeepLoudest});
    AudioClipData clip = MakeConstClip(100, 0.5f);
    AudioPlayParams params = NoJitterParams();
    params.loop_count = 3;
    ASSERT_TRUE(mixer.Play(ch, &clip, params));
    Render(&mixer, 299);
    EXPECT_EQ(mixer.Stats().active_voices, 1u);
    Render(&mixer, 2);
    EXPECT_EQ(mixer.Stats().active_voices, 0u);

    params.loop_count = -1;
    ASSERT_TRUE(mixer.Play(ch, &clip, params));
    Render(&mixer, 5000);
    EXPECT_EQ(mixer.Stats().active_voices, 1u);
}

TEST(MixerTest, TopKKeepsLoudest) {
    AudioMixer mixer = MakeMixer();
    const int ch = mixer.CreateChannel(AudioChannelDesc{1, 1.0f, AudioOverflow::kKeepLoudest});
    AudioClipData clip = MakeConstClip(1000, 1.0f);
    // 同一 block 到达 3 个请求，只留最响的 0.9（不是先到先得）。
    ASSERT_TRUE(mixer.Play(ch, &clip, NoJitterParams(0.3f)));
    ASSERT_TRUE(mixer.Play(ch, &clip, NoJitterParams(0.9f)));
    ASSERT_TRUE(mixer.Play(ch, &clip, NoJitterParams(0.6f)));
    std::vector<float> out = Render(&mixer, 64);
    const AudioStats stats = mixer.Stats();
    EXPECT_EQ(stats.played, 1u);
    EXPECT_EQ(stats.dropped_limit, 2u);
    EXPECT_NEAR(MaxAbs(out), 0.9f, 1e-4f);
}

TEST(MixerTest, DropNewestKeepsArrivalOrder) {
    AudioMixer mixer = MakeMixer();
    const int ch = mixer.CreateChannel(AudioChannelDesc{1, 1.0f, AudioOverflow::kDropNewest});
    AudioClipData clip = MakeConstClip(1000, 1.0f);
    ASSERT_TRUE(mixer.Play(ch, &clip, NoJitterParams(0.3f)));
    ASSERT_TRUE(mixer.Play(ch, &clip, NoJitterParams(0.9f)));
    std::vector<float> out = Render(&mixer, 64);
    EXPECT_NEAR(MaxAbs(out), 0.3f, 1e-4f);
    EXPECT_EQ(mixer.Stats().dropped_limit, 1u);
}

TEST(MixerTest, ChannelGainMutePauseStop) {
    AudioMixer mixer = MakeMixer();
    const int ch = mixer.CreateChannel(AudioChannelDesc{1, 1.0f, AudioOverflow::kKeepLoudest});
    AudioClipData clip = MakeConstClip(kSampleRate, 1.0f);
    ASSERT_TRUE(mixer.Play(ch, &clip, NoJitterParams()));
    Render(&mixer, 128);

    mixer.SetChannelGain(ch, 0.5f, 0.0f);
    Render(&mixer, kSampleRate / 10);  // 至少 1ms 平滑后稳定
    EXPECT_NEAR(MaxAbs(Render(&mixer, 64)), 0.5f, 1e-3f);

    mixer.SetChannelMuted(ch, true, 0.0f);
    Render(&mixer, kSampleRate / 10);
    EXPECT_NEAR(MaxAbs(Render(&mixer, 64)), 0.0f, 1e-5f);
    mixer.SetChannelMuted(ch, false, 0.0f);
    Render(&mixer, kSampleRate / 10);
    EXPECT_NEAR(MaxAbs(Render(&mixer, 64)), 0.5f, 1e-3f);

    // 暂停：时间轴冻结 + 输出静音；恢复后位置接着走。
    const float pos_before = mixer.ChannelPosition(ch);
    mixer.SetChannelPaused(ch, true);
    Render(&mixer, kSampleRate / 10);
    EXPECT_FALSE(mixer.ChannelIsPlaying(ch));
    EXPECT_FLOAT_EQ(mixer.ChannelPosition(ch), pos_before);
    mixer.SetChannelPaused(ch, false);
    Render(&mixer, kSampleRate / 10);
    EXPECT_TRUE(mixer.ChannelIsPlaying(ch));
    EXPECT_GT(mixer.ChannelPosition(ch), pos_before);

    // 停止：淡出后释放全部 voice，不动 gain（之后新请求仍按 0.5 出声）。
    mixer.StopChannel(ch, 0.01f);
    Render(&mixer, kSampleRate / 10);
    EXPECT_EQ(mixer.Stats().active_voices, 0u);
    AudioClipData short_clip = MakeConstClip(1000, 1.0f);
    ASSERT_TRUE(mixer.Play(ch, &short_clip, NoJitterParams()));
    Render(&mixer, 128);
    EXPECT_NEAR(MaxAbs(Render(&mixer, 64)), 0.5f, 1e-3f);
}

TEST(MixerTest, PersistentVoiceReplacementCrossfades) {
    AudioMixer mixer = MakeMixer();
    const int ch = mixer.CreateChannel(AudioChannelDesc{2, 1.0f, AudioOverflow::kKeepLoudest});
    AudioClipData a = MakeConstClip(1000, 0.5f);
    AudioClipData b = MakeConstClip(1000, 0.25f);
    AudioPlayParams loop = NoJitterParams();
    loop.loop_count = -1;
    ASSERT_TRUE(mixer.Play(ch, &a, loop));
    Render(&mixer, 64);
    EXPECT_EQ(mixer.Stats().active_voices, 1u);

    AudioPlayParams crossfade = loop;
    crossfade.fade_in_seconds = 0.005f;
    ASSERT_TRUE(mixer.Play(ch, &b, crossfade));
    Render(&mixer, 32);
    EXPECT_EQ(mixer.Stats().active_voices, 2u);  // 交叉淡化重叠
    Render(&mixer, kSampleRate / 50);
    EXPECT_EQ(mixer.Stats().active_voices, 1u);  // 旧的淡完释放
}

TEST(MixerTest, PersistentReplacementWaitsWithoutSecondSlot) {
    AudioMixer mixer = MakeMixer();
    const int ch = mixer.CreateChannel(AudioChannelDesc{1, 1.0f, AudioOverflow::kKeepLoudest});
    AudioClipData a = MakeConstClip(1000, 0.5f);
    AudioClipData b = MakeConstClip(1000, 1.0f);
    AudioPlayParams loop = NoJitterParams();
    loop.loop_count = -1;
    ASSERT_TRUE(mixer.Play(ch, &a, loop));
    Render(&mixer, 64);

    AudioPlayParams replace = loop;
    replace.fade_in_seconds = 0.005f;
    ASSERT_TRUE(mixer.Play(ch, &b, replace));
    Render(&mixer, 32);
    EXPECT_EQ(mixer.Stats().played, 1u);  // 还没腾出槽位
    // 单槽通道：先等旧 voice 淡完（跨 block），下个 block 边界才起新的。
    for (int i = 0; i < 8 && mixer.Stats().played < 2u; ++i) {
        Render(&mixer, 256);
    }
    EXPECT_EQ(mixer.Stats().played, 2u);
    const std::vector<float> out = Render(&mixer, 64);
    EXPECT_NEAR(MaxAbs(out), 1.0f, 1e-3f);
}

TEST(MixerTest, OneShotDoesNotEvictPersistentVoice) {
    AudioMixer mixer = MakeMixer();
    const int ch = mixer.CreateChannel(AudioChannelDesc{1, 1.0f, AudioOverflow::kKeepLoudest});
    AudioClipData loop_clip = MakeConstClip(1000, 0.5f);
    AudioClipData shot = MakeConstClip(100, 1.0f);
    AudioPlayParams loop = NoJitterParams();
    loop.loop_count = -1;
    ASSERT_TRUE(mixer.Play(ch, &loop_clip, loop));
    Render(&mixer, 64);
    ASSERT_TRUE(mixer.Play(ch, &shot, NoJitterParams(1.0f)));
    Render(&mixer, 64);
    const AudioStats stats = mixer.Stats();
    EXPECT_EQ(stats.active_voices, 1u);  // 常驻 voice 没被挤掉
    EXPECT_EQ(stats.dropped_limit, 1u);
    EXPECT_NEAR(MaxAbs(Render(&mixer, 64)), 0.5f, 1e-3f);
}

TEST(MixerTest, JitterDeterministicBySeed) {
    AudioClipData clip = MakeConstClip(4800, 0.5f);
    auto run = [&clip](uint64_t seed, bool jitter) {
        AudioMixer mixer = MakeMixer(seed);
        const int ch = mixer.CreateChannel(
            AudioChannelDesc{4, 1.0f, AudioOverflow::kKeepLoudest});
        AudioPlayParams p;
        p.gain = 0.7f;
        p.jitter = jitter;
        std::vector<float> pcm;
        for (int block = 0; block < 4; ++block) {
            mixer.Play(ch, &clip, p);
            std::vector<float> out = Render(&mixer, 256);
            pcm.insert(pcm.end(), out.begin(), out.end());
        }
        return pcm;
    };
    const std::vector<float> a = run(7, true);
    const std::vector<float> b = run(7, true);
    const std::vector<float> c = run(8, true);
    const std::vector<float> d1 = run(7, false);
    const std::vector<float> d2 = run(8, false);
    EXPECT_EQ(a.size(), b.size());
    EXPECT_EQ(0, std::memcmp(a.data(), b.data(), a.size() * sizeof(float)));
    EXPECT_NE(0, std::memcmp(a.data(), c.data(), a.size() * sizeof(float)));
    EXPECT_EQ(0, std::memcmp(d1.data(), d2.data(), d1.size() * sizeof(float)));
}

}  // namespace
