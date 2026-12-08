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
#include "tools/jpov/src/skydome/cloud_volume_glsl.h"
#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/skydome/cloud_bsm.h"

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
uniform vec3 uCamPos;
uniform int  uShape;

out vec3 vCenter;
out vec3 vRadii;
out float vDensity;
out vec2 vRot;
out float vSeed;
out vec3 vWorld;
out float vVisibility;

// march 盒相对 CloudParticle::radii 的放大系数（与 FS 的 kVolumeMarchScale 同值）。
// 可见外形由 halo 决定，|wp-c| 最远 ~1.76×radii；四边形必须覆盖它。
const float kVolumeMarchScale = 1.8;

void main() {
    vec2 corner = vec2((gl_VertexID == 1 || gl_VertexID == 3) ? 1.0 : -1.0,
                       (gl_VertexID >= 2) ? 1.0 : -1.0);
    vec3 rr = aRadiiDensity.xyz * kVolumeMarchScale;
    vec2 half_size;
    if (uShape == 7) {
        // 轴对齐盒：**透视**下的角向包围盒（八角的角向范围投影到中心平面）。
        // 两个必须处理的退化：
        //   · 旧实现用「相机基上的支撑函数」当半宽 —— 正交投影才成立；
        //     透视下近角张角更大，大扁盒会被四边形的顶边裁成一条直线。
        //   · 只要有角点落在近平面内/相机后方，角向范围就是**无界**（覆盖全屏）；
        //     旧实现直接 `continue` 掉这些角，于是算出一个偏小的四边形 ⇒
        //     云上出现一条**矩形硬切边**（实测 g3/云海图右上角）。
        vec3 fwd = normalize(cross(uCamUp, uCamRight));
        float dc = dot(aCenter - uCamPos, fwd);
        float sx = 0.0;
        float sy = 0.0;
        bool unbounded = false;
        for (int i = 0; i < 8; ++i) {
            vec3 c = aCenter + vec3((i & 1) == 0 ? -rr.x : rr.x,
                                    (i & 2) == 0 ? -rr.y : rr.y,
                                    (i & 4) == 0 ? -rr.z : rr.z);
            vec3 v = c - uCamPos;
            float d = dot(v, fwd);
            if (d <= 1.0) {
                unbounded = true;
                break;
            }
            sx = max(sx, abs(dot(v, uCamRight)) / d);
            sy = max(sy, abs(dot(v, uCamUp)) / d);
        }
        // 100 km 的四边形：任何视锥都会被它覆盖（顶点仍在相机前方 ⇒ 正常光栅化）。
        half_size = unbounded ? vec2(1.0e5) : (vec2(sx, sy) * max(dc, 1.0) * 1.10);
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
uniform int   uIntegrator;  // 0 = 逐点 march（旧）；1 = 解析核 + 噪音边（新）
uniform int   uSunTaps;
uniform float uNoiseAmp;
uniform float uNoiseScale;
uniform float uBrightness;
uniform float uPixelAngle;  // 一个像素的角尺寸（弧度）
uniform float uFeatureM;    // 体积档：噪声基频特征尺度（米）
uniform vec2  uAnisoDir;    // 噪声各向异性方向（世界 xz，未归一化也行）
uniform float uAniso;       // >1 = 沿该方向拉长（卷云 3~6，其它 1）

// ── 每实例的形状差异（"不要复制粘贴"）──
// 云盒只有 center/radii/density/seed 是每实例的；yaw/tilt 对体积档空出来了，
// 就当作两个**形状变体旋钮**：变体 A 改噪声种子（轮廓/洞口全变），变体 B 改侵蚀强度。
// 没有它，同一帧里的云就是"同一朵缩放+旋转"，一眼假。
float ShapeSeed() { return vSeed + fract(vRot.x / 6.2831853) * 61.0; }
float ShapeAmp()  { return uNoiseAmp * clamp(0.85 + 0.30 * vRot.y, 0.55, 1.35); }

// ── BSM（Beer Shadow Map）──
uniform int      uUseBsm;
uniform sampler2D uBsm0;   // cascade 0, interval tex0
uniform sampler2D uBsm1;   // cascade 0, interval tex1
uniform sampler2D uBsm2;   // cascade 1, interval tex0
uniform sampler2D uBsm3;   // cascade 1, interval tex1
uniform vec4     uBsmCascade0;   // (center.xyz, extent)
uniform vec4     uBsmCascade1;
uniform float    uBsmDepthRange;

const float kPi = 3.14159265358979;
// 体积档的 march 盒相对 CloudParticle::radii 的放大系数。
// 密度场的**可见外形**由 halo 决定：|wp-c| 最远可达 ~1.76×radii
//（rn ≤ 1.32、halo_w ≤ 1.22、warp 位移 0.3），比 radii 本身还大。
// march 盒（ray-box / billboard / BSM 剔除）必须把这段也包进来，否则
// 云会在盒面被切出一条**笔直的平面边**。
const float kVolumeMarchScale = 1.8;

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

)glsl";

    static constexpr const char* kFsTail = R"glsl(float DensityLocal(vec3 u, float fp) {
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
    // 采样数由命令给（uSunTaps），不再按形状硬编码。
    int sun_steps = clamp(uSunTaps, 1, 10);
    float dt = tExit / float(sun_steps);
    // 带限：dt 是**世界米**，|d| = 局部单位/世界米 ⇒ 太阳步长的局部足迹 = dt·√a。
    // （旧写法 fp·√a 把两个"每米"量相乘，实际小了 min_radius(400~900) 倍 ⇒ 太阳采样
    //   去采未解析的高频，阴影出像素级噪点。）
    float fp_sun = max(fp, dt * sqrt(a));
    float od = 0.0;
    for (int i = 0; i < sun_steps; ++i) {
        // vDensity：与视线 march 的消光口径一致（缺了它，density<1 的云自阴影被放大 1/density 倍）。
        od += DensityLocal(o + d * (dt * (float(i) + 0.5)), fp_sun) * vDensity * dt;
    }
    return od;
}

