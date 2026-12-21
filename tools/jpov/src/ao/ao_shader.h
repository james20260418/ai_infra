// JPOV AO — 屏幕空间环境遮蔽（固定 GTAO 高精度 + 同面双边降噪）的 GLSL（header-only）
//
// 算法固定为 GTAO（Ground-Truth AO，Jimenez et al. 2016）：余弦加权切片的闭式
// 积分（每切片两个地平线 h1/h2），8 slices × 12 steps/侧（= 192 次深度 fetch/px）。
// 输入只有全分辨率场景深度（3D pass 的 MRT#1，R32F，值 = gl_FragCoord.z，reversed-Z：0 = 远平面）。
// 法线不读 G-buffer —— 直接从深度重建（ReconstructNormal：邻域上取深度差更小的
// 那一侧 + 叉乘），不侵入主 pass，也不依赖 SSR 的逐物体属性纹理。
//
// 统一坐标约定：视空间，相机在原点、朝 −Z 看；P.z < 0；
//   V = normalize(−P)：从表面指向相机的单位向量；
//   N：视空间法线，经点乘 V 翻转保证朝向相机（dot(N, V) >= 0；注意不能只判
//      N.z —— 俯视/仰机位下水平面（顶盖底面/地面）的合法朝向法线 z 可正可负）。
//
// 降噪/分辨率：每像素白噪声（Hash12）做切片相位抖动 + 步进抖动；由后续 2 遍可分离
// 5-tap 同面双边模糊压噪（AoRenderer 的 blur 趟，开关 = AoConfig::blur）。
// 可选半分辨率（AoConfig::half_res）：GTAO 写到 1/2×1/2 目标，每片元代表 2×2 全分
// 方块（取左上像素的深度/法线/采样原点，fetch 数 ÷4），再用 kAoUpsampleFs 按同款
// 同面判定双边 4-tap 升回全分辨率（之后照常走可选 blur）。
// 同面判定（模糊的深度权）= 1/z 屏幕仿射预测残差（梯度由法线解析推导）：
//   1/z 在任何平面上对屏幕坐标仿射 ⇒ 平面 rel≈0；跨深度壁垒 rel 大 → 硬拒。
// 不能拿 |zq−zC| 直接比（斜视平面每像素深度差本身可 >2% → 同面邻居被误拒 →
// 一维模糊 → 条纹），也不能用线性深度外推（透视下线性深度不是仿射的），
// 也不能拿左右邻居差分求梯度（剪影边把跨面跳变混进梯度 → 硬拒失效 → 黑边/串色）。

#ifndef JPOV_SRC_AO_AO_SHADER_H_
#define JPOV_SRC_AO_AO_SHADER_H_

#include <string>

#include "tools/jpov/src/depth_error.h"

namespace jpov {

// 全屏三角形 VS（与 SMAA 同款：无 VBO，靠 gl_VertexID 铺满屏幕）。
// gl_FragCoord 用于逐像素 texelFetch；vUV 只给需要归一化坐标的地方备用。
static const char* kAoFullscreenVs = R"glsl(
#version 330 core
out vec2 vUV;
void main() {
    vec2 pos;
    if (gl_VertexID == 0) {
        pos = vec2(-1.0, -1.0);
    } else if (gl_VertexID == 1) {
        pos = vec2(3.0, -1.0);
    } else {
        pos = vec2(-1.0, 3.0);
    }
    vUV = pos * 0.5 + 0.5;
    gl_Position = vec4(pos, 0.0, 1.0);
}
)glsl";

