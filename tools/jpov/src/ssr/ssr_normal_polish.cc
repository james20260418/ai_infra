// JPOV SSR — 输入侧高分法线「抛光」实现（设计/三种模式见 ssr_normal_polish.h）。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/ssr/ssr_normal_polish.h"

#include <cmath>
#include <string>

#include <GL/gl.h>
#include <GL/glext.h>

#ifdef _WIN32
#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include "third_party/gl_loader-mingw/gl_loader.h"
#endif

#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/ssr/ssr_shader.h"

namespace jpov {
namespace {

constexpr int kTexUnitDepth = 0;
constexpr int kTexUnitNormal = 1;
constexpr int kTexUnitCount = 2;

constexpr const char* kSsrNormalPolishFs = R"glsl(
uniform sampler2D uDepth;
uniform sampler2D uNormal;
uniform ivec2 uFullRes;
uniform float uNear;
uniform float uFar;
uniform int uMode;
uniform float uDepthTol;
uniform float uHardCut;
uniform float uCosMin;
out vec4 FragNormal;

float ZView(float depth) {
    float ndc = 2.0 * depth - 1.0;
    float denom = (uFar + uNear) - ndc * (uFar - uNear);
    if (!(abs(denom) > 1.0e-6)) {
        return max(uNear, 1.0e-4);
    }
    return (2.0 * uNear * uFar) / denom;
}

vec3 NormalOf(vec4 attr) {
    float n2 = dot(attr.xyz, attr.xyz);
    return (n2 > 1.0e-12) ? attr.xyz * inversesqrt(n2) : vec3(0.0);
}

float WOf(ivec2 p, out bool has) {
    float depth = texelFetch(uDepth, p, 0).r;
    has = depth < 1.0;
    return 1.0 / max(ZView(depth), 1.0e-4);
}

// 与本文件之外的升采样同款的 1/z 屏幕梯度（平面仿射预测；单侧回退）。
vec2 WScreenGrad(ivec2 ip, float w_hi, ivec2 hi) {
    bool has_x = false;
    bool has_y = false;
    float wx = 0.0;
    float wy = 0.0;
    float w_px = WOf(clamp(ip + ivec2(1, 0), ivec2(0), hi), has_x);
    if (has_x) {
        wx = w_px - w_hi;
    } else {
        bool has_mx = false;
        float w_mx = WOf(clamp(ip - ivec2(1, 0), ivec2(0), hi), has_mx);
        wx = has_mx ? (w_hi - w_mx) : 0.0;
    }
    float w_py = WOf(clamp(ip + ivec2(0, 1), ivec2(0), hi), has_y);
    if (has_y) {
        wy = w_py - w_hi;
    } else {
        bool has_my = false;
        float w_my = WOf(clamp(ip - ivec2(0, 1), ivec2(0), hi), has_my);
        wy = has_my ? (w_hi - w_my) : 0.0;
    }
    return vec2(wx, wy);
}

void main() {
    ivec2 ip = ivec2(gl_FragCoord.xy);
    ivec2 hi = uFullRes - 1;
    vec4 cattr = texelFetch(uNormal, ip, 0);
    vec3 nc = NormalOf(cattr);
    float dc = texelFetch(uDepth, ip, 0).r;
    if (!(dc < 1.0) || !(dot(nc, nc) > 0.25)) {
        FragNormal = cattr;
        return;
    }
    float wc = 1.0 / max(ZView(dc), 1.0e-4);
    vec2 gw = WScreenGrad(ip, wc, hi);

    if (uMode == 2) {
        // 同面向量中值：候选均取同为同面的邻域法线，按加权角距离和最小选一个。
        vec3 cand_n[9];
        float cand_w[9];
        int count = 0;
        for (int j = -1; j <= 1; ++j) {
            for (int i = -1; i <= 1; ++i) {
                ivec2 p = ip + ivec2(i, j);
                if (p.x < 0 || p.y < 0 || p.x > hi.x || p.y > hi.y) {
                    continue;
                }
                vec4 nattr = texelFetch(uNormal, p, 0);
                vec3 nn = NormalOf(nattr);
                float dn = texelFetch(uDepth, p, 0).r;
                if (!(dn < 1.0) || !(dot(nn, nn) > 0.25)) {
                    continue;
                }
                vec2 off = vec2(p - ip);
                float wn = 1.0 / max(ZView(dn), 1.0e-4);
                float w_pred = wc + dot(gw, off);
                float rel = abs(wn - w_pred) / max(abs(w_pred), 1.0e-9);
                if (rel > uHardCut) {
                    continue;
                }
                float ndot = clamp(dot(nc, nn), 0.0, 1.0);
                if (ndot < uCosMin) {
                    continue;
                }
                // 经典 vector median：同面邻域内等权（不拿软权让中心自身压过邻居）。
                cand_n[count] = nn;
                cand_w[count] = 1.0;
                ++count;
            }
        }
        vec3 best = nc;
        float best_cost = 1.0e30;
        for (int k = 0; k < count; ++k) {
            float cost = 0.0;
            for (int l = 0; l < count; ++l) {
                cost += cand_w[l] * (1.0 - clamp(dot(cand_n[k], cand_n[l]), -1.0, 1.0));
            }
            if (cost < best_cost) {
                best_cost = cost;
                best = cand_n[k];
            }
        }
        FragNormal = vec4(normalize(best), cattr.a);
        return;
    }

    vec3 acc = vec3(0.0);
    float wsum = 0.0;
    for (int j = -1; j <= 1; ++j) {
        for (int i = -1; i <= 1; ++i) {
            ivec2 p = ip + ivec2(i, j);
            if (p.x < 0 || p.y < 0 || p.x > hi.x || p.y > hi.y) {
                continue;
            }
            vec4 nattr = texelFetch(uNormal, p, 0);
            vec3 nn = NormalOf(nattr);
            float dn = texelFetch(uDepth, p, 0).r;
            if (!(dn < 1.0) || !(dot(nn, nn) > 0.25)) {
                continue;
            }
            vec2 off = vec2(p - ip);
            float wn = 1.0 / max(ZView(dn), 1.0e-4);
            float w_pred = wc + dot(gw, off);
            float rel = abs(wn - w_pred) / max(abs(w_pred), 1.0e-9);
            float ndot = clamp(dot(nc, nn), 0.0, 1.0);

            if (uMode == 1) {
                // 同面双边：深度残差软权 × 法线夹角软权 × 空间高斯。
                if (rel > uHardCut) {
                    continue;
                }
                float ws = exp(-0.5 * dot(off, off));
                float wr = ws * (1.0 / (rel + uDepthTol)) * ndot;
                acc += wr * nn;
                wsum += wr;
            } else {
                // 同面硬门限盒式平均（约束 Laplacian / diffusion）。
                // 软判据 → 硬门限：rel 硬拒 + 法线夹角下限（uCosMin）。
                if (rel <= uHardCut && ndot >= uCosMin) {
                    acc += nn;
                    wsum += 1.0;
                }
            }
        }
    }
    vec3 n = (wsum > 1.0e-12 && dot(acc, acc) > 1.0e-12) ? normalize(acc) : nc;
    FragNormal = vec4(n, cattr.a);
}
)glsl";

}  // namespace