// ── 体积档：一个粒子 = 一朵云的包围盒（连续场，不再是一堆球）──
float VolumeDensity(vec3 wp, float fp) {
    // 与 BSM 生成共用同一份密度（cloud_volume_glsl.h）：单一真相。
    return CloudVolumeDensity(wp, vCenter, vRadii, uFeatureM, ShapeSeed(), ShapeAmp(),
                              fp, uAnisoDir, uAniso);
}

vec3 BsmRight(vec3 L) {
    vec3 ref = (abs(L.y) < 0.9) ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    return normalize(cross(ref, L));
}
vec3 BsmUp(vec3 L, vec3 right) { return cross(L, right); }

// 每 texel 存两段云：(front, thickness, od) ×2。
float BsmRamp(vec3 fto, float dTop) {
    float t = clamp((dTop - fto.x) / max(fto.y, 1.0), 0.0, 1.0);
    return fto.z * t;
}

// 返回无量纲积分 ∫density ds；<0 表示点在级联覆盖之外（调用方回退到逐点采样）。
float BsmOD(vec3 wp) {
    vec4 c = (length(wp - uBsmCascade0.xyz) < 0.5 * uBsmCascade0.w)
                 ? uBsmCascade0 : uBsmCascade1;
    vec3 right = BsmRight(uSunDir);
    vec3 up = BsmUp(uSunDir, right);
    vec2 uv = vec2(dot(wp - c.xyz, right), dot(wp - c.xyz, up)) / c.w + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) { return -1.0; }
    vec4 a;
    vec4 b;
    if (c.w == uBsmCascade0.w) {
        a = texture(uBsm0, uv);
        b = texture(uBsm1, uv);
    } else {
        a = texture(uBsm2, uv);
        b = texture(uBsm3, uv);
    }
    float dTop = 0.5 * uBsmDepthRange - dot(wp - c.xyz, uSunDir);
    return BsmRamp(a.xyz, dTop) + BsmRamp(vec3(a.w, b.x, b.y), dTop);
}

