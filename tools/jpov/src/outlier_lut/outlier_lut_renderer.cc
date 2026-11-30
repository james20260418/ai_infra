// JPOV OutlierLutRenderer 实现（离群点修复，单趟）。设计见 outlier_lut_renderer.h。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/outlier_lut/outlier_lut_renderer.h"

#include <GL/gl.h>
#include <GL/glext.h>

#ifdef _WIN32
#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include "third_party/gl_loader-mingw/gl_loader.h"
#endif

#include <glog/logging.h>

#include <array>

#include "tools/jpov/src/outlier_lut/outlier_lut_shader.h"
#include "tools/jpov/src/outlier_lut/outlier_lut_table.h"

namespace jpov {

namespace {

// 内部目标尺寸上限（与 Renderer::kMaxFboDim 一致；本 pass 尺寸 = viewport，
// 而 viewport ≤ 主 FBO ≤ kMaxFboDim，此处再守一道防御式上界）。
constexpr int kOutlierLutMaxDim = 4096;

// 本 pass 独占 unit 0..1（后处理 pass 自 unit 0 起的约定，见 texture_units.h）。
constexpr int kTexUnitColor = 0;
constexpr int kTexUnitLut = 1;

}  // namespace

OutlierLutRenderer::OutlierLutRenderer() = default;

OutlierLutRenderer::~OutlierLutRenderer() {
    Finalize();
}

void OutlierLutRenderer::Init(ShaderManager* shader_mgr) {
    CHECK(shader_mgr != nullptr);
    shader_mgr_ = shader_mgr;

    prog_ = shader_mgr_->GetOrCreate("outlier_lut", {kOutlierLutVs, kOutlierLutFs, {}});
    UploadLookupTable();
    initialized_ = true;
}

void OutlierLutRenderer::UploadLookupTable() {
    const std::array<unsigned char, kOutlierLutSize> table = BuildOutlierLutTable();

    glGenTextures(1, &lut_tex_);
    glBindTexture(GL_TEXTURE_2D, lut_tex_);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, kOutlierLutSize, 1, 0,
                 GL_RED, GL_UNSIGNED_BYTE, table.data());
    // 索引是整数 ⇒ 必须 NEAREST：线性过滤会把相邻两个模式的 α 混起来，
    // 等于凭空发明一个不存在的策略。clamp 防越界索引。
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
}

void OutlierLutRenderer::Finalize() {
    DestroyTargets();
    if (lut_tex_) {
        glDeleteTextures(1, &lut_tex_);
        lut_tex_ = 0;
    }
    // shader program 由 ShaderManager 统一释放。
    initialized_ = false;
}

void OutlierLutRenderer::DestroyTargets() {
    if (scene_fbo_) {
        glDeleteFramebuffers(1, &scene_fbo_);
        scene_fbo_ = 0;
    }
    if (scene_tex_) {
        glDeleteTextures(1, &scene_tex_);
        scene_tex_ = 0;
    }
    tex_w_ = 0;
    tex_h_ = 0;
}

void OutlierLutRenderer::EnsureSceneFBO(int w, int h) {
    CHECK(initialized_) << "OutlierLutRenderer::EnsureSceneFBO 需先 Init";
    CHECK_GT(w, 0);
    CHECK_GT(h, 0);
    CHECK_LE(w, kOutlierLutMaxDim);
    CHECK_LE(h, kOutlierLutMaxDim);
    if (scene_fbo_ && tex_w_ == w && tex_h_ == h) {
        return;
    }
    DestroyTargets();

    // 场景（本 pass 输入/输出底色）：LDR sRGB，RGBA8 足够（与 tone map 的输出格式一致）。
    glGenTextures(1, &scene_tex_);
    glBindTexture(GL_TEXTURE_2D, scene_tex_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    // 逐像素 1:1 采样（uv 落在 texel 中心）⇒ NEAREST 就够，且避免任何跨像素混合
    // 把"坏点判据"本身变成模糊值。
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    glGenFramebuffers(1, &scene_fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, scene_fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, scene_tex_, 0);
    // 显式置单个绘制缓冲：本 FBO 只写 attachment0（避免继承上一 FBO 的 MRT 状态）。
    const GLenum draw_buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &draw_buf);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    CHECK_EQ(status, GL_FRAMEBUFFER_COMPLETE)
        << "OutlierLut target FBO incomplete, status=" << status
        << " (" << w << "x" << h << ")";
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    tex_w_ = w;
    tex_h_ = h;
}

void OutlierLutRenderer::Apply(float mad_k, float luma_floor, float strength,
                               int w, int h,
                               unsigned int target_fbo, int vp_x, int vp_y) {
    CHECK(initialized_) << "OutlierLutRenderer::Apply 需先 Init";
    CHECK(scene_tex_ != 0) << "OutlierLutRenderer::Apply 需先 EnsureSceneFBO";
    CHECK_GT(w, 0);
    CHECK_GT(h, 0);
    CHECK(target_fbo != 0);
    CHECK_GT(mad_k, 0.0f) << "mad_k 必须 > 0（0 ⇒ 全图被判离群）";
    CHECK_GE(luma_floor, 0.0f);
    CHECK_GE(strength, 0.0f);
    CHECK_LE(strength, 1.0f);

    // 本 pass 是全屏三角形，不需要深度/剔除/混合（要写精确值）。
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDepthMask(GL_FALSE);

    glBindFramebuffer(GL_FRAMEBUFFER, target_fbo);
    glViewport(vp_x, vp_y, w, h);
    glUseProgram(prog_);
    // 用 glUniform4f（逐分量）而非 glUniform4fv：MinGW 的 GL loader 未提供 glUniform4fv。
    glUniform4f(shader_mgr_->GetUniform(prog_, "uRtMetrics"),
                1.0f / static_cast<float>(w),
                1.0f / static_cast<float>(h),
                static_cast<float>(w),
                static_cast<float>(h));
    glUniform1f(shader_mgr_->GetUniform(prog_, "uMadK"), mad_k);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uLumaFloor"), luma_floor);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uStrength"), strength);

    glActiveTexture(GL_TEXTURE0 + kTexUnitColor);
    glBindTexture(GL_TEXTURE_2D, scene_tex_);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uColorTex"), kTexUnitColor);

    glActiveTexture(GL_TEXTURE0 + kTexUnitLut);
    glBindTexture(GL_TEXTURE_2D, lut_tex_);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uLutTex"), kTexUnitLut);

    glDrawArrays(GL_TRIANGLES, 0, 3);

    // 收尾：只清本 pass 自己的局部绑定，不动 enable 位（调用方用 glPushAttrib 包裹）。
    glActiveTexture(GL_TEXTURE0 + kTexUnitLut);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0 + kTexUnitColor);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glUseProgram(0);
    glDepthMask(GL_TRUE);
}

}  // namespace jpov
