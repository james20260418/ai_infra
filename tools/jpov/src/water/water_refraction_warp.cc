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
// ── 位移场的三个「保观感」开关（都不影响正确性，只影响重影/撕裂）──
// 偏移由逐像素法线算出，相邻像素的偏移在波峰/物体轮廓附近会突然差很多，采样点
// 就会「折叠」：同一个背景点被两个相邻像素各采一次 ⇒ 画面出现重影/撕裂。
// 下面三个各管一种成因，可单独开，评估谁在起作用：
//   ① 高斯平滑：把偏移场的梯度压平（σ 越大越平）。
//   ② 硬限幅：把本像素位移夹进「每个有效 4 邻的 [nb−uMaxGapPx, nb+uMaxGapPx]」。
//   ③ 跨轮廓淡出：沿位移方向检测深度断裂（另一张表面），把位移截断在断裂之前。
uniform float uGaussSigmaPx;   // ① 高斯平滑 σ（像素）；0 = 关
uniform float uMaxGapPx;       // ② 相邻像素位移差上限（像素）；0 = 关
uniform int   uSeamFade;       // ③ 跨轮廓淡出；0 = 关
uniform float uNear;           // ③ 用的深度映射参数
uniform float uFar;
uniform float uFocalPx;        // = 0.5·视口高 / tan(fovY/2)
layout(location = 0) out vec4 oColor;
layout(location = 1) out float oDepth;

// ── mask 纹素遍历（严格 texel DDA）────────────────────────────────────────
// 采样点必须落在「参与扭曲」的 mask 纹素内，否则会采到水面之外的表面（天空、
// 水上物体），把别的东西拖进水里。规则：
//   · 「源像素 → 位移目标」是屏幕空间的一条射线，与 mask 纹素的 box 边界逐格
//     求交（Amanatides–Woo）；第一次进入非 mask 纹素的位置就是「不越界的最大
//     长度」，直接取它；
//   · 取色只从 mask 纹素取：4 个双线性 tap 里非 mask 的 tap 连颜色都不取，权重
//     丢掉后重新归一化；全无效时退回最后一个 mask 纹素的 texelFetch。
const int kMaxDdaSteps = 128;   // 防御性上限（实测位移 |off| ≤ 27 px）；触顶保守截断
const float kBoundaryEpsPx = 0.01;  // 最大长度可能正好落在纹素边界上：采样点回退 0.01 px，
                                    // 避开 floor 落到越界侧

bool MaskTexel(ivec2 c, ivec2 size) {
    if (c.x < 0 || c.y < 0 || c.x >= size.x || c.y >= size.y) {
        return false;          // 出屏 = 非 mask（与"越界"同一种处理）
    }
    return texelFetch(uWarpMask, c, 0).r > 0.5;
}

// 从 uv 沿 off_px（屏幕像素）走到「第一次 touch 非 mask 纹素」为止。
// 返回 [0, |off|]：不越界的最大像素长度。last_cell 输出最后停留的 mask 纹素。
// Pre-condition: mask 纹理与视口同尺寸（warp 的 mask FBO 按视口建）。
float MaxSafeOffsetPx(vec2 uv, vec2 off_px, out ivec2 last_cell) {
    ivec2 size = textureSize(uWarpMask, 0);
    float len = length(off_px);
    vec2 p0 = uv * vec2(size);        // 纹素坐标：纹素 (i,j) 覆盖 [i,i+1)
    ivec2 cell = ivec2(floor(p0));
    last_cell = cell;
    if (len < 1.0e-3) {
        return 0.0;
    }
    if (!MaskTexel(cell, size)) {
        return 0.0;                   // 源像素自己不在 mask：不扭曲
    }
    vec2 dir = off_px / len;
    ivec2 step = ivec2(dir.x > 0.0 ? 1 : -1, dir.y > 0.0 ? 1 : -1);
    // 到两条轴下一根网格线的距离，以及跨一整个纹素的步长。
    vec2 t_max;
    t_max.x = (dir.x > 0.0)   ? (float(cell.x + 1) - p0.x) / dir.x
            : (dir.x < 0.0)   ? (p0.x - float(cell.x)) / -dir.x
                              : 1.0e30;
    t_max.y = (dir.y > 0.0)   ? (float(cell.y + 1) - p0.y) / dir.y
            : (dir.y < 0.0)   ? (p0.y - float(cell.y)) / -dir.y
                              : 1.0e30;
    vec2 t_delta = vec2((dir.x != 0.0) ? abs(1.0 / dir.x) : 1.0e30,
                        (dir.y != 0.0) ? abs(1.0 / dir.y) : 1.0e30);
    float t = 0.0;
    for (int i = 0; i < kMaxDdaSteps; ++i) {
        float tn = min(t_max.x, t_max.y);   // 下一根纹素边界的距离
        if (tn >= len) {
            return len;                     // 整段都还在当前（mask）纹素里
        }
        t = tn;
        if (t_max.x < t_max.y) {
            cell.x += step.x;
            t_max.x += t_delta.x;
        } else {
            cell.y += step.y;
            t_max.y += t_delta.y;
        }
        if (!MaskTexel(cell, size)) {
            return t;                       // 第一次 touch 非 mask：最大长度就是这条边界
        }
        last_cell = cell;
    }
    return t;      // 触顶：保守停在已走到的位置（不回退到 0，也不越过已知边界）
}

