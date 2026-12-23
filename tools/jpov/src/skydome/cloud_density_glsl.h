// JPOV CloudServer GLSL（M2 LUT 烘焙 + M3 视线积分 + b_out 混合）
//
// 密度公式：**C1/C2 预实验原版**（build_periodic_dens.py 的 density_field_periodic +
// render_cloud_v4.py 的 ray-march 3 层 detail）。输入与预实验一致：
//   · 2D weather（R=cover, G=type；2048²，repeat）；
//   · 3D 噪声体（RGBA8，C2 实验噪声：R=LF Perlin-Worley, G=HF Perlin-Worley,
//     B=LF Worley, A=HF Worley；周期；采样坐标顺序与 sample_vol 一致：(x, z, y)）。
//   世界：xz 周期 uPeriodM (48km)，y ∈ [uBaseM, uTopM]。
//   密度标定：基础密度（含 LUT）统一乘 kDensityCalibration=0.125（等价 C1 预实验
//   SIGMA_EXT*k 的 factors=0.125）；march 细节侵蚀在标定前作用于未缩放密度。
//
// LUT 层索引约定：layer 0 = 云顶（h = 1 − (layer+0.5)/uLutD），向下递减到云底；
// Tup 的跨层 cumsum 用 carry 乒乓传递。LUT 为 RGBA32F：R=Tup=exp(−τ)，G=Tsun=exp(−σ·∫D ds)
// 均存**原始值**；march 采样后再按 C1 口径取 **0.125（先采样再幂，精度用 32F）。
// LUT 的 xz 采样需周期（repeat），高度 w 在 shader 里 clamp 到层中心。
//
// equirect 约定（输出纹理 & 采样统一）：2:1 整球；u=(col+0.5)/W,
//   φ=(u−0.5)·2π（u=0.5 → +X）；纹理 v=(row+0.5)/H，
//   elev=(0.5−v)·π（v=0 → 天顶，v=1 → 天底）；
//   dir=(cos(elev)·cosφ, sin(elev), cos(elev)·sinφ)。
//   GL 纹理 v=0 即 FBO 第 0 行（gl_FragCoord.y≈0），所以 FBO 底行写天顶。

#ifndef JPOV_SRC_SKYDOME_CLOUD_DENSITY_GLSL_H_
#define JPOV_SRC_SKYDOME_CLOUD_DENSITY_GLSL_H_

namespace jpov {

// 全屏三角形 VS（3 顶点、无 VBO）。
inline constexpr const char* kCloudFullscreenVs = R"glsl(
#version 330 core
void main() {
    vec2 c = vec2((gl_VertexID == 1) ? 3.0 : -1.0,
                  (gl_VertexID == 2) ? 3.0 : -1.0);
    gl_Position = vec4(c, 0.0, 1.0);
}
)glsl";

// 共享密度函数（不含 #version；LUT 烘焙与视线积分共用）。
inline constexpr const char* kCloudDensityGlsl = R"glsl(
uniform sampler2D uWeather;
uniform sampler3D uNoise;
uniform float uPeriodM;
uniform float uInvPeriodM;
uniform float uBaseM;
uniform float uTopM;
uniform float uInvCloudHeight;

const float kDensityCalibration = 0.125;  // == C1 预实验 factors=0.125

