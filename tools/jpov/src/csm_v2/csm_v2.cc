// CSM V2 实现（见 csm_v2.h 顶部说明）。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/csm_v2/csm_v2.h"

#include <algorithm>
#include <cmath>

// GL 头文件必须最先 include（在 MinGW #define 宏替换之前）。
#include <GL/gl.h>
#include <GL/glext.h>

#ifdef _WIN32
#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include "third_party/gl_loader-mingw/gl_loader.h"
#endif

#ifdef _WIN32
// MinGW: windef.h 定义 near/far 宏，与 Camera::near/far 字段冲突。
#undef near
#undef far
#endif

#include <glog/logging.h>

#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/texture_units.h"

namespace jpov {

namespace {

// ---- 局部矩阵小工具（与旧 CSM 同一布局；V2 独立持有，不再共享）----

void Mat4Mul(const float a[16], const float b[16], float out[16]) {
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += a[k * 4 + r] * b[c * 4 + k];
            }
            out[c * 4 + r] = sum;
        }
    }
}

void BuildOrthoProj(float left, float right, float bottom, float top,
                    float near_, float far_, float out[16]) {
    for (int i = 0; i < 16; ++i) {
        out[i] = 0.0f;
    }
    out[0] = 2.0f / (right - left);
    out[5] = 2.0f / (top - bottom);
    out[10] = -2.0f / (far_ - near_);
    out[12] = -(right + left) / (right - left);
    out[13] = -(top + bottom) / (top - bottom);
    out[14] = -(far_ + near_) / (far_ - near_);
    out[15] = 1.0f;
}

// 与旧阴影 pass 同一转置布局（side/upv/-fwd 写入列主序）。
void BuildLookAt(const Vec3f& eye, const Vec3f& center, const Vec3f& up,
                 float out[16]) {
    Vec3f fwd = center - eye;
    float f_len = std::sqrt(fwd.x() * fwd.x() + fwd.y() * fwd.y() + fwd.z() * fwd.z());
    if (f_len < 1e-8f) {
        fwd = Vec3f(0.0f, 0.0f, -1.0f);
    } else {
        fwd = Vec3f(fwd.x() / f_len, fwd.y() / f_len, fwd.z() / f_len);
    }

    Vec3f side = Vec3f(fwd.y() * up.z() - fwd.z() * up.y(),
                       fwd.z() * up.x() - fwd.x() * up.z(),
                       fwd.x() * up.y() - fwd.y() * up.x());
    float s_len = std::sqrt(side.x() * side.x() + side.y() * side.y()
                            + side.z() * side.z());
    if (s_len < 1e-8f) {
        side = Vec3f(1.0f, 0.0f, 0.0f);
    } else {
        side = Vec3f(side.x() / s_len, side.y() / s_len, side.z() / s_len);
    }

    Vec3f upv = Vec3f(side.y() * fwd.z() - side.z() * fwd.y(),
                      side.z() * fwd.x() - side.x() * fwd.z(),
                      side.x() * fwd.y() - side.y() * fwd.x());

    out[0] = side.x();
    out[1] = upv.x();
    out[2] = -fwd.x();
    out[3] = 0.0f;
    out[4] = side.y();
    out[5] = upv.y();
    out[6] = -fwd.y();
    out[7] = 0.0f;
    out[8] = side.z();
    out[9] = upv.z();
    out[10] = -fwd.z();
    out[11] = 0.0f;
    out[12] = -(side.x() * eye.x() + side.y() * eye.y() + side.z() * eye.z());
    out[13] = -(upv.x() * eye.x() + upv.y() * eye.y() + upv.z() * eye.z());
    out[14] = (fwd.x() * eye.x() + fwd.y() * eye.y() + fwd.z() * eye.z());
    out[15] = 1.0f;
}

}  // namespace

void ValidateCsmV2Config(const CsmV2Config& cfg) {
    CHECK_GE(cfg.cascade_count, 1) << "CsmV2Config::cascade_count 至少 1";
    CHECK_LE(cfg.cascade_count, kCsmV2MaxCascades)
        << "CsmV2Config::cascade_count 至多 " << kCsmV2MaxCascades;
    CHECK_GT(cfg.first_distance, 0.0f) << "CsmV2Config::first_distance 必须 > 0";
    CHECK_GE(cfg.resolution, 1) << "CsmV2Config::resolution 必须 ≥ 1";
    CHECK_LE(cfg.resolution, 4096) << "CsmV2Config::resolution 必须 ≤ 4096";
    CHECK_GT(cfg.fade_fraction, 0.0f) << "CsmV2Config::fade_fraction 必须 > 0";
    CHECK_LE(cfg.fade_fraction, 1.0f) << "CsmV2Config::fade_fraction 必须 ≤ 1";
}