// 逐点太阳光程（n 个采样；n=10 是全量，n=5 是"只覆盖自身"的短程）。
float SunTapsN(vec3 wp, float fp, int n) {
    const int kMax = 10;
    int taps = clamp(n, 1, kMax);
    // 光程只覆盖 **wp → 盒外**（slab method）：旧实现把 n 个 tap 均匀撒在
    // "整条盒弦"上（2·Σ|r·L|），对扁盒等于步长 1.5 km —— 460 m 厚的层云
    // 只被采到 0~2 次 ⇒ 自阴影忽有忽无，画面上是**平行条带/放射状摩尔纹**。
    vec3 box_r = vRadii * kVolumeMarchScale;
    vec3 bp = (wp - vCenter) / box_r;
    // 方向分量做 epsilon 钳制：1/0 在 GLSL 里是 inf，而 0*inf = NaN 会污染 min/max。
    vec3 L = sign(uSunDir) * max(abs(uSunDir), vec3(1.0e-6));
    // ⚠️ bp 是**归一化盒坐标**（半径 1），射线方向在该空间里是 L/box_r（逐分量）。
    //    所以出盒距离 t = (±1 − bp) · box_r / L —— **必须乘 box_r**。
    //    （漏了这一项：t_exit 小 box_r 倍 → sun_step 被 1 m 下限钳住 →
    //      10 个 tap 只扫 10 m ⇒ od_short≈10 ⇒ 云的**自阴影整个消失**。）
    vec3 tp = (vec3(1.0) - bp) * box_r / L;
    vec3 tn = (-vec3(1.0) - bp) * box_r / L;
    float t_exit = min(min(max(tp.x, tn.x), max(tp.y, tn.y)),
                       max(tp.z, tn.z));
    if (!(t_exit > 0.0)) { return 0.0; }
    t_exit = min(t_exit, 1.0e5);
    float sun_step = max(t_exit / float(taps), 1.0);
    // 带限：太阳步长（米）换算成特征胞元数；比视线足迹粗时按粗的来。
    float fp_taps = max(fp, sun_step / max(uFeatureM, 1.0));
    float od = 0.0;
    for (int k = 0; k < kMax; ++k) {
        if (k >= taps) { break; }
        vec3 sp = wp + uSunDir * (sun_step * (float(k) + 0.5));
        // 乘 vDensity：与视线 march / BSM 的密度口径统一（否则 density<1 的云阴影过重）。
        od += VolumeDensity(sp, fp_taps) * vDensity * sun_step;
    }
    return od;
}

