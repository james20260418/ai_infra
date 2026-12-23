// CPUTexture 单元测试 —— 纯 CPU、GL-free。
//
// 守住切片契约（JPOV 全局 512 KiB 行带）与文件操作：
//   ① 切片数/每片行数符合公式，末片可不满；
//   ② 所有切片按行序覆盖整张纹理、互不重叠，指针指向正确像素；
//   ③ 边界：极小纹理 1 片、单行超单元退化为 1 行/片；
//   ④ Create 全 0；View 不拷贝原始像素；SavePng → DecodeFile / Decode 往返一致。

#include "tools/jpov/interface/cpu_texture.h"

#include <gtest/gtest.h>

#include <cstring>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace {

TEST(CPUTextureTest, CreateIsZeroAndDimensions) {
    jpov::CPUTexture t = jpov::CPUTexture::Create(17, 5);
    EXPECT_EQ(t.width(), 17);
    EXPECT_EQ(t.height(), 5);
    const size_t bytes = static_cast<size_t>(17) * 5 * 4;
    const unsigned char* p = t.data();
    ASSERT_NE(p, nullptr);
    for (size_t i = 0; i < bytes; ++i) {
        ASSERT_EQ(p[i], 0u) << "byte " << i;
    }
}

TEST(CPUTextureTest, SliceLayoutCoversEveryRowExactlyOnce) {
    const int w = 640;
    const int h = 360;
    jpov::CPUTexture t = jpov::CPUTexture::Create(w, h);
    // 写行号到每行首像素，校验切片指针/行覆盖。
    unsigned char* p = t.data();
    for (int y = 0; y < h; ++y) {
        p[static_cast<size_t>(y) * w * 4] = static_cast<unsigned char>(y & 0xFF);
    }

    const int rows_per_slice = static_cast<int>(
        jpov::CPUTexture::kUploadSliceBytes / (static_cast<int64_t>(w) * 4));
    ASSERT_EQ(t.slice_count(), 2);  // 640*360*4=921600 → 每片 204 行 → 2 片
    ASSERT_EQ(rows_per_slice, 204);

    int y_expected = 0;
    for (int i = 0; i < t.slice_count(); ++i) {
        const jpov::CPUTexture::Slice s = t.slice(i);
        ASSERT_EQ(s.x, 0);
        ASSERT_EQ(s.y, y_expected);
        ASSERT_EQ(s.width, w);
        ASSERT_EQ(s.height, (i == 0) ? 204 : 156);
        ASSERT_EQ(s.rgba, t.data() + static_cast<size_t>(s.y) * w * 4);
        EXPECT_EQ(s.rgba[0], static_cast<unsigned char>(s.y & 0xFF));
        y_expected += s.height;
    }
    EXPECT_EQ(y_expected, h);
}

TEST(CPUTextureTest, SliceCountMatchesFormulaAcrossSizes) {
    struct Case {
        int w;
        int h;
        int expected_slices;
    };
    const Case cases[] = {
        {1, 1, 1},
        {256, 256, 1},       // 256 KiB < 512 KiB → 1 片
        {512, 512, 2},       // 1 MiB → 2 片
        {512, 300, 2},       // 600 KiB → 2 片（末片 44 行）
        {4096, 4096, 128},   // 64 MiB → 128 片（每片 32 行）
        {3, 50000, 2},       // 行宽 12B；每片 43690 行 → 2 片
    };
    for (const Case& c : cases) {
        jpov::CPUTexture t = jpov::CPUTexture::Create(c.w, c.h);
        EXPECT_EQ(t.slice_count(), c.expected_slices) << c.w << "x" << c.h;
        int covered = 0;
        for (int i = 0; i < t.slice_count(); ++i) {
            const jpov::CPUTexture::Slice s = t.slice(i);
            EXPECT_EQ(s.y, covered) << c.w << "x" << c.h << " slice " << i;
            EXPECT_GT(s.height, 0);
            covered += s.height;
        }
        EXPECT_EQ(covered, c.h);
    }
}

TEST(CPUTextureTest, SingleRowWiderThanSliceUnit) {
    // 宽度 200000 → 一行 800000B > 512 KiB ⇒ 每片 1 行。
    const int w = 200000;
    const int h = 3;
    jpov::CPUTexture t = jpov::CPUTexture::Create(w, h);
    ASSERT_EQ(t.slice_count(), 3);
    for (int i = 0; i < t.slice_count(); ++i) {
        const jpov::CPUTexture::Slice s = t.slice(i);
        EXPECT_EQ(s.y, i);
        EXPECT_EQ(s.height, 1);
    }
}

TEST(CPUTextureTest, MoveLeavesSourceEmpty) {
    jpov::CPUTexture a = jpov::CPUTexture::Create(4, 4);
    a.data()[0] = 42;
    jpov::CPUTexture b = std::move(a);
    EXPECT_EQ(a.width(), 0);
    EXPECT_EQ(a.height(), 0);
    EXPECT_EQ(b.width(), 4);
    ASSERT_NE(b.data(), nullptr);
    EXPECT_EQ(b.data()[0], 42);

    jpov::CPUTexture c;
    c = std::move(b);
    EXPECT_EQ(b.width(), 0);
    EXPECT_EQ(b.height(), 0);
    EXPECT_EQ(c.width(), 4);
    ASSERT_NE(c.data(), nullptr);
    EXPECT_EQ(c.data()[0], 42);
}

