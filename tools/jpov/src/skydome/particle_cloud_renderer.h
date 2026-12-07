// JPOV ParticleCloudRenderer —— 云体积粒子（volumetric impostor）预实验
//
// 不是 billboard：每个粒子是一个可旋转椭球，片元里解析 ray-ellipsoid 求交，
// 再沿弦做少量采样（默认 6 步）。粒子之间不做体积交叠修正——本轮预实验靠
// 拉开间距规避，先把「粒子内部的形状与光照」看清楚。
//
// 参考：Yusov 2014 (HPG) "High-Performance Rendering of Realistic Cumulus
// Clouds Using Pre-computed Lighting" 的粒子路线；本实现刻意不做 LUT，
// 用廉价解析求交 + 少量 tap，先量「形状/成本」这条坐标轴。
//
// 绘制时机（Renderer）：天空垫底之后、不透明 3D 之前；深度测试关、不写深度。
// 混合：预乘 alpha（ONE, ONE_MINUS_SRC_ALPHA），粒子按相机距离**从远到近**排序。
//
// Pre-condition: GL context 已激活。

#ifndef JPOV_SRC_SKYDOME_PARTICLE_CLOUD_RENDERER_H_
#define JPOV_SRC_SKYDOME_PARTICLE_CLOUD_RENDERER_H_

#include "tools/jpov/interface/camera.h"
#include "tools/jpov/interface/render_command.h"
#include "tools/jpov/src/instance_buffer.h"
#include "tools/jpov/src/shader_manager.h"

namespace jpov {

// per-instance 属性布局（loc0..2，与 kVs 的 layout 逐字对应）。
inline constexpr InstanceAttrSpec kCloudParticleCenterSpec{/*base_loc*/ 0, /*slot_count*/ 1,
                                                           /*slot_components*/ 3, /*stride*/ 3};
inline constexpr InstanceAttrSpec kCloudParticleRadiiSpec{/*base_loc*/ 1, /*slot_count*/ 1,
                                                          /*slot_components*/ 4, /*stride*/ 4};
inline constexpr InstanceAttrSpec kCloudParticleRotSpec{/*base_loc*/ 2, /*slot_count*/ 1,
                                                        /*slot_components*/ 4, /*stride*/ 4};

class ParticleCloudRenderer {
public:
    ParticleCloudRenderer() = default;
    ~ParticleCloudRenderer() = default;

    ParticleCloudRenderer(const ParticleCloudRenderer&) = delete;
    ParticleCloudRenderer& operator=(const ParticleCloudRenderer&) = delete;

    // 顶点着色器：gl_VertexID 生成面片四角 + 简单屏幕对齐 billboard。
    // 面片只负责「覆盖粒子的屏幕包围盒」；真正的体积求交在 FS 里做。
    static constexpr const char* kVs = R"glsl(
#version 330 core
layout(location = 0) in vec3 aCenter;
layout(location = 1) in vec4 aRadiiDensity;   // (rx, ry, rz, density)
layout(location = 2) in vec4 aRotSeed;        // (yaw, tilt, seed, unused)

uniform mat4 uViewProj;
uniform vec3 uCamRight;
uniform vec3 uCamUp;
uniform int  uShape;

out vec3 vCenter;
out vec3 vRadii;
out float vDensity;
out vec2 vRot;
out float vSeed;
out vec3 vWorld;
out float vVisibility;

void main() {
    vec2 corner = vec2((gl_VertexID == 1 || gl_VertexID == 3) ? 1.0 : -1.0,
                       (gl_VertexID >= 2) ? 1.0 : -1.0);
    vec3 rr = aRadiiDensity.xyz;
    vec2 half_size;
    if (uShape == 7) {
        // 轴对齐盒：沿相机基的支撑函数给出**精确**投影半宽（不留裁切）。
        half_size = vec2(rr.x * abs(uCamRight.x) + rr.y * abs(uCamRight.y) +
                             rr.z * abs(uCamRight.z),
                         rr.x * abs(uCamUp.x) + rr.y * abs(uCamUp.y) +
                             rr.z * abs(uCamUp.z)) * 1.03;
    } else {
        half_size = vec2(max(max(rr.x, rr.y), rr.z) * 1.05);
    }
    vec3 world = aCenter + (uCamRight * (corner.x * half_size.x) +
                            uCamUp * (corner.y * half_size.y));
    vWorld  = world;
    vCenter = aCenter;
    vRadii  = aRadiiDensity.xyz;
    vDensity= aRadiiDensity.w;
    vRot    = aRotSeed.xy;
    vSeed   = aRotSeed.z;
    vVisibility = aRotSeed.w;
    gl_Position = uViewProj * vec4(world, 1.0);
}
)glsl";

