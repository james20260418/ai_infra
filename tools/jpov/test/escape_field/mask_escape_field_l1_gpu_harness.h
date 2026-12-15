// JPOV 掩码逃逸场 L1 的 GPU 测试夹具：headless GL context、mask 上传、场读回。
//
// 两个 target 共用（工程契约测试 / 数值对拍测试），保证两边上传与读回的口径一致：
//   · mask 上传成 R16F 二值（与 WaterRefractionWarpMask 的产出同格式、同 NEAREST）；
//   · 场经临时 FBO + glReadPixels 读回 GL_FLOAT（R16F 里的整数在 float 里仍是精确值）。
//
// 读回行序：glTexImage2D / glReadPixels 的行 0 都是纹理行 0，所以读回下标
// `y*w + x` 与 CPU 参考的下标 `y*w + x` 直接对齐，不需要翻转。

#ifndef JPOV_TEST_ESCAPE_FIELD_MASK_ESCAPE_FIELD_L1_GPU_HARNESS_H_
#define JPOV_TEST_ESCAPE_FIELD_MASK_ESCAPE_FIELD_L1_GPU_HARNESS_H_

#ifndef GL_GLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES
#endif

#include <memory>
#include <vector>

#include <GL/gl.h>
#include <GL/glext.h>

#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include <glog/logging.h>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/src/escape_field/mask_escape_field_l1.h"
#include "tools/jpov/src/shader_manager.h"

namespace jpov {
namespace escape_field_test {

// 只需要 JPOV 交出 GL context：不跑循环、不画东西。
class NullApp : public JPOV {
public:
    using JPOV::JPOV;
    void OneIteration(int64_t, const jpov::InputSnapshot&, const jpov::WindowInfo&,
                      jpov::RenderCommandList*) override {}
};

// 整个测试二进制共用一个 context：JPOV 的 Init 会建窗口/上下文，重复建没必要。
struct GlEnv {
    std::unique_ptr<NullApp> app;

    static GlEnv& Get() {
        static GlEnv env;
        return env;
    }

    void Ensure() {
        if (app) {
            return;
        }
        JPOV::Config cfg;
        cfg.title = "Escape Field GPU Test";
        cfg.headless = true;
        app = std::make_unique<NullApp>(cfg);
        app->Init();
    }
};

// mask → R16F 纹理（1 = 在 mask 内）。
inline unsigned int UploadMask(const std::vector<unsigned char>& mask, int w, int h) {
    CHECK_EQ(mask.size(), static_cast<size_t>(w) * h);
    std::vector<float> data(mask.size());
    for (size_t i = 0; i < mask.size(); ++i) {
        data[i] = (mask[i] != 0) ? 1.0f : 0.0f;
    }
    unsigned int tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, w, h, 0, GL_RED, GL_FLOAT, data.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    return tex;
}

// 把单通道纹理挂到临时 FBO 上读回（R16F / R32F 都走 GL_FLOAT）。
inline std::vector<float> ReadTexFloat(unsigned int tex, int w, int h) {
    unsigned int fbo = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    const GLenum buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &buf);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), GL_FRAMEBUFFER_COMPLETE);
    std::vector<float> out(static_cast<size_t>(w) * h, 0.0f);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glReadPixels(0, 0, w, h, GL_RED, GL_FLOAT, out.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    return out;
}

// 一个用例的现场：context 已就绪、场对象已 Init。
struct Fixture {
    ShaderManager shader_mgr;
    MaskEscapeFieldL1 field;
    std::vector<unsigned int> owned_textures;

    void Setup() {
        GlEnv::Get().Ensure();
        field.Init(&shader_mgr);
    }

    ~Fixture() {
        field.Finalize();
        for (unsigned int tex : owned_textures) {
            glDeleteTextures(1, &tex);
        }
    }

    unsigned int TrackMask(const std::vector<unsigned char>& mask, int w, int h) {
        const unsigned int tex = UploadMask(mask, w, h);
        owned_textures.push_back(tex);
        return tex;
    }

    std::vector<float> ReadField(int w, int h) { return ReadTexFloat(field.field_tex(), w, h); }
};

}  // namespace escape_field_test
}  // namespace jpov

#endif  // JPOV_TEST_ESCAPE_FIELD_MASK_ESCAPE_FIELD_L1_GPU_HARNESS_H_
