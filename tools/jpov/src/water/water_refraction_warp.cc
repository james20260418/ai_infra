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
uniform sampler2D uBgDepth;  // 背景场景深度（R32F，1.0 = 背景/远平面）
uniform sampler2D uRefr;     // 水皮 att4（RGBA16F）：xy = **像素偏移**；z = 有效（1/0）
uniform sampler2D uWarpMask; // 参与扭曲的 mask（R16F）：1 = 有资格
uniform vec2 uViewport;      // 3D FBO 尺寸（像素偏移 → uv）
// 抗折叠：0 = 关；1 = 按位移场的 Jacobian 行列式逐像素限幅（算法见
// water_refraction_nofold.h，这里与它同源）；2 = 简单版：位移梯度上限（≤0.7 px/px）。
uniform int uNoFold;
uniform float uNoFoldMinDet;   // 抗折叠阈值（Jacobian 行列式下限；0.05 = 压到 5%）
// 跨轮廓淡出：源像素背景深度与命中点背景深度差太多 ⇒ 这次采样跨过了另一个表面
// （同一物体被搬走一份 = 分身）。把位移平滑降到 0，让画面被拉伸而不是复制。
uniform int uSeamFade;
layout(location = 0) out vec4 oColor;
layout(location = 1) out float oDepth;

void main() {
    vec2 uv = vTexCoord;
    vec4 refr = texture(uRefr, uv);
    vec2 off = (refr.z > 0.5) ? refr.xy : vec2(0.0);
    if (uNoFold != 0) {
        // dFdx/dFdy 是「每像素」的变化量，与偏移同为像素单位 ⇒ 直接就是 J = I + ∇d 的 ∇d。
        vec2 gx = dFdx(off);
        vec2 gy = dFdy(off);
        float s = 1.0;
        if (uNoFold == 1) {
            float a = gx.x;
            float b = gy.x;
            float c = gx.y;
            float d = gy.y;
            float tr = a + d;
            float det = a * d - b * c;
            float kMinDet = clamp(uNoFoldMinDet, 1.0e-3, 0.999);
            float cc = 1.0 - kMinDet;
            if (abs(det) < 1.0e-6) {
                s = (tr < 0.0) ? clamp(-cc / tr, 0.0, 1.0) : 1.0;
            } else {
                float disc = tr * tr - 4.0 * det * cc;
                if (disc >= 0.0) {
                    float sq = sqrt(disc);
                    float r1 = (-tr - sq) / (2.0 * det);
                    float r2 = (-tr + sq) / (2.0 * det);
                    float lo = min(r1, r2);
                    float hi = max(r1, r2);
                    s = (lo > 0.0) ? lo : ((hi > 0.0) ? hi : 1.0);
                    s = clamp(s, 0.0, 1.0);
                }
            }
        } else {
            float m = max(max(abs(gx.x), abs(gx.y)), max(abs(gy.x), abs(gy.y)));
            s = (m > 1.0e-6) ? clamp(0.7 / m, 0.0, 1.0) : 1.0;
        }
        off *= s;
    }
    if (uSeamFade != 0 && refr.z > 0.5) {
        float z_src = texture(uBgDepth, uv).r;
        float z_hit = texture(uBgDepth, clamp(uv + off / uViewport, vec2(0.0), vec2(1.0))).r;
        // 天空（1.0）与任何深度都算「跨轮廓」；两者都在前景时按相对差判。
        float rel = 1.0;
        if (z_src < 0.999999 && z_hit < 0.999999) {
            rel = abs(z_hit - z_src) / max(min(z_src, z_hit), 1.0e-4);
        }
        off *= 1.0 - smoothstep(0.05, 0.30, rel);
    }
    vec2 bg_uv = uv;
    if (refr.z > 0.5) {
        // 越界直接 clamp 回屏幕（Danis 2026-12-08：第一版不管连续性/过渡）。
        vec2 target = clamp(uv + off / uViewport, vec2(0.0), vec2(1.0));
        // 资格必须两处同时成立（保守优先）：
        //   ① 源像素：有水皮，且水皮严格在实心背景之前；
        //   ② 命中像素：同样有资格 —— 否则采到的不是「水下实心」（天空/水上物体）。
        float gate = texture(uWarpMask, uv).r * texture(uWarpMask, target).r;
        bg_uv = (gate > 0.0) ? target : uv;
    }
    oColor = vec4(texture(uBgColor, bg_uv).rgb, texture(uBgColor, uv).a);
    // 深度跟着同一 uv 走：合成器的 T/S 闭合积分用的是它。
    oDepth = texture(uBgDepth, bg_uv).r;
}
)glsl";

}  // namespace

WaterRefractionWarp::~WaterRefractionWarp() = default;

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
                               int h, int no_fold, float no_fold_min_det, int seam_fade) {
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
    glUniform1i(shader_mgr_->GetUniform(prog_, "uNoFold"), no_fold);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uNoFoldMinDet"), no_fold_min_det);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uSeamFade"), seam_fade);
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