// ── GTAO（固定高精度：8 slices × 12 steps/侧）──
inline static const std::string kAoGtaoFs = std::string(R"glsl(
#version 330 core
in vec2 vUV;
uniform sampler2D uDepth;
uniform vec2  uRes;
uniform float uNear;
uniform float uFar;
uniform float uTanHalf;
uniform float uAspect;
uniform float uRadius;      // 世界空间采样半径（米）
uniform int   uHalfRes;     // 1 = 半分辨率输出：本片元代表 2×2 全分辨率方块
out vec4 FragColor;

)glsl") + JpovDepthErrorGlsl() + R"glsl(
const int kSlices = 8;      // 切片数（XeGTAO 默认 3、Filament 4；这里取高精度）
const int kSteps  = 12;     // 每侧步数（全分辨率 8×12×2 = 192 fetch/px；半分辨率 ÷4）
const float kBgDepth = 1e-6;  // 深度值 ≤ 它 = 远平面/背景（MRT#1 约定，reversed-Z）

float LinearDepth(float d) {
    // reversed-Z：d=1→near、d=0→far。z = n*f/(d*(f-n)+n)；分母恒 >= n > 0，无 NaN 风险。
    return (uNear * uFar) / (d * (uFar - uNear) + uNear);
}
vec3 ViewPosFromDepth(vec2 uv, float d) {
    float dist = LinearDepth(d);
    vec2 ndc = uv * 2.0 - 1.0;
    return vec3(ndc.x * uAspect * uTanHalf * dist,
                ndc.y * uTanHalf * dist,
                -dist);
}
vec3 FetchViewPos(ivec2 ip) {
    ivec2 ts = textureSize(uDepth, 0);
    ip = clamp(ip, ivec2(0), ts - ivec2(1));
    float d = texelFetch(uDepth, ip, 0).r;
    return ViewPosFromDepth((vec2(ip) + 0.5) / uRes, d);
}
vec3 ReconstructNormal(ivec2 ip) {
    vec3 P  = FetchViewPos(ip);
    vec3 Pl = FetchViewPos(ip - ivec2(1, 0));
    vec3 Pr = FetchViewPos(ip + ivec2(1, 0));
    vec3 Pd = FetchViewPos(ip - ivec2(0, 1));
    vec3 Pu = FetchViewPos(ip + ivec2(0, 1));
    vec3 dxr = Pr - P;
    vec3 dxl = P - Pl;
    vec3 dx = (length(dxr) > 1.0e-6 && length(dxr) < length(dxl)) ? dxr : dxl;
    vec3 dyu = Pu - P;
    vec3 dyd = P - Pd;
    vec3 dy = (length(dyu) > 1.0e-6 && length(dyu) < length(dyd)) ? dyu : dyd;
    vec3 n = cross(dx, dy);
    float len = length(n);
    vec3 V = normalize(-P);
    if (len < 1.0e-12) {
        // 屏幕边界处邻居被 clamp 成自己（差分退化）：退回朝相机的占位法线，
        // 避免 normalize(0) = NaN 让整片 AO 变成 0。
        return V;
    }
    n /= len;
    if (dot(n, V) < 0.0) {
        n = -n;
    }
    return n;
}
// 逐像素白噪声（比 IGN 无周期性；切片相位抖动/步进抖动用）。
float Hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}
const float kPi = 3.14159265358979323846;

