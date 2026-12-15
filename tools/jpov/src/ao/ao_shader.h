// JPOV AO — 屏幕空间环境遮蔽三算法（SSAO / HBAO / GTAO）的 GLSL（header-only）
//
// 三种算法共用同一套输入：全分辨率场景深度（3D pass 的 MRT#1，R32F，值 =
// gl_FragCoord.z，1 = 远平面/背景）。法线不读 G-buffer —— 直接从深度重建
// （ReconstructNormal：邻域上取深度差更小的那一侧 + 叉乘）。这样不侵入主 pass，
// 也不依赖 SSR 的逐物体属性纹理。
//
// 统一坐标约定：视空间，相机在原点、朝 −Z 看；P.z < 0；
//   V = normalize(−P)：从表面指向相机的单位向量；
//   N：视空间法线，经点乘 V 翻转保证朝向相机（dot(N, V) >= 0；注意不能只判
//      N.z —— 俯视/仰视机位下水平面（顶盖底面/地面）的合法朝向法线 z 可正可负）。
//
// 算法数学出处：
//   SSAO : 经典切线空间半球采样（16 点 + 深度比较 + 距离衰减）。
//   HBAO : 「Horizon-Based Ambient Occlusion」（Bavoil & Saini）的屏幕空间地平线形式
//          （切线平面仰角 sin t + 沿途最高地平线 sin h；W(r) = 1 − r²/R²）。
//   GTAO : 「Practical Real-Time Strategies for Accurate Indirect Occlusion」
//          （Jimenez et al. 2016）的余弦加权切片闭式积分（每切片两个地平线 h1/h2）。
//
// 噪声：每像素白噪声（Hash12）做旋转/切片相位抖动 + 步进抖动（GTAO）；由后续
// 2 遍 5×5 深度感知双边模糊压噪（AoRenderer 的 blur 趟）。
// 同面判定（模糊的深度权）= 1/z 屏幕仿射预测残差（SSR 升采样同款）：
//   1/z 在任何平面上对屏幕坐标仿射 ⇒ 平面 rel≈0；跨深度壁垒 rel 大 → 硬拒。
// 不能拿 |zq−zC| 直接比（斜视平面每像素深度差本身可 >2% → 同面邻居被误拒 →
// 一维模糊 → 条纹），也不能用线性深度外推（透视下线性深度不是仿射的）。
//
// ⚠️ ShaderManager 不支持 chunk 拼装（见 shader_manager.h），所以三种算法的 FS
//    各自是完整源码；公共段（LinearDepth / ViewPosFromDepth / FetchViewPos /
//    ReconstructNormal / Ign）在三个 FS 里逐字相同 —— 改一份必须同步改另外两份。

#ifndef JPOV_SRC_AO_AO_SHADER_H_
#define JPOV_SRC_AO_AO_SHADER_H_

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

// ── SSAO（完整源码）──
static const char* kAoSsaoFs = R"glsl(
#version 330 core
in vec2 vUV;
uniform sampler2D uDepth;
uniform vec2  uRes;
uniform float uNear;
uniform float uFar;
uniform float uTanHalf;
uniform float uAspect;
uniform float uRadius;
out vec4 FragColor;

