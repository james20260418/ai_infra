// JPOV 掩码逃逸场 L1：CPU 参考 vs GPU 实现逐格 0 容差对拍。
//
// 前一 target（mask_escape_field_l1_gpu_test）锁工程契约，本文件锁**数值**：
// 同一份 mask 分别送进 CPU 参考实现与 12 趟 GPU 实现，读回 R16F 场逐格比对。
// 0 容差是合理的 —— 场里所有有限值都是 ≤ cap ≤ 63 的整数，R16F 对 2^11 以内的整数精确。
// 失败时打印前 10 个不一致坐标（坐标 / 期望 / 实得），不用翻整张图找。
//
// 用例矩阵覆盖设计文档 §7.2 的边界与尺寸清单：全 mask / 全开 / 单洞 / 孤立像素 / 单行单列 /
// 1px 细线 / 边框环 / 棋盘 / 多档随机密度；尺寸 1x1、17x13、37x23、256x256、1280x720；
// cap 1/2/7/32/63；外加同一实例上来回切换尺寸（资源重建后数值仍须一致）。

#define GL_GLEXT_PROTOTYPES

#include <algorithm>
#include <cstdint>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include <GL/gl.h>
#include <GL/glext.h>

#include <gtest/gtest.h>

#include "tools/jpov/src/escape_field/mask_escape_field_l1_cpu.h"
#include "tools/jpov/test/escape_field/mask_escape_field_l1_gpu_harness.h"

namespace {

using jpov::ComputeEscapeFieldL1Cpu;
using jpov::EscapeFieldL1Params;
using jpov::escape_field_test::Fixture;
using jpov::escape_field_test::UploadMask;

struct MaskCase {
    std::string name;
    std::vector<uint8_t> mask;
};

// ───────────────────────── 逐格比对 ─────────────────────────

struct FieldDiff {
    int mismatches = 0;
    std::string detail;   // 前 10 个不一致坐标
};

FieldDiff DiffField(const std::vector<float>& actual, const std::vector<uint16_t>& expected, int w,
                    int h) {
    CHECK_EQ(actual.size(), expected.size());
    FieldDiff diff;
    std::ostringstream detail;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t i = static_cast<size_t>(y) * w + x;
            const float want = static_cast<float>(expected[i]);
            if (actual[i] == want) {
                continue;
            }
            ++diff.mismatches;
            if (diff.mismatches <= 10) {
                detail << "  (" << x << ", " << y << "): expected " << want << ", got "
                       << actual[i] << "\n";
            }
        }
    }
    diff.detail = detail.str();
    return diff;
}

// ───────────────────────── mask 生成 ─────────────────────────

std::vector<uint8_t> Constant(int w, int h, uint8_t value) {
    return std::vector<uint8_t>(static_cast<size_t>(w) * h, value);
}

std::vector<MaskCase> BuildCases(int w, int h) {
    const int cx = w / 2;
    const int cy = h / 2;
    auto at = [w](int x, int y) { return static_cast<size_t>(y) * w + x; };

    std::vector<MaskCase> cases;
    cases.push_back({"all_mask", Constant(w, h, 1)});
    cases.push_back({"all_open", Constant(w, h, 0)});

    {
        std::vector<uint8_t> m = Constant(w, h, 1);
        m[at(cx, cy)] = 0;
        cases.push_back({"single_hole", std::move(m)});
    }
    {
        std::vector<uint8_t> m = Constant(w, h, 0);
        m[at(cx, cy)] = 1;
        cases.push_back({"isolated_mask_pixel", std::move(m)});
    }
    {
        std::vector<uint8_t> m = Constant(w, h, 0);
        for (int y = 0; y < h; ++y) {
            m[at(cx, y)] = 1;
        }
        cases.push_back({"single_column", std::move(m)});
    }
    {
        std::vector<uint8_t> m = Constant(w, h, 0);
        for (int x = 0; x < w; ++x) {
            m[at(x, cy)] = 1;
        }
        cases.push_back({"single_row", std::move(m)});
    }
    {
        // all mask 中间开一条 1px 的竖缝：出口藏在最深处，考验倍增链的长度。
        std::vector<uint8_t> m = Constant(w, h, 1);
        for (int y = 0; y < h; ++y) {
            m[at(cx, y)] = 0;
        }
        cases.push_back({"open_line_in_mask", std::move(m)});
    }
    {
        std::vector<uint8_t> m = Constant(w, h, 0);
        for (int x = 0; x < w; ++x) {
            m[at(x, 0)] = 1;
            m[at(x, h - 1)] = 1;
        }
        for (int y = 0; y < h; ++y) {
            m[at(0, y)] = 1;
            m[at(w - 1, y)] = 1;
        }
        cases.push_back({"border_ring", std::move(m)});
    }
    {
        std::vector<uint8_t> m(static_cast<size_t>(w) * h);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                m[at(x, y)] = static_cast<uint8_t>((x + y) % 2);
            }
        }
        cases.push_back({"checkerboard", std::move(m)});
    }
    if (w >= 8 && h >= 8) {
        // 结构化的中心大开口（不是噪声）：出口在画面中央，四周一圈 mask。
        std::vector<uint8_t> m = Constant(w, h, 1);
        for (int y = cy - 3; y <= cy + 3; ++y) {
            for (int x = cx - 3; x <= cx + 3; ++x) {
                m[at(x, y)] = 0;
            }
        }
        cases.push_back({"open_square_in_mask", std::move(m)});
    }
    return cases;
}

