// JPOV ParticleCloudRenderer 实现。见 particle_cloud_renderer.h。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/skydome/particle_cloud_renderer.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include <GL/gl.h>
#include <GL/glext.h>

#ifdef _WIN32
#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include "third_party/gl_loader-mingw/gl_loader.h"
#endif

#include <glog/logging.h>

namespace jpov {

namespace {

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
    if (n < 1e-6f) {
        return fallback;
    }
    return Vec3f(v.x() / n, v.y() / n, v.z() / n);
}

}  // namespace

void ParticleCloudRenderer::Init(ShaderManager* shader_mgr) {
    CHECK(shader_mgr != nullptr) << "ParticleCloudRenderer::Init: shader_mgr 不能为空";
    CHECK(!initialized_) << "ParticleCloudRenderer::Init 重复调用";
    shader_mgr_ = shader_mgr;
    prog_ = shader_mgr_->GetOrCreate("particle_cloud", {kVs, kFs});
    glGenVertexArrays(1, &vao_);
    CHECK_NE(vao_, 0u);
    initialized_ = true;
}

void ParticleCloudRenderer::Finalize() {
    if (vao_ != 0) {
        glDeleteVertexArrays(1, &vao_);
        vao_ = 0;
    }
    prog_ = 0;
    initialized_ = false;
}

void ParticleCloudRenderer::Draw(const ParticleCloudCommand& cmd,
                                 const Camera& cam,
                                 const float view_proj[16],
                                 const Vec3f& sun_dir,
                                 const Color& sun_color,
                                 const Color& ambient_color,
                                 float pixel_angle_rad) {
    CHECK(initialized_) << "ParticleCloudRenderer::Draw: 未 Init";
    if (cmd.particles.empty()) {
        return;
    }
    CHECK(view_proj != nullptr) << "ParticleCloudRenderer::Draw: view_proj 不能为空";

    // 从远到近排序：预乘 alpha 的 over 合成要求后画的更近。
    // 粒子数量是几百量级，CPU 排序成本可忽略；换来的是零排序伪影。
    std::vector<int> order(cmd.particles.size());
    for (size_t i = 0; i < order.size(); ++i) {
        order[i] = static_cast<int>(i);
    }
    std::sort(order.begin(), order.end(), [&](int lhs, int rhs) {
        const Vec3f dl = Sub(cmd.particles[lhs].center, cam.position);
        const Vec3f dr = Sub(cmd.particles[rhs].center, cam.position);
        return dl.Norm() > dr.Norm();
    });

    std::vector<float> centers;
    std::vector<float> radii;
    std::vector<float> rots;
    centers.reserve(order.size() * 3);
    radii.reserve(order.size() * 4);
    rots.reserve(order.size() * 4);
    int skipped = 0;
    for (int idx : order) {
        const CloudParticle& p = cmd.particles[static_cast<size_t>(idx)];
        if (p.radii.x() <= 0.0f || p.radii.y() <= 0.0f || p.radii.z() <= 0.0f) {
            ++skipped;
            continue;
        }
        centers.push_back(p.center.x());
        centers.push_back(p.center.y());
        centers.push_back(p.center.z());
        radii.push_back(p.radii.x());
        radii.push_back(p.radii.y());
        radii.push_back(p.radii.z());
        radii.push_back(p.density);
        rots.push_back(p.yaw);
        rots.push_back(p.tilt);
        rots.push_back(p.seed);
        rots.push_back(p.sun_visibility);
    }
    if (skipped > 0) {
        LOG(WARNING) << "ParticleCloudRenderer: 跳过 " << skipped
                     << " 个半径非正的粒子";
    }
    if (centers.empty()) {
        return;
    }

    center_buf_.Upload(centers);
    radii_buf_.Upload(radii);
    rot_buf_.Upload(rots);

    // 相机基向量（billboard 用）
    const Vec3f world_up = Vec3f(0.0f, 1.0f, 0.0f);
    const Vec3f forward = NormalizeOr(Sub(cam.target, cam.position),
                                      Vec3f(0.0f, 0.0f, -1.0f));
    const Vec3f right = NormalizeOr(CrossVec(forward, NormalizeOr(cam.up, world_up)),
                                    Vec3f(1.0f, 0.0f, 0.0f));
    const Vec3f up = CrossVec(right, forward);

    glUseProgram(prog_);
    glUniformMatrix4fv(glGetUniformLocation(prog_, "uViewProj"), 1, GL_FALSE, view_proj);
    glUniform3f(glGetUniformLocation(prog_, "uCamPos"),
                cam.position.x(), cam.position.y(), cam.position.z());
    glUniform3f(glGetUniformLocation(prog_, "uCamRight"), right.x(), right.y(), right.z());
    glUniform3f(glGetUniformLocation(prog_, "uCamUp"), up.x(), up.y(), up.z());
    const Vec3f sun = NormalizeOr(sun_dir, Vec3f(0.0f, 1.0f, 0.0f));
    glUniform3f(glGetUniformLocation(prog_, "uSunDir"), sun.x(), sun.y(), sun.z());
    glUniform3f(glGetUniformLocation(prog_, "uSunColor"),
                sun_color.r, sun_color.g, sun_color.b);
    glUniform3f(glGetUniformLocation(prog_, "uAmbient"),
                ambient_color.r, ambient_color.g, ambient_color.b);
    glUniform1i(glGetUniformLocation(prog_, "uShape"),
                static_cast<int>(cmd.shape));
    glUniform1f(glGetUniformLocation(prog_, "uSigma"),
                std::max(cmd.sigma, 0.0f));
    glUniform1i(glGetUniformLocation(prog_, "uViewSteps"), cmd.view_steps);
    glUniform1f(glGetUniformLocation(prog_, "uNoiseAmp"),
                std::max(cmd.noise_amp, 0.0f));
    glUniform1f(glGetUniformLocation(prog_, "uNoiseScale"),
                std::max(cmd.noise_scale, 0.0f));
    glUniform1f(glGetUniformLocation(prog_, "uBrightness"),
                std::max(cmd.brightness, 0.0f));
    glUniform1f(glGetUniformLocation(prog_, "uPixelAngle"),
                std::max(pixel_angle_rad, 1.0e-6f));
    glUniform1f(glGetUniformLocation(prog_, "uFeatureM"),
                std::max(cmd.feature_m, 1.0f));

    // 状态：云是不透明场景之后的半透明背景层，不写深度、不参与深度测试。
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);   // 预乘 alpha

    {
        InstanceBufferBinding bind(vao_, {&center_buf_, &radii_buf_, &rot_buf_});
        glBindVertexArray(vao_);
        glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4,
                              static_cast<GLsizei>(centers.size() / 3));
        glBindVertexArray(0);
    }

    // 还原：调用方（Renderer）随后会重新打开深度测试/写。
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glUseProgram(0);
}

}  // namespace jpov
