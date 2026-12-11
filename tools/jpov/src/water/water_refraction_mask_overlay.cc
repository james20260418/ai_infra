// JPOV WaterRefractionMaskOverlay 实现。见 water_refraction_mask_overlay.h。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/water/water_refraction_mask_overlay.h"

#include <GL/gl.h>
#include <GL/glext.h>

#ifdef _WIN32
#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include "third_party/gl_loader-mingw/gl_loader.h"
#endif

#include <glog/logging.h>

#include "tools/jpov/src/fog/fog_shader.h"   // kFogVs

namespace jpov {

namespace {

constexpr const char* kFsMask = R"glsl(
#version 330 core
in vec2 vTexCoord;
uniform sampler2D uMask;
out vec4 oColor;

void main() {
    float m = clamp(texture(uMask, vTexCoord).r, 0.0, 1.0);
    if (m <= 0.0) {
        discard;
    }
    oColor = vec4(1.0, 0.80, 0.05, 0.55 * m);
}
)glsl";

constexpr const char* kFsBgMask = R"glsl(
#version 330 core
in vec2 vTexCoord;
uniform sampler2D uBg;    // warp 之前的原始背景（HDR，线性）
uniform sampler2D uMask;  // 水面 mask（R16F）
uniform int uMode;        // 1 = 只留 mask 内；2 = 扣掉 mask 内；3 = 全背景
out vec4 oColor;

void main() {
    vec3 c = texture(uBg, vTexCoord).rgb;
    float m = texture(uMask, vTexCoord).r;
    bool in_mask = m > 0.5;
    if (uMode == 1 && !in_mask) {
        c = vec3(0.0);
    } else if (uMode == 2 && in_mask) {
        c = vec3(0.0);
    }
    oColor = vec4(c, 1.0);
}
)glsl";

}  // namespace

WaterRefractionMaskOverlay::~WaterRefractionMaskOverlay() = default;

void WaterRefractionMaskOverlay::Init(ShaderManager* shader_mgr) {
    CHECK(shader_mgr != nullptr);
    shader_mgr_ = shader_mgr;
    prog_ = shader_mgr_->GetOrCreate("water_refraction_mask_overlay", {kFogVs, kFsMask});
}

void WaterRefractionMaskOverlay::Finalize() {
    shader_mgr_ = nullptr;
    prog_ = 0;
}

void WaterRefractionMaskOverlay::Draw(unsigned int mask_tex, int w, int h) {
    CHECK(shader_mgr_ != nullptr) << "WaterRefractionMaskOverlay::Init 未调用";
    CHECK_NE(mask_tex, 0u);
    CHECK_GT(w, 0);
    CHECK_GT(h, 0);

    const GLboolean prev_blend = glIsEnabled(GL_BLEND);
    const GLboolean prev_depth = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean prev_cull = glIsEnabled(GL_CULL_FACE);
    GLint prev_active = GL_TEXTURE0;
    GLint prev_bind = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind);

    // blend func 也要保存/恢复：后面的 OIT / 合成趟用的是别的方程（ONE/ONE 等），
    // 只恢复 enable 位不改 func 会污染后续 pass（P8 review 2026-12-11 修）。
    // ⚠️ 不用 glBlendFuncSeparate / GL_BLEND_SRC_RGB：MinGW 的 gl_loader 没有它们
    //（仓库既有约定，见 fog_composite_renderer.h）。这里只用 glBlendFunc 的
    // GL_BLEND_SRC / GL_BLEND_DST（GL 1.0，跨平台）。
    GLint prev_src = GL_ONE;
    GLint prev_dst = GL_ZERO;
    glGetIntegerv(GL_BLEND_SRC, &prev_src);
    glGetIntegerv(GL_BLEND_DST, &prev_dst);

    glViewport(0, 0, w, h);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glUseProgram(prog_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, mask_tex);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uMask"), 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glUseProgram(0);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind));
    glActiveTexture(static_cast<GLenum>(prev_active));
    glBlendFunc(static_cast<GLenum>(prev_src), static_cast<GLenum>(prev_dst));
    if (prev_blend != 0) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    if (prev_depth != 0) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    if (prev_cull != 0) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
}

void WaterRefractionMaskOverlay::DrawBgMask(unsigned int bg_tex,
                                            unsigned int mask_tex, int w, int h,
                                            int mode) {
    CHECK(shader_mgr_ != nullptr) << "WaterRefractionMaskOverlay::Init 未调用";
    CHECK_NE(bg_tex, 0u);
    CHECK_NE(mask_tex, 0u);
    CHECK_GT(w, 0);
    CHECK_GT(h, 0);
    CHECK(mode >= 1 && mode <= 3) << "DrawBgMask: mode 必须是 1/2/3";

    // 同一份程序缓存里单独建一个 prog（与黄色叠加互不影响）。
    unsigned int prog = shader_mgr_->GetOrCreate(
        "water_refraction_bg_mask", {kFogVs, kFsBgMask});

    const GLboolean prev_blend = glIsEnabled(GL_BLEND);
    const GLboolean prev_depth = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean prev_cull = glIsEnabled(GL_CULL_FACE);
    GLint prev_active = GL_TEXTURE0;
    GLint prev_bind0 = 0;
    GLint prev_bind1 = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind0);
    glActiveTexture(GL_TEXTURE1);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind1);

    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);   // 直接覆盖整帧（不乘 alpha）
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glUseProgram(prog);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, bg_tex);
    glUniform1i(shader_mgr_->GetUniform(prog, "uBg"), 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, mask_tex);
    glUniform1i(shader_mgr_->GetUniform(prog, "uMask"), 1);
    glUniform1i(shader_mgr_->GetUniform(prog, "uMode"), mode);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glUseProgram(0);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind1));
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind0));
    glActiveTexture(static_cast<GLenum>(prev_active));
    if (prev_blend != 0) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    if (prev_depth != 0) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    if (prev_cull != 0) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
}

}  // namespace jpov