SsrNormalPolish::SsrNormalPolish() = default;
SsrNormalPolish::~SsrNormalPolish() { Finalize(); }

void SsrNormalPolish::Init(ShaderManager* shader_mgr) {
    CHECK(shader_mgr != nullptr);
    if (shader_mgr_ != nullptr || prog_ != 0 || fbo_[0] != 0 || fbo_[1] != 0) {
        Finalize();
    }
    shader_mgr_ = shader_mgr;
    const std::string fs = std::string(kSsrGlslVersion) + kSsrSameSurfaceGlsl +
                           kSsrNormalPolishFs;
    prog_ = shader_mgr_->GetOrCreate("ssr_normal_polish",
                                     {kSsrFullscreenVs, fs.c_str(), {}});
    CHECK_NE(prog_, 0u) << "ssr_normal_polish shader 编译失败";
}

void SsrNormalPolish::Finalize() {
    DestroyTargets();
    prog_ = 0;
    shader_mgr_ = nullptr;
}

void SsrNormalPolish::DestroyTargets() {
    for (int i = 0; i < 2; ++i) {
        if (fbo_[i] != 0) {
            glDeleteFramebuffers(1, &fbo_[i]);
            fbo_[i] = 0;
        }
        if (tex_[i] != 0) {
            glDeleteTextures(1, &tex_[i]);
            tex_[i] = 0;
        }
    }
    width_ = 0;
    height_ = 0;
}