float LinearDepth(float d) {
    float ndc = 2.0 * d - 1.0;
    float denom = (uFar + uNear) - ndc * (uFar - uNear);
    if (!(abs(denom) > 1.0e-6)) {
        return max(uNear, 1.0e-4);
    }
    return (2.0 * uNear * uFar) / denom;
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
float Ign(vec2 p) {
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}
const float kPi = 3.14159265358979323846;

const int kSamples = 16;

void main() {
    ivec2 ip = ivec2(gl_FragCoord.xy);
    float d = texelFetch(uDepth, ip, 0).r;
    if (d >= 0.99999) {
        FragColor = vec4(1.0, 0.0, 0.0, 1.0);
        return;
    }
    vec3 P = ViewPosFromDepth((vec2(ip) + 0.5) / uRes, d);
    vec3 N = ReconstructNormal(ip);
    float rnd = Ign(vec2(ip));

    // 切线基：任取与 N 不平行的参考方向，再绕 N 随机旋转。
    vec3 ref = (abs(N.z) < 0.99) ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
    vec3 T0 = normalize(cross(ref, N));
    vec3 B0 = cross(N, T0);
    float ang = rnd * 2.0 * kPi;
    float ca = cos(ang);
    float sa = sin(ang);
    vec3 T = ca * T0 + sa * B0;
    vec3 B = -sa * T0 + ca * B0;

    float occ = 0.0;
    for (int i = 0; i < kSamples; ++i) {
        // golden-angle 半球点 + 半径向中心偏置（经典 SSAO kernel 形状）。
        float t = (float(i) + 0.5) / float(kSamples);
        float z = t;
        float rr = sqrt(max(0.0, 1.0 - z * z));
        float phi = float(i) * 2.39996323 + rnd * 2.0 * kPi;
        vec3 h = vec3(cos(phi) * rr, sin(phi) * rr, z);
        h *= mix(0.15, 1.0, t * t);
        vec3 S = P + (T * h.x + B * h.y + N * h.z) * uRadius;
        if (S.z > -1.0e-3) {
            continue;
        }
        vec2 suv = vec2(S.x / (-S.z) / (uAspect * uTanHalf),
                        S.y / (-S.z) / uTanHalf) * 0.5 + 0.5;
        if (suv.x < 0.0 || suv.x > 1.0 || suv.y < 0.0 || suv.y > 1.0) {
            continue;
        }
        ivec2 sp = ivec2(suv * uRes);
        float sd = texelFetch(uDepth, sp, 0).r;
        if (sd >= 0.99999) {
            continue;
        }
        vec3 SP = ViewPosFromDepth((vec2(sp) + 0.5) / uRes, sd);
        // 场景表面比采样点更靠近相机 ⇒ 采样点被遮挡。
        if (SP.z >= S.z + 0.02 * uRadius) {
            float range = smoothstep(0.0, 1.0,
                                     uRadius / max(abs(P.z - SP.z), 1.0e-4));
            occ += range;
        }
    }
    float ao = clamp(1.0 - occ / float(kSamples), 0.0, 1.0);
    FragColor = vec4(ao, 0.0, 0.0, 1.0);
}
)glsl";

// ── HBAO（完整源码）──
static const char* kAoHbaoFs = R"glsl(
#version 330 core
in vec2 vUV;
uniform sampler2D uDepth;
uniform vec2  uRes;
uniform float uNear;
uniform float uFar;
uniform float uTanHalf;
uniform float uAspect;
uniform float uRadius;
uniform int   uDirs;        // 方向数（8 默认；16/32 更高精度）
uniform int   uSteps;       // 每方向步数（6 默认）
out vec4 FragColor;