// ── 位移场平滑 ────────────────────────────────────────────────────────────
// uRefr 是 LINEAR 采样的 RGBA16F（xy = 像素偏移，z = 有效位）⇒ 纹素内天然插值。
// 这里沿 4 个轴在 ±σ、±2σ 处取邻居，只对「有效」的邻居计权（无效邻居不把场拉向 0；
// 收边由后面的 DDA 负责）。
vec2 OffsetAt(vec2 uv, out float valid) {
    vec4 r = texture(uRefr, uv);
    valid = (r.z > 0.5) ? 1.0 : 0.0;
    return r.xy;
}

vec2 SmoothOffset(vec2 uv, vec2 off0) {
    vec2 d = 1.0 / uViewport;
    float sg = max(uGaussSigmaPx, 0.5);   // 亚像素 σ 会退化成「只取自己」，没有意义
    float w1 = exp(-0.5);                 // r = 1σ
    float w2 = exp(-2.0);                 // r = 2σ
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

// ── 硬限幅 ────────────────────────────────────────────────────────────────
// 把本像素位移夹进「每个有效 4 邻的 [nb − gap, nb + gap]」的交集里：单趟局部的
// Lipschitz 限制，保证相邻像素的采样点不会一步跳开。交集为空（位移场在这里本来
// 就断开）时不限制，交给后面的 DDA 截断 —— GLSL 的 clamp 在 lo > hi 时未定义。
vec2 ClampOffset(vec2 uv, vec2 off0) {
    vec2 d = 1.0 / uViewport;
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
            lo = max(lo, o - uMaxGapPx);
            hi = min(hi, o + uMaxGapPx);
            n += 1.0;
        }
    }
    if (n < 1.0 || lo.x > hi.x || lo.y > hi.y) {
        return off0;   // 邻域没有有效位移 / 交集为空 ⇒ 不限制
    }
    return clamp(off0, lo, hi);
}

// ── 跨轮廓淡出 ────────────────────────────────────────────────────────────
// 「重影」= 一个背景点被多个像素引用。要求采样点必须是源像素所在的那张表面，
// 所以位移不能跨过另一张表面：判据是同一段位移上 1/z_view 的斜率 ——
// 1/z 对平面在屏幕空间是仿射的（每像素变化量是常数，与视角/距离/场景尺度无关），
// 跨过轮廓时某一步的斜率会成为离群值，第一次离群就是边界位置。
// 找到边界后按像素距离线性衰减：s = clamp((d_edge−1)/|off|, 0, 1)，off *= s。
// （斜率为 1 ≤ 1 px/px，位移场不会被这个衰减自己搞出新的折叠。）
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

// 只从 mask 纹素取颜色/深度：双线性的 4 个 tap 里，非 mask 的 tap **不取色**，
// 权重丢弃并重新归一化（等价于把该 tap 的贡献从插值里剔除）。
// fallback_cell：4 个 tap 全部无效时（采样点贴在越界侧）退回的最后一个 mask 纹素。
vec4 SampleMaskedColorDepth(vec2 pos_px, ivec2 fallback_cell) {
    ivec2 size = textureSize(uWarpMask, 0);
    vec2 s = pos_px - 0.5;          // 纹素中心在 i+0.5
    vec2 fl = floor(s);
    ivec2 base = ivec2(fl);
    vec2 f = s - fl;
    float w[4] = float[4]((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y),
                          (1.0 - f.x) * f.y, f.x * f.y);
    ivec2 o[4] = ivec2[4](ivec2(0, 0), ivec2(1, 0), ivec2(0, 1), ivec2(1, 1));
    // 先取 4 个 mask tap 判定资格（内点占绝大多数）。
    ivec2 tap[4];
    bool ok[4];
    for (int i = 0; i < 4; ++i) {
        tap[i] = base + o[i];
        ok[i] = MaskTexel(tap[i], size);
    }
    // 快路径：4 tap 全在 mask 内 ⇒ 颜色用一次双线性（与逐 tap 加权和等价，省 3 次
    // color fetch）；深度仍逐 tap（深度纹理是 NEAREST，双线性会改变语义）。
    if (ok[0] && ok[1] && ok[2] && ok[3]) {
        vec3 rgb = texture(uBgColor, pos_px / vec2(size)).rgb;
        float z = texelFetch(uBgDepth, tap[0], 0).r * w[0] +
                  texelFetch(uBgDepth, tap[1], 0).r * w[1] +
                  texelFetch(uBgDepth, tap[2], 0).r * w[2] +
                  texelFetch(uBgDepth, tap[3], 0).r * w[3];
        return vec4(rgb, z);        // 4 个权重之和 = 1
    }
    vec3 rgb = vec3(0.0);
    float z = 0.0;
    float wsum = 0.0;
    for (int i = 0; i < 4; ++i) {
        if (w[i] <= 0.0 || !ok[i]) {
            continue;               // 非 mask tap：连颜色都不访问
        }
        rgb += texelFetch(uBgColor, tap[i], 0).rgb * w[i];
        z += texelFetch(uBgDepth, tap[i], 0).r * w[i];
        wsum += w[i];
    }
    if (wsum <= 1.0e-5) {
        return vec4(texelFetch(uBgColor, fallback_cell, 0).rgb,
                    texelFetch(uBgDepth, fallback_cell, 0).r);
    }
    return vec4(rgb / wsum, z / wsum);
}