CsmV2::CsmV2() = default;

CsmV2::~CsmV2() {
    Finalize();
}

void CsmV2::Finalize() {
    DestroyResources();
    has_cfg_ = false;
    data_ = CsmV2ShadowData{};
}

void CsmV2::DestroyResources() {
    for (int i = 0; i < 2; ++i) {
        if (fbo_[i] != 0) {
            glDeleteFramebuffers(1, &fbo_[i]);
            fbo_[i] = 0;
        }
        if (tex_[i] != 0) {
            glDeleteTextures(1, &tex_[i]);
            tex_[i] = 0;
        }
        if (depth_rb_[i] != 0) {
            glDeleteRenderbuffers(1, &depth_rb_[i]);
            depth_rb_[i] = 0;
        }
    }
    map_count_ = 0;
}

void CsmV2::EnsureResources(const CsmV2Config& cfg) {
    const int need_maps = (cfg.cascade_count + 3) / 4;
    const bool same = has_cfg_
        && cfg.cascade_count == cfg_.cascade_count
        && cfg.resolution == cfg_.resolution
        && need_maps == map_count_;
    if (same) {
        return;
    }
    DestroyResources();

    for (int m = 0; m < need_maps; ++m) {
        glGenTextures(1, &tex_[m]);
        glBindTexture(GL_TEXTURE_2D, tex_[m]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, cfg.resolution, cfg.resolution, 0,
                     GL_RGBA, GL_FLOAT, nullptr);
        // NEAREST：PCF 逐 tap 取 2×2 纹素做二值比较再滤波（与 v1 同一理由）。
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glGenFramebuffers(1, &fbo_[m]);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_[m]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                               tex_[m], 0);
        // 每个纹理一个深度 renderbuffer，4 个级联顺序复用（每级联清一次）。
        glGenRenderbuffers(1, &depth_rb_[m]);
        glBindRenderbuffer(GL_RENDERBUFFER, depth_rb_[m]);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24,
                              cfg.resolution, cfg.resolution);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                                  GL_RENDERBUFFER, depth_rb_[m]);
        glBindRenderbuffer(GL_RENDERBUFFER, 0);

        const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        CHECK_EQ(status, static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE))
            << "CSM V2 shadow FBO 不完整，status=" << status;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    glBindTexture(GL_TEXTURE_2D, 0);

    map_count_ = need_maps;
    cfg_ = cfg;
    has_cfg_ = true;
}