std::vector<MaskCase> BuildRandomCases(int w, int h, const std::vector<double>& densities,
                                       const std::vector<uint32_t>& seeds) {
    std::vector<MaskCase> cases;
    for (double density : densities) {
        for (uint32_t seed : seeds) {
            std::mt19937 rng(seed);
            std::uniform_real_distribution<double> dist(0.0, 1.0);
            std::vector<uint8_t> m(static_cast<size_t>(w) * h);
            for (size_t i = 0; i < m.size(); ++i) {
                m[i] = (dist(rng) < density) ? 1 : 0;
            }
            std::ostringstream name;
            name << "random_d" << density << "_s" << seed;
            cases.push_back({name.str(), std::move(m)});
        }
    }
    return cases;
}

// ───────────────────────── Fixture ─────────────────────────

class CpuGpuNumericTest : public ::testing::Test {
protected:
    void SetUp() override { fixture_.Setup(); }

    void ExpectMatch(const MaskCase& c, int w, int h, int cap) {
        const unsigned int mask_tex = UploadMask(c.mask, w, h);
        fixture_.field.Draw(mask_tex, w, h, cap);
        const std::vector<float> actual = fixture_.ReadField(w, h);
        glDeleteTextures(1, &mask_tex);

        const std::vector<uint16_t> expected =
            ComputeEscapeFieldL1Cpu(c.mask.data(), EscapeFieldL1Params{w, h, cap});
        const FieldDiff diff = DiffField(actual, expected, w, h);
        EXPECT_EQ(diff.mismatches, 0) << "case=" << c.name << " size=" << w << "x" << h
                                      << " cap=" << cap << "\n  "
                                      << std::min(diff.mismatches, 10)
                                      << " mismatch(es) shown:\n"
                                      << diff.detail;
    }

    Fixture fixture_;
};

// ───────────────────────── 用例 ─────────────────────────

// 尺寸矩阵 × 基础图案：四种尺寸各跑一遍全部图案。
TEST_F(CpuGpuNumericTest, SizeMatrixBasicPatterns) {
    struct Size {
        int w;
        int h;
    };
    const std::vector<Size> sizes = {{1, 1}, {17, 13}, {256, 256}, {1280, 720}};
    for (const Size& s : sizes) {
        for (const MaskCase& c : BuildCases(s.w, s.h)) {
            ExpectMatch(c, s.w, s.h, /*cap=*/63);
        }
    }
}

// 随机密度矩阵（固定种子，不许 time/random_device）。
TEST_F(CpuGpuNumericTest, RandomDensityMatrix) {
    for (const MaskCase& c :
         BuildRandomCases(17, 13, {0.2, 0.4, 0.6, 0.8, 0.95}, {1, 2, 3})) {
        ExpectMatch(c, 17, 13, 63);
    }
    for (const MaskCase& c : BuildRandomCases(256, 256, {0.2, 0.6, 0.95}, {7})) {
        ExpectMatch(c, 256, 256, 63);
    }
    for (const MaskCase& c : BuildRandomCases(1280, 720, {0.2, 0.6, 0.95}, {11})) {
        ExpectMatch(c, 1280, 720, 63);
    }
}

// cap 矩阵：封顶只影响 uniform，不应改变任何 < cap 的值。
TEST_F(CpuGpuNumericTest, CapMatrix) {
    const int w = 37;
    const int h = 23;
    std::vector<MaskCase> cases = BuildCases(w, h);
    for (const MaskCase& c : BuildRandomCases(w, h, {0.6}, {5})) {
        cases.push_back(c);
    }
    for (const MaskCase& c : cases) {
        for (int cap : {1, 2, 7, 32, 63}) {
            ExpectMatch(c, w, h, cap);
        }
    }
}

