// JPOV 掩码逃逸场 L1 —— CPU 参考实现单测（GL-free，不需要 GL context）
//
// 被测实现是「L1 倍增逃逸扫描」（Hillis–Steele 并行扫描）。它的错误形态很隐蔽：
// 边界带里多走一两个像素，出图几乎看不出来。所以这里**不复述算法**，而是给三层互相
// 独立的真值，逐格 0 容差对账：
//   ① 暴力解：逐像素扫全体非 mask（O(N²)），只跑小图，用来背书 ②；
//   ② 4 邻域多源 BFS：图上的最短路 ⇒ 精确 L1 距离（屏外作为源点，贴边像素距离 1）；
//   ③ 解析式：全 mask / 单洞 / 孤立 0 / 棋盘 / 单行单列 / 全宽条带直接写死公式。
// 整数场没有舍入空间，任何一格不同都算失败。
//
// 口径（与 mask_escape_field_l1_cpu.h 一致，逐条都有断言）：
//   · 非 mask 像素 = 0；
//   · **屏外 = 非 mask** ⇒ 贴边 mask 像素 = 1（不是 cap）；
//   · 距离 = 像素步数，像素中心到像素中心；
//   · 输出 = min(d_L1, cap)（封顶是低估 ⇒ 当「能走多远」的上界永远安全）。
//
// 菱形界（Diamond Bound）单独一组：s_safe(u) = max(0, d/(|ux|+|uy|) − margin) 必须处处
// ≤ 沿 u 的真实射线出口（0 次越界），并把 s_safe/出口 的中位数与 p05 当基线打出来。
//
// 与 GPU 实现的逐格对拍不在这里：那份断言属于 test/escape_field 的 GPU target。

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

#include <gtest/gtest.h>

#include "tools/jpov/src/escape_field/mask_escape_field_l1_cpu.h"

namespace {

using jpov::ComputeEscapeFieldL1Cpu;
using jpov::EscapeFieldL1Params;
using jpov::RayExitDistancePx;

// 生产口径的封顶：6 趟水平 + 6 趟竖向刚好覆盖 1..63。
constexpr int kCap63 = 63;

// 规格 §5.6 的纹素口径余量：DP 是「中心到中心」，DDA 是「中心到边界」，相邻非 mask 差 0.5 px。
constexpr float kMarginPx = 1.0f;

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 2.0f * kPi;

// ─────────────────────────── 掩码与场的构造 ───────────────────────────

std::vector<uint8_t> FullMask(int w, int h) {
    return std::vector<uint8_t>(static_cast<std::size_t>(w) * h, 1);
}

std::vector<uint16_t> RunField(const std::vector<uint8_t>& mask, int w, int h, int cap) {
    return ComputeEscapeFieldL1Cpu(mask.data(), EscapeFieldL1Params{
                                                    .width = w,
                                                    .height = h,
                                                    .cap = cap,
                                                });
}

// 到「屏外那一圈」的 L1 距离（像素中心到像素中心）。屏外 = 非 mask ⇒ 贴边像素 = 1。
int RingDistancePx(int w, int h, int x, int y) {
    return std::min(std::min(x + 1, w - x), std::min(y + 1, h - y));
}

// ─────────────────────────── 真值（三层，独立于被测算法）───────────────────────────

// 真值 ②：4 邻域多源 BFS。屏外也是源点 —— 贴边的 mask 像素跨出屏幕就是 1 步。
// 与倍增扫描在数学上无关：这是图上的最短路，不是并行松弛。
std::vector<int> ExactL1ByBfs(const std::vector<uint8_t>& mask, int w, int h) {
    const int n = w * h;
    std::vector<int> dist(n, -1);
    std::vector<int> queue;
    queue.reserve(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        if (mask[i] == 0) {
            dist[i] = 0;
            queue.push_back(i);
        }
    }
    // 贴边像素与屏外相邻 ⇒ 初始距离 1。源点按距离非降序入队，FIFO 仍然给出精确值。
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const bool on_screen_border = (x == 0) || (x == w - 1) || (y == 0) || (y == h - 1);
            const int i = y * w + x;
            if (on_screen_border && dist[i] < 0) {
                dist[i] = 1;
                queue.push_back(i);
            }
        }
    }
    for (std::size_t head = 0; head < queue.size(); ++head) {
        const int i = queue[head];
        const int x = i % w;
        const int y = i / w;
        const int next_dist = dist[i] + 1;
        const int neighbours[4][2] = {{x - 1, y}, {x + 1, y}, {x, y - 1}, {x, y + 1}};
        for (int k = 0; k < 4; ++k) {
            const int nx = neighbours[k][0];
            const int ny = neighbours[k][1];
            if (nx < 0 || nx >= w || ny < 0 || ny >= h) {
                continue;
            }
            const int j = ny * w + nx;
            if (dist[j] < 0) {
                dist[j] = next_dist;
                queue.push_back(j);
            }
        }
    }
    return dist;
}

