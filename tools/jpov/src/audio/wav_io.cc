#include "tools/jpov/src/audio/wav_io.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <vector>

namespace jpov {
namespace audio {
namespace {

uint16_t ReadU16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

uint32_t ReadU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

void WriteU16(std::vector<uint8_t>* out, uint16_t v) {
    out->push_back(static_cast<uint8_t>(v & 0xFF));
    out->push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

void WriteU32(std::vector<uint8_t>* out, uint32_t v) {
    out->push_back(static_cast<uint8_t>(v & 0xFF));
    out->push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out->push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out->push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

bool LoadFileBytes(const std::string& path, std::vector<uint8_t>* out) {
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) {
        return false;
    }
    f.seekg(0, std::ios::end);
    const std::streamoff size = f.tellg();
    f.seekg(0, std::ios::beg);
    if (size <= 0) {
        return false;
    }
    out->resize(static_cast<size_t>(size));
    f.read(reinterpret_cast<char*>(out->data()), size);
    return f.good() || f.eof();
}

}  // namespace

bool LoadWavFile(const std::string& path, int target_sample_rate,
                 AudioClipData* out /*output*/) {
    if (target_sample_rate <= 0) {
        return false;
    }
    std::vector<uint8_t> bytes;
    if (!LoadFileBytes(path, &bytes) || bytes.size() < 12) {
        return false;
    }
    if (std::memcmp(bytes.data(), "RIFF", 4) != 0 ||
        std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
        return false;
    }

    uint16_t audio_format = 0;
    uint16_t channels = 0;
    uint32_t sample_rate = 0;
    uint16_t bits_per_sample = 0;
    const uint8_t* data = nullptr;
    uint32_t data_size = 0;

    size_t offset = 12;
    while (offset + 8 <= bytes.size()) {
        const uint8_t* chunk = bytes.data() + offset;
        const uint32_t chunk_size = ReadU32(chunk + 4);
        const size_t body = offset + 8;
        if (body + chunk_size > bytes.size()) {
            break;
        }
        if (std::memcmp(chunk, "fmt ", 4) == 0 && chunk_size >= 16) {
            audio_format = ReadU16(bytes.data() + body);
            channels = ReadU16(bytes.data() + body + 2);
            sample_rate = ReadU32(bytes.data() + body + 4);
            bits_per_sample = ReadU16(bytes.data() + body + 14);
            // WAVE_FORMAT_EXTENSIBLE：真实格式在 SubFormat GUID 的头两字节。
            if (audio_format == 0xFFFE && chunk_size >= 40) {
                audio_format = ReadU16(bytes.data() + body + 24);
            }
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            data = bytes.data() + body;
            data_size = chunk_size;
        }
        offset = body + chunk_size + (chunk_size & 1u);  // 块按 2 字节对齐
    }
    if (data == nullptr || channels < 1 || channels > 2 || sample_rate == 0) {
        return false;
    }
    const bool is_pcm = (audio_format == 1);
    const bool is_float = (audio_format == 3);
    if (!is_pcm && !is_float) {
        return false;
    }
    if (!((is_pcm && (bits_per_sample == 8 || bits_per_sample == 16 ||
                      bits_per_sample == 24 || bits_per_sample == 32)) ||
          (is_float && bits_per_sample == 32))) {
        return false;
    }

    const int bytes_per_sample = bits_per_sample / 8;
    const size_t total_samples = data_size / static_cast<size_t>(bytes_per_sample);
    const size_t src_frames = total_samples / channels;
    if (src_frames == 0) {
        return false;
    }

    std::vector<float> src(total_samples);
    for (size_t i = 0; i < total_samples; ++i) {
        const uint8_t* p = data + i * static_cast<size_t>(bytes_per_sample);
        if (is_float) {
            float v = 0.0f;
            std::memcpy(&v, p, sizeof(v));
            src[i] = v;
        } else if (bits_per_sample == 8) {
            src[i] = (static_cast<int>(p[0]) - 128) / 128.0f;
        } else if (bits_per_sample == 16) {
            const int16_t v = static_cast<int16_t>(ReadU16(p));
            src[i] = v / 32768.0f;
        } else if (bits_per_sample == 24) {
            int32_t v = static_cast<int32_t>(p[0]) | (static_cast<int32_t>(p[1]) << 8) |
                        (static_cast<int32_t>(p[2]) << 16);
            if (v & 0x800000) {
                v -= 0x1000000;
            }
            src[i] = v / 8388608.0f;
        } else {  // 32-bit PCM
            const int32_t v = static_cast<int32_t>(ReadU32(p));
            src[i] = v / 2147483648.0f;
        }
    }

    out->is_stream = false;
    out->channels = static_cast<int>(channels);
    if (static_cast<int>(sample_rate) == target_sample_rate) {
        out->sample_rate = target_sample_rate;
        out->samples = std::move(src);
        return true;
    }

    // 线性重采样（确定性；调用方素材已统一 48k，这里只防意外采样率）。
    const double ratio = static_cast<double>(sample_rate) / target_sample_rate;
    const int dst_frames = static_cast<int>(src_frames / ratio);
    if (dst_frames <= 0) {
        return false;
    }
    out->sample_rate = target_sample_rate;
    out->samples.resize(static_cast<size_t>(dst_frames) * channels);
    for (int i = 0; i < dst_frames; ++i) {
        const double pos = i * ratio;
        const int i0 = static_cast<int>(pos);
        const double frac = pos - i0;
        const int i1 = std::min(i0 + 1, static_cast<int>(src_frames) - 1);
        for (int c = 0; c < channels; ++c) {
            const float a = src[static_cast<size_t>(i0) * channels + c];
            const float b = src[static_cast<size_t>(i1) * channels + c];
            out->samples[static_cast<size_t>(i) * channels + c] =
                static_cast<float>(a * (1.0 - frac) + b * frac);
        }
    }
    return true;
}

bool WriteWav16File(const std::string& path, const std::vector<float>& samples,
                    int channels, int sample_rate) {
    if (channels < 1 || channels > 2 || sample_rate <= 0) {
        return false;
    }
    const uint32_t data_bytes =
        static_cast<uint32_t>(samples.size() * sizeof(int16_t));
    std::vector<uint8_t> header;
    header.reserve(44);
    header.insert(header.end(), {'R', 'I', 'F', 'F'});
    WriteU32(&header, 36 + data_bytes);
    header.insert(header.end(), {'W', 'A', 'V', 'E'});
    header.insert(header.end(), {'f', 'm', 't', ' '});
    WriteU32(&header, 16);
    WriteU16(&header, /*format PCM=*/1);
    WriteU16(&header, static_cast<uint16_t>(channels));
    WriteU32(&header, static_cast<uint32_t>(sample_rate));
    WriteU32(&header, static_cast<uint32_t>(sample_rate * channels * 2));
    WriteU16(&header, static_cast<uint16_t>(channels * 2));
    WriteU16(&header, 16);
    header.insert(header.end(), {'d', 'a', 't', 'a'});
    WriteU32(&header, data_bytes);

    std::vector<int16_t> pcm(samples.size());
    for (size_t i = 0; i < samples.size(); ++i) {
        float v = samples[i];
        if (!(v == v)) {  // NaN → 0
            v = 0.0f;
        }
        v = std::max(-1.0f, std::min(1.0f, v));
        pcm[i] = static_cast<int16_t>(std::lround(v * 32767.0f));
    }

    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f.is_open()) {
        return false;
    }
    f.write(reinterpret_cast<const char*>(header.data()),
            static_cast<std::streamsize>(header.size()));
    f.write(reinterpret_cast<const char*>(pcm.data()),
            static_cast<std::streamsize>(pcm.size() * sizeof(int16_t)));
    return f.good();
}

}  // namespace audio
}  // namespace jpov
