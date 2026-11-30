// JPOV postprocess — 离群点（坏点）LUT 的决策表测试（纯 CPU、零渲染）
//
// 目标：把 512 项表的**每一个决策**钉死。这张表是策略的唯一出处，GPU 只做索引，
// 所以表错了整条链路就错了 —— 这里是唯一能做穷举验证的地方。
//
// 覆盖：
//   1. 尺寸 = 512（= 2^9：8 邻域 + 中心）。
//   2. **安全阀**：中心 bit 为 0 的 256 项**必须全部**是「不动」。这条一旦破了，
//      就会出现「本来正常的像素被改」—— 这是本功能最不能接受的失败模式。
//   3. 逐项独立重算：对 512 个索引按头文件写明的策略再算一遍，与表逐项比对
//      （不是拿同一个函数算两遍，而是按注释里的规则重新实现，防止实现漂移）。
//   4. 计数锚点：α=255 的恰好 9 项（中心 1 + 单邻居 8）。数量不对就说明分界线
//      被改了（这是"开关接反也会全绿"的防线）。

#include <array>
#include <cstdio>

#include <glog/logging.h>

#include "tools/jpov/src/outlier_lut/outlier_lut_table.h"

namespace {

// 头文件声明的位序：0=N 1=NE 2=E 3=SE 4=S 5=SW 6=W 7=NW，8=中心。
constexpr int kCenterBit = 8;

// 按 outlier_lut_table.h 顶部注释里的规则**独立**重算 α（期望值）。
//
// 刻意用「集合成员」而不是「popcount ≤ 1」来表达（实现里用的是 popcount）：
// 若两边写成同一种形式，同一个理解错误会让两处一起错、测试照样绿。这里把
// "允许修的 9 种形态"逐条列出来，和人读注释时的心智模型一一对应。
int ExpectedAlpha(int index) {
    const bool center_is_outlier = ((index >> kCenterBit) & 1) != 0;
    if (!center_is_outlier) {
        return 0;
    }
    const int neighbor_mask = index & 0xFF;
    // 允许的形态：没有任何邻居离群，或只有一个邻居离群（8 选 1）。
    if (neighbor_mask == 0x00) {
        return 255;
    }
    for (int bit = 0; bit < 8; ++bit) {
        if (neighbor_mask == (1 << bit)) {
            return 255;
        }
    }
    return 0;
}

}  // namespace

int main() {
    const std::array<unsigned char, jpov::kOutlierLutSize> table =
        jpov::BuildOutlierLutTable();

    // ---- 1. 尺寸 ----
    CHECK_EQ(static_cast<int>(table.size()), 512);
    CHECK_EQ(jpov::kOutlierLutBits, 9);
    LOG(INFO) << "PASS: 表尺寸 512（9 bit = 8 邻域 + 中心）";

    // ---- 2. 安全阀：中心正常 ⇒ 一个像素都不许动 ----
    int center_normal_nonzero = 0;
    for (int index = 0; index < 256; ++index) {
        if (table[index] != 0) {
            ++center_normal_nonzero;
        }
    }
    CHECK_EQ(center_normal_nonzero, 0)
        << "中心 bit=0（中心本来就正常）却有 " << center_normal_nonzero
        << " 项返回非 0 ⇒ 会改动正常像素";
    LOG(INFO) << "PASS: 中心正常的 256 项全部为 0（安全阀成立）";

    // ---- 3. 逐项重算比对 ----
    int mismatch = 0;
    int full = 0;
    for (int index = 0; index < jpov::kOutlierLutSize; ++index) {
        const int expected = ExpectedAlpha(index);
        if (static_cast<int>(table[index]) != expected) {
            if (mismatch < 8) {
                LOG(ERROR) << "索引 " << index << " 表值 " << static_cast<int>(table[index])
                           << " ≠ 期望 " << expected
                           << "（neighbor_mask=" << (index & 0xFF)
                           << ", center=" << ((index >> kCenterBit) & 1) << "）";
            }
            ++mismatch;
        }
        if (table[index] == 255) {
            ++full;
        }
    }
    CHECK_EQ(mismatch, 0) << mismatch << " 项与策略不一致";
    LOG(INFO) << "PASS: 512 项逐项与策略一致";

    // ---- 4. 计数锚点 ----
    CHECK_EQ(full, 9)
        << "α=255 的项数应为 9（中心 + 8 个单邻居），实际 " << full
        << " ⇒ 分界线被改过（或邻域位序变了）";
    LOG(INFO) << "PASS: α=255 恰好 9 项（孤立坏点 1 种 + 坏点对 8 种）";

    // ---- 5. 具名用例（人能一眼核对的几个格子）----
    CHECK_EQ(static_cast<int>(table[0]), 0) << "全干净 ⇒ 不动";
    CHECK_EQ(static_cast<int>(table[256]), 255) << "中心孤立离群、邻居全干净 ⇒ 全强度修";
    CHECK_EQ(static_cast<int>(table[256 | (1 << 0)]), 255) << "中心 + 1 个邻居离群 ⇒ 修（2px 坏点对）";
    CHECK_EQ(static_cast<int>(table[256 | (1 << 0) | (1 << 1)]), 0)
        << "中心 + 2 个邻居离群 ⇒ 不动（可能是 1px 细线端点/转角）";
    CHECK_EQ(static_cast<int>(table[256 | 0xFF]), 0) << "中心 + 8 个邻居全离群 ⇒ 不动（纹理）";
    LOG(INFO) << "PASS: 具名用例（全干净 / 孤立 / 坏点对 / 双邻居 / 全离群）全部符合预期";

    LOG(INFO) << "TEST PASSED: OutlierLut 决策表穷举验证通过";
    return 0;
}
