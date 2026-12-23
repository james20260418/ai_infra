// JPOV CloudServer GLSL（M2 LUT 烘焙 + M3 视线积分 + b_out 混合）
//
// 密度公式（临时版，M4 出图后再细调；与 C1 同源但只用一个 R8 3D 噪声）：
//   D = saturate((comp − (1 − dim)) · 3)
//     dim    = cover · bottom(h) · top(h)（Nubis 2.5D 垂直剖面，type 决定云顶）
//     comp   = 0.6·n_lo + 0.4·n_hi（同一张周期噪声在不同尺度/偏移下采样）
//   输入：weather RG8（R=cover，G=type；需 repeat 平铺 + uv 周期）、noise R8 128³ repeat。
//   世界坐标：xz 周期 = uPeriodM（48 km），y ∈ [uBaseM, uTopM]。
//
// LUT 层索引约定：layer 0 = 云顶（h = 1 − (layer+0.5)/uLutD），向下递减到云底；
// 这样 z 层带按调度器递增顺序从上往下烘，Tup 的跨层 cumsum 用 carry 乒乓传递，
// 无需回读。R = Tup = exp(−τ)，G = Tsun = exp(−σ·∫D ds)（uSunTaps 个 tap × uSunTapStep）。
// LUT 的 xz 采样需周期（repeat），y（w）在 shader 里 clamp 到层中心。
//
// equirect 约定（输出纹理 & 采样统一）：2:1 整球；u=(col+0.5)/W,
//   φ=(u−0.5)·2π（u=0.5 → +X）；纹理 v=(row+0.5)/H，
//   elev=(0.5−v)·π（v=0 → 天顶，v=1 → 天底）；
//   dir=(cos(elev)·cosφ, sin(elev), cos(elev)·sinφ)。
//   GL 纹理 v=0 即 FBO 第 0 行（gl_FragCoord.y≈0），所以 FBO 底行写天顶；
//   用 glReadPixels 按行 0→H-1 存 PNG 时图片顶行 = 天顶（与 equirect 文档一致）。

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
uniform float uBaseM;
uniform float uTopM;

float cloudDensity(vec3 p) {
    float h = (p.y - uBaseM) / (uTopM - uBaseM);
    if (h <= 0.0 || h >= 1.0) {
        return 0.0;
    }
    vec2 w = texture(uWeather, p.xz / uPeriodM).rg;
    float cover = w.r;
    float type = w.g;
    if (cover <= 0.01) {
        return 0.0;
    }
    float bottom = smoothstep(0.0, 0.11 + 0.05 * (1.0 - type), h);
    float top_h = 0.24 + 0.66 * type;
    float top = 1.0 - smoothstep(max(top_h - 0.22, 0.14), top_h + 0.02, h);
    float dim = cover * bottom * top;

    float scale_lo = uPeriodM / 4.0;
    float scale_hi = uPeriodM / 16.0;
    float n_lo = texture(uNoise, vec3(p.x, p.y, p.z) / scale_lo).r;
    float n_hi = texture(uNoise, vec3(p.x + 1700.0, p.y + 900.0, p.z + 2600.0) / scale_hi).r;
    float comp = clamp((0.6 * n_lo + 0.4 * n_hi) * 1.4 + 0.05, 0.0, 1.0);
    // 密度标定 0.125：与 C1 预实验的 factors=0.125（SIGMA_EXT*k）对齐；使 sigma_ext_per_m
    // 默认 0.018 就能得到参考图那种半透明观感（LUT 与积分共用同一 D）。
    return clamp((comp - (1.0 - dim)) * 3.0, 0.0, 1.0) * 0.125;
}
)glsl";

// LUT 逐层烘焙 main（location 0 = LUT RG8: R=Tup,G=Tsun；location 1 = carry RGBA32F）。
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

    float d = cloudDensity(p);
    float dy = (uTopM - uBaseM) / float(uLutD);
    float tau = texelFetch(uCarryIn, px, 0).r + d * uSigmaExt * dy;
    float tup = exp(-tau);

    float acc = 0.0;
    for (int i = 0; i < uSunTaps; ++i) {
        vec3 q = p + uSunDir * (uSunTapStep * (float(i) + 0.5));
        if (q.y > uBaseM && q.y < uTopM) {
            acc += cloudDensity(q) * uSunTapStep;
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
uniform float uMaxDistM;
uniform vec3  uSunDir;
uniform vec3  uSunColor;
uniform vec3  uSkyAmbTop;
uniform vec3  uSkyAmbHorizon;
uniform vec3  uGroundColor;
uniform float uAmbGain;
uniform float uBounceGain;
uniform float uHazeScaleM;

layout(location = 0) out vec4 oColor;

float hgPhase(float c, float g) {
    float g2 = g * g;
    float denom = max(1.0 + g2 - 2.0 * g * c, 1e-4);
    return (1.0 - g2) / pow(denom, 1.5);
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
    vec3 sun_dir = normalize(uSunDir);
    float fade_width = max(uMaxDistM * 0.2, 1.0);
    float lut_d = max(float(textureSize(uLut, 0).z), 1.0);

    for (int i = uRayBegin; i < uRayEnd; ++i) {
        float t = t0 + (float(i) + 0.5) * dsc;
        vec3 p = uObserver + dir * t;
        float D = cloudDensity(p);
        if (D <= 0.0) {
            continue;
        }
        float hh = clamp((p.y - uBaseM) / (uTopM - uBaseM), 0.0, 1.0);
        float lut_w = clamp(1.0 - hh, 0.5 / lut_d, 1.0 - 0.5 / lut_d);
        vec2 lut_rg = texture(uLut, vec3(p.x / uPeriodM, p.z / uPeriodM, lut_w)).rg;
        float Tup = clamp(lut_rg.r, 0.0, 1.0);
        float Tsun = clamp(lut_rg.g, 0.0, 1.0);

        float cos_sun = dot(dir, sun_dir);
        float ph0 = 0.7 * hgPhase(cos_sun, 0.70) + 0.3 * hgPhase(cos_sun, -0.25);
        float ph1 = 0.7 * hgPhase(cos_sun * 0.5, 0.70) + 0.3 * hgPhase(cos_sun * 0.5, -0.25);
        float ph2 = 0.7 * hgPhase(cos_sun * 0.25, 0.70) + 0.3 * hgPhase(cos_sun * 0.25, -0.25);
        vec3 sun_L = uSunColor * (ph0 * Tsun + 0.35 * ph1 * sqrt(Tsun) +
                                  0.15 * ph2 * pow(Tsun, 0.25));
        vec3 ambc = mix(uSkyAmbHorizon, uSkyAmbTop, hh);
        vec3 skyamb = ambc * (0.30 + 0.70 * Tup) * uAmbGain;
        vec3 bounce = uGroundColor * ((1.0 - 0.6 * Tup) * uBounceGain);
        vec3 L = sun_L + skyamb + bounce;

        float fade = clamp((uMaxDistM - t) / fade_width, 0.0, 1.0);
        float a = (1.0 - exp(-uSigmaExt * D * dsc)) * fade;
        float haze = 1.0 - exp(-t / max(uHazeScaleM, 1e-3));
        L = L * (1.0 - haze) + uSkyAmbHorizon * haze;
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
