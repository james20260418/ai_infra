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
    // 密度函数与 BSM 共用（cloud_volume_glsl.h）；head + shared + tail。
    const std::string fs = std::string(kFs) + kCloudVolumeGlsl + kFsTail;
    prog_ = shader_mgr_->GetOrCreate("particle_cloud", {kVs, fs.c_str()});
    glGenVertexArrays(1, &vao_);
    CHECK_NE(vao_, 0u);
    bsm_.Init(shader_mgr_);
    initialized_ = true;
}

void ParticleCloudRenderer::Finalize() {
    bsm_.Finalize();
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

    // ── 保存调用方状态 ───────────────────────────────────────────────────
    // 本趟会动：FBO/viewport/program（BSM Build）、depth test/mask、blend、cull、
    // 以及 0..3 号纹理单元（BSM 的 4 张图）。全部原样还回去 —— 与其它 renderer
    // 同一纪律，避免"云画完以后谁的纹理/混合被改了"这种跨模块隐式依赖。
    GLint prev_fbo = 0;
    GLint prev_viewport[4] = {0, 0, 0, 0};
    GLint prev_program = 0;
    GLint prev_active = GL_TEXTURE0;
    GLint prev_bind[4] = {0, 0, 0, 0};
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
    for (int i = 0; i < 4; ++i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind[i]);
    }
    glActiveTexture(static_cast<GLenum>(prev_active));
    glGetIntegerv(GL_BLEND_SRC_RGB, &prev_blend_src);
    glGetIntegerv(GL_BLEND_DST_RGB, &prev_blend_dst);
    glGetIntegerv(GL_BLEND_EQUATION_RGB, &prev_blend_eq);
    glGetIntegerv(GL_DEPTH_WRITEMASK, &prev_depth_mask);

    glUseProgram(prog_);
    glUniformMatrix4fv(glGetUniformLocation(prog_, "uViewProj"), 1, GL_FALSE, view_proj);
    glUniform3f(glGetUniformLocation(prog_, "uCamPos"),
                cam.position.x(), cam.position.y(), cam.position.z());
    glUniform3f(glGetUniformLocation(prog_, "uCamRight"), right.x(), right.y(), right.z());
    glUniform3f(glGetUniformLocation(prog_, "uCamUp"), up.x(), up.y(), up.z());
    const Vec3f sun = NormalizeOr(sun_dir, Vec3f(0.0f, 1.0f, 0.0f));

    // BSM：先构建（读所有云盒），再在云 march 里查表。
    // ⚠️ Build 会绑自己的 FBO/viewport；必须保存并恢复调用方的，
    //    否则云会被画到默认帧缓冲（画面里云直接消失）。
    GLint saved_fbo = 0;
    GLint saved_viewport[4] = {0, 0, 0, 0};
    if (cmd.use_bsm && !cmd.particles.empty()) {
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &saved_fbo);
        glGetIntegerv(GL_VIEWPORT, saved_viewport);
        bsm_.Build(cmd.particles, sun, cam.position, cmd.noise_amp,
                   cmd.feature_m, cmd.bsm_extent0, cmd.bsm_depth_range,
                   cmd.aniso, cmd.aniso_dir);
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(saved_fbo));
        glViewport(saved_viewport[0], saved_viewport[1], saved_viewport[2],
                   saved_viewport[3]);
        // Build 结尾会 glUseProgram(0)：必须把云程序重新绑回来，
        // 否则后面的 uniform 全部写不到（draw 用 program 0 ⇒ 云直接不画）。
        glUseProgram(prog_);
    }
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
    glUniform1i(glGetUniformLocation(prog_, "uIntegrator"),
                static_cast<int>(cmd.integrator));
    glUniform1i(glGetUniformLocation(prog_, "uSunTaps"),
                std::clamp(cmd.sun_taps, 1, 10));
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
    glUniform2f(glGetUniformLocation(prog_, "uAnisoDir"),
                cmd.aniso_dir.x(), cmd.aniso_dir.z());
    glUniform1f(glGetUniformLocation(prog_, "uAniso"),
                std::max(cmd.aniso, 1.0f));

    // BSM uniforms + 纹理单元 0..3（每级 2 张：两段云）。
    glUniform1i(glGetUniformLocation(prog_, "uUseBsm"), cmd.use_bsm ? 1 : 0);
    glUniform1f(glGetUniformLocation(prog_, "uBsmDepthRange"),
                bsm_.depth_range());
    glUniform4f(glGetUniformLocation(prog_, "uBsmCascade0"),
                bsm_.center(0).x(), bsm_.center(0).y(), bsm_.center(0).z(),
                bsm_.extent(0));
    glUniform4f(glGetUniformLocation(prog_, "uBsmCascade1"),
                bsm_.center(1).x(), bsm_.center(1).y(), bsm_.center(1).z(),
                bsm_.extent(1));
    glUniform1i(glGetUniformLocation(prog_, "uBsm0"), 0);
    glUniform1i(glGetUniformLocation(prog_, "uBsm1"), 1);
    glUniform1i(glGetUniformLocation(prog_, "uBsm2"), 2);
    glUniform1i(glGetUniformLocation(prog_, "uBsm3"), 3);
    const unsigned int bsm_tex[4] = {bsm_.tex0(0), bsm_.tex1(0),
                                     bsm_.tex0(1), bsm_.tex1(1)};
    for (int i = 0; i < 4; ++i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, bsm_tex[i]);
    }
    glActiveTexture(GL_TEXTURE0);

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

    // ── 还原调用方状态 ──
    for (int i = 0; i < 4; ++i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind[i]));
    }
    glActiveTexture(static_cast<GLenum>(prev_active));
    glBlendEquation(static_cast<GLenum>(prev_blend_eq));
    glBlendFunc(static_cast<GLenum>(prev_blend_src),
                static_cast<GLenum>(prev_blend_dst));
    glDepthMask(prev_depth_mask != 0 ? GL_TRUE : GL_FALSE);
    if (prev_blend != 0) { glEnable(GL_BLEND); } else { glDisable(GL_BLEND); }
    if (prev_depth != 0) { glEnable(GL_DEPTH_TEST); } else { glDisable(GL_DEPTH_TEST); }
    if (prev_cull != 0) { glEnable(GL_CULL_FACE); } else { glDisable(GL_CULL_FACE); }
    glUseProgram(static_cast<GLuint>(prev_program));
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
    glViewport(prev_viewport[0], prev_viewport[1], prev_viewport[2], prev_viewport[3]);
}

}  // namespace jpov
