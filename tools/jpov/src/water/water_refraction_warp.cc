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
uniform sampler2D uBgColor;  // 拷出来的背景 HDR（opaque + 实心 SSR）
uniform sampler2D uBgDepth;  // 背景场景深度（R32F，1.0 = 背景）
uniform sampler2D uRefr;     // 水皮 att4（RG16F）：(u,v)；x < 0 = 无效
uniform sampler2D uWarpMask; // 参与扭曲的 mask（R16F）：1 = 有资格
uniform vec2  uViewport;
uniform float uJitterPx;     // 调试：采样时的随机像素扰动（0 = 关）
layout(location = 0) out vec4 oColor;
layout(location = 1) out float oDepth;

float Hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

void main() {
    vec2 uv = vTexCoord;
    vec2 r = texture(uRefr, uv).rg;
    // 资格（两处必须同时成立，保守优先）：
    //   ① 源像素：有水皮，且水皮严格在实心背景之前；
    //   ② 命中像素：同样有资格 —— 否则采到的不是「水下实心」（天空/水上物体）。
    // mask 在图里需要读水皮本趟的 WBO 输出，只能在合成链路里算（warp_mask pass）。
    float gate = (r.x >= 0.0)
                     ? (texture(uWarpMask, uv).r * texture(uWarpMask, r).r)
                     : 0.0;
    vec2 bg_uv = mix(uv, r, gate);
    if (gate > 0.0 && uJitterPx > 0.0) {
        // 调试抖动只加在采样上；偏移图本身仍是连续场。图像边 48 px 归零。
        vec2 edgev = min(uv, vec2(1.0) - uv) * uViewport;
        float fade = smoothstep(0.0, 48.0, min(edgev.x, edgev.y));
        vec2 j = vec2(Hash12(gl_FragCoord.xy), Hash12(gl_FragCoord.xy + 19.19)) - 0.5;
        bg_uv += (2.0 * j * uJitterPx * fade) / uViewport;
    }
    vec3 rgb = texture(uBgColor, bg_uv).rgb;
    // alpha 保持本像素（老合成器的 dst alpha 语义不变）。
    oColor = vec4(rgb, texture(uBgColor, uv).a);
    // 深度也必须跟着同一 uv 走：合成器的 T/S 闭合积分用的是它。
    oDepth = texture(uBgDepth, bg_uv).r;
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

void WaterRefractionWarp::Draw(unsigned int bg_color_tex, unsigned int bg_depth_tex,
                              unsigned int refr_tex, unsigned int warp_mask_tex, int w,
                              int h, float jitter_px) {
    CHECK(shader_mgr_ != nullptr) << "WaterRefractionWarp::Init 未调用";
    CHECK_NE(bg_color_tex, 0u);
    CHECK_NE(bg_depth_tex, 0u);
    CHECK_NE(refr_tex, 0u);
    CHECK_NE(warp_mask_tex, 0u);
    CHECK_GT(w, 0);
    CHECK_GT(h, 0);

    const GLboolean prev_blend = glIsEnabled(GL_BLEND);
    const GLboolean prev_depth = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean prev_cull = glIsEnabled(GL_CULL_FACE);
    GLint prev_active = GL_TEXTURE0;
    GLint prev_bind0 = 0;
    GLint prev_bind1 = 0;
    GLint prev_bind2 = 0;
    GLint prev_bind3 = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind0);
    glActiveTexture(GL_TEXTURE1);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind1);
    glActiveTexture(GL_TEXTURE2);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind2);
    glActiveTexture(GL_TEXTURE3);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind3);
    glActiveTexture(static_cast<GLenum>(prev_active));

    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glUseProgram(prog_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, bg_color_tex);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uBgColor"), 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, bg_depth_tex);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uBgDepth"), 1);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, refr_tex);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uRefr"), 2);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, warp_mask_tex);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uWarpMask"), 3);
    glUniform2f(shader_mgr_->GetUniform(prog_, "uViewport"),
                static_cast<float>(w), static_cast<float>(h));
    glUniform1f(shader_mgr_->GetUniform(prog_, "uJitterPx"), jitter_px);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glUseProgram(0);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind0));
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind1));
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind2));
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind3));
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