// 真值 ①：暴力。O(N²)，只给小图用。
int BruteForceL1(const std::vector<uint8_t>& mask, int w, int h, int x, int y) {
    if (mask[y * w + x] == 0) {
        return 0;
    }
    int best = RingDistancePx(w, h, x, y);
    for (int qy = 0; qy < h; ++qy) {
        for (int qx = 0; qx < w; ++qx) {
            if (mask[qy * w + qx] == 0) {
                best = std::min(best, std::abs(qx - x) + std::abs(qy - y));
            }
        }
    }
    return best;
}

std::vector<uint16_t> ClampToCap(const std::vector<int>& exact, int cap) {
    std::vector<uint16_t> out(exact.size());
    for (std::size_t i = 0; i < exact.size(); ++i) {
        out[i] = static_cast<uint16_t>(std::min(exact[i], cap));
    }
    return out;
}

// 逐格 0 容差比较，返回不一致格数；前 10 个坐标打到 stdout，方便直接定位。
int CountMismatches(const std::vector<uint16_t>& actual, const std::vector<uint16_t>& expected,
                    int w, const char* label) {
    int mismatches = 0;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        if (actual[i] == expected[i]) {
            continue;
        }
        if (mismatches < 10) {
            std::printf("[%s] 不一致 at (%zu,%zu): 实际 %u 期望 %u\n", label, i % static_cast<std::size_t>(w),
                        i / static_cast<std::size_t>(w), static_cast<unsigned>(actual[i]),
                        static_cast<unsigned>(expected[i]));
        }
        ++mismatches;
    }
    return mismatches;
}

void ExpectMatchesBfs(const std::vector<uint8_t>& mask, int w, int h, int cap, const char* label) {
    const std::vector<int> exact = ExactL1ByBfs(mask, w, h);
    const std::vector<uint16_t> actual = RunField(mask, w, h, cap);
    EXPECT_EQ(CountMismatches(actual, ClampToCap(exact, cap), w, label), 0) << label;
}

// 随机 mask：`open_ratio` = **非 mask** 像素占比（与规格脚本里的「密度」同义）。
std::vector<uint8_t> RandomMask(int w, int h, float open_ratio, uint32_t seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    std::vector<uint8_t> mask(static_cast<std::size_t>(w) * h, 1);
    for (std::size_t i = 0; i < mask.size(); ++i) {
        if (uniform(rng) < open_ratio) {
            mask[i] = 0;
        }
    }
    return mask;
}

// ─────────────────────────── 边界用例 ───────────────────────────

