// JPOV CloudBsm 实现。见 cloud_bsm.h。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/skydome/cloud_bsm.h"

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
#endif

#include <glog/logging.h>

#include "tools/jpov/src/skydome/cloud_volume_glsl.h"
#include "tools/jpov/src/shader_manager.h"

namespace jpov {

namespace {

constexpr int kMaxClouds = 16;

const char* kVs = R"glsl(
#version 330 core
out vec2 vUV;
void main() {
    vec2 pos;
    if (gl_VertexID == 0) pos = vec2(-1.0, -1.0);
    else if (gl_VertexID == 1) pos = vec2(3.0, -1.0);
    else pos = vec2(-1.0, 3.0);
    vUV = pos * 0.5 + 0.5;
    gl_Position = vec4(pos, 1.0, 1.0);
}
)glsl";

const char* kFsHead = R"glsl(
#version 330 core
in vec2 vUV;
layout(location = 0) out vec4 o0;
layout(location = 1) out vec4 o1;

uniform vec3  uSunDir;       // 指向太阳
uniform vec3  uCenter;       // 级联中心（世界）
uniform float uExtent;       // 级联边长（世界米）
uniform float uDepthRange;   // 沿太阳方向的扫描范围（米）
uniform int   uCloudCount;
uniform vec4  uCloudCenter[16];
uniform vec4  uCloudRadii[16];
uniform vec4  uCloudMisc[16];   // (density, seed, feature_m, unused)
uniform float uNoiseAmp;
uniform vec2  uAnisoDir;
uniform float uAniso;

vec3 BsmRight(vec3 L) {
    vec3 ref = (abs(L.y) < 0.9) ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    return normalize(cross(ref, L));
}
vec3 BsmUp(vec3 L, vec3 right) { return cross(L, right); }
)glsl";

const char* kFsTail = R"glsl(
float SceneDensity(vec3 wp, float fp) {
    float sum = 0.0;
    for (int i = 0; i < 16; ++i) {
        if (i >= uCloudCount) { break; }
        vec3 c = uCloudCenter[i].xyz;
        // 与运行时 march 盒一致：halo 会把可见外形推到 ~1.76×radii，
        // 只剔到 1.15 会让 BSM 的密度场比画面上的云小一圈（阴影对不上）。
        vec3 r = uCloudRadii[i].xyz * 1.8;
        if (abs(wp.x - c.x) > r.x || abs(wp.y - c.y) > r.y ||
            abs(wp.z - c.z) > r.z) {
            continue;
        }
        float d = CloudVolumeDensity(wp, uCloudCenter[i].xyz, uCloudRadii[i].xyz,
                                     uCloudMisc[i].z, uCloudMisc[i].y,
                                     uNoiseAmp, fp, uAnisoDir, uAniso);
        sum += d * uCloudMisc[i].x;
    }
    return sum;
}

void main() {
    vec3 L = normalize(uSunDir);
    vec3 right = BsmRight(L);
    vec3 up = BsmUp(L, right);
    vec3 plane_p = uCenter + (vUV.x - 0.5) * uExtent * right +
                              (vUV.y - 0.5) * uExtent * up;

    const int kSteps = 48;
    const float kEps = 1.0e-3;
    float R = 0.5 * uDepthRange;
    float ds = uDepthRange / float(kSteps);
    // 步长对应的光空间足迹（用于带限）：取最大 feature 保守一点。
    float feature = max(uCloudMisc[0].z, 1.0);
    float fp = ds / feature;

    int stage = 0;   // 0=空 1=第一段 2=两段之间 3=第二段 4=结束
    float front0 = -1.0, end0 = -1.0, front1 = -1.0, end1 = -1.0;
    float od0 = 0.0, od1 = 0.0;

    for (int i = 0; i < kSteps; ++i) {
        float t = -R + (float(i) + 0.5) * ds;
        vec3 wp = plane_p + L * t;
        float d = SceneDensity(wp, fp);
        bool hit = d > kEps;

        if (stage == 0) {
            if (hit) { stage = 1; front0 = t; od0 += d * ds; }
        } else if (stage == 1) {
            if (hit) { od0 += d * ds; } else { end0 = t; stage = 2; }
        } else if (stage == 2) {
            if (hit) { stage = 3; front1 = t; od1 += d * ds; }
        } else if (stage == 3) {
            if (hit) { od1 += d * ds; } else { end1 = t; stage = 4; }
        }
    }
    if (stage == 1) { end0 = R; }
    if (stage == 3) { end1 = R; }

    // front = 从"顶面(+R)"往下量到云的**顶**。
    // 我们是从 -R（远离太阳）向 +R（朝向太阳）march：first hit 是云的**底**，
    // exit 才是云的**顶**。所以 front 必须用 end，不是 start（用 start 会把
    // 整段云的 τ 都算成 0 —— 阴影完全消失/方向反）。
    float f0 = (end0 > -R + 0.5 * ds) ? max(R - end0, 0.0f) : R;
    float t0 = (end0 > front0 && front0 > -R) ? max(end0 - front0, 0.0f) : 0.0f;
    float f1 = (end1 > -R + 0.5 * ds) ? max(R - end1, 0.0f) : R;
    float t1 = (end1 > front1 && front1 > -R) ? max(end1 - front1, 0.0f) : 0.0f;

    // 没有云：front = R, thick = 0, od = 0。
    if (od0 <= 0.0) { f0 = R; t0 = 0.0; }
    if (od1 <= 0.0) { f1 = R; t1 = 0.0; }

    o0 = vec4(f0, t0, od0, f1);
    o1 = vec4(t1, od1, 0.0, 0.0);
}
)glsl";

