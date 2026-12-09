// JPOV CloudRenderer 实现。见 cloud_renderer.h。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/skydome/cloud_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

#include <GL/gl.h>
#include <GL/glext.h>

#ifdef _WIN32
#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include "third_party/gl_loader-mingw/gl_loader.h"
// windef.h 把 near / far 定义成空宏，会让 `camera.near` / `camera.far` 展开成
// `camera.`（MinGW 下报 expected unqualified-id）。与 strip/water 同一处理。
#undef near
#undef far
#endif

#include <glog/logging.h>

#include "tools/jpov/src/skydome/cloud_layout.h"
#include "tools/jpov/src/skydome/cloud_volume_glsl.h"
#include "tools/jpov/src/wbo/wbo_shader.h"

namespace jpov {

namespace {

Vec3f Sub(const Vec3f& a, const Vec3f& b) {
    return Vec3f{a.x() - b.x(), a.y() - b.y(), a.z() - b.z()};
}

Vec3f CrossVec(const Vec3f& a, const Vec3f& b) {
    return Vec3f{a.y() * b.z() - a.z() * b.y(),
                 a.z() * b.x() - a.x() * b.z(),
                 a.x() * b.y() - a.y() * b.x()};
}

float Dot(const Vec3f& a, const Vec3f& b) {
    return a.x() * b.x() + a.y() * b.y() + a.z() * b.z();
}

Vec3f NormalizeOr(const Vec3f& v, const Vec3f& fallback) {
    const float n = v.Norm();
    if (n < 1.0e-6f) {
        return fallback;
    }
    return Vec3f{v.x() / n, v.y() / n, v.z() / n};
}

// 云间遮挡（CPU 预计算，逐云盒）：沿太阳方向把其他云盒当球求弦长，
// 折算成光学厚度。只用于直射项的一个乘法因子，精度不需要高。
// 注意：只做**同层**遮挡（层间遮挡留给将来的 BSM；v1 不做，避免假精度）。
void ComputeSunVisibility(std::vector<CloudPuff>* puffs,
                          const Vec3f& sun_toward,
                          float sigma) {
    CHECK(puffs != nullptr);
    for (size_t i = 0; i < puffs->size(); ++i) {
        float od = 0.0f;
        for (size_t j = 0; j < puffs->size(); ++j) {
            if (i == j) {
                continue;
            }
            const Vec3f oc = Sub((*puffs)[j].center, (*puffs)[i].center);
            const float radius =
                0.90f * std::max(std::max((*puffs)[j].radii.x(),
                                          (*puffs)[j].radii.y()),
                                 (*puffs)[j].radii.z());
            const float b = -Dot(oc, sun_toward);
            const float c = Dot(oc, oc) - radius * radius;
            if (c < 0.0f) {
                od += 2.0f * radius * 0.45f;
                continue;
            }
            const float disc = b * b - c;
            if (disc <= 0.0f) {
                continue;
            }
            const float sq = std::sqrt(disc);
            const float t0 = -b - sq;
            const float t1 = -b + sq;
            if (t1 <= 0.0f) {
                continue;
            }
            od += (t1 - std::max(t0, 0.0f)) * 0.45f;
        }
        (*puffs)[i].sun_visibility =
            std::clamp(std::exp(-sigma * od), 0.0f, 1.0f);
    }
}

constexpr const char* kCloudVs = R"glsl(
#version 330 core
layout(location = 0) in vec3 aCenter;
layout(location = 1) in vec4 aRadiiDensity;   // (rx, ry, rz, density)
layout(location = 2) in vec4 aRotSeed;        // (yaw, tilt, seed, sunVisibility)

uniform mat4 uViewProj;
uniform vec3 uCamRight;
uniform vec3 uCamUp;
uniform vec3 uCamPos;

out vec3 vCenter;
out vec3 vRadii;
out float vDensity;
out vec2 vRot;
out float vSeed;
out vec3 vWorld;
out float vVisibility;

// 可见外形由 halo 决定，最远 ~1.76×radii；march 盒必须包住它。
const float kVolumeMarchScale = 1.8;

void main() {
    vec2 corner = vec2((gl_VertexID == 1 || gl_VertexID == 3) ? 1.0 : -1.0,
                       (gl_VertexID >= 2) ? 1.0 : -1.0);
    vec3 rr = aRadiiDensity.xyz * kVolumeMarchScale;

    // 透视下的**角向包围盒**（八角的角向范围投影到中心平面）。
    // 只用相机基支撑函数是正交投影才成立；透视下大扁盒会被四边形顶边裁成直线。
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
    vec2 half_size = unbounded ? vec2(1.0e5)
                               : (vec2(sx, sy) * max(dc, 1.0) * 1.10);

    vec3 world = aCenter + (uCamRight * (corner.x * half_size.x) +
                            uCamUp * (corner.y * half_size.y));
    vWorld = world;
    vCenter = aCenter;
    vRadii = aRadiiDensity.xyz;
    vDensity = aRadiiDensity.w;
    vRot = aRotSeed.xy;
    vSeed = aRotSeed.z;
    vVisibility = aRotSeed.w;

    gl_Position = uViewProj * vec4(world, 1.0);
    // 云可以远于相机 far plane（默认 far=3 km，云场铺到 16 km）。深度测试/写入
    // 全程关闭，只有**裁剪**关心 z：归零后 -w < z < w 恒成立，云不会被远平面裁掉。
    gl_Position.z = 0.0;
}
)glsl";

constexpr const char* kCloudFsHead = R"glsl(
#version 330 core
in vec3 vCenter;
in vec3 vRadii;
in float vDensity;
in vec2 vRot;
in float vSeed;
in vec3 vWorld;
in float vVisibility;

uniform vec3 uCamPos;
uniform vec3 uCamForward;
uniform vec3 uSunDir;       // 指向太阳（单位向量）
uniform vec3 uSunColor;     // HDR（DirectionalLight::color × intensity）
uniform vec3 uAmbient;      // HDR（AmbientLight::IsotropicColor × intensity）

uniform float uSigma;       // 消光系数（1/m，density=1 时）
uniform float uAlbedo;      // 单散射反照率 A
uniform float uPhaseG;      // HG 前向瓣
uniform float uPhaseGBack;  // HG 后向瓣
uniform int   uViewSteps;   // 视线 march 步数（质量档已换算）
uniform int   uSunTaps;     // 太阳方向短程采样数
uniform float uNoiseAmp;    // 侵蚀强度（= CloudLayer::erosion）
uniform float uFeatureM;    // 噪声基频（米）
uniform float uVerticality; // 0.1 扁盘 … 0.9 塔
uniform float uAniso;       // >1 沿风向拉长
uniform vec2  uAnisoDir;    // 风向（xz）
uniform int   uCloudType;   // CloudType
uniform float uBrightness;
uniform float uPixelAngle;  // 一个像素的角尺寸（弧度）
uniform float uNearFadeM;
uniform float uNearWhiteoutM;
uniform float uSoftDepthM;

uniform sampler2D uSceneDepth;  // MRT#1：不透明场景的窗口深度
uniform vec2  uViewport;
uniform float uNear;
uniform float uFar;

layout(location = 0) out vec4 FragAccum;    // Σ(色·α·w, α·w)
layout(location = 1) out float FragReveal;  // Π(1−α)
layout(location = 3) out float FragDepth;   // Σ(z̄·α·w)

const float kPi = 3.14159265358979;
const float kVolumeMarchScale = 1.8;

vec3 RotY(vec3 p, float a) {
    float c = cos(a);
    float s = sin(a);
    return vec3(c * p.x + s * p.z, p.y, -s * p.x + c * p.z);
}
vec3 RotX(vec3 p, float a) {
    float c = cos(a);
    float s = sin(a);
    return vec3(p.x, c * p.y - s * p.z, s * p.y + c * p.z);
}
// 窗口深度 [0,1] → 视空间深度（正，米）。与 particles / strip 同一份公式。
float CloudZView(float d) {
    float ndc = 2.0 * d - 1.0;
    float denom = (uFar + uNear) - ndc * (uFar - uNear);
    if (!(abs(denom) > 1e-6)) {
        return max(uNear, 1e-4);
    }
    return (2.0 * uNear * uFar) / denom;
}

float HgPhase(float cos_theta, float g) {
    float g2 = g * g;
    float denom = max(1.0 + g2 - 2.0 * g * cos_theta, 1.0e-4);
    return (1.0 - g2) / (4.0 * kPi * pow(denom, 1.5));
}
)glsl";