// 规格 §5 内部有一处互斥：测试 1「全 mask（无出口）⇒ 全 = cap」与测试 4「贴边 mask 像素 = 1」。
// 在「屏外 = 非 mask」（§5.3：否则画面边缘的水会以为离边界很远）下两者不可能同时成立 ——
// 全 mask 画面的贴边像素距离就是 1。这里按 §5.3 / 测试 4 判，并对「离屏边 > cap 的内部像素
// = cap」单独断言：那才是测试 1 想守的东西（无出口 ⇒ 封顶）。
TEST(EscapeFieldL1Cpu, FullMaskIsClampedDistanceToScreenRing) {
    const int w = 256;
    const int h = 256;
    const std::vector<uint8_t> mask = FullMask(w, h);
    const std::vector<uint16_t> field = RunField(mask, w, h, kCap63);

    int cap_pixels = 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int want = std::min(RingDistancePx(w, h, x, y), kCap63);
            ASSERT_EQ(static_cast<int>(field[y * w + x]), want) << "(" << x << "," << y << ")";
            if (want == kCap63) {
                ++cap_pixels;
            }
        }
    }
    EXPECT_GT(cap_pixels, 0);

    // 贴边 = 1（不是 cap）：四条边各抽一格。
    EXPECT_EQ(field[0], 1);
    EXPECT_EQ(field[w - 1], 1);
    EXPECT_EQ(field[static_cast<std::size_t>(h - 1) * w], 1);
    EXPECT_EQ(field[static_cast<std::size_t>(h) * w - 1], 1);
    // 离屏边 128 px 的正中心：到任何出口都 > cap ⇒ 封顶。
    EXPECT_EQ(field[static_cast<std::size_t>(h / 2) * w + w / 2], kCap63);
}

TEST(EscapeFieldL1Cpu, SingleHoleMatchesClosedForm) {
    const int w = 64;
    const int h = 64;
    const int hole_x = 32;
    const int hole_y = 40;
    std::vector<uint8_t> mask = FullMask(w, h);
    mask[static_cast<std::size_t>(hole_y) * w + hole_x] = 0;

    // cap 放宽到 1023：本例要验证的是「不封顶时的精确值」。
    const std::vector<uint16_t> field = RunField(mask, w, h, 1023);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int want = std::min(std::abs(x - hole_x) + std::abs(y - hole_y),
                                      RingDistancePx(w, h, x, y));
            ASSERT_EQ(static_cast<int>(field[y * w + x]), want) << "(" << x << "," << y << ")";
        }
    }

    // 洞正上方 20 px：最优逃逸是**向下**穿洞（中继点在起点下方、路径与来向相反），
    // 这是竖扫 min-plus 必须双向松弛的原因。
    EXPECT_EQ(field[static_cast<std::size_t>(20) * w + hole_x], 20);
    EXPECT_EQ(field[static_cast<std::size_t>(50) * w + hole_x], 10);
    EXPECT_EQ(field[static_cast<std::size_t>(hole_y) * w + hole_x - 7], 7);
    // 屏边压过一切。
    EXPECT_EQ(field[0], 1);
}

// 全宽条带（每一行都是「整行 mask」）—— left/right 在离屏边 > cap 的列上拿不到任何出口，
// lr 全为 INF。如果 result 只用 lr == 0 播种，这些行一个种子都没有，竖扫会永远留在 INF。
TEST(EscapeFieldL1Cpu, FullWidthRowBandSeedsEveryPixel) {
    const int w = 64;
    const int h = 64;
    const int band_top = 20;
    const int band_bottom = 40;  // 含
    std::vector<uint8_t> mask(w * h, 0);
    for (int y = band_top; y <= band_bottom; ++y) {
        for (int x = 0; x < w; ++x) {
            mask[static_cast<std::size_t>(y) * w + x] = 1;
        }
    }
    ExpectMatchesBfs(mask, w, h, kCap63, "band");

    const std::vector<uint16_t> field = RunField(mask, w, h, 1023);
    // 带中心：竖向出带 11 步；横向要走到屏幕边（33 步）。
    EXPECT_EQ(field[static_cast<std::size_t>(30) * w + 32], 11);
    // 上下边缘 = 1，左右屏幕边 = 1。
    EXPECT_EQ(field[static_cast<std::size_t>(band_top) * w + 32], 1);
    EXPECT_EQ(field[static_cast<std::size_t>(band_bottom) * w + 32], 1);
    EXPECT_EQ(field[static_cast<std::size_t>(30) * w], 1);
    EXPECT_EQ(field[static_cast<std::size_t>(30) * w + w - 1], 1);
    // 带外非 mask = 0。
    EXPECT_EQ(field[0], 0);
}

