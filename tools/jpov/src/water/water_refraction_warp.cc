// JPOV WaterRefractionWarp 实现。见 water_refraction_warp.h。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/water/water_refraction_warp.h"

#include <GL/gl.h>
#include <GL/glext.h>

#ifdef _WIN32
#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include "third_party/gl_loader-mingw/gl_loader.h"
#endif

#include <glog/logging.h>

#include "tools/jpov/src/fog/fog_shader.h"   // kFogVs（全屏三角形 + vTexCoord）

namespace jpov {

namespace {

constexpr const char* kFsWarp = R"glsl(
#version 330 core
in vec2 vTexCoord;
uniform sampler2D uBg;     // 拷出来的背景 HDR（opaque + 实心 SSR）
uniform sampler2D uRefr;   // 水皮 att4（RG16F）：(u,v)；x < 0 = 无效
out vec4 oColor;

void main() {
    vec2 uv = vTexCoord;
    vec2 r = texture(uRefr, uv).rg;
    vec2 bg_uv = (r.x >= 0.0) ? r : uv;
    vec3 rgb = texture(uBg, bg_uv).rgb;
    // alpha 保持本像素（老合成器的 dst alpha 语义不变）。
    oColor = vec4(rgb, texture(uBg, uv).a);
}
)glsl";

}  // namespace

WaterRefractionWarp::~WaterRefractionWarp() {
    // GL 资源由 Finalize 释放（析构不碰 GL）。
}

void WaterRefractionWarp::Init(ShaderManager* shader_mgr) {
    CHECK(shader_mgr != nullptr);
    shader_mgr_ = shader_mgr;
    prog_ = shader_mgr_->GetOrCreate("water_refraction_warp", {kFogVs, kFsWarp});
}

void WaterRefractionWarp::Finalize() {
    shader_mgr_ = nullptr;
    prog_ = 0;
}

void WaterRefractionWarp::Draw(unsigned int bg_tex, unsigned int refr_tex, int w, int h) {
    CHECK(shader_mgr_ != nullptr) << "WaterRefractionWarp::Init 未调用";
    CHECK_NE(bg_tex, 0u);
    CHECK_NE(refr_tex, 0u);
    CHECK_GT(w, 0);
    CHECK_GT(h, 0);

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
    glActiveTexture(static_cast<GLenum>(prev_active));

    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glUseProgram(prog_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, bg_tex);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uBg"), 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, refr_tex);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uRefr"), 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glUseProgram(0);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind0));
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind1));
    glActiveTexture(static_cast<GLenum>(prev_active));
    if (prev_blend != 0) {
        glEnable(GL_BLEND);
    } else {
        glDisable(GL_BLEND);
    }
    if (prev_depth != 0) {
        glEnable(GL_DEPTH_TEST);
    } else {
        glDisable(GL_DEPTH_TEST);
    }
    if (prev_cull != 0) {
        glEnable(GL_CULL_FACE);
    } else {
        glDisable(GL_CULL_FACE);
    }
}

}  // namespace jpov