TEST(CPUTextureTest, ViewBorrowsWithoutCopyAndSlicesPointIntoSource) {
    std::vector<unsigned char> src(static_cast<size_t>(512) * 512 * 4);
    for (size_t i = 0; i < src.size(); ++i) {
        src[i] = static_cast<unsigned char>(i % 251);
    }
    const jpov::CPUTexture view = jpov::CPUTexture::View(src.data(), 512, 512);
    EXPECT_EQ(view.data(), src.data());
    ASSERT_EQ(view.slice_count(), 2);
    EXPECT_EQ(view.slice(1).rgba, src.data() + static_cast<size_t>(256) * 512 * 4);
}

TEST(CPUTextureTest, SavePngDecodeRoundTrip) {
    const int w = 37;
    const int h = 23;
    jpov::CPUTexture t = jpov::CPUTexture::Create(w, h);
    unsigned char* p = t.data();
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t o = (static_cast<size_t>(y) * w + x) * 4;
            p[o + 0] = static_cast<unsigned char>(x * 7);
            p[o + 1] = static_cast<unsigned char>(y * 11);
            p[o + 2] = static_cast<unsigned char>(x ^ y);
            p[o + 3] = static_cast<unsigned char>(200 + ((x + y) % 56));
        }
    }

    const std::string path = ::testing::TempDir() + "cpu_texture_roundtrip.png";
    t.SavePng(path);

    const jpov::CPUTexture decoded = jpov::CPUTexture::DecodeFile(path);
    EXPECT_EQ(decoded.width(), w);
    EXPECT_EQ(decoded.height(), h);
    ASSERT_EQ(static_cast<size_t>(decoded.width()) * decoded.height() * 4,
              static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t o = (static_cast<size_t>(y) * w + x) * 4;
            ASSERT_EQ(decoded.data()[o + 0], p[o + 0]) << "x=" << x << " y=" << y;
            ASSERT_EQ(decoded.data()[o + 1], p[o + 1]) << "x=" << x << " y=" << y;
            ASSERT_EQ(decoded.data()[o + 2], p[o + 2]) << "x=" << x << " y=" << y;
            ASSERT_EQ(decoded.data()[o + 3], p[o + 3]) << "x=" << x << " y=" << y;
        }
    }

    // 内存解码与文件解码结果一致。
    std::ifstream in(path, std::ios::binary);
    ASSERT_TRUE(in.good());
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)),
                                     std::istreambuf_iterator<char>());
    ASSERT_GT(bytes.size(), 0u);
    const jpov::CPUTexture from_mem =
        jpov::CPUTexture::Decode(bytes.data(), bytes.size());
    EXPECT_EQ(from_mem.width(), w);
    EXPECT_EQ(from_mem.height(), h);
    ASSERT_EQ(from_mem.slice_count(), decoded.slice_count());
    EXPECT_EQ(std::memcmp(from_mem.data(), decoded.data(),
                          static_cast<size_t>(w) * h * 4),
              0);
}


TEST(CPUTextureF32Test, SliceLayoutMatchesUploadUnitRule) {
    // RGBA32F: 16 B/px；1024 宽 → 行 16 KiB → 每片 32 行；70 行 → 3 片（32/32/6）。
    const int w = 1024;
    const int h = 70;
    jpov::CPUTextureF32 t = jpov::CPUTextureF32::Create(w, h);
    EXPECT_EQ(jpov::TextureUploadRowsPerSlice(w, 16), 32);
    ASSERT_EQ(t.slice_count(), 3);
    float* p = t.data();
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float v = static_cast<float>(y) * 1000.0f + static_cast<float>(x);
            for (int c = 0; c < 4; ++c) {
                p[(static_cast<size_t>(y) * w + x) * 4 + c] = v + c * 0.25f;
            }
        }
    }
    int y_expected = 0;
    for (int i = 0; i < t.slice_count(); ++i) {
        const jpov::CPUTextureF32::Slice s = t.slice(i);
        EXPECT_EQ(s.x, 0);
        EXPECT_EQ(s.y, y_expected);
        EXPECT_EQ(s.width, w);
        EXPECT_EQ(s.height, (i == 2) ? 6 : 32);
        EXPECT_EQ(s.rgba, t.data() + static_cast<size_t>(s.y) * w * 4);
        EXPECT_EQ(s.rgba[0], static_cast<float>(s.y) * 1000.0f);
        EXPECT_EQ(s.rgba[3], static_cast<float>(s.y) * 1000.0f + 0.75f);
        y_expected += s.height;
    }
    EXPECT_EQ(y_expected, h);

    // View 借用同一内存（不拷贝）。
    const jpov::CPUTextureF32 view = jpov::CPUTextureF32::View(t.data(), w, h);
    EXPECT_EQ(view.slice_count(), 3);
    EXPECT_EQ(view.slice(1).rgba, t.data() + static_cast<size_t>(32) * w * 4);
}

}  // namespace