TEST(EscapeFieldL1Cpu, OutOfScreenIsOutside) {
    // 内部矩形 [10,53] × [8,39]：四周都是非 mask，屏边不参与。
    const int w = 64;
    const int h = 48;
    std::vector<uint8_t> mask(w * h, 0);
    for (int y = 8; y <= 39; ++y) {
        for (int x = 10; x <= 53; ++x) {
            mask[static_cast<std::size_t>(y) * w + x] = 1;
        }
    }
    ExpectMatchesBfs(mask, w, h, kCap63, "rect");
    const std::vector<uint16_t> field = RunField(mask, w, h, 1023);
    EXPECT_EQ(field[static_cast<std::size_t>(8) * w + 10], 1);   // 左上角
    EXPECT_EQ(field[static_cast<std::size_t>(8) * w + 30], 1);   // 上边
    EXPECT_EQ(field[static_cast<std::size_t>(23) * w + 10], 1);  // 左边
    EXPECT_EQ(field[static_cast<std::size_t>(23) * w + 30], 16); // (30,23)：到上边 15+1
    EXPECT_EQ(field[static_cast<std::size_t>(20) * w], 0);

    // mask 贴住屏幕左/右：那条边的像素距离 = 1（屏外就是非 mask）。
    std::vector<uint8_t> touching(w * h, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x <= 31; ++x) {
            touching[static_cast<std::size_t>(y) * w + x] = 1;
        }
    }
    ExpectMatchesBfs(touching, w, h, kCap63, "touching");
    const std::vector<uint16_t> touching_field = RunField(touching, w, h, kCap63);
    EXPECT_EQ(touching_field[0], 1);
    EXPECT_EQ(touching_field[static_cast<std::size_t>(23) * w], 1);
    EXPECT_EQ(touching_field[static_cast<std::size_t>(23) * w + 31], 1);
    EXPECT_EQ(touching_field[static_cast<std::size_t>(23) * w + 16], 16);
}

TEST(EscapeFieldL1Cpu, OneByOne) {
    std::vector<uint8_t> inside(1, 1);
    EXPECT_EQ(RunField(inside, 1, 1, kCap63)[0], 1);  // 唯一邻居就是屏外
    std::vector<uint8_t> outside(1, 0);
    EXPECT_EQ(RunField(outside, 1, 1, kCap63)[0], 0);
}

TEST(EscapeFieldL1Cpu, SingleRowAndSingleColumn) {
    // 单行全 mask：上下都紧贴屏外 ⇒ 恒 1。
    std::vector<uint8_t> row(8, 1);
    const std::vector<uint16_t> row_field = RunField(row, 8, 1, kCap63);
    for (int x = 0; x < 8; ++x) {
        EXPECT_EQ(row_field[static_cast<std::size_t>(x)], 1);
    }
    // 单列全 mask：同理恒 1。
    std::vector<uint8_t> column(8, 1);
    const std::vector<uint16_t> column_field = RunField(column, 1, 8, kCap63);
    for (int y = 0; y < 8; ++y) {
        EXPECT_EQ(column_field[static_cast<std::size_t>(y)], 1);
    }
    // 单列（宽 1）里只有一个 mask 像素：左右两侧都是屏外 ⇒ 仍恒 1。
    // 竖向距离要单独考，得用「全宽条带」（见 FullWidthRowBandSeedsEveryPixel）。
    std::vector<uint8_t> single(8, 0);
    single[3] = 1;
    EXPECT_EQ(RunField(single, 1, 8, kCap63)[3], 1);
    // 单行里只有一个 mask 像素：紧贴上下屏外 ⇒ 1（不是 4）。
    std::vector<uint8_t> single_row(8, 0);
    single_row[3] = 1;
    EXPECT_EQ(RunField(single_row, 8, 1, kCap63)[3], 1);
}