constexpr const char* kCloudFsTail = R"glsl(
float VolumeDensity(vec3 wp, float fp) {
    // 逐团旋转：把密度场绕云盒中心转 (yaw, tilt)。盒子保持轴对齐（ray-box/太阳
    // slab 都不动），只转内部的形状/噪声 —— 否则所有云都是同一个朝向，
    // 一眼就能看出是复制粘贴的椭球。
    vec3 rel = RotX(RotY(wp - vCenter, -vRot.x), -vRot.y);
    vec3 wp_rot = vCenter + rel;
    // 逐团微调垂直度与噪声尺度（由 seed 决定，可复现）—— 打破"同款缩放"感。
    float sf = fract(vSeed * 0.1373);
    float vert = clamp(uVerticality + (sf - 0.5) * 0.30, 0.05, 1.0);
    float feature = uFeatureM * (0.80 + 0.40 * fract(vSeed * 0.31 + 0.17));
    return CloudVolumeDensity(wp_rot, vCenter, vRadii, feature, vSeed, uNoiseAmp, fp,
                              vert, uAniso, uAnisoDir, uCloudType);
}

// 从 wp 沿太阳方向穿出本云盒的光学厚度（slab method，逐分量求 t_exit）。
// 带限：太阳步长（米）换算成特征胞元数；比视线足迹粗时按粗的来。
float SunOD(vec3 wp, float fp) {
    vec3 box_r = vRadii * kVolumeMarchScale;
    vec3 bp = (wp - vCenter) / box_r;
    vec3 L = sign(uSunDir) * max(abs(uSunDir), vec3(1.0e-6));
    vec3 tp = (vec3(1.0) - bp) * box_r / L;
    vec3 tn = (-vec3(1.0) - bp) * box_r / L;
    float t_exit = min(min(max(tp.x, tn.x), max(tp.y, tn.y)),
                       max(tp.z, tn.z));
    if (!(t_exit > 0.0)) {
        return 0.0;
    }
    t_exit = min(t_exit, 1.0e5);
    int taps = clamp(uSunTaps, 1, 10);
    float sun_step = max(t_exit / float(taps), 1.0);
    // 太阳方向的带限可以比视线更粗：阴影本来就是低频量，而按步长丢掉
    // 高频 octave 能把 6 个 tap 的成本压下来（视线仍用像素足迹保留细节）。
    float fp_taps = max(fp, sun_step / max(uFeatureM, 1.0));
    float od = 0.0;
    for (int k = 0; k < 10; ++k) {
        if (k >= taps) {
            break;
        }
        vec3 sp = wp + uSunDir * (sun_step * (float(k) + 0.5));
        od += VolumeDensity(sp, fp_taps) * vDensity * sun_step;
    }
    return od;
}