float LinearDepth(float d) {
    float ndc = 2.0 * d - 1.0;
    float denom = (uFar + uNear) - ndc * (uFar - uNear);
    if (!(abs(denom) > 1.0e-6)) {
        return max(uNear, 1.0e-4);
    }
    return (2.0 * uNear * uFar) / denom;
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
float Ign(vec2 p) {
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}
const float kPi = 3.14159265358979323846;

void main() {
    ivec2 ip = ivec2(gl_FragCoord.xy);
    float d = texelFetch(uDepth, ip, 0).r;
    if (d >= 0.99999) {
        FragColor = vec4(1.0, 0.0, 0.0, 1.0);
        return;
    }
    vec3 P = ViewPosFromDepth((vec2(ip) + 0.5) / uRes, d);
    vec3 N = ReconstructNormal(ip);
    vec3 V = normalize(-P);

    // 世界半径 → 当前深度处的屏幕像素半径（透视投影）。
    float focalPx = 0.5 * uRes.y / uTanHalf;
    float radiusPx = uRadius * focalPx / max(-P.z, 1.0e-3);
    if (radiusPx < 1.0) {
        FragColor = vec4(1.0, 0.0, 0.0, 1.0);
        return;
    }
    float stepPx = radiusPx / float(uSteps + 1);
    float noise = Ign(vec2(ip));

    float occ = 0.0;
    for (int k = 0; k < uDirs; ++k) {
        float theta = (2.0 * kPi * (float(k) + noise)) / float(uDirs);
        vec2 dir = vec2(cos(theta), sin(theta));
        vec3 c3 = vec3(dir.x, dir.y, 0.0);
        vec3 c = normalize(c3 - V * dot(c3, V));

        // 切线平面在该方向上的仰角 sin(t)：tan t = −(N·c)/(N·V)。
        float nc = dot(N, c);
        float nv = dot(N, V);
        float sinT = -nc / max(sqrt(nc * nc + nv * nv), 1.0e-5);
        sinT = clamp(sinT, -1.0, 1.0);
        float sinH = sinT;
        ivec2 ts = textureSize(uDepth, 0);

        for (int s = 1; s <= uSteps; ++s) {
            vec2 spf = vec2(ip) + 0.5 + dir * (float(s) * stepPx);
            ivec2 sp = ivec2(floor(spf));
            if (sp.x < 0 || sp.y < 0 || sp.x >= ts.x || sp.y >= ts.y) {
                continue;
            }
            float sd = texelFetch(uDepth, sp, 0).r;
            if (sd >= 0.99999) {
                continue;
            }
            vec3 S = ViewPosFromDepth((vec2(sp) + 0.5) / uRes, sd);
            vec3 delta = S - P;
            float r = length(delta);
            if (r > uRadius || r < 1.0e-5) {
                continue;
            }
            // 采样点相对「视平面」的仰角正弦。
            float sinAlpha = dot(delta, V) / r;
            if (sinAlpha > sinH) {
                float w = 1.0 - (r * r) / (uRadius * uRadius);
                occ += w * (sinAlpha - sinH);
                sinH = sinAlpha;
            }
        }
    }
    float ao = clamp(1.0 - occ / float(uDirs), 0.0, 1.0);
    FragColor = vec4(ao, 0.0, 0.0, 1.0);
}
)glsl";

// ── GTAO（完整源码）──
static const char* kAoGtaoFs = R"glsl(
#version 330 core
in vec2 vUV;
uniform sampler2D uDepth;
uniform vec2  uRes;
uniform float uNear;
uniform float uFar;
uniform float uTanHalf;
uniform float uAspect;
uniform float uRadius;
uniform int   uSlices;      // 切片数（4 默认；8/16 更高精度）
uniform int   uSteps;       // 每侧步数（6 默认）
out vec4 FragColor;

