// JPOV CloudServer LUT 烘焙 GLSL（M2）—— 密度采样 + Tup/Tsun 逐层烘焙。
//
// 密度公式（临时版，M4 出图后再细调；与 C1 同源但只用一个 R8 3D 噪声）：
//   D = saturate((comp − (1 − dim)) · 3)
//     dim    = cover · bottom(h) · top(h)（Nubis 2.5D 垂直剖面，type 决定云顶）
//     comp   = 0.6·n_lo + 0.4·n_hi（同一张周期噪声在不同尺度/偏移下采样）
//   输入：weather RG8（R=cover，G=type；uv ∈ [0,1]）、noise R8 128³ repeat。
//   世界坐标：xz 周期 = uPeriodM（48 km），y ∈ [uBaseM, uTopM]。
//
// LUT 层索引约定：layer 0 = 云顶（h = 1 − (layer+0.5)/uLutD），向下递减到云底；
// 这样 z 层带按调度器递增顺序从上往下烘，Tup 的跨层 cumsum 用 carry 乒乓传递，
// 无需回读。R = Tup = exp(−τ)，G = Tsun = exp(−σ·∫D ds)（uSunTaps 个 tap × uSunTapStep）。

#ifndef JPOV_SRC_SKYDOME_CLOUD_DENSITY_GLSL_H_
#define JPOV_SRC_SKYDOME_CLOUD_DENSITY_GLSL_H_

namespace jpov {

// 全屏三角形 VS（3 顶点、无 VBO）。
inline constexpr const char* kCloudLutVs = R"glsl(
#version 330 core
void main() {
    vec2 c = vec2((gl_VertexID == 1) ? 3.0 : -1.0,
                  (gl_VertexID == 2) ? 3.0 : -1.0);
    gl_Position = vec4(c, 0.0, 1.0);
}
)glsl";

// LUT 逐层烘焙 FS：location 0 = LUT RG8（R=Tup, G=Tsun），location 1 = carry RGBA32F。
inline constexpr const char* kCloudLutFs = R"glsl(
#version 330 core
uniform sampler2D uWeather;
uniform sampler3D uNoise;
uniform sampler2D uCarryIn;
uniform float uPeriodM;
uniform float uBaseM;
uniform float uTopM;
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
    return clamp((comp - (1.0 - dim)) * 3.0, 0.0, 1.0);
}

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

}  // namespace jpov

#endif  // JPOV_SRC_SKYDOME_CLOUD_DENSITY_GLSL_H_
