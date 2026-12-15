// JPOV AoRenderer 实现（SSAO / HBAO / GTAO 后处理）。设计见 ao_renderer.h。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/ao/ao_renderer.h"

#include <GL/gl.h>
#include <GL/glext.h>

#ifdef _WIN32
#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include "third_party/gl_loader-mingw/gl_loader.h"
#endif

#include <glog/logging.h>

#include "tools/jpov/src/ao/ao_shader.h"

namespace jpov {

namespace {

// 本 pass 是后处理，独占 unit 0..1（与 SMAA / SSR 合成同一约定：pass-local）。
constexpr int kTexUnitAoInput0 = 0;
constexpr int kTexUnitAoInput1 = 1;
constexpr int kAoMaxDim = 4096;

// 建一张单通道浮点颜色目标（R16F）+ 配套 FBO。
void MakeR16Target(unsigned int* fbo, unsigned int* tex, int w, int h) {
    glGenTextures(1, tex);
    glBindTexture(GL_TEXTURE_2D, *tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, w, h, 0, GL_RED, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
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
        << "AO target FBO incomplete, status=" << status << " (" << w << "x" << h << ")";
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

}  // namespace

AoRenderer::AoRenderer() = default;

AoRenderer::~AoRenderer() {
    Finalize();
}

void AoRenderer::Init(ShaderManager* shader_mgr) {
    CHECK(shader_mgr != nullptr);
    Finalize();
    shader_mgr_ = shader_mgr;
    prog_ssao_ = shader_mgr_->GetOrCreate(
        "ao_ssao", {kAoFullscreenVs, kAoSsaoFs, {}});
    prog_hbao_ = shader_mgr_->GetOrCreate(
        "ao_hbao", {kAoFullscreenVs, kAoHbaoFs, {}});
    prog_gtao_ = shader_mgr_->GetOrCreate(
        "ao_gtao", {kAoFullscreenVs, kAoGtaoFs, {}});
    prog_blur_ = shader_mgr_->GetOrCreate(
        "ao_blur", {kAoFullscreenVs, kAoBlurFs, {}});
    prog_composite_ = shader_mgr_->GetOrCreate(
        "ao_composite", {kAoFullscreenVs, kAoCompositeFs, {}});
    initialized_ = true;
}

void AoRenderer::DestroyTargets() {
    if (ao_fbo_) {
        glDeleteFramebuffers(1, &ao_fbo_);
        ao_fbo_ = 0;
    }
    if (ao_tex_) {
        glDeleteTextures(1, &ao_tex_);
        ao_tex_ = 0;
    }
    if (blur_fbo_) {
        glDeleteFramebuffers(1, &blur_fbo_);
        blur_fbo_ = 0;
    }
    if (blur_tex_) {
        glDeleteTextures(1, &blur_tex_);
        blur_tex_ = 0;
    }
    w_ = 0;
    h_ = 0;
}

void AoRenderer::Finalize() {
    DestroyTargets();
    // program 由 ShaderManager 统一释放。
    initialized_ = false;
}

void AoRenderer::EnsureTargets(int w, int h) {
    if (ao_fbo_ != 0 && w_ == w && h_ == h) {
        return;
    }
    DestroyTargets();
    MakeR16Target(&ao_fbo_, &ao_tex_, w, h);
    MakeR16Target(&blur_fbo_, &blur_tex_, w, h);
    w_ = w;
    h_ = h;
}

void AoRenderer::Render(const AoPassInputs& in, unsigned int dst_fbo) {
    CHECK(initialized_) << "AoRenderer::Render 需先 Init";
    CHECK(in.depth_tex != 0u) << "AoPassInputs::depth_tex 未设置";
    CHECK(in.color_copy_tex != 0u) << "AoPassInputs::color_copy_tex 未设置";
    CHECK_GT(in.width, 0);
    CHECK_GT(in.height, 0);
    CHECK_LE(in.width, kAoMaxDim);
    CHECK_LE(in.height, kAoMaxDim);
    CHECK(dst_fbo != 0u) << "AoRenderer::Render 需要非 0 的 dst_fbo";
    CHECK(in.cfg.enabled) << "AoConfig::enabled=false 时不应调用 AoRenderer::Render";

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

    // ── 1) AO 计算 → ao_tex_ ──
    glBindFramebuffer(GL_FRAMEBUFFER, ao_fbo_);
    glViewport(0, 0, in.width, in.height);
    glDrawBuffers(1, draw_one);

    unsigned int prog = 0;
    switch (in.cfg.algorithm) {
        case AoAlgorithm::kSsao:
            prog = prog_ssao_;
            break;
        case AoAlgorithm::kHbao:
            prog = prog_hbao_;
            break;
        case AoAlgorithm::kGtao:
            prog = prog_gtao_;
            break;
    }
    CHECK(prog != 0u) << "未知 AoAlgorithm: " << static_cast<int>(in.cfg.algorithm);

    glUseProgram(prog);
    glUniform1i(shader_mgr_->GetUniform(prog, "uDepth"), kTexUnitAoInput0);
    glUniform2f(shader_mgr_->GetUniform(prog, "uRes"),
                static_cast<float>(in.width), static_cast<float>(in.height));
    glUniform1f(shader_mgr_->GetUniform(prog, "uNear"), in.near_plane);
    glUniform1f(shader_mgr_->GetUniform(prog, "uFar"), in.far_plane);
    glUniform1f(shader_mgr_->GetUniform(prog, "uTanHalf"), in.tan_half_fov_y);
    glUniform1f(shader_mgr_->GetUniform(prog, "uAspect"), in.aspect);
    glUniform1f(shader_mgr_->GetUniform(prog, "uRadius"), in.cfg.radius_m);
    if (in.cfg.algorithm == AoAlgorithm::kGtao) {
        glUniform1i(shader_mgr_->GetUniform(prog, "uSlices"), in.cfg.gtao_slices);
        glUniform1i(shader_mgr_->GetUniform(prog, "uSteps"), in.cfg.gtao_steps);
    } else if (in.cfg.algorithm == AoAlgorithm::kHbao) {
        glUniform1i(shader_mgr_->GetUniform(prog, "uDirs"), in.cfg.hbao_directions);
        glUniform1i(shader_mgr_->GetUniform(prog, "uSteps"), in.cfg.hbao_steps);
    }
    glActiveTexture(GL_TEXTURE0 + kTexUnitAoInput0);
    glBindTexture(GL_TEXTURE_2D, in.depth_tex);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // ── 2) 可选深度感知双边模糊 → blur_tex_ ──
    unsigned int result_tex = ao_tex_;
    if (in.cfg.blur) {
        glBindFramebuffer(GL_FRAMEBUFFER, blur_fbo_);
        glViewport(0, 0, in.width, in.height);
        glDrawBuffers(1, draw_one);
        glUseProgram(prog_blur_);
        glUniform1i(shader_mgr_->GetUniform(prog_blur_, "uAo"), kTexUnitAoInput0);
        glUniform1i(shader_mgr_->GetUniform(prog_blur_, "uDepth"), kTexUnitAoInput1);
        glUniform1f(shader_mgr_->GetUniform(prog_blur_, "uNear"), in.near_plane);
        glUniform1f(shader_mgr_->GetUniform(prog_blur_, "uFar"), in.far_plane);
        glActiveTexture(GL_TEXTURE0 + kTexUnitAoInput0);
        glBindTexture(GL_TEXTURE_2D, ao_tex_);
        glActiveTexture(GL_TEXTURE0 + kTexUnitAoInput1);
        glBindTexture(GL_TEXTURE_2D, in.depth_tex);
        glDrawArrays(GL_TRIANGLES, 0, 3);

        // 多遍 5×5 双边（ao/blur ping-pong）。单遍压不住 GTAO 在陡 AO 梯度处
        // 残留的 1px 噪声（视觉上成条纹）；4 遍后肉眼基本消失。
        constexpr int kBlurExtraPasses = 1;
        for (int pass = 0; pass < kBlurExtraPasses; ++pass) {
            const bool src_is_ao = (pass % 2) == 0;
            glBindFramebuffer(GL_FRAMEBUFFER, src_is_ao ? ao_fbo_ : blur_fbo_);
            glViewport(0, 0, in.width, in.height);
            glDrawBuffers(1, draw_one);
            glUseProgram(prog_blur_);
            glActiveTexture(GL_TEXTURE0 + kTexUnitAoInput0);
            glBindTexture(GL_TEXTURE_2D, src_is_ao ? blur_tex_ : ao_tex_);
            glActiveTexture(GL_TEXTURE0 + kTexUnitAoInput1);
            glBindTexture(GL_TEXTURE_2D, in.depth_tex);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        result_tex = (kBlurExtraPasses % 2 == 0) ? blur_tex_ : ao_tex_;
    }

    // ── 3) 合成：颜色副本 × AO → dst_fbo 的 COLOR_ATTACHMENT0 ──
    glBindFramebuffer(GL_FRAMEBUFFER, dst_fbo);
    glViewport(0, 0, in.width, in.height);
    glDrawBuffers(1, draw_one);
    glUseProgram(prog_composite_);
    glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uColor"), kTexUnitAoInput0);
    glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uAo"), kTexUnitAoInput1);
    glUniform1f(shader_mgr_->GetUniform(prog_composite_, "uStrength"), in.cfg.strength);
    glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uDebugView"), in.cfg.debug_view);
    glActiveTexture(GL_TEXTURE0 + kTexUnitAoInput0);
    glBindTexture(GL_TEXTURE_2D, in.color_copy_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitAoInput1);
    glBindTexture(GL_TEXTURE_2D, result_tex);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // 收尾：解绑本 pass 的纹理/程序，恢复进来时的状态。
    glActiveTexture(GL_TEXTURE0 + kTexUnitAoInput1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0 + kTexUnitAoInput0);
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
}

}  // namespace jpov