void VolumeMain() {
    vec3 rd = normalize(vWorld - uCamPos);
    vec3 box_r = vRadii * kVolumeMarchScale;
    vec3 lo = vCenter - box_r;
    vec3 hi = vCenter + box_r;
    vec3 inv = 1.0 / rd;
    vec3 ta = (lo - uCamPos) * inv;
    vec3 tb = (hi - uCamPos) * inv;
    vec3 tmn = min(ta, tb);
    vec3 tmx = max(ta, tb);
    float tEnter = max(max(tmn.x, tmn.y), max(tmn.z, 0.0));
    float tExit = min(min(tmx.x, tmx.y), tmx.z);
    if (tExit <= tEnter) { discard; }

    // 上限曾经是 48：大盒/掠视时步长可达 300 m，云顶 140 m 的淡出被整段跳过
    // ⇒ 轮廓变成一条 1 px 硬边。步数必须能随"盒内光程"增长。
    // march 盒放大到 kVolumeMarchScale 后，步数必须**同比例**放大：
    // 否则 dt 变大 ⇒ 带限 fp = dt/feature 跟着变粗 ⇒ FbmLod 把细节 octave 全砍掉，
    // 云会从"絮状花椰菜"退化成光滑馒头（实测：同样 56 步，改盒后细节全丢）。
    int steps = clamp(int(float(uViewSteps) * kVolumeMarchScale + 0.5), 6, 512);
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

        // 太阳方向：**混合**——自身/近场用 5 点短程（干净的高光与边缘），
        // 云间长距离遮挡再加 BSM 的"超出部分"。
        // 纯 BSM 会让受光面出现低分辨率斑驳（bilinear 的 front/thickness 在轮廓处
        // 抖动 → 亮部发脏）；混合后亮部由短程 march 决定，BSM 只补 >2 OD 的额外遮蔽。
        float od_short = SunTapsN(wp, fp, uSunTaps);
        float od = od_short;
        // 上游遮挡只能有一个来源，否则是双重计数；而且 CPU 的 sun_visibility 是"硬"乘子
        //（vis≈0 ⇒ 直射直接归零），会完全盖掉 BSM 的贡献（实测 A/B = 0 px）。
        //   · BSM 开且查表在级联内 ⇒ 用 BSM（含自身 + 上游），sun_vis 置 1；
        //   · BSM 关 / 查表越界 ⇒ 回退到 CPU 预计算的 sun_visibility。
        float sun_vis = vVisibility;
        if (uUseBsm != 0) {
            float od_bsm = BsmOD(wp);
            if (od_bsm >= 0.0) {
                // BSM 只补"超出本地短程"的额外遮挡；受光面的自阴影仍由短程 march 决定
                //（纯 BSM 的 bilinear front/thickness 会让高光发脏）。
                // 阈值 6 = "BSM 相对本地自阴影的容差"：单朵云时两者本应相等，差异来自
                // ramp 的均匀密度假设；云间阴影的 OD 通常 15~30，6 不会挡掉真正的跨云遮挡。
                od += max(0.0, od_bsm - od_short - 6.0);
                sun_vis = 1.0;
            }
        }
        float Tsun = exp(-uSigma * od) * sun_vis;

        float ms = 0.0;
        float att = 1.0;
        float odx = od + (1.0 - sun_vis) * 40.0;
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

// ───────────────────────── 新范式：解析核 + 噪音边 ─────────────────────────
//
// 问题：旧路径是「每步一次 7 octave fbm」的 march —— 1280×720 上一帧 ~1e9 次
// hash，而且噪声必须做带限，步长一大就出摩尔纹。
//
// 观察：**云内部的光学厚度是饱和的**（τ 一过 3~4，e^{-τ}≈0，后面的细节根本看不见）。
// 真正需要噪声的只有「轮廓」——边上有 1~3 px 的绒边。
//
// 所以把积分拆开：
//   · 解析核：把密度带限到极限（fp → ∞ ⇒ FbmLod 全部返回 0.5）得到**光滑核**
//     （core + halo + 剖面），它没有高频 ⇒ 6 个采样就够（甚至可以做闭式）。
//   · 噪音边：噪声只在**入交点**求一次（3 octave），用来
//       ① 抖动半径（轮廓变成起伏的绒边，而不是一条几何曲线）；
//       ② 抖动不透明度（边缘的厚薄变化）。
// 每像素密度求值从 ~700 次降到 ~24 次，且没有带限/摩尔纹问题。
// 体密度：**只按像素足迹做带限**（不用步长当下限）。
// 这是 2026-11-24 那条教训的另一半：步长管积分精度、像素足迹管抗锯齿。
// 旧 march 把 dt 混进 fp ⇒ 为了保细节只能把步数堆到 100+；这里步数只影响积分
// 精度，所以 6~8 步就够，细节仍按像素锁定。
float BodyDensity(vec3 wp, float fp, float shape_scale) {
    // shape_scale = 边缘噪声给的形状缩放（轮廓绒边）——作用在半径上，
    // 不是作用在积分域上（后者会把 halo 切出硬边）。
    return CloudVolumeDensity(wp, vCenter, vRadii * shape_scale,
                              uFeatureM, ShapeSeed(), ShapeAmp(), fp,
                              uAnisoDir, uAniso);
}

// 核的太阳光程（平滑核、4 个 tap；噪声边由调用方乘到不透明度上）。
float CoreSunOD(vec3 wp, float fp, float shape_scale) {
    const int kTaps = 4;
    vec3 box_r = vRadii * kVolumeMarchScale;
    vec3 bp = (wp - vCenter) / box_r;
    vec3 L = sign(uSunDir) * max(abs(uSunDir), vec3(1.0e-6));
    vec3 tp = (vec3(1.0) - bp) * box_r / L;
    vec3 tn = (-vec3(1.0) - bp) * box_r / L;
    float t_exit = min(min(max(tp.x, tn.x), max(tp.y, tn.y)), max(tp.z, tn.z));
    if (!(t_exit > 0.0)) { return 0.0; }
    t_exit = min(t_exit, 1.0e5);
    float step = max(t_exit / float(kTaps), 1.0);
    float od = 0.0;
    for (int i = 0; i < kTaps; ++i) {
        od += BodyDensity(wp + uSunDir * (step * (float(i) + 0.5)),
                          max(fp, step / max(uFeatureM, 1.0)), shape_scale) * step;
    }
    return od * vDensity;
}

void VolumeMainAnalytic() {
    vec3 rd = normalize(vWorld - uCamPos);

    // ① 先用 march 盒（含 halo）求出粗区间：它同时给出"噪声采样点"和光程上限。
    vec3 box_r = vRadii * kVolumeMarchScale;
    vec3 inv_rd = 1.0 / rd;
    vec3 ta = (vCenter - box_r - uCamPos) * inv_rd;
    vec3 tb = (vCenter + box_r - uCamPos) * inv_rd;
    float t_in = max(max(min(ta.x, tb.x), min(ta.y, tb.y)), max(min(ta.z, tb.z), 0.0));
    float t_out = min(min(max(ta.x, tb.x), max(ta.y, tb.y)), max(ta.z, tb.z));
    if (t_out <= t_in) { discard; }

    // ② 噪声**只在这里**求一次：入交点处 → 半径抖动 + 不透明度抖动。
    //    足迹按入交点的像素尺寸带限（不用步长，避免"细节被一起抹掉"）。
    // 边缘噪声要用**小尺度 + 多 octave**：它负责让轮廓碎成绒边，
    // 用整朵云的特征尺度去抖半径只会得到"一两个大鼓包"（实测像颗粒团）。
    // 位移尺度必须 ≥ 噪声波长，否则相邻像素的半径差 > 波长 ⇒ 轮廓变成"白霜"。
    // 取 0.6×特征尺度（≈100 m@feature 170）+ 6% 半径幅度 ⇒ 位移 ~50 m < 波长 ✓。
    float edge_scale = max(uFeatureM * 0.60, 20.0);
    float fp_edge = max(t_in * uPixelAngle, 1.0) / edge_scale;
    vec3 npos = (uCamPos + rd * t_in) / edge_scale +
                vec3(vSeed * 13.0, vSeed * 7.0, vSeed * 3.0);
    // fp 下限 0.45：把最高频那一层砍掉（它是 1 spp 边缘盐噪的来源），
    // 绒边的尺度仍然远小于云体，肉眼看不出少了一层。
    float n_edge = FbmLod(npos, max(fp_edge, 0.60), 4);
    // 远处的 1 spp 边缘噪声在屏幕上只有 1~2 px ⇒ 看起来是"噪点"而不是"绒边"。
    // 按距离淡出**位移**（密度/明暗不受影响），这是最便宜的对症药。
    float noise_fade = 1.0 - smoothstep(16000.0, 34000.0, t_in);
    // 核的**形状位移**：三个方向各取一次噪声 ⇒ 整个体积被"揉"出团块，
    // 这是一次 O(1) 的域扭曲，等效于把中频细节烘进形状里（而不是每步重算 fbm）。
    // 域扭曲必须是**低频**的（0.8×特征尺度、2 octave）：逐像素的高频位移
    // 会把轮廓打成"静电噪点"（实测）。它的作用是让大块形状歪掉，不是磨边。
    const float kWarpScale = 0.8;
    vec3 wpos = (uCamPos + rd * t_in) / max(uFeatureM * kWarpScale, 40.0) +
                vec3(vSeed * 3.3, vSeed * 11.9, vSeed * 6.1);
    float fp_warp = max(t_in * uPixelAngle, 1.0) / max(uFeatureM * kWarpScale, 40.0);
    float nwx = FbmLod(wpos + vec3(17.1, 3.7, 9.3), max(fp_warp, 0.30), 2);
    float nwy = FbmLod(wpos + vec3(5.3, 23.9, 1.7), max(fp_warp, 0.30), 2);
    float nwz = FbmLod(wpos + vec3(11.7, 7.1, 29.3), max(fp_warp, 0.30), 2);
    vec3 warp = (vec3(nwx, nwy, nwz) - 0.5) * 2.0 * (uFeatureM * 0.25 * noise_fade);

    // ③ 积分域 = march 盒的进出点（1.8×radii，正好包住 halo）。
    //    不要用"2.2×radii 的椭球"当积分域：它比云的实际支撑长 ~1.5 倍，
    //    6 个样本被摊在多余的空气上，云只占其中 2/3 ⇒ 体积被"摊薄"。
    //    轮廓由密度场决定（形状跟着 n_edge 缩放），不是靠裁积分域。
    float radius_scale = 1.0 + 0.06 * noise_fade * (n_edge - 0.5) * 2.0;
    float t0 = t_in;
    float t1 = t_out;
    if (t1 <= t0) { discard; }

    // ④ 平滑核的积分：6 个采样（无 fbm）⇒ 便宜且没有带限问题。
    int steps = clamp(uViewSteps / 4, 16, 48);
    float dt = (t1 - t0) / float(steps);
    // 抖动的两难：逐像素 = 远处"盐粒"；完全不抖 = 薄层出现积分条带（实测 5/10）。
    // 折中：**2×2 相干抖动 + 0.85 幅度** —— 噪声尺度翻倍（IMAA 可压），
    // 又能打破步进对齐。根治要 TAA（本项目还没有），这条是最便宜的解。
    float jitter = 0.5 + (Hash13(vec3(floor(gl_FragCoord.xy * 0.5),
                                      vSeed * 17.3 + 5.1)) - 0.5) * 0.65;

    float airmass = 1.0 / max(uSunDir.y, 0.02);
    vec3 sunCol = uSunColor * exp(-vec3(0.075, 0.190, 0.460) * max(airmass - 1.0, 0.0));
    float cosTheta = dot(rd, uSunDir);
    float gg = 0.72;
    float phase = (1.0 - gg * gg) /
                  (4.0 * kPi * pow(max(1.0 + gg * gg - 2.0 * gg * cosTheta, 1e-4), 1.5));

    float T = 1.0;
    vec3 L = vec3(0.0);
    for (int i = 0; i < steps; ++i) {
        float t = t0 + dt * (float(i) + jitter);
        vec3 wp = uCamPos + rd * t;
        // 核密度 × 边缘不透明度抖动（薄边更透、厚处更实）
        // 带限只按**像素足迹**（2026-11-24 的结论：步长管积分精度，像素足迹管抗锯齿）。
        // 前提是步数够（≥16）；步数一少，这条就会变成散粒噪点。
        float fp_body = max(t * uPixelAngle, 1.0) / max(uFeatureM, 1.0);
        // 形状缩放 = 边缘噪声（湿漉漉的绒边），再加上低频的大块起伏。
        float fp_lo = max(fp_edge, 0.25) * 0.6;
        float n_lo = FbmLod(wp / max(uFeatureM * 1.6, 40.0) +
                                vec3(vSeed * 5.1, vSeed * 9.7, vSeed * 2.3),
                            fp_lo, 2);
        float dens = BodyDensity(wp + warp, fp_body, radius_scale) * vDensity *
                     mix(0.78, 1.22, n_lo);
        if (dens <= 1.0e-4) { continue; }

        // 太阳光程：一条射线只算一次（核是光滑的，逐点重算没有收益）。
        float od = CoreSunOD(wp + warp, max(fp_edge, 0.2), radius_scale);
        float Tsun = exp(-uSigma * od);
        float ms = 0.0;
        float att = 1.0;
        float odx = od;
        for (int k = 0; k < 3; ++k) {
            ms += att * exp(-uSigma * odx);
            odx *= 0.55;
            att *= 0.55;
        }
        ms *= 0.55;

        float h = clamp(((wp.y - (vCenter.y - vRadii.y)) / max(2.0 * vRadii.y, 1.0)),
                        0.0, 1.0);
        float powder = 1.0 - exp(-4.0 * dens);
        vec3 lum = sunCol * (phase * Tsun * 4.6 + ms * 1.1) * (0.22 + 0.78 * powder) +
                   uAmbient * mix(0.18, 0.58, h);
        float mu_fwd = max(dot(rd, uSunDir), 0.0);
        lum += sunCol * pow(mu_fwd, 5.0) * (1.0 - dens) * 1.1;

        float tau = uSigma * dens * dt;
        L += T * lum * (1.0 - exp(-tau));
        T *= exp(-tau);
        if (T < 0.01) { break; }
    }

    float dist = length(vCenter - uCamPos);
    float veil = 1.0 - exp(-dist / 45000.0);
    float alpha = (1.0 - T) * mix(1.0, 0.72, veil);
    L = mix(L, (uAmbient * 1.7 + sunCol * 0.04) * alpha, veil * 0.55);
    if (alpha < 5e-3) { discard; }
    FragColor = vec4(L * uBrightness, alpha);
}

void main() {
    if (uShape == 7) {
        if (uIntegrator == 1) { VolumeMainAnalytic(); } else { VolumeMain(); }
        return;
    }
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
    CloudBsm bsm_;
};

}  // namespace jpov

#endif  // JPOV_SRC_SKYDOME_PARTICLE_CLOUD_RENDERER_H_