// 同一个实例上来回换尺寸：资源重建后数值必须仍然逐格一致。
TEST_F(CpuGpuNumericTest, AlternatingSizesReuseField) {
    struct Step {
        int w;
        int h;
        std::vector<MaskCase> cases;
    };
    const std::vector<Step> steps = {
        {1, 1, BuildCases(1, 1)},
        {17, 13, BuildCases(17, 13)},
        {256, 256, BuildRandomCases(256, 256, {0.5}, {3})},
        {1280, 720, BuildRandomCases(1280, 720, {0.5}, {3})},
        {17, 13, BuildCases(17, 13)},
    };
    for (const Step& step : steps) {
        for (const MaskCase& c : step.cases) {
            ExpectMatch(c, step.w, step.h, 63);
        }
    }
}

// 倍增链的覆盖边界：6 趟的覆盖是 0..63。clamp 会掩盖「覆盖不够」——少一趟就只剩 0..31，
// 而 d > 31 的像素会被 clamp 成 cap 而看不出差；只有「真距离 < cap」的像素才分得出真假。
// 这里在一张全 mask 的大图里开一个单洞，把 d = 31/32/33/40 与覆盖上限 63、64 一次钉住。
TEST_F(CpuGpuNumericTest, DoublingCoverageBoundaryIsExact) {
    const int w = 301;
    const int h = 301;
    const int hole_x = 150;
    const int hole_y = 150;
    std::vector<uint8_t> mask(static_cast<size_t>(w) * h, 1);
    mask[static_cast<size_t>(hole_y) * w + hole_x] = 0;
    const MaskCase c{"single_hole_boundary", mask};

    // 整张图与 CPU 参考逐格相等（CPU 侧同样跑 6 趟倍增）。
    ExpectMatch(c, w, h, /*cap=*/63);

    const unsigned int mask_tex = UploadMask(mask, w, h);
    fixture_.field.Draw(mask_tex, w, h, 63);
    const std::vector<float> field = fixture_.ReadField(w, h);
    glDeleteTextures(1, &mask_tex);

    // 解析值：单洞周围 d = 到洞的曼哈顿距离，直到碰到 clamp。
    // 31/32/33 骑在「跳距 16 → 32」的分界上，40 需要跳距 32 才走得通（少一趟立刻变 cap）。
    for (int d : {1, 2, 3, 15, 16, 17, 31, 32, 33, 40, 62, 63}) {
        EXPECT_EQ(field[static_cast<size_t>(hole_y) * w + hole_x + d], static_cast<float>(d))
            << "水平 " << d << " px";
        EXPECT_EQ(field[static_cast<size_t>(hole_y + d) * w + hole_x], static_cast<float>(d))
            << "竖直 " << d << " px";
    }
    // 64 > cap：场里存的是低估值 cap（不是真距离）。
    EXPECT_EQ(field[static_cast<size_t>(hole_y) * w + hole_x + 64], 63.0f);
    EXPECT_EQ(field[static_cast<size_t>(hole_y + 64) * w + hole_x], 63.0f);
}

// 比较器自身的负向对照：把期望值改坏一格，必须正好报 1 处并给出该坐标。
// 否则「全部 0 差」可能只是比较器没在比。
TEST_F(CpuGpuNumericTest, ComparatorDetectsSinglePixelDrift) {
    const int w = 9;
    const int h = 7;
    const MaskCase c = BuildCases(w, h)[2];   // single_hole
    const unsigned int mask_tex = UploadMask(c.mask, w, h);
    fixture_.field.Draw(mask_tex, w, h, 63);
    const std::vector<float> actual = fixture_.ReadField(w, h);
    glDeleteTextures(1, &mask_tex);

    std::vector<uint16_t> expected =
        ComputeEscapeFieldL1Cpu(c.mask.data(), EscapeFieldL1Params{w, h, 63});
    EXPECT_EQ(DiffField(actual, expected, w, h).mismatches, 0);

    const size_t probe = static_cast<size_t>(1) * w + 1;   // 远离洞的一格
    expected[probe] = static_cast<uint16_t>(expected[probe] + 1);
    const FieldDiff diff = DiffField(actual, expected, w, h);
    EXPECT_EQ(diff.mismatches, 1);
    EXPECT_NE(diff.detail.find("(1, 1)"), std::string::npos) << diff.detail;
}

}  // namespace