void main() {
    ivec2 ip = ivec2(gl_FragCoord.xy);
    if (uHalfRes != 0) {
        ip *= 2;   // 半分辨率：每个片元算 2×2 方块左上角像素（深度/法线/采样都用全分辨率）
    }
    float d = texelFetch(uDepth, ip, 0).r;
    if (d <= kBgDepth) {
        FragColor = vec4(1.0, 0.0, 0.0, 1.0);
        return;
    }
    vec3 P = ViewPosFromDepth((vec2(ip) + 0.5) / uRes, d);

    // 深度误差（见 src/depth_error.h）：MRT#1 的误差在 NDC z 上近似加性 → 反投影
    // 到视空间后位置误差 ∝ d²（且随 near/far 缩放）。GTAO 的采样/比对都吃这个位置，
    // 处理两条：
    //   1) 误差界 ≥ 0.5×AO 半径：位置已经不够支撑这个半径，直接返回无遮蔽；
    //   2) 中心样本沿 +z 向相机偏置一个误差界（XeGTAO 用 0.99999 固定 1e-5 的同类做法，
    //      这里按实测误差界随距离缩放），避免深度误差造成自遮挡。
    float depthErr = JpovSolidDepthErrorBound(-P.z, uNear, uFar);
    if (depthErr >= 0.5 * uRadius) {
        FragColor = vec4(1.0, 0.0, 0.0, 1.0);
        return;
    }
    P.z += depthErr;
    vec3 N = ReconstructNormal(ip);
    vec3 V = normalize(-P);

    float focalPx = 0.5 * uRes.y / uTanHalf;
    float radiusPx = uRadius * focalPx / max(-P.z, 1.0e-3);
    // 屏幕半径不足 1 px 时 AO 已是亚像素级、无视觉贡献，直接返回 1（无遮蔽）。
    //（reversed-Z + D32F 已落地，见 docs/jpov_depth_precision_design.md；原 radiusPx<4
    //  的发版前遮丑阈值已删除。）
    if (radiusPx < 1.0) {
        FragColor = vec4(1.0, 0.0, 0.0, 1.0);
        return;
    }
    float stepPx = radiusPx / float(kSteps + 1);
    float noise = Hash12(vec2(ip));
    // 逐像素步进抖动：打破离散采样格点与像素网格对齐产生的周期性条纹。
    float stepJitter = Hash12(vec2(ip) + vec2(17.0, 31.0));
    ivec2 ts = textureSize(uDepth, 0);

    float visibility = 0.0;
    for (int k = 0; k < kSlices; ++k) {
        // 切片方向 φ ∈ [0, π)；每切片同时向 +c / −c 两侧找地平线。
        float phi = (kPi * (float(k) + noise)) / float(kSlices);
        vec2 dir = vec2(cos(phi), sin(phi));
        vec3 c3 = vec3(dir.x, dir.y, 0.0);
        vec3 c = normalize(c3 - V * dot(c3, V));

        float nc = dot(N, c);
        float nv = dot(N, V);
        float gamma = atan(nc, nv);                  // 投影法线在切片内的带符号角
        float np = sqrt(nc * nc + nv * nv);          // |n_p|：投影法线长度

        // 两侧地平线的初始值 = 切线边界 γ ∓ π/2（把地平线钳在法线半球内）。
        float cosH1 = cos(gamma - 0.5 * kPi);        // −c 侧
        float cosH2 = cos(gamma + 0.5 * kPi);        // +c 侧

        for (int s = 1; s <= kSteps; ++s) {
            vec2 off = dir * ((float(s) + stepJitter) * stepPx);

            ivec2 sp2 = ivec2(floor(vec2(ip) + 0.5 + off));
            if (sp2.x >= 0 && sp2.y >= 0 && sp2.x < ts.x && sp2.y < ts.y) {
                float sd = texelFetch(uDepth, sp2, 0).r;
                if (sd > kBgDepth) {
                    vec3 S = ViewPosFromDepth((vec2(sp2) + 0.5) / uRes, sd);
                    vec3 delta = S - P;
                    float dist = length(delta);
                    if (dist <= uRadius && dist > 1.0e-5) {
                        cosH2 = max(cosH2, dot(delta, V) / dist);
                    }
                }
            }

            ivec2 sp1 = ivec2(floor(vec2(ip) + 0.5 - off));
            if (sp1.x >= 0 && sp1.y >= 0 && sp1.x < ts.x && sp1.y < ts.y) {
                float sd = texelFetch(uDepth, sp1, 0).r;
                if (sd > kBgDepth) {
                    vec3 S = ViewPosFromDepth((vec2(sp1) + 0.5) / uRes, sd);
                    vec3 delta = S - P;
                    float dist = length(delta);
                    if (dist <= uRadius && dist > 1.0e-5) {
                        cosH1 = max(cosH1, dot(delta, V) / dist);
                    }
                }
            }
        }

        float h2 = acos(clamp(cosH2, -1.0, 1.0));
        float h1 = -acos(clamp(cosH1, -1.0, 1.0));
        // 余弦加权内积的闭式解（每侧 1/4 系数，两侧相加）。
        float a = 0.25 * (-cos(2.0 * h1 - gamma) + cos(gamma)
                          + 2.0 * h1 * sin(gamma))
                + 0.25 * (-cos(2.0 * h2 - gamma) + cos(gamma)
                          + 2.0 * h2 * sin(gamma));
        visibility += np * a;
    }
    float ao = clamp(visibility / float(kSlices), 0.0, 1.0);
    // 误差逼近半径时 AO 可信度线性淡出（0 → 全 AO，0.5r → 无 AO）。
    float conf = 1.0 - clamp(depthErr / (0.5 * uRadius), 0.0, 1.0);
    FragColor = vec4(mix(1.0, ao, conf), 0.0, 0.0, 1.0);
}
)glsl";

