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
    if (prev_blend != 0) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    if (prev_depth != 0) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    if (prev_cull != 0) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
}

}  // namespace jpov
