// TextureManager 3D 纹理 / RGBA16F·32F 渲染目标原语测试（GPU，headless JPOV）。
//
// 对应 CloudServer M2（docs/jpov_cloud_server_design.md §9）：
//   · CreateTexture3D(R8/RG8) + UploadTexture3DRegion 按 z 层带写入，读回逐字节一致；
//   · 3D RG8 层可作为 FBO 颜色附件（glFramebufferTexture3D）并被写入；
//   · CreateRenderTarget2D(RGBA16F/RGBA32F) 可渲染 + float 读回，Release 后失效。

#ifndef GL_GLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES
#endif

#include <GL/gl.h>
#include <GL/glext.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/src/texture_manager.h"

namespace {

// 只需要 JPOV 建一个 headless GL context。
class NullApp : public JPOV {
public:
    using JPOV::JPOV;
    void OneIteration(int64_t, const jpov::InputSnapshot&, const jpov::WindowInfo&,
                      jpov::RenderCommandList*) override {}
};

void EnsureGlContext() {
    static std::unique_ptr<NullApp> app;
    if (!app) {
        JPOV::Config cfg;
        cfg.title = "Texture 3D / RenderTarget Test";
        cfg.headless = true;
        app = std::make_unique<NullApp>(cfg);
        app->Init();
    }
}

unsigned int CreateFbo() {
    GLuint fbo = 0;
    glGenFramebuffers(1, &fbo);
    return fbo;
}

// 读回 RGBA32F/RGBA16F 纹理的全部像素（先挂临时 FBO，再 glReadPixels）。
std::vector<float> ReadRgbaFloat(unsigned int tex, int w, int h) {
    const GLuint fbo = CreateFbo();
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    const GLenum buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &buf);
    EXPECT_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), GL_FRAMEBUFFER_COMPLETE);
    std::vector<float> out(static_cast<size_t>(w) * h * 4, 0.0f);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_FLOAT, out.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    return out;
}

TEST(Texture3DTest, R8UploadBandsReadbackExact) {
    EnsureGlContext();
    jpov::TextureManager tm;
    const int w = 3;
    const int h = 2;
    const int d = 4;
    std::vector<unsigned char> volume(static_cast<size_t>(w) * h * d);
    for (int z = 0; z < d; ++z) {
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                volume[(static_cast<size_t>(z) * h + y) * w + x] =
                    static_cast<unsigned char>((x + 7 * y + 13 * z) % 251);
            }
        }
    }

    const uint32_t id = tm.CreateTexture3D(w, h, d, jpov::TextureFormat::kR8,
                                           jpov::TextureWrap::kRepeat);
    ASSERT_NE(id, 0u);
    // 乱序写两个 z 层带：先 [2,4) 再 [0,2)。
    tm.UploadTexture3DRegion(id, 2, 4, volume.data() + 2 * w * h);
    tm.UploadTexture3DRegion(id, 0, 2, volume.data());
    EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));

    const unsigned int gl_tex = tm.GetGLTexture(id);
    ASSERT_NE(gl_tex, 0u);
    glBindTexture(GL_TEXTURE_3D, gl_tex);
    std::vector<unsigned char> back(volume.size(), 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTexImage(GL_TEXTURE_3D, 0, GL_RED, GL_UNSIGNED_BYTE, back.data());
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glBindTexture(GL_TEXTURE_3D, 0);
    EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));
    EXPECT_EQ(back, volume);

    tm.Release(id);
    EXPECT_EQ(tm.GetGLTexture(id), 0u);
    tm.Release(id);  // 幂等
}

TEST(Texture3DTest, Rg8UploadReadbackExact) {
    EnsureGlContext();
    jpov::TextureManager tm;
    const int w = 5;
    const int h = 3;
    const int d = 2;
    std::vector<unsigned char> volume(static_cast<size_t>(w) * h * d * 2);
    for (size_t i = 0; i < volume.size(); ++i) {
        volume[i] = static_cast<unsigned char>((i * 37 + 11) % 256);
    }

    const uint32_t id = tm.CreateTexture3D(w, h, d, jpov::TextureFormat::kRG8,
                                           jpov::TextureWrap::kClampToEdge);
    ASSERT_NE(id, 0u);
    tm.UploadTexture3DRegion(id, 0, d, volume.data());
    EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));

    glBindTexture(GL_TEXTURE_3D, tm.GetGLTexture(id));
    std::vector<unsigned char> back(volume.size(), 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTexImage(GL_TEXTURE_3D, 0, GL_RG, GL_UNSIGNED_BYTE, back.data());
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glBindTexture(GL_TEXTURE_3D, 0);
    EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));
    EXPECT_EQ(back, volume);
}

TEST(Texture3DTest, Rg8LayerIsColorRenderable) {
    EnsureGlContext();
    jpov::TextureManager tm;
    const int w = 4;
    const int h = 4;
    const int d = 2;
    const uint32_t id = tm.CreateTexture3D(w, h, d, jpov::TextureFormat::kRG8,
                                           jpov::TextureWrap::kClampToEdge);
    ASSERT_NE(id, 0u);

    const GLuint fbo = CreateFbo();
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture3D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_3D,
                           tm.GetGLTexture(id), 0, /*zoffset=*/1);
    const GLenum buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &buf);
    ASSERT_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), GL_FRAMEBUFFER_COMPLETE);

    glViewport(0, 0, w, h);
    glClearColor(0.25f, 0.75f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));

    glBindTexture(GL_TEXTURE_3D, tm.GetGLTexture(id));
    std::vector<unsigned char> back(static_cast<size_t>(w) * h * d * 2, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTexImage(GL_TEXTURE_3D, 0, GL_RG, GL_UNSIGNED_BYTE, back.data());
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glBindTexture(GL_TEXTURE_3D, 0);
    // 只有 layer 1 被 clear；layer 0 保持未定义（不检查）。
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t o = (static_cast<size_t>(1) * h * w + y * w + x) * 2;
            EXPECT_NEAR(back[o + 0], 64, 1);
            EXPECT_NEAR(back[o + 1], 191, 1);
        }
    }
}