    // 片元着色器：解析求交 + 弦内 view_steps 次采样 + 逐采样点的太阳方向 4 次采样。
    // 密度剖面由 uShape 选择（见 interface/render_command.h 的 CloudParticleShape）。
    static constexpr const char* kFs = R"glsl(
#version 330 core
in vec3 vCenter;
in vec3 vRadii;
in float vDensity;
in vec2 vRot;
in float vSeed;
in vec3 vWorld;
in float vVisibility;

layout(location = 0) out vec4 FragColor;

uniform vec3  uCamPos;
uniform vec3  uSunDir;      // 指向太阳（单位向量）
uniform vec3  uSunColor;    // HDR（= DirectionalLight::color * intensity）
uniform vec3  uAmbient;     // HDR（= AmbientLight::color * intensity）
uniform int   uShape;
uniform float uSigma;       // 消光系数（1/m，density=1 时）
uniform int   uViewSteps;
uniform float uNoiseAmp;
uniform float uNoiseScale;
uniform float uBrightness;
uniform float uPixelAngle;  // 一个像素的角尺寸（弧度）
uniform float uFeatureM;    // 体积档：噪声基频特征尺度（米）

const float kPi = 3.14159265358979;

vec3 RotY(vec3 p, float a) {
    float c = cos(a), s = sin(a);
    return vec3(c * p.x + s * p.z, p.y, -s * p.x + c * p.z);
}
vec3 RotX(vec3 p, float a) {
    float c = cos(a), s = sin(a);
    return vec3(p.x, c * p.y - s * p.z, s * p.y + c * p.z);
}
vec3 ToLocal(vec3 w) {
    return RotX(RotY(w - vCenter, -vRot.x), -vRot.y) / vRadii;
}
vec3 DirToLocal(vec3 d) {
    return RotX(RotY(d, -vRot.x), -vRot.y) / vRadii;
}

float Hash13(vec3 p) {
    p = fract(p * 0.1031);
    p += dot(p, p.yzx + 33.33);
    return fract((p.x + p.y) * p.z);
}
float Noise3(vec3 x) {
    vec3 i = floor(x);
    vec3 f = fract(x);
    f = f * f * (3.0 - 2.0 * f);
    float n000 = Hash13(i + vec3(0.0, 0.0, 0.0));
    float n100 = Hash13(i + vec3(1.0, 0.0, 0.0));
    float n010 = Hash13(i + vec3(0.0, 1.0, 0.0));
    float n110 = Hash13(i + vec3(1.0, 1.0, 0.0));
    float n001 = Hash13(i + vec3(0.0, 0.0, 1.0));
    float n101 = Hash13(i + vec3(1.0, 0.0, 1.0));
    float n011 = Hash13(i + vec3(0.0, 1.0, 1.0));
    float n111 = Hash13(i + vec3(1.0, 1.0, 1.0));
    return mix(mix(mix(n000, n100, f.x), mix(n010, n110, f.x), f.y),
               mix(mix(n001, n101, f.x), mix(n011, n111, f.x), f.y), f.z);
}
// 带限 fbm：fp = 每个采样跨过多少个**基频**胞元；超过 Nyquist 的 octave 直接丢弃
//（不采样，吃均值 0.5）。这是消 grain 的关键（与解析云同一套口径）。
float FbmLod(vec3 p, float fp, int octaves) {
    float sum = 0.0;
    float amp = 0.5;
    float norm = 0.0;
    float freq = 1.0;
    for (int i = 0; i < octaves; ++i) {
        float w = clamp((0.5 - fp * freq) / 0.25, 0.0, 1.0);
        if (w <= 0.0) { break; }
        sum += amp * w * (Noise3(p) - 0.5);
        norm += amp;
        p = p * 2.03 + vec3(13.7, 7.3, 3.1);
        freq *= 2.0;
        amp *= 0.5;
    }
    return (norm > 0.0) ? (0.5 + sum / norm) : 0.5;
}

// u：local 单位球空间；fp：每个采样在 local 单位下跨过的距离（带限用）。
float DensityLocal(vec3 u, float fp) {
    float r2 = dot(u, u);
    if (r2 >= 1.0) { return 0.0; }
    float q = 1.0 - r2;
    float d = 0.0;
    if (uShape == 0) {
        d = q;
    } else if (uShape == 1) {
        d = q * q * q;
    } else if (uShape == 2) {
        d = q * q * smoothstep(-0.80, -0.35, u.y);
    } else if (uShape == 3) {
        float a = vSeed * 6.2831853;
        vec3 c0 = vec3(0.34 * cos(a), 0.20, 0.34 * sin(a));
        vec3 c1 = vec3(0.34 * cos(a + 2.0944), -0.18, 0.34 * sin(a + 2.0944));
        vec3 c2 = vec3(0.34 * cos(a + 4.1888), 0.05, 0.34 * sin(a + 4.1888));
        vec3 c3 = vec3(0.0, 0.38, 0.0);
        float b0 = 1.0 - dot(u - c0, u - c0) * 1.9;
        float b1 = 1.0 - dot(u - c1, u - c1) * 1.9;
        float b2 = 1.0 - dot(u - c2, u - c2) * 1.9;
        float b3 = 1.0 - dot(u - c3, u - c3) * 3.0;
        d = max(max(max(b0, b1), max(b2, b3)), 0.0);
        d = d * d;
    } else if (uShape == 5) {
        float n = FbmLod(u * 1.6 + vec3(vSeed * 13.0, vSeed * 7.0, vSeed * 3.0),
                         fp * 1.6, 3);
        float warp = 1.0 + uNoiseAmp * (n - 0.5) * 2.0;
        vec3 uu = u * warp;
        float a = vSeed * 6.2831853;
        vec3 c0 = vec3(0.34 * cos(a), 0.20, 0.34 * sin(a));
        vec3 c1 = vec3(0.34 * cos(a + 2.0944), -0.18, 0.34 * sin(a + 2.0944));
        vec3 c2 = vec3(0.34 * cos(a + 4.1888), 0.05, 0.34 * sin(a + 4.1888));
        vec3 c3 = vec3(0.0, 0.38, 0.0);
        float b0 = 1.0 - dot(uu - c0, uu - c0) * 1.9;
        float b1 = 1.0 - dot(uu - c1, uu - c1) * 1.9;
        float b2 = 1.0 - dot(uu - c2, uu - c2) * 1.9;
        float b3 = 1.0 - dot(uu - c3, uu - c3) * 3.0;
        float lump = max(max(max(b0, b1), max(b2, b3)), 0.0);
        d = lump * lump * smoothstep(-0.85, -0.45, uu.y);
    } else if (uShape == 6) {
        // 真实档：平底 + 圆顶 + 多尺度侵蚀（低频造大块缺口，高频撕边）。
        // 真实档：**硬平底**（凝结高度）+ 圆顶 + 3 个尺度的侵蚀。
        float h = u.y * 0.5 + 0.5;
        float prof = smoothstep(0.02, 0.07, h) * smoothstep(1.0, 0.58, h);
        float base = pow(max(0.0, 1.0 - r2), 1.6);
        float n1 = FbmLod(u * 3.0 + vec3(vSeed * 3.1, vSeed * 1.7, vSeed * 2.3),
                          fp * 3.0, 4);
        float n2 = FbmLod(u * 7.5 + vec3(vSeed * 1.3, vSeed * 4.1, vSeed * 0.7),
                          fp * 7.5, 3);
        float n3 = FbmLod(u * 16.0 + vec3(vSeed * 5.7, vSeed * 2.9, vSeed * 8.3),
                          fp * 16.0, 2);
        float erode = (1.0 - n1) * 0.58 + (1.0 - n2) * 0.30 + (1.0 - n3) * 0.12;
        d = clamp(base * 1.55 - erode * uNoiseAmp, 0.0, 1.0);
        d *= prof;
    } else {
        // eroded：fbm 扭曲半径
        float n = FbmLod(u * 1.6 + vec3(vSeed * 13.0, vSeed * 7.0, vSeed * 3.0),
                         fp * 1.6, 3);
        float warp = 1.0 + uNoiseAmp * (n - 0.5) * 2.0;
        float q2 = max(0.0, 1.0 - r2 * warp * warp);
        d = q2 * q2;
    }
    return max(d, 0.0);
}

// 从 worldPos 沿太阳方向穿出粒子的光学厚度。
float SunOD(vec3 worldPos, float fp) {
    vec3 o = ToLocal(worldPos);
    vec3 d = DirToLocal(uSunDir);
    float a = dot(d, d);
    if (a < 1e-12) { return 0.0; }
    float b = 2.0 * dot(o, d);
    float c = dot(o, o) - 1.0;
    float disc = b * b - 4.0 * a * c;
    if (disc <= 0.0) { return 0.0; }
    float tExit = (-b + sqrt(disc)) / (2.0 * a);
    if (tExit <= 0.0) { return 0.0; }
    int sun_steps = (uShape >= 4) ? 10 : 4;
    float dt = tExit / float(sun_steps);
    float fp_sun = fp * sqrt(a);   // world dt -> local 步长
    float od = 0.0;
    for (int i = 0; i < sun_steps; ++i) {
        od += DensityLocal(o + d * (dt * (float(i) + 0.5)), fp_sun) * dt;
    }
    return od;
}

// ── 体积档：一个粒子 = 一朵云的包围盒（连续场，不再是一堆球）──
float VolumeDensity(vec3 wp, float fp) {
    // ⚠️ 形状只占盒子的 78%：域扭曲会把轮廓推出 ~20%；若直接用盒子尺寸，
    // 超出部分会被 `|p|>1` 硬切成平面（画面上一刀切的直边）。
    vec3 p = (wp - vCenter) / max(vRadii * 0.78, vec3(1.0));
    if (any(greaterThan(abs(p), vec3(1.12)))) { return 0.0; }
    float h = p.y * 0.5 + 0.5;

    vec3 q = wp / max(uFeatureM, 1.0) +
             vec3(vSeed * 13.0, vSeed * 7.0, vSeed * 3.0);

    // ① 低频域扭曲：让整体轮廓不是圆柱/椭球（这一条决定"像不像一朵"）。
    float warp = FbmLod(q * 1.1, fp * 1.1, 3) - 0.5;
    vec3 pw = p + vec3(warp * 0.60, 0.0, warp * 0.60);
    // 两级径向扰动：轮廓要在**多个尺度**上不规则，否则永远是一圈均匀模糊边。
    float rn = 1.0 + 0.22 * (FbmLod(q * 2.0 + 11.0, fp * 2.0, 3) - 0.5) * 2.0 +
               0.10 * (FbmLod(q * 6.0 + 23.0, fp * 6.0, 2) - 0.5) * 2.0;

    // ② 水平截面：基底最宽、顶部收窄 ⇒ **平底 + 圆顶**（积云最强的形状线索）。
    float rxz = length(pw.xz) / max(rn, 0.55);
    float seedf = fract(vSeed * 0.1373);
    float taper = mix(1.0, 0.34 + 0.16 * seedf,
                      smoothstep(0.50 + 0.12 * seedf, 1.0, h));
    // 双层包络：core（实体）+ halo（低密度外裙）。
    // 塑料感来自"alpha 在 1~2 px 内从 0 跳到 1"；halo 提供几十像素宽的
    // 低密度过渡，边缘才会**渐薄成半透明**。
    float core = 1.0 - smoothstep(0.58 * taper, 0.92 * taper, rxz);
    float halo_w = 1.0 + 0.22 * (FbmLod(q * 3.0 + 31.0, fp * 3.0, 2) - 0.5) * 2.0;
    float halo = 1.0 - smoothstep(0.84 * taper * halo_w,
                                  1.12 * taper * halo_w, rxz);

    // ③ 垂直剖面：底部硬切（凝结面），顶部圆收。
    float prof = smoothstep(0.0, 0.040, h) * smoothstep(1.0, 0.68, h);

    // ④ 两个尺度的侵蚀：低频掏大洞、高频撕边。**必须能减到 0 以下**才有花椰菜轮廓。
    float n1 = FbmLod(q, fp, 4);
    float n2 = FbmLod(q * 3.0, fp * 3.0, 4);
    float n3 = FbmLod(q * 7.0, fp * 7.0, 3);
    float erode = (1.0 - n1) * 0.42 + (1.0 - n2) * 0.36 + (1.0 - n3) * 0.22;
    // 底部侵蚀更强：真实积云的凝结底是被上升气流撕碎的，不是一块平板。
    // 底部保持"平"（凝结面是最强的形状线索），只保留少量撕裂。
    float erode_gain = mix(0.92, 1.05, smoothstep(0.0, 0.35, h));
    // 侵蚀只调"覆盖率"，**不再从密度里硬减**：外缘必然 d→0（连续），
    // 这样边缘是渐薄的半透明裙边，而不是等密度硬壳。
    float cov = clamp(1.15 - erode * 1.35 * uNoiseAmp * erode_gain, 0.0, 1.0);
    // 裙边也吃同一份噪声 ⇒ 不是"固定半径模糊"，而是有粗细变化的绒毛边。
    float skirt = 0.10 * halo * (1.0 - core) * (0.45 + 0.90 * n2);
    float d = core * cov + skirt;
    // 内部密度起伏：让受光面有"团块"明暗，而不是一整块均匀白。
    d *= 0.80 + 0.40 * n2;
    return d * prof;
}

void VolumeMain() {
    vec3 rd = normalize(vWorld - uCamPos);
    vec3 lo = vCenter - vRadii;
    vec3 hi = vCenter + vRadii;
    vec3 inv = 1.0 / rd;
    vec3 ta = (lo - uCamPos) * inv;
    vec3 tb = (hi - uCamPos) * inv;
    vec3 tmn = min(ta, tb);
    vec3 tmx = max(ta, tb);
    float tEnter = max(max(tmn.x, tmn.y), max(tmn.z, 0.0));
    float tExit = min(min(tmx.x, tmx.y), tmx.z);
    if (tExit <= tEnter) { discard; }

    int steps = clamp(uViewSteps, 6, 48);
    float dt = (tExit - tEnter) / float(steps);
    float jitter = Hash13(vec3(gl_FragCoord.xy, vSeed * 17.3 + 5.1));

    float airmass = 1.0 / max(uSunDir.y, 0.02);
    vec3 sunCol = uSunColor * exp(-vec3(0.075, 0.190, 0.460) * max(airmass - 1.0, 0.0));
    float cosTheta = dot(rd, uSunDir);
    float gg = 0.72;
    float phase = (1.0 - gg * gg) /
                  (4.0 * kPi * pow(max(1.0 + gg * gg - 2.0 * gg * cosTheta, 1e-4), 1.5));

    float T = 1.0;
    vec3 L = vec3(0.0);
    for (int i = 0; i < steps; ++i) {
        float t = tEnter + dt * (float(i) + jitter);
        vec3 wp = uCamPos + rd * t;
        float fp = max(dt, t * uPixelAngle) / max(uFeatureM, 1.0);
        float dens = VolumeDensity(wp, fp) * vDensity;
        // 孤立低密度体素在远看会变成"白点"；低于阈值直接当空。
        if (dens <= 1e-4) { continue; }

        // 太阳方向光程（10 个点，穿过本盒）——点太少会把凹凸采平 ⇒ 塑料感。
        const int kSunSteps = 10;
        float sun_step = max(max(vRadii.x, max(vRadii.y, vRadii.z)) * 1.5 /
                             float(kSunSteps), 1.0);
        float od = 0.0;
        for (int k = 0; k < kSunSteps; ++k) {
            vec3 sp = wp + uSunDir * (sun_step * (float(k) + 0.5));
            od += VolumeDensity(sp, fp) * sun_step;
        }
        float Tsun = exp(-uSigma * od) * vVisibility;

        float ms = 0.0;
        float att = 1.0;
        float odx = od + (1.0 - vVisibility) * 40.0;
        for (int k = 0; k < 3; ++k) {
            ms += att * exp(-uSigma * odx);
            odx *= 0.55;
            att *= 0.55;
        }
        ms *= 0.55;

        float h = clamp(((wp.y - (vCenter.y - vRadii.y)) /
                         max(2.0 * vRadii.y, 1.0)), 0.0, 1.0);
        float powder = 1.0 - exp(-4.0 * dens);
        vec3 lum = sunCol * (phase * Tsun * 4.6 + ms * 1.1) *
                       (0.22 + 0.78 * powder) +
                   uAmbient * mix(0.18, 0.58, h);
        float mu_fwd = max(dot(rd, uSunDir), 0.0);
        lum += sunCol * pow(mu_fwd, 5.0) * (1.0 - dens) * 1.1;

        float tau = uSigma * dens * dt;
        float ext = 1.0 - exp(-tau);
        L += T * lum * ext;
        T *= exp(-tau);
        if (T < 0.01) { break; }
    }

    float dist = length(vCenter - uCamPos);
    float veil = 1.0 - exp(-dist / 45000.0);
    float alpha = (1.0 - T) * mix(1.0, 0.72, veil);
    // ⚠️ 预乘 alpha：雾色必须**乘 alpha** 再混进去，否则 alpha≈0 的边缘会留一圈灰边。
    L = mix(L, (uAmbient * 1.7 + sunCol * 0.04) * alpha, veil * 0.55);
    if (alpha < 5e-3) { discard; }
    FragColor = vec4(L * uBrightness, alpha);
}

void main() {
    if (uShape == 7) { VolumeMain(); return; }
    vec3 rd = normalize(vWorld - uCamPos);
    vec3 o = ToLocal(uCamPos);
    vec3 d = DirToLocal(rd);
    float a = dot(d, d);
    if (a < 1e-12) { discard; }
    float b = 2.0 * dot(o, d);
    float c = dot(o, o) - 1.0;
    float disc = b * b - 4.0 * a * c;
    if (disc <= 0.0) { discard; }
    float sq = sqrt(disc);
    float t0 = (-b - sq) / (2.0 * a);
    float t1 = (-b + sq) / (2.0 * a);
    float tEnter = max(t0, 0.0);
    if (t1 <= tEnter) { discard; }

    int steps = clamp(uViewSteps, 1, 24);
    float dt = (t1 - tEnter) / float(steps);
    float jitter = Hash13(vec3(gl_FragCoord.xy, vSeed * 91.7 + 3.1));

    // 每个采样在 local 单位下跨过的距离（≈ 拍像素的足迹）——带限的输入。
    float min_radius = max(min(min(vRadii.x, vRadii.y), vRadii.z), 1.0);
    float fp = max(dt, 0.5 * (t0 + t1) * uPixelAngle) / min_radius;

    // 低仰角三通道消光（火烧云）
    float airmass = 1.0 / max(uSunDir.y, 0.02);
    vec3 sunCol = uSunColor * exp(-vec3(0.075, 0.190, 0.460) * max(airmass - 1.0, 0.0));

    float cosTheta = dot(rd, uSunDir);
    float g = 0.62;
    float phase = (1.0 - g * g) /
                  (4.0 * kPi * pow(max(1.0 + g * g - 2.0 * g * cosTheta, 1e-4), 1.5));

    float T = 1.0;
    vec3 L = vec3(0.0);
    for (int i = 0; i < steps; ++i) {
        float t = tEnter + dt * (float(i) + jitter);
        vec3 u = o + d * t;
        float dens = DensityLocal(u, fp) * vDensity;
        if (dens <= 1e-4) { continue; }

        float h = clamp(u.y * 0.5 + 0.5, 0.0, 1.0);
        float od = SunOD(uCamPos + rd * t, fp);
        float Tsun = exp(-uSigma * od) * vVisibility;

        // 三次散射的廉价 octave：厚处衰减慢、颜色被环境光混入。
        float ms = 0.0;
        float att = 1.0;
        float odx = od + (1.0 - vVisibility) * 40.0;
        for (int k = 0; k < 3; ++k) {
            ms += att * exp(-uSigma * odx);
            odx *= 0.55;
            att *= 0.55;
        }
        ms *= 0.55;

        // 粉末效应：薄处（边缘）在正面光下更暗，厚处更亮 —— 去"塑料球"的关键。
        float powder = 1.0 - exp(-4.0 * dens);
        // 直射:环境 ≈ 5:1（真实云的受光面/暗部反差），环境再按高度压暗云底。
        vec3 lum = sunCol * (phase * Tsun * 4.6 + ms * 1.1) *
                       (0.22 + 0.78 * powder) +
                   uAmbient * mix(0.18, 0.58, h);

        // 前向散射：逆光时薄处被背后太阳透亮（银边）。
        float mu_fwd = max(dot(rd, uSunDir), 0.0);
        lum += sunCol * pow(mu_fwd, 5.0) * (1.0 - dens) * 1.1;

        float tau = uSigma * dens * dt;
        float ext = 1.0 - exp(-tau);
        L += T * lum * ext;
        T *= exp(-tau);
        if (T < 0.01) { break; }
    }

    // 轮廓软淡出（同时作用到颜色，避免加法亮环）。
    float dd = dot(d, d);
    vec3 oc = o - d * (dot(o, d) / max(dd, 1e-9));
    float rim = smoothstep(1.0, 0.90, length(oc));

    // 空气透视：远处云被大气散射洗淡、向天光色靠拢。
    float dist = length(vCenter - uCamPos);
    float veil = 1.0 - exp(-dist / 45000.0);
    float alpha = (1.0 - T) * rim * mix(1.0, 0.72, veil);
    L = mix(L, (uAmbient * 1.7 + sunCol * 0.04) * alpha, veil * 0.55);
    if (alpha < 5e-3) { discard; }
    FragColor = vec4(L * uBrightness * rim, alpha);
}
)glsl";

    void Init(ShaderManager* shader_mgr);
    void Finalize();

    // Pre-conditions:
    //   - 已 Init；view_proj 非空；cam.up 非零；target != position
    //   - 目标 FBO 已绑定；粒子半径 > 0（否则该粒子被跳过）
    void Draw(const ParticleCloudCommand& cmd,
              const Camera& cam,
              const float view_proj[16],
              const Vec3f& sun_dir,
              const Color& sun_color,
              const Color& ambient_color,
              float pixel_angle_rad);

private:
    bool initialized_ = false;
    ShaderManager* shader_mgr_ = nullptr;
    unsigned int prog_ = 0;
    unsigned int vao_ = 0;
    InstanceBuffer center_buf_{kCloudParticleCenterSpec};
    InstanceBuffer radii_buf_{kCloudParticleRadiiSpec};
    InstanceBuffer rot_buf_{kCloudParticleRotSpec};
};

}  // namespace jpov

#endif  // JPOV_SRC_SKYDOME_PARTICLE_CLOUD_RENDERER_H_