TEST(EscapeFieldL1Cpu, OnePixelWideBar) {
    const int w = 17;
    const int h = 13;
    // 竖向 1 px 细条：左右都是非 mask ⇒ 条上恒 1。
    std::vector<uint8_t> vertical(w * h, 0);
    for (int y = 0; y < h; ++y) {
        vertical[static_cast<std::size_t>(y) * w + 8] = 1;
    }
    const std::vector<uint16_t> vertical_field = RunField(vertical, w, h, kCap63);
    for (int y = 0; y < h; ++y) {
        EXPECT_EQ(vertical_field[static_cast<std::size_t>(y) * w + 8], 1);
    }
    ExpectMatchesBfs(vertical, w, h, kCap63, "vertical_bar");

    // 横向 1 px 细条：同理恒 1。
    std::vector<uint8_t> horizontal(w * h, 0);
    for (int x = 3; x < 14; ++x) {
        horizontal[static_cast<std::size_t>(6) * w + x] = 1;
    }
    const std::vector<uint16_t> horizontal_field = RunField(horizontal, w, h, kCap63);
    for (int x = 3; x < 14; ++x) {
        EXPECT_EQ(horizontal_field[static_cast<std::size_t>(6) * w + x], 1);
    }
    ExpectMatchesBfs(horizontal, w, h, kCap63, "horizontal_bar");
}

TEST(EscapeFieldL1Cpu, IsolatedZeroInsideLargeMask) {
    const int w = 256;
    const int h = 256;
    const int zero_x = 200;
    const int zero_y = 60;
    std::vector<uint8_t> mask = FullMask(w, h);
    mask[static_cast<std::size_t>(zero_y) * w + zero_x] = 0;

    // 到孤立 0 的 L1 与到屏外一圈的 L1 取小；cap 生效后中心的坑被夹到 63。
    const std::vector<uint16_t> field = RunField(mask, w, h, kCap63);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int want = std::min(std::min(std::abs(x - zero_x) + std::abs(y - zero_y),
                                               RingDistancePx(w, h, x, y)),
                                      kCap63);
            ASSERT_EQ(static_cast<int>(field[y * w + x]), want) << "(" << x << "," << y << ")";
        }
    }
    EXPECT_EQ(field[static_cast<std::size_t>(zero_y) * w + zero_x], 0);
    EXPECT_EQ(field[static_cast<std::size_t>(zero_y) * w + zero_x + 1], 1);
    EXPECT_EQ(field[static_cast<std::size_t>(zero_y) * w + zero_x + 5], 5);
    // 离坑和屏边都超过 cap 的深处：封顶生效，坑不再影响。
    EXPECT_EQ(field[static_cast<std::size_t>(130) * w + 130], kCap63);
}

TEST(EscapeFieldL1Cpu, CheckerboardEveryCellIsOne) {
    const int w = 32;
    const int h = 24;
    std::vector<uint8_t> mask(w * h, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            mask[static_cast<std::size_t>(y) * w + x] = ((x + y) % 2 == 0) ? 1 : 0;
        }
    }
    const std::vector<uint16_t> field = RunField(mask, w, h, kCap63);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const uint16_t want = ((x + y) % 2 == 0) ? 1 : 0;
            ASSERT_EQ(field[static_cast<std::size_t>(y) * w + x], want) << "(" << x << "," << y << ")";
        }
    }
    ExpectMatchesBfs(mask, w, h, kCap63, "checkerboard");
}