TEST(Texture3DTest, RenderTarget2DRgba32fClearReadback) {
    EnsureGlContext();
    jpov::TextureManager tm;
    const int w = 5;
    const int h = 3;
    const uint32_t id = tm.CreateRenderTarget2D(w, h, jpov::TextureFormat::kRGBA32F);
    ASSERT_NE(id, 0u);
    const unsigned int gl_tex = tm.GetGLTexture(id);
    ASSERT_NE(gl_tex, 0u);

    const GLuint fbo = CreateFbo();
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gl_tex, 0);
    const GLenum buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &buf);
    ASSERT_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), GL_FRAMEBUFFER_COMPLETE);
    glViewport(0, 0, w, h);
    glClearColor(0.25f, -1.5f, 3.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));

    const std::vector<float> pixels = ReadRgbaFloat(gl_tex, w, h);
    for (int i = 0; i < w * h; ++i) {
        EXPECT_FLOAT_EQ(pixels[i * 4 + 0], 0.25f);
        EXPECT_FLOAT_EQ(pixels[i * 4 + 1], -1.5f);
        EXPECT_FLOAT_EQ(pixels[i * 4 + 2], 3.0f);
        EXPECT_FLOAT_EQ(pixels[i * 4 + 3], 1.0f);
    }

    tm.Release(id);
    EXPECT_EQ(tm.GetGLTexture(id), 0u);
}

TEST(Texture3DTest, RenderTarget2DRgba16fClearReadback) {
    EnsureGlContext();
    jpov::TextureManager tm;
    const int w = 4;
    const int h = 4;
    const uint32_t id = tm.CreateRenderTarget2D(w, h, jpov::TextureFormat::kRGBA16F);
    ASSERT_NE(id, 0u);
    const unsigned int gl_tex = tm.GetGLTexture(id);
    ASSERT_NE(gl_tex, 0u);

    const GLuint fbo = CreateFbo();
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gl_tex, 0);
    const GLenum buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &buf);
    ASSERT_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), GL_FRAMEBUFFER_COMPLETE);
    glViewport(0, 0, w, h);
    glClearColor(0.5f, 0.25f, 0.125f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));

    const std::vector<float> pixels = ReadRgbaFloat(gl_tex, w, h);
    for (int i = 0; i < w * h; ++i) {
        EXPECT_NEAR(pixels[i * 4 + 0], 0.5f, 1.0e-3f);
        EXPECT_NEAR(pixels[i * 4 + 1], 0.25f, 1.0e-3f);
        EXPECT_NEAR(pixels[i * 4 + 2], 0.125f, 1.0e-3f);
        EXPECT_NEAR(pixels[i * 4 + 3], 1.0f, 1.0e-3f);
    }
}

TEST(Texture3DTest, Rgba32fSliceUploadRoundTrip) {
    EnsureGlContext();
    jpov::TextureManager tm;
    const int w = 1024;
    const int h = 70;
    jpov::CPUTextureF32 cpu = jpov::CPUTextureF32::Create(w, h);
    float* p = cpu.data();
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t o = (static_cast<size_t>(y) * w + x) * 4;
            p[o + 0] = static_cast<float>(x) * 0.25f;
            p[o + 1] = static_cast<float>(y) * 3.0f;
            p[o + 2] = -static_cast<float>(x) - static_cast<float>(y) * 0.5f;
            p[o + 3] = 1.0f;
        }
    }
    ASSERT_EQ(cpu.slice_count(), 3);

    const uint32_t id = tm.RegisterUnfilledTexture(w, h, jpov::TextureFormat::kRGBA32F);
    ASSERT_NE(id, 0u);
    // 乱序填 3 片。
    for (int i = cpu.slice_count() - 1; i >= 0; --i) {
        tm.FillSubTexture(id, i, cpu);
    }
    EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));

    glBindTexture(GL_TEXTURE_2D, tm.GetGLTexture(id));
    std::vector<float> back(static_cast<size_t>(w) * h * 4, 0.0f);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, back.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));
    ASSERT_EQ(back.size(), static_cast<size_t>(w) * h * 4);
    for (size_t i = 0; i < back.size(); ++i) {
        ASSERT_EQ(back[i], cpu.data()[i]) << "pixel float index " << i;
    }
    tm.Release(id);
}

TEST(Texture3DTest, InvalidInputsCrash) {
    EnsureGlContext();
    jpov::TextureManager tm;
    EXPECT_DEATH(tm.CreateRenderTarget2D(4, 4, jpov::TextureFormat::kRGBA8), "");
    const uint32_t tex2d = tm.RegisterUnfilledTexture(4, 4);
    std::vector<unsigned char> data(16, 0);
    EXPECT_DEATH(tm.UploadTexture3DRegion(tex2d, 0, 1, data.data()), "");
    const uint32_t tex3d = tm.CreateTexture3D(4, 4, 2, jpov::TextureFormat::kR8,
                                              jpov::TextureWrap::kRepeat);
    EXPECT_DEATH(tm.UploadTexture3DRegion(tex3d, 0, 3, data.data()), "");
    EXPECT_DEATH(tm.UploadTexture3DRegion(tex3d, 1, 1, data.data()), "");
}

}  // namespace