void CsmV2::BeginFrame(const CsmV2Config& cfg, const Camera& camera,
                       const DirectionalLight& sun) {
    ValidateCsmV2Config(cfg);
    EnsureResources(cfg);
    cfg_ = cfg;
    data_ = CsmV2ShadowData{};

    // ---- 保存阴影 pass 会碰的 GL 状态（EndFrame 恢复）----
    glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT
                 | GL_VIEWPORT_BIT);
    // 阴影纹理里存的是裸线性深度（含 alpha 通道装级联），必须关混合：
    // Render() 入口开着 GL_SRC_ALPHA/ONE_MINUS_SRC_ALPHA，不关会把深度按自身当 alpha 混掉。
    glDisable(GL_BLEND);

    const int n = cfg.cascade_count;
    const float far_total = cfg.FarDistance();

    // ---- 光方向归一化 + 与 world_up 平行的兜底（与旧 pass 同款）----
    constexpr float kEpsNorm = 1e-8f;
    constexpr float kMinLightHorizontal = 1e-4f;
    float dx = sun.direction.x();
    float dy = sun.direction.y();
    float dz = sun.direction.z();
    float dlen = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (dlen < kEpsNorm) {
        dx = 0.0f;
        dy = -1.0f;
        dz = 0.0f;
        dlen = 1.0f;
    }
    dx /= dlen;
    dy /= dlen;
    dz /= dlen;
    {
        const float hlen = std::sqrt(dx * dx + dz * dz);
        if (hlen < kMinLightHorizontal) {
            float hx = dx;
            float hz = dz;
            if (hlen > kEpsNorm) {
                const float s = kMinLightHorizontal / hlen;
                hx *= s;
                hz *= s;
            } else {
                hx = kMinLightHorizontal;
                hz = 0.0f;
            }
            const float nd = std::sqrt(hx * hx + dy * dy + hz * hz);
            dx = hx / nd;
            dy = dy / nd;
            dz = hz / nd;
        }
    }

    const Vec3f world_up(0.0f, 1.0f, 0.0f);
    const float kLightDist = 2.0f * far_total;
    const Vec3f camera_pos = {camera.position.x(), camera.position.y(),
                              camera.position.z()};
    const Vec3f eye = camera_pos - Vec3f(dx, dy, dz) * kLightDist;
    float view[16];
    BuildLookAt(eye, camera_pos, world_up, view);

    // 线性深度矩阵：DepthProj * view，输出 z = fwd·(pos − focus)（米）。
    const Vec3f focus = {camera.target.x(), camera.target.y(), camera.target.z()};
    const float d_center = view[2] * focus.x() + view[6] * focus.y()
                         + view[10] * focus.z() + view[14];
    {
        float depth_proj[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, 0, 0, 0, d_center, 1};
        float dvp[16];
        Mat4Mul(depth_proj, view, dvp);
        for (int k = 0; k < 16; ++k) {
            data_.depth_vp[k] = dvp[k];
        }
    }

    // ---- 相机参数（级联切片包围球用；与旧 pass 同口径）----
    const float aspect = static_cast<float>(camera.fbo_3d_width_ > 0.0f
            ? camera.fbo_3d_width_ : 1280.0f)
        / static_cast<float>(camera.fbo_3d_height_ > 0.0f
            ? camera.fbo_3d_height_ : 720.0f);
    const float fov_rad = camera.fov * 3.14159265358979323846f / 180.0f;
    const float tan_half = std::tan(fov_rad * 0.5f);

    Vec3f fwd = {
        camera.target.x() - camera.position.x(),
        camera.target.y() - camera.position.y(),
        camera.target.z() - camera.position.z()
    };
    float fl = std::sqrt(fwd.x() * fwd.x() + fwd.y() * fwd.y() + fwd.z() * fwd.z());
    if (fl < 1e-8f) {
        fwd = Vec3f(0.0f, 0.0f, -1.0f);
    } else {
        fwd = Vec3f(fwd.x() / fl, fwd.y() / fl, fwd.z() / fl);
    }

    float prev_far = camera.near;
    for (int c = 0; c < n; ++c) {
        const float near_i = prev_far;
        const float far_i = cfg.CascadeFar(c);

        const float h_near = tan_half * near_i;
        const float h_far = tan_half * far_i;
        const float w_near = h_near * aspect;
        const float w_far = h_far * aspect;
        const float d_near = std::sqrt(w_near * w_near + h_near * h_near);
        const float d_far = std::sqrt(w_far * w_far + h_far * h_far);
        const float slice_len = far_i - near_i;
        float z_center = 0.0f;
        if (slice_len > 1e-6f) {
            z_center = (d_far * d_far - d_near * d_near + slice_len * slice_len)
                       / (2.0f * slice_len);
        }
        z_center = std::max(0.0f, std::min(slice_len, z_center));
        const Vec3f sphere_c = camera_pos + fwd * (near_i + z_center);
        const float r_near = std::sqrt(d_near * d_near + z_center * z_center);
        const float r_far = std::sqrt(d_far * d_far
                            + (slice_len - z_center) * (slice_len - z_center));
        const float sphere_r = std::max(r_near, r_far);

        data_.ranges[c] = far_i;
        if (sphere_r < 1e-5f || slice_len < 1e-5f) {
            // 退化级联：给一个最小有效正交盒（与旧路径同样兜底）。
            float vp[16];
            BuildOrthoProj(-1.0f, 1.0f, -1.0f, 1.0f, 0.1f, 2.0f, vp);
            Mat4Mul(vp, view, data_.vp[c]);
            data_.texel_world[c] = 0.0f;
            // 退化级联的剔除盒取"全通过"（±1e30）：这种级联 slice 近零，
            // 宁可不剔也不能拿一个与正交盒不同坐标系的盒子误剔。
            cull_x_axis_[c][0] = 1.0f;
            cull_x_axis_[c][1] = 0.0f;
            cull_x_axis_[c][2] = 0.0f;
            cull_y_axis_[c][0] = 0.0f;
            cull_y_axis_[c][1] = 1.0f;
            cull_y_axis_[c][2] = 0.0f;
            cull_origin_[c][0] = 0.0f;
            cull_origin_[c][1] = 0.0f;
            cull_min_[c][0] = -1e30f;
            cull_min_[c][1] = -1e30f;
            cull_max_[c][0] = 1e30f;
            cull_max_[c][1] = 1e30f;
            prev_far = far_i;
            continue;
        }

        // ---- texel snapping（世界投影量化，锚定世界网格）----
        const float map_size = static_cast<float>(cfg.resolution);
        const float box_r = (map_size > 2.0f)
            ? sphere_r * (map_size / (map_size - 2.0f)) : sphere_r;
        const float texel_w = 2.0f * box_r / map_size;
        const float c_wp_x = view[0] * sphere_c.x() + view[4] * sphere_c.y()
                           + view[8] * sphere_c.z();
        const float c_wp_y = view[1] * sphere_c.x() + view[5] * sphere_c.y()
                           + view[9] * sphere_c.z();
        const float left_wp = std::floor((c_wp_x - box_r) / texel_w) * texel_w;
        const float bottom_wp = std::floor((c_wp_y - box_r) / texel_w) * texel_w;
        const float left = left_wp + view[12];
        const float right = left_wp + 2.0f * box_r + view[12];
        const float bottom = bottom_wp + view[13];
        const float top = bottom_wp + 2.0f * box_r + view[13];
        const float near_dist = 0.0f;
        const float far_dist = 2.0f * kLightDist;

        // 剔除盒（光空间 x/y 矩形 + 坐标轴与平移）：x = dot(side, p) + view[12]，
        // y = dot(upv, p) + view[13]（与上面 left/right/bottom/top 同坐标系）。
        cull_x_axis_[c][0] = view[0];
        cull_x_axis_[c][1] = view[4];
        cull_x_axis_[c][2] = view[8];
        cull_y_axis_[c][0] = view[1];
        cull_y_axis_[c][1] = view[5];
        cull_y_axis_[c][2] = view[9];
        cull_origin_[c][0] = view[12];
        cull_origin_[c][1] = view[13];
        cull_min_[c][0] = left;
        cull_min_[c][1] = bottom;
        cull_max_[c][0] = right;
        cull_max_[c][1] = top;

        float proj[16];
        BuildOrthoProj(left, right, bottom, top, near_dist, far_dist, proj);
        Mat4Mul(proj, view, data_.vp[c]);
        data_.texel_world[c] = texel_w;
        prev_far = far_i;
    }

    data_.valid = true;
    data_.cascade_count = n;
    data_.resolution = cfg.resolution;
    data_.texel_step = 1.0f / static_cast<float>(cfg.resolution);
    data_.fade_start = cfg.FadeStart();
    data_.fade_end = far_total;
    data_.map0 = tex_[0];
    data_.map1 = (map_count_ > 1) ? tex_[1] : 0;

    // ---- 清空通道（无遮挡哨兵）：整张纹理一次清掉所有通道 ----
    for (int m = 0; m < map_count_; ++m) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_[m]);
        glViewport(0, 0, cfg.resolution, cfg.resolution);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearColor(kCsmV2DepthClear, kCsmV2DepthClear, kCsmV2DepthClear,
                     kCsmV2DepthClear);
        glClear(GL_COLOR_BUFFER_BIT);
    }
}