void main() {
    vec3 rd = normalize(vWorld - uCamPos);

    // 与云盒求交（march 盒放大到 kVolumeMarchScale）。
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
    if (tExit <= tEnter) {
        discard;
    }

    // 不透明场景深度：window z=1（天空/没有命中）⇒ 没有遮挡。
    vec2 uv = gl_FragCoord.xy / uViewport;
    float scene_depth = texture(uSceneDepth, uv).r;
    float cos_fwd = dot(rd, uCamForward);
    float t_scene = (scene_depth >= 0.99999)
                        ? 1.0e7
                        : CloudZView(scene_depth) / max(cos_fwd, 0.05);
    tExit = min(tExit, t_scene);
    if (tExit <= tEnter) {
        discard;
    }

    int steps = clamp(uViewSteps, 8, 128);
    float dt = (tExit - tEnter) / float(steps);
    if (!(dt > 0.0)) {
        discard;
    }
    float jitter = CloudHash13(vec3(gl_FragCoord.xy, vSeed * 17.3 + 5.1));

    float airmass = 1.0 / max(uSunDir.y, 0.02);
    vec3 sun_col = uSunColor * exp(-vec3(0.075, 0.190, 0.460) * max(airmass - 1.0, 0.0));
    float cos_theta = dot(rd, uSunDir);
    float phase = mix(HgPhase(cos_theta, uPhaseG),
                      HgPhase(cos_theta, uPhaseGBack), 0.25);

    float T = 1.0;
    vec3 L = vec3(0.0);
    float alpha_sum = 0.0;
    float depth_sum = 0.0;

    for (int i = 0; i < 128; ++i) {
        if (i >= steps) {
            break;
        }
        float t = tEnter + dt * (float(i) + jitter);
        vec3 wp = uCamPos + rd * t;
        // 像素足迹（抗锯齿带宽）与步长（积分精度）必须分开：
        //   · fp 只由「这个像素覆盖的世界尺寸」决定；
        //   · 步长 dt 只决定积分是否收敛。
        // 旧写法 max(dt, ...) 会在大步长时把所有侵蚀 octave 砍掉 ⇒ 云退化成光滑椭球。
        float fp = max(t * uPixelAngle, 1.0e-4) / max(uFeatureM, 1.0);
        float dens = VolumeDensity(wp, fp) * vDensity;
        if (dens <= 1.0e-4) {
            continue;
        }

        // 软深度：逐采样向不透明面淡出（过渡宽度随距离放大到 ~2~4 px）。
        // soft_depth_m = 0 是显式的"硬切"调试档；>0 时实际宽度随距离放大到 ~2~4 px。
        float soft = (uSoftDepthM > 0.0)
                         ? max(uSoftDepthM, 0.004 * t_scene)
                         : 1.0e-3;
        dens *= clamp((t_scene - t) / soft, 0.0, 1.0);
        if (dens <= 1.0e-4) {
            continue;
        }

        float od = SunOD(wp, fp);
        float Tsun = exp(-uSigma * od) * vVisibility;

        // 三次散射的廉价 octave：厚处衰减慢、颜色被环境光混入。
        float ms = 0.0;
        float att = 1.0;
        float odx = od;
        for (int k = 0; k < 3; ++k) {
            ms += att * exp(-uSigma * odx);
            odx *= 0.55;
            att *= 0.55;
        }
        ms *= 0.55;

        float h = clamp((wp.y - (vCenter.y - vRadii.y)) /
                        max(2.0 * vRadii.y, 1.0), 0.0, 1.0);
        float powder = 1.0 - exp(-4.0 * dens);
        vec3 lum = sun_col * (phase * Tsun * 4.6 + ms * 1.1) *
                       (0.22 + 0.78 * powder) +
                   uAmbient * mix(0.10, 0.42, h);
        // 前向散射：逆光时薄处被背后太阳透亮（银边）。
        float mu_fwd = max(dot(rd, uSunDir), 0.0);
        lum += sun_col * pow(mu_fwd, 5.0) * (1.0 - dens) * 1.1;

        float tau = uSigma * dens * dt;
        float ext = 1.0 - exp(-tau);
        float wa = T * ext;
        alpha_sum += wa;
        depth_sum += t * wa;
        L += T * lum * ext * uAlbedo;
        T *= exp(-tau);
        if (T < 0.01) {
            break;
        }
    }

    float alpha = 1.0 - T;
    if (!(alpha > 5.0e-3)) {
        discard;
    }

    // 代表深度：Σ(t·α)/Σα（没有可用权重时退回弦起点）。
    float zbar = (alpha_sum > 1.0e-6) ? (depth_sum / alpha_sum) : tEnter;

    // 近场白化：相机贴近/进入云体时把颜色推向多次散射的渐近色、alpha → 1。
    float d_surface = length(vCenter - uCamPos) -
                      max(max(vRadii.x, vRadii.y), vRadii.z) * kVolumeMarchScale;
    float fade_range = max(uNearFadeM - uNearWhiteoutM, 1.0);
    float near_t = 1.0 - clamp((d_surface - uNearWhiteoutM) / fade_range, 0.0, 1.0);
    near_t = clamp(near_t, 0.0, 1.0);
    if (near_t > 0.0) {
        vec3 white_col = uSunColor * 0.35 + uAmbient * 0.90;
        L = mix(L, white_col, near_t * 0.90);
        alpha = mix(alpha, 1.0, near_t * 0.90);
        zbar = mix(zbar, max(length(vCenter - uCamPos), 1.0), near_t);
    }

    // 空气透视：远处云被大气散射洗淡、向天光色靠拢（乘 alpha，避免灰边）。
    float dist = length(vCenter - uCamPos);
    float veil = 1.0 - exp(-dist / 45000.0);
    alpha *= mix(1.0, 0.72, veil);
    L = mix(L, uAmbient * 1.7 + uSunColor * 0.04, veil * 0.55);

    L *= uBrightness;

    float w = WeightWbo(zbar, alpha, L);
    FragAccum = vec4(L * alpha, alpha) * w;
    FragReveal = alpha;
    FragDepth = zbar * alpha * w;
}
)glsl";

}  // namespace

