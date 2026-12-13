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

#include <cstdlib>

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
uniform int uDebugMaskOut;   // 临时：输出「原始 target 是否出 mask / 出屏 / 安全比例」
uniform int uDebugOffset;    // 临时（2026-12-10）：把位移场写成 RGBA16F 供 CPU 读回
                             //   RGB = line search 之前的 off.xy、安全比例 t；A = 有效位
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

// ── 位移场采样 / 保连续 ────────────────────────────────────────────────────
// uRefr 是 LINEAR 采样的 RGBA16F（xy = 像素偏移，z = 有效位）⇒ 纹素内天然插值。
// 保连续沿 1/2 像素步长取邻域，全部只对「有效」的邻居计权（无效邻居不把场拉向 0；
// 边界处的收边由跨轮廓淡出负责）。
vec2 OffsetAt(vec2 uv, out float valid) {
    vec4 r = texture(uRefr, uv);
    valid = (r.z > 0.5) ? 1.0 : 0.0;
    return r.xy;
}

// ── mask 纹素遍历（严格 texel DDA）────────────────────────────────────────
// 位移后的采样点必须仍在「参与扭曲」的 mask 内。Danis 2026-12-11 定的修法：
//
//   「twist 射线和 mask 内 texel 的 box 边界严格求交，射线头一次 touch 到非 mask
//    的像素视为越界；找到不越界的最大长度所对应的 twist uv，用它采颜色；采样
//    颜色时不能访问任何非 mask 内的像素。」
//
// 旧实现是沿射线做 4 段粗搜 + 5 次二分，且 mask 用**双线性**采样（> 0.5 判据）
// ⇒ ① 判据是「0/1 插值的等值线」，不是纹素边界；② 采样点可以落在非 mask 纹素
// 内部而判为合法；③ 取色仍用普通双线性，足迹跨过边界就采到外面的另一张表面。
//
// 现在：
//   · DDA 逐纹素步进（Amanatides–Woo），步进量是**纹素边界**，第一次进入非 mask
//     纹素立刻返回该边界的距离 —— 即「不越界的最大长度」；
//   · 取色只从 mask 纹素取：4 个双线性 tap 里非 mask 的 tap 连颜色都不取，权重
//     丢掉后重新归一化；全无效时退回最后一个 mask 纹素的 texelFetch。
const int kMaxDdaSteps = 128;   // 防御性上限（实测位移 |off| ≤ 27 px）；触顶保守截断
const float kBoundaryEpsPx = 0.01;  // 最大长度可能正好落在纹素边界上：采样点回退 0.01 px，避开 floor 落到越界侧

bool MaskTexel(ivec2 c, ivec2 size) {
    if (c.x < 0 || c.y < 0 || c.x >= size.x || c.y >= size.y) {
        return false;          // 出屏 = 非 mask（与"越界"同一种处理）
    }
    return texelFetch(uWarpMask, c, 0).r > 0.5;
}

// 从 uv 沿 off_px（屏幕像素）走到「第一次 touch 非 mask 纹素」为止。
// 返回 [0, |off|]：不越界的最大像素长度。last_cell 输出最后停留的 mask 纹素。
// Pre-condition: mask 纹理与视口同尺寸（warp 的 mask FBO 按视口建）。
float MaxSafeTwistPx(vec2 uv, vec2 off_px, out ivec2 last_cell) {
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
    // 4 邻的 [nb−gap, nb+gap] 可能没有交集（位移场在这里本来就断开了，这正是这根
    // 旋钮要处理的场合）。GLSL 的 clamp(x, lo, hi) 在 lo > hi 时结果未定义
    //（Mesa 上会退化成 hi）⇒ 这种情况直接不限制，交给后面的 DDA 截断。
    if (lo.x > hi.x || lo.y > hi.y) {
        return off0;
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
        // 另一张表面（深度断裂）的边界；mask 边界交给下面的 DDA（更严格）。
        float d_edge = SeamEdgeDistancePx(uv, off,
                                          InvViewDepth(texture(uBgDepth, uv).r));
        // 留 1 px：贴着轮廓采样会两边混色。位移截断在轮廓前（线性）。
        off *= clamp((d_edge - 1.0) / len, 0.0, 1.0);
    }

    // 默认：本像素原样（不扭曲）。
    vec3 color = texture(uBgColor, uv).rgb;
    float depth = texture(uBgDepth, uv).r;

    float t_ratio = 0.0;
    if (refr.z > 0.5 && dot(off, off) > 0.0) {
        ivec2 last_cell;
        float len = length(off);
        float t_limit = MaxSafeTwistPx(uv, off, last_cell);
        t_ratio = (len > 1.0e-6) ? clamp(t_limit / len, 0.0, 1.0) : 0.0;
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

    if (uDebugOffset != 0) {
        // RGB = 限幅前的位移；B = 安全比例；A = 位移有效位（CPU 端按此解包）。
        oColor = vec4(off, t_ratio, refr.z);
        oDepth = depth;
        return;
    }
    if (uDebugMaskOut != 0) {
        vec3 c = vec3(0.0);
        if (refr.z > 0.5 && dot(off, off) > 0.0) {
            ivec2 mask_size = textureSize(uWarpMask, 0);
            vec2 tgt_px = (uv + off / uViewport) * vec2(mask_size);
            ivec2 tgt_cell = ivec2(floor(tgt_px));
            float inside = MaskTexel(tgt_cell, mask_size) ? 1.0 : 0.0;
            float onscreen = (tgt_px.x >= 0.0 && tgt_px.y >= 0.0 &&
                              tgt_px.x < float(mask_size.x) &&
                              tgt_px.y < float(mask_size.y)) ? 1.0 : 0.0;
            c = vec3((1.0 - inside) * 4.0, onscreen * 4.0, t_ratio * 4.0);
        }
        oColor = vec4(c, 1.0);
    } else {
        oColor = vec4(color, texture(uBgColor, uv).a);
    }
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
    // 参数契约（P8 review 2026-12-11 补）：smooth_mode 只有 0/1/2；seam fade 的
    // 判据里有 w0/uFocalPx，focal_px 必须为正；near/far 必须构成有效裁剪范围。
    CHECK_GE(smooth_mode, 0);
    CHECK_LE(smooth_mode, 2);
    CHECK_GE(gauss_sigma_px, 0.0f);
    CHECK_GE(max_gap_px, 0.0f);
    CHECK_GT(focal_px, 0.0f) << "focal_px 必须 > 0（= 0.5*h/tan(fov/2)）";
    CHECK_GT(near_plane, 0.0f);
    CHECK_GT(far_plane, near_plane);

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
    static const int dbg_mask = std::getenv("JPOV_DEBUG_MASKOUT") != nullptr ? 1 : 0;
    glUniform1i(shader_mgr_->GetUniform(prog_, "uDebugMaskOut"), dbg_mask);
    static const int dbg_offset = std::getenv("JPOV_DBG_OFFSET") != nullptr ? 1 : 0;
    glUniform1i(shader_mgr_->GetUniform(prog_, "uDebugOffset"), dbg_offset);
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
