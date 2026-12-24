// 试听/单测共用的两个音频场景脚本（纯 CPU / GL-free / 确定性）。
// 场景脚本 → interleaved float32 PCM（48k stereo），供：
//   · scene_waves_seagull / scene_musket 二进制写出可听 WAV
//   · audio_scene_gold_test 对比 gold（.f32）
//   · scene_gold_gen 重新生成 gold

#ifndef JPOV_TEST_AUDIO_SCENE_SCRIPTS_H_
#define JPOV_TEST_AUDIO_SCENE_SCRIPTS_H_

#include <string>
#include <vector>

#include "tools/jpov/interface/audio.h"

namespace scene_scripts {

struct SceneCounts {
    int events = 0;  // 场景1: 海浪次数；场景2: 开火次数
    int extras = 0;  // 场景1: 海鸥叫声次数；场景2: 回声次数
    jpov::AudioStats stats;
};

// 场景 1：通道1 = 周期性海浪拍岸 + 随机海鸥叫（8 槽）；通道2 = 持续风声（循环）。
std::vector<float> RenderWavesSeagull(const std::string& asset_dir, float seconds,
                                      SceneCounts* counts /*output*/);

// 场景 2：大量随机开火的滑膛枪声（有远有近，含射手差异/距离低通/多径回声）+ 风声底。
std::vector<float> RenderMusketVolley(const std::string& asset_dir, float seconds,
                                      SceneCounts* counts /*output*/);

}  // namespace scene_scripts

#endif  // JPOV_TEST_AUDIO_SCENE_SCRIPTS_H_
