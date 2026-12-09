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
// 跨轮廓淡出（防分身）：判据见 SeamEdgeDistancePx()。
uniform int uSeamFade;
uniform float uNear;
uniform float uFar;
uniform float uFocalPx;   // 图像平面焦距（像素）= 0.5*viewportY / tan(fovY/2)
layout(location = 0) out vec4 oColor;
layout(location = 1) out float oDepth;

// ── 跨轮廓淡出（防「分身」）────────────────────────────────────────────────
// 「分身」= 一个背景点被多个扭曲点引用。要求：物体最多变形、不能复制一份，
// 所以采样位移**不能跨过另一张表面**：命中点必须是源像素所在的那张表面。
//
// 判据只看**同一段位移上 1/z_view 的斜率**，没有任何「深度相对差」阈值：
//   · 1/z_view 对平面在屏幕空间是仿射的 ⇒ 同一表面上每像素的变化量是常数，
//     与视角、距离、near/far、场景尺度全都无关；
//     （相对差用的是窗口深度：近处 1 m 落差 ≈ 5%，20 m 处 1 m 落差 ≈ 0.005%
//      —— 这就是「5%~30%」只能对一个场景成立的根源。）
//   · 跨过轮廓时某一步的斜率是其余斜率的离群值 ⇒ 第一次离群就是边界位置。
//
// 然后**按像素距离线性衰减**：s = clamp((d_edge−1)/|off|, 0, 1)，off *= s。
//   · 单位是像素（与位移同口径）⇒ 与场景尺度无关；
//   · d_edge 用 1,2,3,4,6,… 的稀疏采样（近处 1 px 一档）+ 二分细化 ⇒ 边界位置连续；
//   · 斜率为 1 ≤ 1 px/px ⇒ 位移场不会被这个衰减自己搞出折叠（二次衰减的斜率是 2·t，
//     在衰减起点会 > 1 ⇒ 反而可能折出副本）。
const int kSeamTaps = 12;
const int kSeamBisect = 3;
const float kJumpRatio = 4.0;
// 采样距离（像素）：近处 1 px 一档（边界位置要连续），远处几何式放宽（省采样）。
const float kSeamTapPx[12] = float[12](1.0, 2.0, 3.0, 4.0, 6.0, 8.0,
                                       11.0, 14.0, 18.0, 24.0, 32.0, 44.0);

// 1/z_view 在窗口深度 z∈[0,1] 上是仿射的：w = (b+a) − 2a·z。
float InvViewDepth(float window_z) {
    float a = (uFar - uNear) / (2.0 * uFar * uNear);
    float b = (uFar + uNear) / (2.0 * uFar * uNear);
    return (b + a) - 2.0 * a * window_z;
}

// 沿 off_px 找「第一处跨轮廓」的像素距离；找不到返回 |off|。
float SeamEdgeDistancePx(vec2 uv, vec2 off_px, float w0) {
    float len = length(off_px);
    if (len < 1.5) {
        return len;   // 位移不到两个像素：没有可跨的轮廓
    }
    vec2 dir = off_px / len;
    float slope[kSeamTaps];
    float dist[kSeamTaps];
    float w_prev = w0;
    float d_prev = 0.0;
    int n = 0;
    for (int i = 0; i < kSeamTaps; ++i) {
        float d = min(kSeamTapPx[i], len);
        if (d <= d_prev + 1.0e-3) {
            break;
        }
        float wi = InvViewDepth(texture(uBgDepth, uv + dir * (d / uViewport)).r);
        slope[n] = abs(wi - w_prev) / (d - d_prev);
        dist[n] = d;
        ++n;
        w_prev = wi;
        d_prev = d;
        if (d >= len) {
            break;
        }
    }
    if (n == 0) {
        return len;
    }
    // 典型斜率 = 中位数（离群的那一步不会把它抬起来）。
    float sorted[kSeamTaps];
    for (int i = 0; i < n; ++i) {
        sorted[i] = slope[i];
    }
    for (int i = 1; i < n; ++i) {
        float v = sorted[i];
        int j = i - 1;
        while (j >= 0 && sorted[j] > v) {
            sorted[j + 1] = sorted[j];
            --j;
        }
        sorted[j + 1] = v;
    }
    float med = sorted[n / 2];
    float thr = kJumpRatio * max(med, w0 / uFocalPx);
    float edge = len;
    for (int i = 0; i < n; ++i) {
        if (slope[i] <= thr) {
            continue;
        }
        // 第一个离群步落在 [dist[i−1], dist[i]]：二分到亚像素。
        float lo = (i > 0) ? dist[i - 1] : 0.0;
        float hi = dist[i];
        float w_lo = (i > 0) ? InvViewDepth(texture(uBgDepth, uv + dir * (lo / uViewport)).r)
                             : w0;
        for (int k = 0; k < kSeamBisect; ++k) {
            float mid = 0.5 * (lo + hi);
            float w_mid = InvViewDepth(texture(uBgDepth, uv + dir * (mid / uViewport)).r);
            if (abs(w_mid - w_lo) / max(mid - lo, 1.0e-3) > thr) {
                hi = mid;
            } else {
                lo = mid;
                w_lo = w_mid;
            }
        }
        edge = lo;
        break;
    }
    return clamp(edge, 0.0, len);
}

// 水皮资格边界（mask 从 1 掉到 0）的像素距离；找不到返回 |off|。
float SeamMaskEdgePx(vec2 uv, vec2 off_px) {
    float len = length(off_px);
    if (len < 1.5) {
        return len;
    }
    vec2 dir = off_px / len;
    float d_prev = 0.0;
    for (int i = 0; i < kSeamTaps; ++i) {
        float d = min(kSeamTapPx[i], len);
        if (d <= d_prev + 1.0e-3) {
            break;
        }
        if (texture(uWarpMask, uv + dir * (d / uViewport)).r <= 0.5) {
            return d_prev;
        }
        d_prev = d;
        if (d >= len) {
            break;
        }
    }
    return len;
}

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
    if (uSeamFade != 0 && refr.z > 0.5 && dot(off, off) > 0.0) {
        float len = length(off);
        // 两道边界取近者：另一张表面（深度断裂）、水皮资格边界（mask 掉 0）。
        float d_edge = min(SeamEdgeDistancePx(uv, off,
                                             InvViewDepth(texture(uBgDepth, uv).r)),
                           SeamMaskEdgePx(uv, off));
        // 留 1 px：双线性采样贴着轮廓会两边混色。位移截断在轮廓前（线性）。
        off *= clamp((d_edge - 1.0) / len, 0.0, 1.0);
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
                               int h, int no_fold, float no_fold_min_det, int seam_fade,
                               float near_plane, float far_plane, float focal_px) {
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
    glUniform1f(shader_mgr_->GetUniform(prog_, "uNear"), near_plane);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uFar"), far_plane);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uFocalPx"), focal_px);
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