// ── 同面双边模糊（可分离 5-tap，H/V 各一遍）──
//
// 同面判定与 SSR 升采样同源（ssr_upsample.cc / ssr_shader.h）：
//   ① 深度软权：w = 1/z 在**任何世界平面**上对屏幕坐标是仿射的 ⇒ 用中心像素的
//      w 屏幕梯度预测邻居 wPred = wC + gx·dx + gy·dy，比残差 rel = |wq−wPred|/|wPred|。
//      rel≈0 = 同平面；rel 大 = 跨深度壁垒。软权 1/(rel+tol)（SSR SsrRangeWeight）。
//   ② 法线软权：clamp(dot(nC, nq), 0, 1)（SSR SsrNormalWeight），压制折角跨面。
//   ③ 硬拒：rel > hardCut 的邻居完全不参与（防串到别的物体表皮）。
//
// 梯度由法线解析推导（Δw 差分在剪影边会被跨面跳变污染 → 跨面邻居 rel≈0 →
// 硬拒失效 → 串色/黑边；推导见 main 里的注释）。
//
// 归一化：中心 + 所有通过同面判定的邻居，权重全部累进 wsum，输出 Σ(w·ao)/Σw
// （参与采样的点越多，分母同步变大 —— 加权平均守恒，不因邻数变化改变亮度）。
static const char* kAoBlurFs = R"glsl(
#version 330 core
in vec2 vUV;
uniform sampler2D uAo;
uniform sampler2D uDepth;
uniform float uNear;
uniform float uFar;
uniform float uTanHalf;   // tan(fovY/2)（法线重建用）
uniform float uAspect;    // width/height
uniform vec2  uDir;       // (1,0) 水平遍 / (0,1) 垂直遍
out vec4 FragColor;

const float kBgDepth = 1e-6;
const float kRelTol = 0.002;      // 软权尺度：rel 等于它时权重约减半
const float kRelHardCut = 0.02;   // rel 超过它：跨深度壁垒，硬拒

float LinearDepth(float d) {
    // reversed-Z：d=1→near、d=0→far。z = n*f/(d*(f-n)+n)；分母恒 >= n > 0，无 NaN 风险。
    return (uNear * uFar) / (d * (uFar - uNear) + uNear);
}

vec3 ViewPosAt(ivec2 p, ivec2 ts, out bool ok) {
    ivec2 c = clamp(p, ivec2(0), ts - ivec2(1));
    ok = (texelFetch(uDepth, c, 0).r > kBgDepth);
    float dist = LinearDepth(texelFetch(uDepth, c, 0).r);
    vec2 ndc = (vec2(c) + 0.5) / vec2(ts) * 2.0 - 1.0;
    return vec3(ndc.x * uAspect * uTanHalf * dist,
                ndc.y * uTanHalf * dist,
                -dist);
}

// 视空间法线：邻域取深度差更小的那一侧（同面差分）+ 叉乘；退化（屏幕边界）回退朝相机向量。
vec3 NormalAt(ivec2 p, ivec2 ts) {
    bool okc;
    vec3 P = ViewPosAt(p, ts, okc);
    if (!okc) {
        return vec3(0.0, 0.0, 1.0);
    }
    bool okl, okr, oku, okd;
    vec3 Pl = ViewPosAt(p - ivec2(1, 0), ts, okl);
    vec3 Pr = ViewPosAt(p + ivec2(1, 0), ts, okr);
    vec3 Pu = ViewPosAt(p + ivec2(0, 1), ts, oku);
    vec3 Pd = ViewPosAt(p - ivec2(0, 1), ts, okd);
    vec3 dx = (okr && (!okl || length(Pr - P) < length(Pl - P))) ? (Pr - P) : (P - Pl);
    vec3 dy = (oku && (!okd || length(Pu - P) < length(Pd - P))) ? (Pu - P) : (P - Pd);
    vec3 n = cross(dx, dy);
    float len = length(n);
    vec3 V = normalize(-P);
    if (len < 1.0e-12) {
        return V;
    }
    n /= len;
    if (dot(n, V) < 0.0) {
        n = -n;
    }
    return n;
}