void CloudRenderer::Init(ShaderManager* shader_mgr) {
    CHECK(shader_mgr != nullptr) << "CloudRenderer::Init: shader_mgr 不能为空";
    CHECK(!initialized_) << "CloudRenderer::Init 重复调用";
    shader_mgr_ = shader_mgr;
    const std::string fs = std::string(kCloudFsHead) + kCloudVolumeGlsl +
                           kWboWeightGlsl + kCloudFsTail;
    prog_ = shader_mgr_->GetOrCreate("cloud_volume", {kCloudVs, fs.c_str()});
    glGenVertexArrays(1, &vao_);
    CHECK_NE(vao_, 0u);
    initialized_ = true;
}

void CloudRenderer::Finalize() {
    wbo_.Destroy();
    if (vao_ != 0) {
        glDeleteVertexArrays(1, &vao_);
        vao_ = 0;
    }
    prog_ = 0;
    initialized_ = false;
}

void CloudRenderer::Begin(int full_w, int full_h) {
    CHECK(initialized_) << "CloudRenderer::Begin: 未 Init";
    CHECK_GT(full_w, 0);
    CHECK_GT(full_h, 0);
    full_w_ = full_w;
    full_h_ = full_h;
    const int cw = std::max(1, static_cast<int>(full_w * kScale));
    const int ch = std::max(1, static_cast<int>(full_h * kScale));
    wbo_.Ensure(WboTargetSpec{cw, ch, /*with_additive=*/false,
                              /*with_depth=*/true, /*linear_filter=*/true});
    wbo_.Clear();
    has_content_ = false;
}