void CsmV2::BeginCascade(int cascade) {
    CHECK_GE(cascade, 0) << "BeginCascade: 级联号越界";
    CHECK_LT(cascade, data_.cascade_count) << "BeginCascade: 级联号越界";
    const int m = cascade / 4;
    const int ch = cascade % 4;
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_[m]);
    glViewport(0, 0, cfg_.resolution, cfg_.resolution);
    // 只写本通道：颜色已被 BeginFrame 整张清成哨兵，这里只需清深度。
    glColorMask(ch == 0 ? GL_TRUE : GL_FALSE,
                ch == 1 ? GL_TRUE : GL_FALSE,
                ch == 2 ? GL_TRUE : GL_FALSE,
                ch == 3 ? GL_TRUE : GL_FALSE);
    glDepthMask(GL_TRUE);
    glClearDepth(1.0);
    glClear(GL_DEPTH_BUFFER_BIT);

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);   // 阴影是正交投影，不受相机 reversed-Z 影响
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);
}

void CsmV2::EndFrame() {
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glActiveTexture(GL_TEXTURE0);
    glPopAttrib();
}

bool CsmV2::SphereIntersectsCascade(int cascade, float cx, float cy, float cz,
                                    float radius) const {
    CHECK_GE(cascade, 0) << "SphereIntersectsCascade: 级联号越界";
    CHECK_LT(cascade, data_.cascade_count) << "SphereIntersectsCascade: 级联号越界";
    const float px = cull_x_axis_[cascade][0] * cx + cull_x_axis_[cascade][1] * cy
                   + cull_x_axis_[cascade][2] * cz + cull_origin_[cascade][0];
    const float py = cull_y_axis_[cascade][0] * cx + cull_y_axis_[cascade][1] * cy
                   + cull_y_axis_[cascade][2] * cz + cull_origin_[cascade][1];
    return px + radius >= cull_min_[cascade][0]
        && px - radius <= cull_max_[cascade][0]
        && py + radius >= cull_min_[cascade][1]
        && py - radius <= cull_max_[cascade][1];
}