// w = 1/z；背景/越界返回 ok=false。
float WAt(ivec2 p, ivec2 ts, out bool ok) {
    ivec2 c = clamp(p, ivec2(0), ts - ivec2(1));
    float d = texelFetch(uDepth, c, 0).r;
    ok = d > kBgDepth;
    return ok ? 1.0 / max(LinearDepth(d), 1.0e-4) : 0.0;
}

void main() {
    ivec2 ip = ivec2(gl_FragCoord.xy);
    ivec2 ts = textureSize(uAo, 0);
    float aoC = texelFetch(uAo, ip, 0).r;
    float dC = texelFetch(uDepth, ip, 0).r;
    if (dC <= kBgDepth) {
        FragColor = vec4(aoC, 0.0, 0.0, 1.0);   // 背景不参与模糊
        return;
    }
    float wC = 1.0 / max(LinearDepth(dC), 1.0e-4);

    vec3 nC = NormalAt(ip, ts);
    // w 屏幕梯度：**由法线解析推导**，不要拿左右邻居差分。
    // 为什么不能用差分：剪影边上的中心像素一侧邻居属于另一表面（深度跳变），
    // 中心差分把跳变混进梯度 → 预测残差对跨面邻居反而≈0 → 硬拒失效 → 串色/黑边。
    // 平面方程 N·P = D（P = dir/w，dir = (ndc_x·A, ndc_y·B, −1)）⇒
    //   w = (N·dir)/D ⇒ ∂w/∂ndc_x = A·N.x·w/(N·dir)
    // （N 来自本像素表面重建，自带「取同侧邻居」的边缘鲁棒性）。
    vec2 ndc = (vec2(ip) + 0.5) / vec2(ts) * 2.0 - 1.0;
    vec3 dirv = vec3(ndc.x * uAspect * uTanHalf, ndc.y * uTanHalf, -1.0);
    float nd = dot(nC, dirv);
    nd = (nd >= 0.0 ? 1.0 : -1.0) * max(abs(nd), 1.0e-4);
    float gx = (uAspect * uTanHalf * nC.x) * wC / nd * (2.0 / float(ts.x));
    float gy = (uTanHalf * nC.y) * wC / nd * (2.0 / float(ts.y));

    // 5-tap 高斯（σ ≈ 1.4）：k = -2..2
    const float kW[5] = float[5](0.3679, 0.7788, 1.0, 0.7788, 0.3679);
    float sum = aoC * kW[2];
    float wsum = kW[2];

    ivec2 step = ivec2(uDir);
    for (int k = -2; k <= 2; ++k) {
        if (k == 0) {
            continue;
        }
        ivec2 q = ip + step * k;
        if (q.x < 0 || q.y < 0 || q.x >= ts.x || q.y >= ts.y) {
            continue;
        }
        bool vq;
        float wq = WAt(q, ts, vq);
        if (!vq) {
            continue;
        }
        // 同面判定 ①：1/z 仿射预测残差（同分辨率 ⇒ 直接代入整数像素偏移）。
        float dx = uDir.x * float(k);
        float dy = uDir.y * float(k);
        float wPred = wC + gx * dx + gy * dy;
        float rel = abs(wq - wPred) / max(abs(wPred), 1.0e-9);
        if (rel > kRelHardCut) {
            continue;   // ③ 跨深度壁垒：不参与
        }
        float wr = 1.0 / (rel + kRelTol);           // ① 深度软权
        // 同面判定 ②：法线夹角软权（折角/异面直接压低）。
        float wn = clamp(dot(nC, NormalAt(q, ts)), 0.0, 1.0);
        float w = kW[2 + k] * wr * wn;
        if (w <= 0.0) {
            continue;
        }
        sum += texelFetch(uAo, q, 0).r * w;
        wsum += w;
    }
    FragColor = vec4(sum / wsum, 0.0, 0.0, 1.0);
}
)glsl";