void SsrNormalPolish::EnsureTargets(int w, int h) {
    if (w == width_ && h == height_ && fbo_[0] != 0 && fbo_[1] != 0) {
        return;
    }
    DestroyTargets();
    width_ = w;
    height_ = h;
    for (int i = 0; i < 2; ++i) {
        glGenTextures(1, &tex_[i]);
        glBindTexture(GL_TEXTURE_2D, tex_[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, 0);

        glGenFramebuffers(1, &fbo_[i]);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_[i]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex_[i], 0);
        GLenum buf = GL_COLOR_ATTACHMENT0;
        glDrawBuffers(1, &buf);
        CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER),
                 static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE))
            << "SsrNormalPolish FBO 不完整（" << w << "×" << h << "，slot=" << i << "）";
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
}

unsigned int SsrNormalPolish::Run(const Inputs& in) {
    CHECK(shader_mgr_ != nullptr) << "SsrNormalPolish::Run 前必须先 Init";
    CHECK_NE(in.depth_tex, 0u) << "SsrNormalPolish::Inputs::depth_tex 未设置";
    CHECK_NE(in.normal_tex, 0u) << "SsrNormalPolish::Inputs::normal_tex 未设置";
    CHECK_GT(in.full_w, 0);
    CHECK_GT(in.full_h, 0);
    CHECK_GT(in.near_plane, 0.0f);
    CHECK_GT(in.far_plane, in.near_plane);
    CHECK_GE(in.mode, 1);
    CHECK_LE(in.mode, 3) << "normal_polish_mode 只支持 0..3";
    CHECK_GE(in.iterations, 1);
    CHECK_GT(in.depth_tolerance, 0.0f);
    CHECK_GT(in.hard_cut, 0.0f);
    CHECK_GE(in.cos_min, 0.0f);
    CHECK_LE(in.cos_min, 1.0f);

    EnsureTargets(in.full_w, in.full_h);

    GLint prev_fbo = 0;
    GLint prev_viewport[4] = {0, 0, 0, 0};
    GLint prev_active = 0;
    GLint prev_prog = 0;
    GLint prev_blend = 0;
    GLint prev_depth = 0;
    GLint prev_cull = 0;
    GLint prev_scissor = 0;
    GLint prev_bind[kTexUnitCount] = {0, 0};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_VIEWPORT, prev_viewport);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    prev_blend = glIsEnabled(GL_BLEND);
    prev_depth = glIsEnabled(GL_DEPTH_TEST);
    prev_cull = glIsEnabled(GL_CULL_FACE);
    prev_scissor = glIsEnabled(GL_SCISSOR_TEST);
    for (int u = 0; u < kTexUnitCount; ++u) {
        glActiveTexture(GL_TEXTURE0 + u);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind[u]);
    }

    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, in.full_w, in.full_h);
    glUseProgram(prog_);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uDepth"), kTexUnitDepth);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uNormal"), kTexUnitNormal);
    glUniform2i(shader_mgr_->GetUniform(prog_, "uFullRes"), in.full_w, in.full_h);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uNear"), in.near_plane);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uFar"), in.far_plane);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uMode"), in.mode);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uDepthTol"), in.depth_tolerance);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uHardCut"), in.hard_cut);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uCosMin"), in.cos_min);

    glActiveTexture(GL_TEXTURE0 + kTexUnitDepth);
    glBindTexture(GL_TEXTURE_2D, in.depth_tex);

    unsigned int src_tex = in.normal_tex;
    int dst = 0;
    for (int iter = 0; iter < in.iterations; ++iter) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_[dst]);
        glActiveTexture(GL_TEXTURE0 + kTexUnitNormal);
        glBindTexture(GL_TEXTURE_2D, src_tex);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        src_tex = tex_[dst];
        dst = 1 - dst;
    }

    // 恢复调用方状态
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
    glViewport(prev_viewport[0], prev_viewport[1], prev_viewport[2], prev_viewport[3]);
    glUseProgram(static_cast<GLuint>(prev_prog));
    if (prev_blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    if (prev_depth) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    if (prev_cull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
    if (prev_scissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
    for (int u = 0; u < kTexUnitCount; ++u) {
        glActiveTexture(GL_TEXTURE0 + u);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind[u]));
    }
    glActiveTexture(static_cast<GLenum>(prev_active));
    return src_tex;
}

}  // namespace jpov
