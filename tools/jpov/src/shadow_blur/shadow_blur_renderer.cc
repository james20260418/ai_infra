// JPOV ShadowBlurRenderer 实现。设计见 shadow_blur_renderer.h。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/shadow_blur/shadow_blur_renderer.h"

#include <GL/gl.h>
#include <GL/glext.h>

#ifdef _WIN32
#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include "third_party/gl_loader-mingw/gl_loader.h"
#endif

#include <glog/logging.h>

#include "tools/jpov/src/shadow_blur/shadow_blur_shader.h"

namespace jpov {

namespace {

// 本 pass 是后处理，独占 unit 0..1（与 AO / SMAA 同一约定：pass-local）。
constexpr int kTexUnitShadowBlurMask = 0;
constexpr int kTexUnitShadowBlurDepth = 1;
constexpr int kShadowBlurMaxDim = 4096;

// 建一张单通道浮点颜色目标（R16F）+ 配套 FBO。
void MakeR16Target(unsigned int* fbo, unsigned int* tex, int w, int h) {
    glGenTextures(1, tex);
    glBindTexture(GL_TEXTURE_2D, *tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, w, h, 0, GL_RED, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    glGenFramebuffers(1, fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *tex, 0);
    const GLenum draw_buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &draw_buf);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    CHECK_EQ(status, GL_FRAMEBUFFER_COMPLETE)
        << "ShadowBlur target FBO incomplete, status=" << status << " (" << w << "x" << h << ")";
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

}  // namespace

ShadowBlurRenderer::ShadowBlurRenderer() = default;

ShadowBlurRenderer::~ShadowBlurRenderer() {
    Finalize();
}

void ShadowBlurRenderer::Init(ShaderManager* shader_mgr) {
    CHECK(shader_mgr != nullptr);
    Finalize();
    shader_mgr_ = shader_mgr;
    prog_blur_ = shader_mgr_->GetOrCreate(
        "shadow_mask_blur", {kShadowBlurFullscreenVs, kShadowMaskBlurFs, {}});
    initialized_ = true;
}

void ShadowBlurRenderer::DestroyTargets() {
    if (fbo_a_ != 0) {
        glDeleteFramebuffers(1, &fbo_a_);
        fbo_a_ = 0;
    }
    if (tex_a_ != 0) {
        glDeleteTextures(1, &tex_a_);
        tex_a_ = 0;
    }
    if (fbo_b_ != 0) {
        glDeleteFramebuffers(1, &fbo_b_);
        fbo_b_ = 0;
    }
    if (tex_b_ != 0) {
        glDeleteTextures(1, &tex_b_);
        tex_b_ = 0;
    }
    w_ = 0;
    h_ = 0;
}

void ShadowBlurRenderer::Finalize() {
    DestroyTargets();
    // program 由 ShaderManager 统一释放。
    initialized_ = false;
}

void ShadowBlurRenderer::EnsureTargets(int w, int h) {
    if (fbo_a_ != 0 && w_ == w && h_ == h) {
        return;
    }
    DestroyTargets();
    MakeR16Target(&fbo_a_, &tex_a_, w, h);
    MakeR16Target(&fbo_b_, &tex_b_, w, h);
    w_ = w;
    h_ = h;
}

unsigned int ShadowBlurRenderer::Render(const ShadowBlurPassInputs& in) {
    CHECK(initialized_) << "ShadowBlurRenderer::Render 需先 Init";
    CHECK(in.shadow_tex != 0u) << "ShadowBlurPassInputs::shadow_tex 未设置";
    CHECK(in.depth_tex != 0u) << "ShadowBlurPassInputs::depth_tex 未设置";
    CHECK_GE(in.cfg.iterations, 0);
    CHECK_LE(in.cfg.iterations, 64) << "ShadowBlurConfig::iterations 过大（上限 64）";
    if (!in.cfg.enabled || in.cfg.iterations == 0) {
        return in.shadow_tex;
    }
    CHECK_GT(in.width, 0);
    CHECK_GT(in.height, 0);
    CHECK_LE(in.width, kShadowBlurMaxDim);
    CHECK_LE(in.height, kShadowBlurMaxDim);

    EnsureTargets(in.width, in.height);

    // 保存本 pass 会动的 GL 状态（调用方处在 3D 主链路状态里）。
    GLint prev_fbo = 0;
    GLint prev_viewport[4] = {0, 0, 0, 0};
    GLint prev_program = 0;
    GLint prev_depth_mask = GL_TRUE;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_VIEWPORT, prev_viewport);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_program);
    glGetIntegerv(GL_DEPTH_WRITEMASK, &prev_depth_mask);
    const GLint prev_depth_test = glIsEnabled(GL_DEPTH_TEST);
    const GLint prev_cull_face = glIsEnabled(GL_CULL_FACE);
    const GLint prev_blend = glIsEnabled(GL_BLEND);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDepthMask(GL_FALSE);