Vec3f Sub(const Vec3f& a, const Vec3f& b) {
    return Vec3f(a.x() - b.x(), a.y() - b.y(), a.z() - b.z());
}
Vec3f CrossVec(const Vec3f& a, const Vec3f& b) {
    return Vec3f(a.y() * b.z() - a.z() * b.y(),
                 a.z() * b.x() - a.x() * b.z(),
                 a.x() * b.y() - a.y() * b.x());
}
Vec3f NormalizeOr(const Vec3f& v, const Vec3f& fallback) {
    const float n = v.Norm();
    if (n < 1e-6f) { return fallback; }
    return Vec3f(v.x() / n, v.y() / n, v.z() / n);
}

}  // namespace

void CloudBsm::Init(ShaderManager* shader_mgr) {
    CHECK(shader_mgr != nullptr) << "CloudBsm::Init: shader_mgr 不能为空";
    CHECK(!initialized_) << "CloudBsm::Init 重复调用";
    shader_mgr_ = shader_mgr;
    // 密度函数与云渲染共用同一份（cloud_volume_glsl.h）。
    const std::string fs = std::string(kFsHead) + kCloudVolumeGlsl + kFsTail;
    prog_ = shader_mgr_->GetOrCreate("cloud_bsm", {kVs, fs.c_str()});
    glGenVertexArrays(1, &vao_);
    CHECK_NE(vao_, 0u);
    glGenFramebuffers(1, &fbo_);
    CHECK_NE(fbo_, 0u);
    initialized_ = true;
}

void CloudBsm::Finalize() {
    for (int i = 0; i < kCascades; ++i) {
        if (tex0_[i] != 0) { glDeleteTextures(1, &tex0_[i]); tex0_[i] = 0; }
        if (tex1_[i] != 0) { glDeleteTextures(1, &tex1_[i]); tex1_[i] = 0; }
    }
    if (fbo_ != 0) { glDeleteFramebuffers(1, &fbo_); fbo_ = 0; }
    if (vao_ != 0) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
    prog_ = 0;
    initialized_ = false;
}

void CloudBsm::EnsureTargets() {
    if (tex0_[0] != 0) { return; }
    for (int i = 0; i < kCascades; ++i) {
        for (int which = 0; which < 2; ++which) {
            unsigned int tex = 0;
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, kSize, kSize, 0,
                         GL_RGBA, GL_FLOAT, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glBindTexture(GL_TEXTURE_2D, 0);
            if (which == 0) { tex0_[i] = tex; } else { tex1_[i] = tex; }
        }
    }
}