void CloudRenderer::Draw(const CloudCommand& cmd,
                         const Camera& camera,
                         const float view_proj[16],
                         const Vec3f& sun_toward,
                         const Color& sun_color,
                         const Color& ambient_color,
                         float pixel_angle_rad,
                         unsigned int scene_depth_tex,
                         int full_w, int full_h) {
    CHECK(initialized_) << "CloudRenderer::Draw: 未 Init";
    CHECK_NE(scene_depth_tex, 0u) << "CloudRenderer::Draw: scene_depth_tex 不能为 0";
    CHECK(view_proj != nullptr) << "CloudRenderer::Draw: view_proj 不能为空";
    CHECK_EQ(full_w, full_w_) << "CloudRenderer::Draw: 与 Begin 尺寸不一致";
    CHECK_EQ(full_h, full_h_) << "CloudRenderer::Draw: 与 Begin 尺寸不一致";
    if (!cmd.enabled || cmd.layers.empty()) {
        return;
    }
    if (cmd.bsm) {
        LOG_FIRST_N(WARNING, 1)
            << "CloudCommand::bsm 在本版云 pass 中尚未实现，本帧忽略光空间阴影";
    }
    for (const CloudLayer& layer : cmd.layers) {
        // 配置错误不静默容忍：σ=0 / density=0 / 负尺寸都会让云"不存在"，
        // 这类问题必须在场景构建时就炸出来，而不是让人盯着一片空天空猜。
        CHECK_GT(layer.medium.extinction_1pm, 0.0f)
            << "CloudLayer::medium.extinction_1pm 必须 > 0（要关云请用 command.enabled=false）";
        CHECK_GT(layer.medium.density, 0.0f) << "CloudLayer::medium.density 必须 > 0";
        CHECK_GT(layer.thickness_m, 0.0f) << "CloudLayer::thickness_m 必须 > 0";
        CHECK_GT(layer.feature_scale_m, 0.0f)
            << "CloudLayer::feature_scale_m 必须 > 0";
        CHECK_GE(layer.coverage, 0.0f) << "CloudLayer::coverage 必须 >= 0";
        CHECK_LE(layer.coverage, 1.0f) << "CloudLayer::coverage 必须 <= 1";
        CHECK_GT(layer.field_radius_m, 0.0f) << "CloudLayer::field_radius_m 必须 > 0";
    }

    // 保存调用方状态：本趟会动 FBO/viewport/program/纹理单元/深度/混合/剔除。
    GLint prev_fbo = 0;
    GLint prev_viewport[4] = {0, 0, 0, 0};
    GLint prev_program = 0;
    GLint prev_active = GL_TEXTURE0;
    GLint prev_bind = 0;
    GLint prev_blend_src = GL_ONE;
    GLint prev_blend_dst = GL_ZERO;
    GLint prev_blend_eq = GL_FUNC_ADD;
    GLint prev_depth_mask = GL_TRUE;
    const GLboolean prev_blend = glIsEnabled(GL_BLEND);
    const GLboolean prev_depth = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean prev_cull = glIsEnabled(GL_CULL_FACE);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_VIEWPORT, prev_viewport);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_program);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind);
    glGetIntegerv(GL_BLEND_SRC_RGB, &prev_blend_src);
    glGetIntegerv(GL_BLEND_DST_RGB, &prev_blend_dst);
    glGetIntegerv(GL_BLEND_EQUATION_RGB, &prev_blend_eq);
    glGetIntegerv(GL_DEPTH_WRITEMASK, &prev_depth_mask);

    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);

    wbo_.BindForDraw();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, scene_depth_tex);

    const Vec3f sun = NormalizeOr(sun_toward, Vec3f{0.0f, 1.0f, 0.0f});
    for (size_t i = 0; i < cmd.layers.size(); ++i) {
        DrawLayer(cmd.layers[i], camera, view_proj, sun, sun_color, ambient_color,
                  pixel_angle_rad, cmd.time_s, cmd.seed + static_cast<uint32_t>(i),
                  cmd.max_distance_m, cmd.soft_depth_m, cmd.view_steps, full_w, full_h);
    }

    wbo_.EndDraw();

    // 还原调用方状态。
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind));
    glActiveTexture(static_cast<GLenum>(prev_active));
    glBlendEquation(static_cast<GLenum>(prev_blend_eq));
    glBlendFunc(static_cast<GLenum>(prev_blend_src),
                static_cast<GLenum>(prev_blend_dst));
    glDepthMask(prev_depth_mask != 0 ? GL_TRUE : GL_FALSE);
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
    glUseProgram(static_cast<GLuint>(prev_program));
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
    glViewport(prev_viewport[0], prev_viewport[1], prev_viewport[2], prev_viewport[3]);
}