// ─────────────────────────── 随机密度对账 ───────────────────────────

TEST(EscapeFieldL1Cpu, RandomDensitiesMatchOracle) {
    const float densities[] = {0.2f, 0.4f, 0.6f, 0.8f, 0.95f};
    const int sizes[][2] = {{24, 18}, {64, 48}};
    for (int s = 0; s < 2; ++s) {
        const int w = sizes[s][0];
        const int h = sizes[s][1];
        for (int d = 0; d < 5; ++d) {
            for (uint32_t seed = 1; seed <= 3; ++seed) {
                const std::vector<uint8_t> mask = RandomMask(w, h, densities[d], seed * 1000u + 17u);
                char label[96] = {};
                std::snprintf(label, sizeof(label), "random %dx%d open=%.2f seed=%u", w, h,
                              static_cast<double>(densities[d]), seed);
                ExpectMatchesBfs(mask, w, h, kCap63, label);
            }
        }
    }
}

TEST(EscapeFieldL1Cpu, SmallCapClampsEverywhere) {
    const int w = 64;
    const int h = 48;
    const std::vector<uint8_t> mask = RandomMask(w, h, 0.6f, 20261214u);
    const int caps[] = {1, 2, 7, 63};
    for (int c = 0; c < 4; ++c) {
        char label[64] = {};
        std::snprintf(label, sizeof(label), "small_cap cap=%d", caps[c]);
        ExpectMatchesBfs(mask, w, h, caps[c], label);
    }
    // cap = 1 时场只可能是 0/1，且必须与真值是否 > 1 一一对应。
    const std::vector<int> exact = ExactL1ByBfs(mask, w, h);
    const std::vector<uint16_t> field = RunField(mask, w, h, 1);
    for (std::size_t i = 0; i < exact.size(); ++i) {
        ASSERT_EQ(static_cast<int>(field[i]), std::min(exact[i], 1)) << i;
    }
}

// ─────────────────────────── 尺寸矩阵 ───────────────────────────

TEST(EscapeFieldL1Cpu, SizeMatrix) {
    // 17 × 13：非 2 的幂、宽高不等，专治倍增边界的 off-by-one。
    {
        const int w = 17;
        const int h = 13;
        const std::vector<uint8_t> mask = RandomMask(w, h, 0.5f, 7u);
        ExpectMatchesBfs(mask, w, h, kCap63, "17x13");
    }
    // 256 × 256：恰好 2 的幂，趟数边界最紧。
    {
        const int w = 256;
        const int h = 256;
        std::vector<uint8_t> mask = FullMask(w, h);
        for (int y = 40; y < 200; y += 37) {
            for (int x = 30; x < 220; x += 41) {
                mask[static_cast<std::size_t>(y) * w + x] = 0;
            }
        }
        ExpectMatchesBfs(mask, w, h, kCap63, "256x256");
    }
    // 1280 × 720：生产分辨率。
    {
        const int w = 1280;
        const int h = 720;
        std::vector<uint8_t> mask = FullMask(w, h);
        // 上方 1/4 是开放天空（非 mask），下方是水皮。
        const int sky_rows = h / 4;
        for (int y = 0; y < sky_rows; ++y) {
            for (int x = 0; x < w; ++x) {
                mask[static_cast<std::size_t>(y) * w + x] = 0;
            }
        }
        // 三条 2 px 竖缝 + 一条横缝 + 一个矩形缺口：让场里同时出现 0 / 小值 / cap。
        const int vertical_gaps[] = {w / 4, w / 2, 3 * w / 4};
        for (int g = 0; g < 3; ++g) {
            for (int y = sky_rows; y < h; ++y) {
                for (int k = 0; k < 2; ++k) {
                    mask[static_cast<std::size_t>(y) * w + vertical_gaps[g] + k] = 0;
                }
            }
        }
        for (int x = 0; x < w; ++x) {
            mask[static_cast<std::size_t>(h / 2) * w + x] = 0;
        }
        for (int y = h - 120; y < h - 40; ++y) {
            for (int x = w / 8; x < w / 8 + 200; ++x) {
                mask[static_cast<std::size_t>(y) * w + x] = 0;
            }
        }
        ExpectMatchesBfs(mask, w, h, kCap63, "1280x720");

        // 生产分辨率下封顶真的会生效：画面深处必然有 == cap 的像素。
        const std::vector<uint16_t> field = RunField(mask, w, h, kCap63);
        int cap_pixels = 0;
        for (std::size_t i = 0; i < field.size(); ++i) {
            if (field[i] == kCap63) {
                ++cap_pixels;
            }
        }
        EXPECT_GT(cap_pixels, 0);
    }
}