float LinearDepth(float d) {
    float ndc = 2.0 * d - 1.0;
    float denom = (uFar + uNear) - ndc * (uFar - uNear);
    if (!(abs(denom) > 1.0e-6)) {
        return max(uNear, 1.0e-4);
    }
    return (2.0 * uNear * uFar) / denom;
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
float Ign(vec2 p) {
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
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
    float d = texelFetch(uDepth, ip, 0).r;
    if (d >= 0.99999) {
        FragColor = vec4(1.0, 0.0, 0.0, 1.0);
        return;
    }
    vec3 P = ViewPosFromDepth((vec2(ip) + 0.5) / uRes, d);
    vec3 N = ReconstructNormal(ip);
    vec3 V = normalize(-P);

    float focalPx = 0.5 * uRes.y / uTanHalf;
    float radiusPx = uRadius * focalPx / max(-P.z, 1.0e-3);
    if (radiusPx < 1.0) {
        FragColor = vec4(1.0, 0.0, 0.0, 1.0);
        return;
    }
    float stepPx = radiusPx / float(uSteps + 1);
    float noise = Hash12(vec2(ip));
    // 逐像素步进抖动：打破离散采样格点与像素网格对齐产生的周期性条纹。
    // 逐像素步进抖动：打破离散采样格点与像素网格对齐产生的周期性条纹。
    float stepJitter = Hash12(vec2(ip) + vec2(17.0, 31.0));
    ivec2 ts = textureSize(uDepth, 0);

    float visibility = 0.0;
    for (int k = 0; k < uSlices; ++k) {
        // 切片方向 φ ∈ [0, π)；每切片同时向 +c / −c 两侧找地平线。
        float phi = (kPi * (float(k) + noise)) / float(uSlices);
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

        for (int s = 1; s <= uSteps; ++s) {
            vec2 off = dir * ((float(s) + stepJitter) * stepPx);

            ivec2 sp2 = ivec2(floor(vec2(ip) + 0.5 + off));
            if (sp2.x >= 0 && sp2.y >= 0 && sp2.x < ts.x && sp2.y < ts.y) {
                float sd = texelFetch(uDepth, sp2, 0).r;
                if (sd < 0.99999) {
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
                if (sd < 0.99999) {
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
    float ao = clamp(visibility / float(uSlices), 0.0, 1.0);
    FragColor = vec4(ao, 0.0, 0.0, 1.0);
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
// 与 SSR 升采样的分辨率差别：SSR 是低分辨率格子→全分辨率，预测里要代入「本像素到
// 低分 texel 中心的偏移」与格子半宽（低分存格内最近深度 = max w）的补偿；这里
// blur 源/目标都在同一全分辨率，tap 偏移就是整数像素 (dx,dy)，直接代入即可，
// 无半格项。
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

float LinearDepth(float d) {
    float ndc = 2.0 * d - 1.0;
    float denom = (uFar + uNear) - ndc * (uFar - uNear);
    if (!(abs(denom) > 1.0e-6)) {
        return max(uNear, 1.0e-4);
    }
    return (2.0 * uNear * uFar) / denom;
}

vec3 ViewPosAt(ivec2 p, ivec2 ts, out bool ok) {
    ivec2 c = clamp(p, ivec2(0), ts - ivec2(1));
    ok = (texelFetch(uDepth, c, 0).r < 0.99999);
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
    ok = d < 0.99999;
    return ok ? 1.0 / max(LinearDepth(d), 1.0e-4) : 0.0;
}

const float kRelTol = 0.002;      // 软权尺度：rel 等于它时权重约减半
const float kRelHardCut = 0.02;   // rel 超过它：跨深度壁垒，硬拒

void main() {
    ivec2 ip = ivec2(gl_FragCoord.xy);
    ivec2 ts = textureSize(uAo, 0);
    float aoC = texelFetch(uAo, ip, 0).r;
    float dC = texelFetch(uDepth, ip, 0).r;
    if (dC >= 0.99999) {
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

// ── 合成：把 AO 乘到 HDR 颜色上（或输出 AO 灰度调试图）──
static const char* kAoCompositeFs = R"glsl(
#version 330 core
in vec2 vUV;
uniform sampler2D uColor;    // 全分辨率 HDR 颜色副本（bgcopy）
uniform sampler2D uAo;       // 全分辨率 AO（R16F）
uniform float uStrength;     // [0,1]：mix(1, ao, strength)
uniform int   uDebugView;    // 1 = 只显示 AO 灰度
out vec4 FragColor;

void main() {
    ivec2 ip = ivec2(gl_FragCoord.xy);
    vec4 c = texelFetch(uColor, ip, 0);
    float ao = clamp(texelFetch(uAo, ip, 0).r, 0.0, 1.0);
    if (uDebugView == 1) {
        FragColor = vec4(vec3(ao), 1.0);
        return;
    }
    float m = mix(1.0, ao, clamp(uStrength, 0.0, 1.0));
    FragColor = vec4(c.rgb * m, c.a);
}
)glsl";

}  // namespace jpov

#endif  // JPOV_SRC_AO_AO_SHADER_H_