void CloudRenderer::DrawLayer(const CloudLayer& layer,
                              const Camera& camera,
                              const float view_proj[16],
                              const Vec3f& sun,
                              const Color& sun_color,
                              const Color& ambient_color,
                              float pixel_angle_rad,
                              double time_s,
                              uint32_t seed,
                              float max_distance_m,
                              float soft_depth_m,
                              int view_steps,
                              int full_w, int full_h) {
    std::vector<CloudPuff> puffs;
    BuildCloudPuffs(layer, seed, time_s, &puffs);

    // 远场裁剪：超过 max_distance_m 的云盒直接不画（逃逸地平线的部分交给雾）。
    const float max_dist = std::max(max_distance_m, 1.0f);
    const float max_dist2 = max_dist * max_dist;
    puffs.erase(std::remove_if(puffs.begin(), puffs.end(),
                               [&camera, max_dist2](const CloudPuff& p) {
                                   const Vec3f d = Sub(p.center, camera.position);
                                   return Dot(d, d) > max_dist2;
                               }),
                puffs.end());
    if (puffs.empty()) {
        return;
    }

    ComputeSunVisibility(&puffs, sun, std::max(layer.medium.extinction_1pm, 0.0f));

    // 逐层装填实例缓冲（数量 ≤ kMaxCloudPuffsPerLayer）。
    centers_.clear();
    radii_.clear();
    rots_.clear();
    centers_.reserve(puffs.size() * 3);
    radii_.reserve(puffs.size() * 4);
    rots_.reserve(puffs.size() * 4);
    for (const CloudPuff& p : puffs) {
        if (p.radii.x() <= 0.0f || p.radii.y() <= 0.0f || p.radii.z() <= 0.0f) {
            continue;
        }
        centers_.push_back(p.center.x());
        centers_.push_back(p.center.y());
        centers_.push_back(p.center.z());
        radii_.push_back(p.radii.x());
        radii_.push_back(p.radii.y());
        radii_.push_back(p.radii.z());
        radii_.push_back(p.density);
        rots_.push_back(p.yaw);
        rots_.push_back(p.tilt);
        rots_.push_back(p.seed);
        rots_.push_back(p.sun_visibility);
    }
    const int instance_count = static_cast<int>(centers_.size() / 3);
    if (instance_count == 0) {
        return;
    }

    center_buf_.Upload(centers_);
    radii_buf_.Upload(radii_);
    rot_buf_.Upload(rots_);

    // 相机基（billboard 用）。
    const Vec3f world_up{0.0f, 1.0f, 0.0f};
    const Vec3f forward = NormalizeOr(Sub(camera.target, camera.position),
                                      Vec3f{0.0f, 0.0f, -1.0f});
    const Vec3f right = NormalizeOr(CrossVec(forward, NormalizeOr(camera.up, world_up)),
                                    Vec3f{1.0f, 0.0f, 0.0f});
    const Vec3f up = CrossVec(right, forward);

    const float wind_rad =
        static_cast<float>(layer.wind_dir_deg * 3.14159265358979323846 / 180.0);
    const float wx = std::cos(wind_rad);
    const float wz = std::sin(wind_rad);

    glUseProgram(prog_);
    glUniformMatrix4fv(glGetUniformLocation(prog_, "uViewProj"), 1, GL_FALSE, view_proj);
    glUniform3f(glGetUniformLocation(prog_, "uCamPos"),
                camera.position.x(), camera.position.y(), camera.position.z());
    glUniform3f(glGetUniformLocation(prog_, "uCamForward"),
                forward.x(), forward.y(), forward.z());
    glUniform3f(glGetUniformLocation(prog_, "uCamRight"),
                right.x(), right.y(), right.z());
    glUniform3f(glGetUniformLocation(prog_, "uCamUp"), up.x(), up.y(), up.z());
    glUniform3f(glGetUniformLocation(prog_, "uSunDir"), sun.x(), sun.y(), sun.z());
    glUniform3f(glGetUniformLocation(prog_, "uSunColor"),
                sun_color.r, sun_color.g, sun_color.b);
    glUniform3f(glGetUniformLocation(prog_, "uAmbient"),
                ambient_color.r, ambient_color.g, ambient_color.b);

    glUniform1f(glGetUniformLocation(prog_, "uSigma"),
                std::max(layer.medium.extinction_1pm, 0.0f));
    glUniform1f(glGetUniformLocation(prog_, "uAlbedo"),
                std::clamp(layer.medium.single_scattering_albedo, 0.0f, 1.0f));
    glUniform1f(glGetUniformLocation(prog_, "uPhaseG"),
                std::clamp(layer.medium.phase_g, -0.95f, 0.95f));
    glUniform1f(glGetUniformLocation(prog_, "uPhaseGBack"),
                std::clamp(layer.medium.phase_g_back, -0.95f, 0.95f));
    // view_steps 是「视线采样数」；云盒 march 用 1/4（解析核按 4 倍步长工作）。
    const int march_steps = std::clamp(view_steps / 4, 8, 128);
    glUniform1i(glGetUniformLocation(prog_, "uViewSteps"), march_steps);
    glUniform1i(glGetUniformLocation(prog_, "uSunTaps"), 5);
    glUniform1f(glGetUniformLocation(prog_, "uNoiseAmp"),
                std::clamp(layer.erosion, 0.0f, 1.0f));
    glUniform1f(glGetUniformLocation(prog_, "uFeatureM"),
                std::max(layer.feature_scale_m * 0.33f, 20.0f));
    glUniform1f(glGetUniformLocation(prog_, "uVerticality"),
                std::clamp(layer.verticality, 0.05f, 1.0f));
    glUniform1f(glGetUniformLocation(prog_, "uAniso"),
                std::max(layer.aniso, 1.0f));
    glUniform2f(glGetUniformLocation(prog_, "uAnisoDir"), wx, wz);
    glUniform1i(glGetUniformLocation(prog_, "uCloudType"),
                static_cast<int>(layer.type));
    glUniform1f(glGetUniformLocation(prog_, "uBrightness"),
                std::max(layer.brightness, 0.0f));
    // 带限按**云 WBO 的像素**算：半分辨率像素覆盖 2×2 全分辨率像素，
    // 用全分辨率足迹会让单个 march 采样跨过多个噪声胞元 ⇒ 上采样后是糊噪。
    const float pixel_scale =
        static_cast<float>(full_h_) / static_cast<float>(wbo_.height());
    glUniform1f(glGetUniformLocation(prog_, "uPixelAngle"),
                std::max(pixel_angle_rad * pixel_scale, 1.0e-6f));
    glUniform1f(glGetUniformLocation(prog_, "uNearFadeM"),
                std::max(layer.near_fade_m, 1.0f));
    glUniform1f(glGetUniformLocation(prog_, "uNearWhiteoutM"),
                std::clamp(layer.near_whiteout_m, 0.0f,
                           std::max(layer.near_fade_m - 1.0f, 0.0f)));
    glUniform1f(glGetUniformLocation(prog_, "uSoftDepthM"),
                std::max(soft_depth_m, 0.0f));
    glUniform2f(glGetUniformLocation(prog_, "uViewport"),
                static_cast<float>(wbo_.width()),
                static_cast<float>(wbo_.height()));
    glUniform1f(glGetUniformLocation(prog_, "uNear"), camera.near);
    glUniform1f(glGetUniformLocation(prog_, "uFar"), camera.far);
    glUniform1i(glGetUniformLocation(prog_, "uSceneDepth"), 0);

    InstanceBufferBinding bind(vao_, {&center_buf_, &radii_buf_, &rot_buf_});
    glBindVertexArray(vao_);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, instance_count);
    glBindVertexArray(0);
    glUseProgram(0);
    has_content_ = true;
}

TransparentLayer CloudRenderer::layer() const {
    TransparentLayer layer;
    if (!has_content_ || !wbo_.valid()) {
        return layer;   // 全 0 = invalid()，TransparentLayerSet::Add 会忽略
    }
    layer.accum_tex = wbo_.accum_tex();
    layer.reveal_tex = wbo_.reveal_tex();
    layer.depth_tex = wbo_.depth_tex();
    return layer;
}

}  // namespace jpov
