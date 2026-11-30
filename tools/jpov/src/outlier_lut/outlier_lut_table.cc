// JPOV OutlierLut —— 512 项决策表生成（策略的唯一出处）。见 outlier_lut_table.h。

#include "tools/jpov/src/outlier_lut/outlier_lut_table.h"

namespace jpov {

namespace {

// 表值的两个档位（R8）。写成常量而不是散落的字面量，改档位只改这里。
constexpr unsigned char kAlphaKeep = 0;      // 不动
constexpr unsigned char kAlphaFull = 255;    // 全强度取代

// 邻域位掩码（低 8 位）里置位的 bit 个数。
int CountNeighborBits(int neighbor_mask) {
    int count = 0;
    for (int bit = 0; bit < 8; ++bit) {
        if (((neighbor_mask >> bit) & 1) != 0) {
            ++count;
        }
    }
    return count;
}

// 单个索引 → 修复强度（策略见 outlier_lut_table.h 顶部注释）。
unsigned char DecideAlpha(int index) {
    const bool center_is_outlier = ((index >> 8) & 1) != 0;
    if (!center_is_outlier) {
        // 中心本来就正常 —— 一个像素都不许动（这是全表最重要的安全阀）。
        return kAlphaKeep;
    }
    // 只有「中心离群 + 至多 1 个邻居也离群」才是孤立坏点/坏点对；
    // ≥2 个邻居同时离群说明这是结构（细节见头文件）。
    const int neighbor_mask = index & 0xFF;
    return (CountNeighborBits(neighbor_mask) <= 1) ? kAlphaFull : kAlphaKeep;
}

}  // namespace

std::array<unsigned char, kOutlierLutSize> BuildOutlierLutTable() {
    std::array<unsigned char, kOutlierLutSize> table{};
    for (int index = 0; index < kOutlierLutSize; ++index) {
        table[index] = DecideAlpha(index);
    }
    return table;
}

}  // namespace jpov
