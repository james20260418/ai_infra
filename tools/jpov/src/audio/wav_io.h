// JPOVAudio 内部：最小 WAV 读写（WAV 解码/编码，CPU）。
//
// 读：RIFF/WAVE，PCM 8/16/24/32-bit 或 IEEE float32，1~2 声道；输出 interleaved
//     float32，必要时线性重采样到目标采样率（舍入/插值公式固定 → 确定性）。
// 写：16-bit PCM（给试听/场景产物）。

#ifndef JPOV_SRC_AUDIO_WAV_IO_H_
#define JPOV_SRC_AUDIO_WAV_IO_H_

#include <string>
#include <vector>

#include "tools/jpov/src/audio/audio_clip.h"

namespace jpov {
namespace audio {

// 读 WAV 到 AudioClipData（sample_rate = target_sample_rate）。
// 文件不存在 / 格式不支持 → 返回 false（不 crash）。
bool LoadWavFile(const std::string& path, int target_sample_rate,
                 AudioClipData* out /*output*/);

// 写 16-bit PCM WAV（samples 为 interleaved float32，写前 clamp 到 [-1, 1]）。
bool WriteWav16File(const std::string& path, const std::vector<float>& samples,
                    int channels, int sample_rate);

}  // namespace audio
}  // namespace jpov

#endif  // JPOV_SRC_AUDIO_WAV_IO_H_