// C1/C2 预实验基础密度（density_field_periodic）：未乘 0.125 标定，∈ [0,1]。
float cloudBaseDensity(vec3 P) {
    float h = (P.y - uBaseM) * uInvCloudHeight;
    if (h <= 0.0 || h >= 1.0) {
        return 0.0;
    }
    float hc = clamp(h, 0.0, 1.0);
    float p = P.x * uInvPeriodM;
    float q = P.z * uInvPeriodM;

    // 3D 噪声采样坐标与 C1 的 sample_vol(vol,u,v,w) 一致：(x, z, y)。
    // 周期 wrap + linear 由 GL 采样器（REPEAT/LINEAR）完成。
    vec3 tc = vec3(P.x, P.z, P.y);

    float wdx = texture(uNoise, tc / 8000.0).b - 0.5;
    float wdz = texture(uNoise, (tc + vec3(3500.0, 1700.0, 2600.0)) / 8000.0).b - 0.5;

    float u1 = fract(3.0 * p + 2.0 * q + 4300.0 / 12000.0);
    float w1 = fract(-2.0 * p + 3.0 * q + 1100.0 / 11160.0);
    float wdx_d = texture(uNoise, vec3(u1, (P.y + 1900.0) / 12840.0, w1)).a - 0.5;
    float u2 = fract(3.0 * p + 2.0 * q + 9100.0 / 12000.0);
    float w2 = fract(-2.0 * p + 3.0 * q + 7300.0 / 11160.0);
    float wdz_d = texture(uNoise, vec3(u2, (P.y + 5100.0) / 12840.0, w2)).a - 0.5;

    float xw = P.x + 1000.0 * wdx + 400.0 * wdx_d;
    float zw = P.z + 1000.0 * wdz + 400.0 * wdz_d;
    vec2 wuv = vec2(xw * uInvPeriodM, zw * uInvPeriodM);
    vec2 weather = texture(uWeather, wuv).rg;
    float C = weather.x;
    float T = weather.y;
    if (C <= 0.0) {
        return 0.0;
    }

    float warp = (0.5 * texture(uNoise, tc / 6000.0).b - 0.5) * 0.20;
    float hw = clamp(hc + warp, 0.0, 1.0);

    float core = smoothstep(0.03, 0.6, C);
    float n_top = texture(uNoise, vec3(P.x / 12000.0, P.z / 12000.0, 0.37)).b;
    float n_top_b = texture(uNoise, vec3(P.x / 6000.0, P.z / 6000.0, 0.63)).b;
    float top_h = 0.24 + 0.66 * T * (1.0 - 0.65 + 0.65 * core);
    top_h += 0.8 * ((n_top - 0.5) + 0.5 * (n_top_b - 0.5));
    top_h = clamp(top_h, 0.14, 0.96);

    float base_h = clamp(0.03 + 0.30 * (wdx + wdz), 0.0, 0.20);
    float bottom = smoothstep(base_h, base_h + 0.11 + 0.05 * (1.0 - T), hw);
    float top = 1.0 - smoothstep(top_h - 0.22, top_h + 0.02, hw);
    float dim = clamp(C * bottom * top, 0.0, 1.0);

    float nlf = texture(uNoise, tc / 12000.0).r;
    float nbil = texture(uNoise, tc / 6000.0).b;
    float comp = clamp((0.55 * nlf + 0.45 * nbil) * 1.4 + 0.05, 0.0, 1.0);
    float us = fract(5.0 * p + 6.0 * q + 1700.0 / 6145.0);
    float ws = fract(-6.0 * p + 5.0 * q + 2600.0 / 5590.0);
    float n_mid = texture(uNoise, vec3(us, (P.y + 900.0) / 6780.0, ws)).a;
    comp = clamp(comp + 0.15 * (n_mid - 0.5), 0.0, 1.0);

    float D = clamp((comp - (1.0 - dim)) * 3.0, 0.0, 1.0);
    D = clamp(D * (1.0 + 0.15 * (n_mid - 0.5)), 0.0, 1.0);
    if (!(dim > 0.06)) {
        D = 0.0;
    }

    // 密度级细侵蚀（C1 dens_periodic 末尾）。
    float nhf = texture(uNoise, tc / 3000.0).g;
    float whf = texture(uNoise, tc / 1500.0).a;
    float detail = 0.5 * nhf + 0.5 * whf;
    float edge = clamp(1.0 - D * 2.5, 0.0, 1.0);
    D = clamp(D - detail * 0.40 * edge, 0.0, 1.0);
    return D;
}

// ray-march 级别 3 层 3D 噪声侵蚀（C1 c1_config_render_4k.py 的 det1..det3）。
// 输入 base D（未乘 0.125），返回同样未缩放的 D。
float cloudMarchDensityRaw(vec3 P, float t) {
    float D = cloudBaseDensity(P);
    if (D <= 0.0) {
        return 0.0;
    }
    vec3 tc = vec3(P.x, P.z, P.y);
    float det1 = texture(uNoise, tc / 2200.0).g;
    float det2 = texture(uNoise, tc / 1100.0).a;
    float det3 = texture(uNoise, tc / 550.0).g;
    float dfade = clamp((28000.0 - t) / 8000.0, 0.0, 1.0);
    D = clamp(D + dfade * (2.8 * (det1 - 0.35) * 4.0 * D * (1.0 - D) +
                           1.2 * (det2 - 0.40) * 4.0 * D * (1.0 - D) +
                           1.4 * (det3 - 0.40) * 4.0 * D * (1.0 - D)),
                0.0, 1.0);
    return D;
}
)glsl";