const float* CsmV2::vp(int cascade) const {
    CHECK_GE(cascade, 0) << "CsmV2::vp: 级联号越界";
    CHECK_LT(cascade, data_.cascade_count) << "CsmV2::vp: 级联号越界";
    return data_.vp[cascade];
}

const float* CsmV2::depth_vp() const {
    return data_.depth_vp;
}

void UploadCsmV2ShadowUniforms(ShaderManager& shader_mgr, unsigned int prog,
                               const CsmV2ShadowData* data, float depth_tol_gain) {
    CHECK_GE(prog, 1u) << "UploadCsmV2ShadowUniforms: program 无效";
    glUniform1i(shader_mgr.GetUniform(prog, "uUseCsmV2"),
                (data != nullptr && data->valid) ? 1 : 0);
    if (data == nullptr || !data->valid) {
        return;
    }
    glUniform1i(shader_mgr.GetUniform(prog, "uCsm2CascadeCount"),
                data->cascade_count);
    glUniform1i(shader_mgr.GetUniform(prog, "uCsm2Resolution"), data->resolution);
    glUniform1f(shader_mgr.GetUniform(prog, "uCsm2TexelStep"), data->texel_step);
    glUniform1f(shader_mgr.GetUniform(prog, "uCsm2FadeStart"), data->fade_start);
    glUniform1f(shader_mgr.GetUniform(prog, "uCsm2FadeEnd"), data->fade_end);
    glUniform1f(shader_mgr.GetUniform(prog, "uShadowDepthTolGain"), depth_tol_gain);
    glUniform1fv(shader_mgr.GetUniform(prog, "uCsm2Ranges"),
                 kCsmV2MaxCascades, data->ranges);
    glUniform1fv(shader_mgr.GetUniform(prog, "uCsm2TexelWorld"),
                 kCsmV2MaxCascades, data->texel_world);
    glUniformMatrix4fv(shader_mgr.GetUniform(prog, "uCsm2VP"),
                       kCsmV2MaxCascades, GL_FALSE, &data->vp[0][0]);
    glUniformMatrix4fv(shader_mgr.GetUniform(prog, "uCsm2DepthVP"),
                       1, GL_FALSE, data->depth_vp);

    glActiveTexture(GL_TEXTURE0 + kTexUnitCsmV2Map0);
    glBindTexture(GL_TEXTURE_2D, data->map0);
    glUniform1i(shader_mgr.GetUniform(prog, "uCsm2Map0"), kTexUnitCsmV2Map0);
    glActiveTexture(GL_TEXTURE0 + kTexUnitCsmV2Map1);
    glBindTexture(GL_TEXTURE_2D, data->map1);
    glUniform1i(shader_mgr.GetUniform(prog, "uCsm2Map1"), kTexUnitCsmV2Map1);
    glActiveTexture(GL_TEXTURE0);
}

}  // namespace jpov