void CloudBsm::Build(const std::vector<CloudParticle>& clouds,
                     const Vec3f& sun_dir,
                     const Vec3f& camera_pos,
                     float noise_amp,
                     float feature_m,
                     float extent0,
                     float depth_range,
                     float aniso,
                     const Vec3f& aniso_dir) {
    CHECK(initialized_) << "CloudBsm::Build: 未 Init";
    if (clouds.empty()) { return; }
    EnsureTargets();

    const Vec3f L = NormalizeOr(sun_dir, Vec3f(0.0f, 1.0f, 0.0f));

    // 缓存键：太阳方向 + 所有云盒 + 参数。静态场景下每帧重建是纯浪费。
    uint64_t key = 1469598103934665603ull;
    auto mixf = [&key](float f) {
        uint32_t u = 0;
        std::memcpy(&u, &f, sizeof(u));
        key ^= static_cast<uint64_t>(u);
        key *= 1099511628211ull;
    };
    mixf(L.x()); mixf(L.y()); mixf(L.z());
    mixf(noise_amp); mixf(feature_m); mixf(extent0); mixf(depth_range);
    for (const CloudParticle& c : clouds) {
        mixf(c.center.x()); mixf(c.center.y()); mixf(c.center.z());
        mixf(c.radii.x()); mixf(c.radii.y()); mixf(c.radii.z());
        mixf(c.density); mixf(c.seed);
    }
    if (has_built_ && key == last_key_) { return; }
    last_key_ = key;
    has_built_ = true;

    depth_range_ = std::max(depth_range, 1.0f);

    // 级联中心：**云群质心**（xz + 平均高度），不是相机位置。
    // 预实验场景是静态的；按质心能让 2 级覆盖整片层云，查表不会掉到级联外。
    // （生产版应改成"跟随相机 + 按需重建"，见 docs。）
    (void)camera_pos;
    Vec3f centroid = {0.0f, 0.0f, 0.0f};
    for (const CloudParticle& c : clouds) { centroid += c.center; }
    centroid = Vec3f(centroid.x() / clouds.size(), centroid.y() / clouds.size(),
                     centroid.z() / clouds.size());
    center_[0] = centroid;
    center_[1] = centroid;
    // 级联 0 必须覆盖**整片云**（含斜对角），否则边缘点会掉出 uv →
    // 回退到逐点采样 ⇒ 画面出现"一半查表、一半硬算"的接缝。
    float need = 0.0f;
    for (const CloudParticle& c : clouds) {
        const float r = std::max(c.radii.x(), std::max(c.radii.y(), c.radii.z()));
        need = std::max(need, (c.center - centroid).Norm() + r);
    }
    extent_[0] = std::max(std::max(extent0, 1000.0f), need * 2.2f);
    extent_[1] = extent_[0] * 10.0f;

    // 深度范围必须覆盖**云群在太阳方向上的投影**，否则低太阳时 dTop 被 clamp，
    // 阴影会出现"贴住某一段"的条带/扇形伪影。
    // ⚠️ 沿 L 的展开是 ±need_l（R = depth_range/2），所以 depth_range 必须是 **2×**；
    //    旧写法 need*1.1 只覆盖 ±0.55·need —— 实测 g1 积云场云沿 L 分布
    //    [-5911, +4607] m 而 R = 4500 m，两端的云整朵不在任何一条光程里。
    float need_l = 0.0f;
    for (const CloudParticle& c : clouds) {
        const Vec3f d = Sub(c.center, centroid);
        const float along = d.x() * L.x() + d.y() * L.y() + d.z() * L.z();
        const float r = std::max(c.radii.x(), std::max(c.radii.y(), c.radii.z()));
        need_l = std::max(need_l, std::abs(along) + r);
    }
    depth_range_ = std::max(depth_range_, 2.2f * need_l);

    glUseProgram(prog_);
    const int count = std::min(static_cast<int>(clouds.size()), kMaxClouds);
    if (static_cast<int>(clouds.size()) > kMaxClouds) {
        // 不 crash：云是"可以多画几个"的数据，不是 API 误用。多出来的盒子不参与
        // 阴影（只影响它们自己/别人的暗部），画面仍可看。
        LOG(WARNING) << "CloudBsm 只支持 " << kMaxClouds << " 个云盒，本次 "
                     << clouds.size() << " 个，后 " << (clouds.size() - kMaxClouds)
                     << " 个不参与阴影";
    }
    for (int i = 0; i < count; ++i) {
        const CloudParticle& c = clouds[static_cast<size_t>(i)];
        const std::string ci = std::to_string(i);
        glUniform4f(glGetUniformLocation(prog_, ("uCloudCenter[" + ci + "]").c_str()),
                    c.center.x(), c.center.y(), c.center.z(), 0.0f);
        glUniform4f(glGetUniformLocation(prog_, ("uCloudRadii[" + ci + "]").c_str()),
                    c.radii.x(), c.radii.y(), c.radii.z(), 0.0f);
        glUniform4f(glGetUniformLocation(prog_, ("uCloudMisc[" + ci + "]").c_str()),
                    c.density, c.seed, feature_m, 0.0f);
    }
    glUniform1i(glGetUniformLocation(prog_, "uCloudCount"), count);
    glUniform1f(glGetUniformLocation(prog_, "uNoiseAmp"), noise_amp);
    glUniform3f(glGetUniformLocation(prog_, "uSunDir"), L.x(), L.y(), L.z());
    glUniform1f(glGetUniformLocation(prog_, "uDepthRange"), depth_range_);
    glUniform2f(glGetUniformLocation(prog_, "uAnisoDir"), aniso_dir.x(), aniso_dir.z());
    glUniform1f(glGetUniformLocation(prog_, "uAniso"), std::max(aniso, 1.0f));

    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);

    for (int cascade = 0; cascade < kCascades; ++cascade) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, tex0_[cascade], 0);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1,
                               GL_TEXTURE_2D, tex1_[cascade], 0);
        const GLenum bufs[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
        glDrawBuffers(2, bufs);
        CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER),
                 static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE))
            << "CloudBsm FBO 不完整";
        glViewport(0, 0, kSize, kSize);
        glUniform3f(glGetUniformLocation(prog_, "uCenter"),
                    center_[cascade].x(), center_[cascade].y(),
                    center_[cascade].z());
        glUniform1f(glGetUniformLocation(prog_, "uExtent"), extent_[cascade]);
        glBindVertexArray(vao_);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(0);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDepthMask(GL_TRUE);
    glUseProgram(0);
}

unsigned int CloudBsm::tex0(int cascade) const { return tex0_[cascade]; }
unsigned int CloudBsm::tex1(int cascade) const { return tex1_[cascade]; }
const Vec3f& CloudBsm::center(int cascade) const { return center_[cascade]; }
float CloudBsm::extent(int cascade) const { return extent_[cascade]; }

}  // namespace jpov