// ─────────────────────────── 真值自身的体检 ───────────────────────────

// 三层真值里 ① 和 ② 必须互相印证，否则后面所有「0 错」都是自己跟自己对账；
// 比较器也必须能抓错（负向对照），否则「不一致格数 = 0」可能只是它永远不会报错。
TEST(EscapeFieldL1Cpu, OraclesAgreeAndComparatorRejectsCorruption) {
    // (a) 暴力 vs BFS：200 张小图。
    for (uint32_t seed = 1; seed <= 200; ++seed) {
        const int w = 7 + static_cast<int>(seed % 5);
        const int h = 5 + static_cast<int>(seed % 4);
        const float open_ratio = 0.15f + 0.01f * static_cast<float>(seed % 70);
        const std::vector<uint8_t> mask = RandomMask(w, h, open_ratio, seed * 7919u);
        const std::vector<int> bfs = ExactL1ByBfs(mask, w, h);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const std::size_t i = static_cast<std::size_t>(y) * w + x;
                ASSERT_EQ(bfs[i], BruteForceL1(mask, w, h, x, y))
                    << "seed=" << seed << " (" << x << "," << y << ")";
            }
        }
    }

    // (b) 比较器的负向对照：把真值任意一格改 +1，必须刚好报 1 处不一致。
    const int w = 24;
    const int h = 18;
    const std::vector<uint8_t> mask = RandomMask(w, h, 0.5f, 424242u);
    const std::vector<int> exact = ExactL1ByBfs(mask, w, h);
    const std::vector<uint16_t> expected = ClampToCap(exact, kCap63);
    const std::size_t probe = static_cast<std::size_t>(9) * w + 11;
    ASSERT_LT(static_cast<int>(expected[probe]), kCap63);
    std::vector<uint16_t> corrupted = expected;
    corrupted[probe] = static_cast<uint16_t>(expected[probe] + 1);
    EXPECT_EQ(CountMismatches(expected, corrupted, w, "corrupt"), 1);
}

// ─────────────────────────── 菱形界（Diamond Bound）───────────────────────────