// ── 半分辨率 AO 升采样（同面判定双边 4-tap）──
//
// 半分辨率 GTAO 每个低分辨率 texel 只算 2×2 全分辨率方块的左上角像素（= 2*low），
// 这里用和 blur 同款的同面判定（解析法线梯度预测 1/z + 法线夹角 + 硬拒）做 4-tap
// 双边插值升回全分辨率。低分 texel 的 wq 取它计算时的那个代表像素（2*low）。
static const char* kAoUpsampleFs = R"glsl(
#version 330 core
in vec2 vUV;
uniform sampler2D uAo;      // 半分辨率 AO
uniform sampler2D uDepth;   // 全分辨率深度
uniform float uNear;
uniform float uFar;
uniform float uTanHalf;
uniform float uAspect;
out vec4 FragColor;

const float kBgDepth = 1e-6;
const float kRelTol = 0.002;
const float kRelHardCut = 0.02;

float LinearDepth(float d) {
    // reversed-Z：d=1→near、d=0→far。z = n*f/(d*(f-n)+n)；分母恒 >= n > 0，无 NaN 风险。
    return (uNear * uFar) / (d * (uFar - uNear) + uNear);
}
vec3 ViewPosAt(ivec2 p, ivec2 ts, out bool ok) {
    ivec2 c = clamp(p, ivec2(0), ts - ivec2(1));
    ok = (texelFetch(uDepth, c, 0).r > kBgDepth);
    float dist = LinearDepth(texelFetch(uDepth, c, 0).r);
    vec2 ndc = (vec2(c) + 0.5) / vec2(ts) * 2.0 - 1.0;
    return vec3(ndc.x * uAspect * uTanHalf * dist,
                ndc.y * uTanHalf * dist,
                -dist);
}
vec3 NormalAt(ivec2 p, ivec2 ts) {
    bool okc;
    vec3 P = ViewPosAt(p, ts, okc);
    if (!okc) {
        return vec3(0.0, 0.0, 1.0);
    }
    bool okl, okr, oku, okd;
    vec3 Pl = ViewPosAt(p - ivec2(1, 0), ts, okl);
    vec3 Pr = ViewPosAt(p + ivec2(1, 0), ts, okr);
    vec3 Pu = ViewPosAt(p + ivec2(0, 1), ts, oku);
    vec3 Pd = ViewPosAt(p - ivec2(0, 1), ts, okd);
    vec3 dx = (okr && (!okl || length(Pr - P) < length(Pl - P))) ? (Pr - P) : (P - Pl);
    vec3 dy = (oku && (!okd || length(Pu - P) < length(Pd - P))) ? (Pu - P) : (P - Pd);
    vec3 n = cross(dx, dy);
    float len = length(n);
    vec3 V = normalize(-P);
    if (len < 1.0e-12) {
        return V;
    }
    n /= len;
    if (dot(n, V) < 0.0) {
        n = -n;
    }
    return n;
}
float WAt(ivec2 p, ivec2 ts, out bool ok) {
    ivec2 c = clamp(p, ivec2(0), ts - ivec2(1));
    float d = texelFetch(uDepth, c, 0).r;
    ok = d > kBgDepth;
    return ok ? 1.0 / max(LinearDepth(d), 1.0e-4) : 0.0;
}
void main() {
    ivec2 ip = ivec2(gl_FragCoord.xy);
    ivec2 ts = textureSize(uDepth, 0);
    ivec2 hts = textureSize(uAo, 0);
    float dC = texelFetch(uDepth, ip, 0).r;
    if (dC <= kBgDepth) {
        FragColor = vec4(1.0, 0.0, 0.0, 1.0);
        return;
    }
    float wC = 1.0 / max(LinearDepth(dC), 1.0e-4);
    vec3 nC = NormalAt(ip, ts);
    vec2 ndc = (vec2(ip) + 0.5) / vec2(ts) * 2.0 - 1.0;
    vec3 dirv = vec3(ndc.x * uAspect * uTanHalf, ndc.y * uTanHalf, -1.0);
    float nd = dot(nC, dirv);
    nd = (nd >= 0.0 ? 1.0 : -1.0) * max(abs(nd), 1.0e-4);
    float gx = (uAspect * uTanHalf * nC.x) * wC / nd * (2.0 / float(ts.x));
    float gy = (uTanHalf * nC.y) * wC / nd * (2.0 / float(ts.y));

    // 本全分辨率像素中心在低分辨率 texel 索引坐标里的位置。
    vec2 lp = (vec2(ip) + 0.5) * 0.5 - 0.5;
    ivec2 i0 = ivec2(floor(lp));
    vec2 f = lp - vec2(i0);

    float sum = 0.0;
    float wsum = 0.0;
    for (int oy = 0; oy < 2; ++oy) {
        for (int ox = 0; ox < 2; ++ox) {
            int ix = i0.x + ox;
            int iy = i0.y + oy;
            if (ix < 0 || iy < 0 || ix >= hts.x || iy >= hts.y) {
                continue;
            }
            float bw = (ox == 0 ? 1.0 - f.x : f.x) * (oy == 0 ? 1.0 - f.y : f.y);
            // 低分 texel 的代表像素 = 2*low（GTAO 半分辨率趟算的就是它）。
            ivec2 fp = ivec2(ix, iy) * 2;
            bool vq;
            float wq = WAt(fp, ts, vq);
            if (!vq) {
                continue;
            }
            float dx = 2.0 * float(ix) - float(ip.x);
            float dy = 2.0 * float(iy) - float(ip.y);
            float wPred = wC + gx * dx + gy * dy;
            float rel = abs(wq - wPred) / max(abs(wPred), 1.0e-9);
            if (rel > kRelHardCut) {
                continue;
            }
            float wr = 1.0 / (rel + kRelTol);
            float wn = clamp(dot(nC, NormalAt(fp, ts)), 0.0, 1.0);
            float w = bw * wr * wn;
            if (w <= 0.0) {
                continue;
            }
            sum += texelFetch(uAo, ivec2(ix, iy), 0).r * w;
            wsum += w;
        }
    }
    if (wsum <= 0.0) {
        // 兜底：没有通过同面判定的候选 → 取最近的半分辨率 texel。
        ivec2 q = clamp(ivec2(floor(lp + 0.5)), ivec2(0), hts - ivec2(1));
        FragColor = vec4(texelFetch(uAo, q, 0).r, 0.0, 0.0, 1.0);
        return;
    }
    FragColor = vec4(sum / wsum, 0.0, 0.0, 1.0);
}
)glsl";

// ── 合成：other + ambient*AO（AO 只乘 MRT#2 的 ambient 项；强度固定为 1）──
static const char* kAoCompositeFs = R"glsl(
#version 330 core
in vec2 vUV;
uniform sampler2D uColor;    // 全分辨率 HDR 颜色副本：直光 + 环境镜面 + 自发光（bgcopy）
uniform sampler2D uAmbient;  // 全分辨率 HDR ambient 项副本（MRT#2；AO 只乘它）
uniform sampler2D uAo;       // 全分辨率 AO（R16F）
out vec4 FragColor;

void main() {
    ivec2 ip = ivec2(gl_FragCoord.xy);
    vec4 c = texelFetch(uColor, ip, 0);
    vec3 ambient = texelFetch(uAmbient, ip, 0).rgb;
    float ao = clamp(texelFetch(uAo, ip, 0).r, 0.0, 1.0);
    // 颜色里含完整结果：other + ambient = c；AO 只把 ambient 项压为 ambient*ao。
    FragColor = vec4(c.rgb - ambient * (1.0 - ao), c.a);
}
)glsl";

}  // namespace jpov

#endif  // JPOV_SRC_AO_AO_SHADER_H_
