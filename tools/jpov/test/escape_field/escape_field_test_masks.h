// 掩码逃逸场测试共用的掩码夹具（CPU 性质测试与 GPU 换算测试同一份）。
//
// 为什么必须「结构化」：纯随机噪声里 d 普遍只有 1~2，减掉 1 px 余量后安全步长恒为 0，
// 比值分布没有信息量，「0 次越界」也就成了空转。这里保留一大片开口、一条竖缝、
// 一个矩形缺口和少量孤立 0，保证有大量 d ≥ 8 的内部像素可供取样。
//
// 掩码口径与生产一致：`mask[i] != 0` = 在 mask 内；屏外视为非 mask。

#ifndef JPOV_TEST_ESCAPE_FIELD_ESCAPE_FIELD_TEST_MASKS_H_
#define JPOV_TEST_ESCAPE_FIELD_ESCAPE_FIELD_TEST_MASKS_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

namespace jpov {
namespace escape_field_test {

// 全是 mask（只有屏幕边界是出口）。
inline std::vector<uint8_t> FullMask(int w, int h) {
    return std::vector<uint8_t>(static_cast<std::size_t>(w) * h, 1);
}

// 一片「水域」：上方开口带 + 2 px 竖缝 + 矩形缺口 + 0.5% 孤立空洞。
// `variant` 只平移/改动这些结构的位置，`rng` 只用来撒孤立空洞 ⇒ 固定种子即固定结果。
inline std::vector<uint8_t> MakeStructuredMask(int w, int h, int variant, std::mt19937* rng) {
    std::vector<uint8_t> mask = FullMask(w, h);
    // 上方开放带（水面上方的天空/岸线），高度随 variant 变。
    const int open_rows = h / 4 + (variant % 5) * 2;
    for (int y = 0; y < open_rows; ++y) {
        for (int x = 0; x < w; ++x) {
            mask[static_cast<std::size_t>(y) * w + x] = 0;
        }
    }
    // 2 px 竖缝：位置随 variant 移动。
    const int gap_x = 8 + 5 * (variant % 7);
    for (int y = open_rows; y < h; ++y) {
        for (int k = 0; k < 2; ++k) {
            if (gap_x + k < w) {
                mask[static_cast<std::size_t>(y) * w + gap_x + k] = 0;
            }
        }
    }
    // 矩形缺口。
    const int notch_x = w / 2 + (variant % 3) * 3;
    const int notch_y = h / 2 + variant % 4;
    for (int y = notch_y; y < std::min(notch_y + 6, h); ++y) {
        for (int x = notch_x; x < std::min(notch_x + 10, w); ++x) {
            mask[static_cast<std::size_t>(y) * w + x] = 0;
        }
    }
    // 少量孤立 0（0.5%）。
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    for (std::size_t i = 0; i < mask.size(); ++i) {
        if (uniform(*rng) < 0.005f) {
            mask[i] = 0;
        }
    }
    return mask;
}

}  // namespace escape_field_test
}  // namespace jpov

#endif  // JPOV_TEST_ESCAPE_FIELD_ESCAPE_FIELD_TEST_MASKS_H_