// 性质：s_safe(u) ≤ 沿 u 的真实射线出口，处处成立，0 次越界。
//
// 结构化 mask 是故意的：纯随机噪声里 d 普遍只有 1~2，减掉 1 px 余量后 s_safe 恒为 0，
// 比值分布没有信息量，「0 越界」也就成了空转。
std::vector<uint8_t> MakeDiamondMask(int w, int h, int variant, std::mt19937* rng) {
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

TEST(EscapeFieldL1Cpu, DiamondBoundNeverExitsMask) {
    const int w = 64;
    const int h = 48;
    const int kRounds = 10;
    const int kSamplesPerRound = 200;
    std::mt19937 rng(20261214u);
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);

    int samples = 0;
    int violations = 0;
    int non_zero_safe = 0;
    std::vector<float> ratios;
    ratios.reserve(static_cast<std::size_t>(kRounds) * kSamplesPerRound);

    for (int round = 0; round < kRounds; ++round) {
        const std::vector<uint8_t> mask = MakeDiamondMask(w, h, round, &rng);
        const std::vector<uint16_t> field = RunField(mask, w, h, kCap63);
        std::vector<int> candidates;
        // 只抽离边界 ≥ 8 px 的内部像素：d ≤ 2 的边界带像素 s_safe 必然接近 0（本来就该走 DDA
        // 保底），混进来会把基线拉偏，让「界有多紧」失去意义。
        for (int i = 0; i < w * h; ++i) {
            if (mask[static_cast<std::size_t>(i)] != 0 && field[static_cast<std::size_t>(i)] >= 8) {
                candidates.push_back(i);
            }
        }
        ASSERT_FALSE(candidates.empty()) << "round " << round;

        for (int k = 0; k < kSamplesPerRound; ++k) {
            const int i = candidates[static_cast<std::size_t>(
                uniform(rng) * static_cast<float>(candidates.size())) % candidates.size()];
            const int x = i % w;
            const int y = i / w;

            // 方向三档轮流：轴对齐（界最紧）/ 45°（界最松）/ 任意角。
            float theta = kTwoPi * uniform(rng);
            const int family = samples % 3;
            if (family == 0) {
                theta = std::round(theta / (kPi * 0.5f)) * (kPi * 0.5f);
            } else if (family == 1) {
                theta = std::round(theta / (kPi * 0.25f)) * (kPi * 0.25f);
            }
            const float ux = std::cos(theta);
            const float uy = std::sin(theta);

            const float d = static_cast<float>(field[static_cast<std::size_t>(i)]);
            const float direction_l1 = std::fabs(ux) + std::fabs(uy);
            const float safe_px = std::max(0.0f, d / direction_l1 - kMarginPx);
            const float exit_px = RayExitDistancePx(mask.data(), w, h, x, y, ux, uy);

            ++samples;
            if (safe_px > 0.0f) {
                ++non_zero_safe;
            }
            if (safe_px > exit_px + 1.0e-3f) {
                ++violations;
                if (violations <= 5) {
                    std::printf("[diamond] 越界 at (%d,%d) u=(%.3f,%.3f) d=%.0f safe=%.3f exit=%.3f\n", x,
                                y, ux, uy, d, safe_px, exit_px);
                }
            }
            if (exit_px > 0.05f) {
                ratios.push_back(safe_px / exit_px);
            }
        }
    }

    EXPECT_EQ(violations, 0);
    // 护栏：这组样本必须真的产出了非零下界，否则上面的「0 越界」是空转。
    EXPECT_GT(non_zero_safe, samples / 4);
    EXPECT_GT(ratios.size(), static_cast<std::size_t>(samples) / 2);

    // 基线（只记录，不设阈值）：接线后调参要和这两个数字比。
    std::sort(ratios.begin(), ratios.end());
    const float median = ratios[ratios.size() / 2];
    const float p05 = ratios[static_cast<std::size_t>(0.05f * static_cast<float>(ratios.size()))];
    std::printf("[diamond] samples=%d violations=%d non_zero=%d ratio_median=%.3f ratio_p05=%.3f\n", samples,
                violations, non_zero_safe, median, p05);
}

// ─────────────────────────── 非法输入必须崩 ───────────────────────────

TEST(EscapeFieldL1CpuDeath, RejectsInvalidParams) {
    const std::vector<uint8_t> mask(64, 1);
    EXPECT_DEATH(RunField(mask, 0, 8, kCap63), "");
    EXPECT_DEATH(RunField(mask, 8, 0, kCap63), "");
    EXPECT_DEATH(RunField(mask, 8, 8, 0), "");
    EXPECT_DEATH(RunField(mask, 8, 8, 1024), "");
    EXPECT_DEATH(ComputeEscapeFieldL1Cpu(nullptr, EscapeFieldL1Params{
                                                        .width = 8,
                                                        .height = 8,
                                                        .cap = kCap63,
                                                    }),
                 "");
}

}  // namespace