// LUT 逐层烘焙 main（location 0 = LUT RGBA32F: R=Tup,G=Tsun；location 1 = carry RGBA32F）。
inline constexpr const char* kCloudLutMainGlsl = R"glsl(
uniform sampler2D uCarryIn;
uniform float uSigmaExt;
uniform vec3  uSunDir;
uniform float uSunTapStep;
uniform int   uSunTaps;
uniform int   uLutW;
uniform int   uLutH;
uniform int   uLutD;
uniform int   uLayer;

layout(location = 0) out vec4 oLut;
layout(location = 1) out vec4 oCarry;

void main() {
    ivec2 px = ivec2(gl_FragCoord.xy);
    vec2 uv = (vec2(px) + 0.5) / vec2(float(uLutW), float(uLutH));
    float h = 1.0 - (float(uLayer) + 0.5) / float(uLutD);  // layer 0 = 云顶
    vec3 p = vec3(uv.x * uPeriodM, uBaseM + h * (uTopM - uBaseM), uv.y * uPeriodM);

    // LUT 存原始 Tup/Tsun（未乘 0.125）；积分时再按 C1 口径 **k（见 march main）。
    // 不能在 LUT 里预乘 0.125：0.125 次幂在采样后做 vs 插值后做不等价（强非线性）。
    float d = cloudBaseDensity(p);
    float dy = (uTopM - uBaseM) / float(uLutD);
    float tau = texelFetch(uCarryIn, px, 0).r + d * uSigmaExt * dy;
    float tup = exp(-tau);

    float acc = 0.0;
    for (int i = 0; i < uSunTaps; ++i) {
        vec3 q = p + uSunDir * (uSunTapStep * (float(i) + 0.5));
        if (q.y > uBaseM && q.y < uTopM) {
            acc += cloudBaseDensity(q) * uSunTapStep;
        }
    }
    float tsun = exp(-uSigmaExt * acc);

    oLut = vec4(tup, tsun, 0.0, 1.0);
    oCarry = vec4(tau, 0.0, 0.0, 0.0);
}
)glsl";

// 视线积分（每步全屏推进 [uRayBegin, uRayEnd) 段；状态 S/T 从 uStateIn 接力）。
inline constexpr const char* kCloudMarchMainGlsl = R"glsl(
uniform sampler2D uStateIn;
uniform sampler3D uLut;
uniform vec3  uObserver;
uniform int   uEqW;
uniform int   uEqH;
uniform int   uMaxSteps;
uniform int   uRayBegin;
uniform int   uRayEnd;
uniform int   uInit;          // 1 = 首片（S=0,T=1，不读 uStateIn）
uniform float uSigmaExt;
uniform float uInvHazeScaleM;
uniform float uMaxDistM;
uniform vec3  uSunDir;
uniform vec3  uSunColor;
uniform vec3  uSkyAmbTop;
uniform vec3  uSkyAmbHorizon;
uniform vec3  uSkyHorizon;
uniform vec3  uGroundColor;
uniform float uAmbGain;
uniform float uBounceGain;

layout(location = 0) out vec4 oColor;

float hgPhase(float c, float g) {
    float g2 = g * g;
    float denom = max(1.0 + g2 - 2.0 * g * c, 1e-4);
    return (1.0 - g2) / (denom * sqrt(denom));
}

