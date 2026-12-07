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

out vec3 vCenter;
out vec3 vRadii;
out float vDensity;
out vec2 vRot;
out float vSeed;
out vec3 vWorld;

void main() {
    vec2 corner = vec2((gl_VertexID == 1 || gl_VertexID == 3) ? 1.0 : -1.0,
                       (gl_VertexID >= 2) ? 1.0 : -1.0);
    float r = max(max(aRadiiDensity.x, aRadiiDensity.y), aRadiiDensity.z);
    vec3 world = aCenter + (uCamRight * corner.x + uCamUp * corner.y) * (r * 1.05);
    vWorld  = world;
    vCenter = aCenter;
    vRadii  = aRadiiDensity.xyz;
    vDensity= aRadiiDensity.w;
    vRot    = aRotSeed.xy;
    vSeed   = aRotSeed.z;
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

const float kPi = 3.14159265358979;

vec3 RotY(vec3 p, float a) {
    float c = cos(a), s = sin(a);
    return vec3(c * p.x + s * p.z, p.y, -s * p.x + c * p.z);
}
vec3 RotX(vec3 p, float a) {
    float c = cos(a), s = sin(a);
    return vec3(p.x, c * p.y - s * p.z, s * p.y + c * p.z);
}
// world -> particle local（单位球空间）。t 始终是**世界米**。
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
float Fbm(vec3 p) {
    return 0.62 * Noise3(p) + 0.38 * Noise3(p * 2.03 + vec3(7.1, 3.7, 1.9));
}

// u：local 单位球空间（|u|<=1 才可能有密度）。
float DensityLocal(vec3 u) {
    float r2 = dot(u, u);
    if (r2 >= 1.0) { return 0.0; }
    float q = 1.0 - r2;
    float d = 0.0;
    if (uShape == 0) {
        d = q;                                    // 软核
    } else if (uShape == 1) {
        d = q * q * q;                            // 密核
    } else if (uShape == 2) {
        d = q * q * smoothstep(-0.80, -0.35, u.y); // 平底
    } else if (uShape == 3) {
        // 花椰菜：3 个偏置球 + 1 个顶球取 max ⇒ 表面有团块感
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
    } else {
        // 侵蚀：用 fbm **扭曲半径**（不是对密度做硬阈值）⇒ 表面成团块/被撕碎，
        // 且不会出现阈值化带来的椒盐噪点。
        float n = Fbm(u * uNoiseScale + vec3(vSeed * 13.0, vSeed * 7.0, vSeed * 3.0));
        float warp = 1.0 + uNoiseAmp * (n - 0.5) * 2.0;
        float q2 = max(0.0, 1.0 - r2 * warp * warp);
        d = q2 * q2;
        if (uShape == 5) {
            // hero：先按噪声把域掰弯，再叠花椰菜的多瓣 + 平底窗口。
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
            lump = lump * lump;
            d = lump * smoothstep(-0.85, -0.45, uu.y);
        }
    }
    return max(d, 0.0);
}

// 从 worldPos 沿太阳方向穿出粒子的光学厚度（4 个中点采样）。
float SunOD(vec3 worldPos) {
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
    // 需要细节的档（eroded/hero）用 8 个采样，否则低频噪声会被 4 个点采成斑点。
    // 注意：不能用 `const int`——初值来自 uniform，GLSL 不认（这个坑踩第二次）。
    int sun_steps = (uShape >= 4) ? 10 : 4;
    float dt = tExit / float(sun_steps);
    float od = 0.0;
    for (int i = 0; i < sun_steps; ++i) {
        od += DensityLocal(o + d * (dt * (float(i) + 0.5))) * dt;
    }
    return od;
}

void main() {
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

    int steps = clamp(uViewSteps, 1, 16);
    float dt = (t1 - tEnter) / float(steps);
    float jitter = Hash13(vec3(gl_FragCoord.xy, vSeed * 91.7 + 3.1));

    // 低仰角时蓝光被瑞利散射吃掉：7° ~= (0.61, 0.27, 0.045)。
    // 只作用于云（与上一轮解析云同口径）——天球自己的色温曲线不动。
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
        float dens = DensityLocal(u) * vDensity;
        if (dens <= 1e-4) { continue; }

        float od = SunOD(uCamPos + rd * t);
        float Tsun = exp(-uSigma * od);
        // 多次散射的廉价近似（同上一轮解析云的口径）：厚处衰减得慢得多。
        float multi = 0.55 * exp(-uSigma * od * 0.35) +
                      0.22 * exp(-uSigma * od * 0.10);
        // 边缘薄处更透亮（powder）：只在密度低时生效，避免中心发白。
        float powder = 1.0 - exp(-2.5 * dens);
        // 前向散射（银边）：视线朝太阳时，薄处被背后太阳透亮。
        float mu_fwd = max(dot(rd, uSunDir), 0.0);
        float fwd = (0.85 * pow(mu_fwd, 6.0) + 0.15) * (1.0 - dens);
        vec3 lum = sunCol * (phase * Tsun * 2.8 + multi * 0.35 + fwd * 0.9) *
                       (0.55 + 0.45 * powder) +
                   uAmbient * 0.25;

        float tau = uSigma * dens * dt;
        float ext = 1.0 - exp(-tau);
        L += T * lum * ext;
        T *= exp(-tau);
        if (T < 0.01) { break; }
    }

    // 轮廓软淡出：撞击参数 b 越接近 1，弦越短、采样越稀；不淡出会在边缘留下
    // 椒盐状断裂（远看像一道脱离主体的新月）。
    float dd = dot(d, d);
    vec3 oc = o - d * (dot(o, d) / max(dd, 1e-9));
    float rim = smoothstep(1.0, 0.90, length(oc));

    float alpha = (1.0 - T) * rim;
    if (alpha < 1e-4) { discard; }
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
              const Color& ambient_color);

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
