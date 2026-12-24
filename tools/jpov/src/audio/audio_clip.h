// JPOVAudio 内部：解码后的只读 PCM 资源。
// 采样率统一为目标采样率（48k）；声道 1~2；样本为 interleaved float32。
// 纯 CPU、GL-free、无第三方依赖（WAV 读写在 wav_io.h）。

#ifndef JPOV_SRC_AUDIO_AUDIO_CLIP_H_
#define JPOV_SRC_AUDIO_AUDIO_CLIP_H_

#include <vector>

namespace jpov {
namespace audio {

struct AudioClipData {
    int sample_rate = 0;
    int channels = 0;
    std::vector<float> samples;  // interleaved
    bool is_stream = false;      // kStream（M1 尚未实现）

    int frame_count() const {
        return channels > 0 ? static_cast<int>(samples.size()) / channels : 0;
    }
};

}  // namespace audio
}  // namespace jpov

#endif  // JPOV_SRC_AUDIO_AUDIO_CLIP_H_