void main() {
    ivec2 px = ivec2(gl_FragCoord.xy);
    float u = (float(px.x) + 0.5) / float(uEqW);
    float v = (float(px.y) + 0.5) / float(uEqH);
    float phi = (u - 0.5) * 6.283185307179586;
    float elev = (0.5 - v) * 3.141592653589793;
    float ce = cos(elev);
    vec3 dir = vec3(ce * cos(phi), sin(elev), ce * sin(phi));

    vec4 prev = (uInit != 0) ? vec4(0.0, 0.0, 0.0, 1.0) : texelFetch(uStateIn, px, 0);
    vec3 S = prev.rgb;
    float T = prev.a;

    // 视线与云层 slab (y ∈ [base, top]) 求交。
    float dy = dir.y;
    float t0 = 0.0;
    float t1 = 0.0;
    bool hit = false;
    if (abs(dy) > 1e-6) {
        float ta = (uBaseM - uObserver.y) / dy;
        float tb = (uTopM - uObserver.y) / dy;
        t0 = min(ta, tb);
        t1 = max(ta, tb);
        hit = true;
    } else if (uObserver.y > uBaseM && uObserver.y < uTopM) {
        t0 = 0.0;
        t1 = uMaxDistM;
        hit = true;
    }
    t0 = max(t0, 0.0);
    t1 = min(t1, uMaxDistM);
    if (!hit || t1 <= t0) {
        oColor = prev;
        return;
    }

    float dsc = (t1 - t0) / float(uMaxSteps);
    vec3 sun_dir = uSunDir;  // 调用方保证已归一化
    float fade_width = max(uMaxDistM * 0.2, 1.0);
    float lut_d = max(float(textureSize(uLut, 0).z), 1.0);

    for (int i = uRayBegin; i < uRayEnd; ++i) {
        float t = t0 + (float(i) + 0.5) * dsc;
        vec3 p = uObserver + dir * t;
        float D = cloudMarchDensityRaw(p, t);
        if (D <= 0.0) {
            continue;
        }
        float Deff = D * kDensityCalibration;
        float hh = clamp((p.y - uBaseM) * uInvCloudHeight, 0.0, 1.0);
        float lut_w = clamp(1.0 - hh, 0.5 / lut_d, 1.0 - 0.5 / lut_d);
        vec2 lut_rg = texture(uLut, vec3(p.x * uInvPeriodM, p.z * uInvPeriodM, lut_w)).rg;
        // C1 口径：先三线性采样原始 Tup/Tsun，再取 **k=0.125（3 次 sqrt，比 pow 快）。
        float tupk = sqrt(sqrt(sqrt(clamp(lut_rg.r, 0.0, 1.0))));
        float Tk = sqrt(sqrt(sqrt(clamp(lut_rg.g, 0.0, 1.0))));

        float cos_sun = dot(dir, sun_dir);
        float ph0 = 0.7 * hgPhase(cos_sun, 0.70) + 0.3 * hgPhase(cos_sun, -0.25);
        float ph1 = 0.7 * hgPhase(cos_sun * 0.5, 0.70) + 0.3 * hgPhase(cos_sun * 0.5, -0.25);
        float ph2 = 0.7 * hgPhase(cos_sun * 0.25, 0.70) + 0.3 * hgPhase(cos_sun * 0.25, -0.25);
        vec3 sun_L = uSunColor * (ph0 * Tk + 0.35 * ph1 * sqrt(Tk) +
                                  0.15 * ph2 * sqrt(sqrt(Tk)));
        vec3 ambc = mix(uSkyAmbHorizon, uSkyAmbTop, hh);
        vec3 skyamb = ambc * (0.30 + 0.70 * tupk) * uAmbGain;
        vec3 bounce = uGroundColor * ((1.0 - 0.6 * tupk) * uBounceGain);
        vec3 L = sun_L + skyamb + bounce;

        float fade = clamp((uMaxDistM - t) / fade_width, 0.0, 1.0);
        float a = (1.0 - exp(-uSigmaExt * Deff * dsc)) * fade;
        float haze = 1.0 - exp(-t * uInvHazeScaleM);
        L = L * (1.0 - haze) + uSkyHorizon * haze;
        S += T * a * L;
        T *= (1.0 - a);
    }
    oColor = vec4(S, T);
}
)glsl";

// b_out 混合：uTwo==0 时拷贝 uA；否则 mix(uA,uB,alpha)（S/T 通道统一 lerp）。
inline constexpr const char* kCloudBlendFs = R"glsl(
#version 330 core
uniform sampler2D uA;
uniform sampler2D uB;
uniform float uAlpha;
uniform int uTwo;
layout(location = 0) out vec4 oColor;

void main() {
    ivec2 px = ivec2(gl_FragCoord.xy);
    vec4 a = texelFetch(uA, px, 0);
    if (uTwo == 0) {
        oColor = a;
        return;
    }
    vec4 b = texelFetch(uB, px, 0);
    oColor = mix(a, b, clamp(uAlpha, 0.0, 1.0));
}
)glsl";

}  // namespace jpov

#endif  // JPOV_SRC_SKYDOME_CLOUD_DENSITY_GLSL_H_