void main() {
    vec2 uv = vTexCoord;
    vec4 refr = texture(uRefr, uv);
    vec2 off = (refr.z > 0.5) ? refr.xy : vec2(0.0);
    if (refr.z > 0.5) {
        if (uGaussSigmaPx > 0.0) {
            off = SmoothOffset(uv, off);
        }
        if (uMaxGapPx > 0.0) {
            off = ClampOffset(uv, off);
        }
        if (uSeamFade != 0 && dot(off, off) > 0.0) {
            float len = length(off);
            float d_edge = SeamEdgeDistancePx(uv, off,
                                              InvViewDepth(texture(uBgDepth, uv).r));
            off *= clamp((d_edge - 1.0) / len, 0.0, 1.0);   // 留 1 px 给轮廓混色
        }
    }

    // 默认：本像素原样（不扭曲）。
    vec3 color = texture(uBgColor, uv).rgb;
    float depth = texture(uBgDepth, uv).r;

    if (refr.z > 0.5 && dot(off, off) > 0.0) {
        ivec2 last_cell;
        float len = length(off);
        float t_limit = MaxSafeOffsetPx(uv, off, last_cell);
        // 采样点再回退 kBoundaryEpsPx：最大长度可能正好落在纹素边界上，floor
        // 会落到越界侧的纹素（双线性 tap 判定也会变）。回退量远小于 1 px。
        float t_sample = max(0.0, t_limit - kBoundaryEpsPx);
        if (t_sample > 1.0e-3) {
            vec2 pos_px = uv * uViewport + off * (t_sample / len);
            vec4 cd = SampleMaskedColorDepth(pos_px, last_cell);
            color = cd.rgb;
            depth = cd.a;
        }
    }
    // alpha 不属于本趟要改的量（本趟只改 rgb 与深度），沿用源像素。
    oColor = vec4(color, texture(uBgColor, uv).a);
    // 深度跟着同一个安全采样点走：合成器的 T/S 闭合积分用的是它。
    oDepth = depth;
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
                               int h, const WarpOptions& opt) {
    CHECK(shader_mgr_ != nullptr) << "WaterRefractionWarp::Init 未调用";
    CHECK_NE(bg_color_tex, 0u);
    CHECK_NE(bg_depth_tex, 0u);
    CHECK_NE(refr_tex, 0u);
    CHECK_NE(warp_mask_tex, 0u);
    CHECK_GT(w, 0);
    CHECK_GT(h, 0);
    CHECK_GE(opt.gauss_sigma_px, 0.0f);
    CHECK_GE(opt.max_gap_px, 0.0f);
    if (opt.seam_fade) {
        // 跨轮廓淡出的判据要用深度映射（1/z 的斜率与焦距归一化）。
        CHECK_GT(opt.focal_px, 0.0f) << "seam_fade 需要 focal_px > 0";
        CHECK_GT(opt.near_plane, 0.0f);
        CHECK_GT(opt.far_plane, opt.near_plane);
    }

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
    glUniform1f(shader_mgr_->GetUniform(prog_, "uGaussSigmaPx"), opt.gauss_sigma_px);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uMaxGapPx"), opt.max_gap_px);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uSeamFade"), opt.seam_fade ? 1 : 0);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uNear"), opt.near_plane);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uFar"), opt.far_plane);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uFocalPx"), opt.focal_px);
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
