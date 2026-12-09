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
// 保连续（位移场的空间平滑）：0 = 关；1 = 高斯；2 = 硬限幅（相邻像素差 ≤ uMaxGapPx）。
// 目的：位移场是「屏幕像素 → 背景采样点」的映射，相邻像素的位移差太大 ⇒ 采样点跳变
// ⇒ 撕裂/折叠型重影。两种做法：
//   · 高斯：对位移场做 1 像素步长的加权平均（σ = uGaussSigmaPx，越大越平）；
//   · 硬限幅：把本像素位移拉回「4 邻均值 ± uMaxGapPx」内（单趟局部 Lipschitz 限制）。
uniform int uSmoothMode;
uniform float uGaussSigmaPx;   // 高斯 σ（像素）
uniform float uMaxGapPx;       // 硬限幅：相邻像素位移差上限（像素）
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


// ── 位移场采样 / 保连续 ────────────────────────────────────────────────────
// uRefr 是 LINEAR 采样的 RGBA16F（xy = 像素偏移，z = 有效位）⇒ 纹素内天然插值。
// 保连续沿 1/2 像素步长取邻域，全部只对「有效」的邻居计权（无效邻居不把场拉向 0；
// 边界处的收边由跨轮廓淡出负责）。
vec2 OffsetAt(vec2 uv, out float valid) {
    vec4 r = texture(uRefr, uv);
    valid = (r.z > 0.5) ? 1.0 : 0.0;
    return r.xy;
}

vec2 SmoothOffset(vec2 uv, vec2 off0) {
    vec2 d = 1.0 / uViewport;
    if (uSmoothMode == 1) {
        // 高斯：4 轴 × 两圈（半径 = σ 与 2σ），权重 exp(-r²/2σ²)。
        // 半径随 σ 缩放 ⇒ 这根旋钮真的改变平滑尺度（不是只改权重）。
        float sg = max(uGaussSigmaPx, 0.5);
        float w1 = exp(-0.5);   // r = 1σ
        float w2 = exp(-2.0);   // r = 2σ
        float wsum = 1.0;
        vec2 acc = off0;
        for (int i = 0; i < 4; ++i) {
            vec2 dir = (i == 0) ? vec2(1.0, 0.0)
                     : (i == 1) ? vec2(-1.0, 0.0)
                     : (i == 2) ? vec2(0.0, 1.0) : vec2(0.0, -1.0);
            float v1;
            acc += OffsetAt(uv + dir * (d * sg), v1) * (w1 * v1);
            wsum += w1 * v1;
            float v2;
            acc += OffsetAt(uv + dir * (d * 2.0 * sg), v2) * (w2 * v2);
            wsum += w2 * v2;
        }
        return acc / max(wsum, 1.0e-4);
    }
    // 硬限幅（单趟局部 Lipschitz 限制）：把本像素位移夹进「每个有效 4 邻的
    // [nb_i − gap, nb_i + gap]」的交集里。gap 单位是像素。
    float gap = max(uMaxGapPx, 0.0);
    vec2 lo = vec2(-1.0e9);
    vec2 hi = vec2(1.0e9);
    float n = 0.0;
    for (int i = 0; i < 4; ++i) {
        vec2 dir = (i == 0) ? vec2(1.0, 0.0)
                 : (i == 1) ? vec2(-1.0, 0.0)
                 : (i == 2) ? vec2(0.0, 1.0) : vec2(0.0, -1.0);
        float v;
        vec2 o = OffsetAt(uv + dir * d, v);
        if (v > 0.5) {
            lo = max(lo, o - gap);
            hi = min(hi, o + gap);
            n += 1.0;
        }
    }
    if (n < 1.0) {
        return off0;   // 邻域没有有效位移 ⇒ 不限制（免得把边界凭空拉向 0）
    }
    return clamp(off0, lo, hi);
}

void main() {
    vec2 uv = vTexCoord;
    vec4 refr = texture(uRefr, uv);
    vec2 off = (refr.z > 0.5) ? refr.xy : vec2(0.0);
    if (uSmoothMode != 0 && refr.z > 0.5) {
        off = SmoothOffset(uv, off);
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
                               int h, int smooth_mode, float gauss_sigma_px,
                               float max_gap_px, int seam_fade, float near_plane,
                               float far_plane, float focal_px) {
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
    glUniform1i(shader_mgr_->GetUniform(prog_, "uSmoothMode"), smooth_mode);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uGaussSigmaPx"), gauss_sigma_px);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uMaxGapPx"), max_gap_px);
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