    const GLenum draw_one[1] = {GL_COLOR_ATTACHMENT0};
    auto blur_pass = [&](unsigned int src_tex, unsigned int dst_fbo,
                         float dir_x, float dir_y) {
        glBindFramebuffer(GL_FRAMEBUFFER, dst_fbo);
        glViewport(0, 0, in.width, in.height);
        glDrawBuffers(1, draw_one);
        glUseProgram(prog_blur_);
        glUniform1i(shader_mgr_->GetUniform(prog_blur_, "uMask"), kTexUnitShadowBlurMask);
        glUniform1i(shader_mgr_->GetUniform(prog_blur_, "uDepth"), kTexUnitShadowBlurDepth);
        glUniform1f(shader_mgr_->GetUniform(prog_blur_, "uNear"), in.near_plane);
        glUniform1f(shader_mgr_->GetUniform(prog_blur_, "uFar"), in.far_plane);
        glUniform1f(shader_mgr_->GetUniform(prog_blur_, "uTanHalf"), in.tan_half_fov_y);
        glUniform1f(shader_mgr_->GetUniform(prog_blur_, "uAspect"), in.aspect);
        glUniform2f(shader_mgr_->GetUniform(prog_blur_, "uDir"), dir_x, dir_y);
        glActiveTexture(GL_TEXTURE0 + kTexUnitShadowBlurMask);
        glBindTexture(GL_TEXTURE_2D, src_tex);
        glActiveTexture(GL_TEXTURE0 + kTexUnitShadowBlurDepth);
        glBindTexture(GL_TEXTURE_2D, in.depth_tex);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    };
    unsigned int src = in.shadow_tex;
    for (int it = 0; it < in.cfg.iterations; ++it) {
        blur_pass(src, fbo_a_, /*dir_x=*/1.0f, /*dir_y=*/0.0f);   // 水平遍
        blur_pass(tex_a_, fbo_b_, /*dir_x=*/0.0f, /*dir_y=*/1.0f);  // 垂直遍
        src = tex_b_;
    }

    // 收尾：解绑本 pass 的纹理/程序，恢复进来时的状态。
    glActiveTexture(GL_TEXTURE0 + kTexUnitShadowBlurDepth);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0 + kTexUnitShadowBlurMask);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glUseProgram(static_cast<unsigned int>(prev_program));

    glDepthMask(prev_depth_mask == GL_TRUE ? GL_TRUE : GL_FALSE);
    if (prev_depth_test) {
        glEnable(GL_DEPTH_TEST);
    } else {
        glDisable(GL_DEPTH_TEST);
    }
    if (prev_cull_face) {
        glEnable(GL_CULL_FACE);
    } else {
        glDisable(GL_CULL_FACE);
    }
    if (prev_blend) {
        glEnable(GL_BLEND);
    } else {
        glDisable(GL_BLEND);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<unsigned int>(prev_fbo));
    glViewport(prev_viewport[0], prev_viewport[1],
               prev_viewport[2], prev_viewport[3]);
    return src;
}

}  // namespace jpov
