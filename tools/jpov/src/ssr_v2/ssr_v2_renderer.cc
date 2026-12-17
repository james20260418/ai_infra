// JPOV SSR V2 实现（Hi-Z 加速，Phase 1 + Phase 2）。设计与契约见 ssr_v2_renderer.h。
//
// 一趟五步，全部是"绑定 + draw"（Render 热路径零分配）：
//   ① SsrDownsample(scale=1) ×2 —— 窗口深度 → w 与输入副本（复用 V1 预处理）
//   ② SsrSlabBack              —— 同面并集柱体 back（复用 V1）
//   ③ 建 Hi-Z：level 0 seed（front=w_cell, back=min(三源)）+ 每级 2×2 聚合
//   ④ trace：每像素一条射线，stackless 逐层遍历 → 取色 + A
//   ④b 预算耗尽附近的门控 à-trous 小波遮丑（可选，budget_denoise_px > 0）
//   ⑤ 恢复调用方 GL 状态

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/ssr_v2/ssr_v2_renderer.h"

#include <algorithm>
#include <cmath>
#include <string>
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

#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/ssr/ssr_math.h"
#include "tools/jpov/src/ssr/ssr_shader.h"
#include "tools/jpov/src/ssr_v2/ssr_v2_shader.h"

namespace jpov {
namespace {

// 纹理单元（与 ssr_renderer.cc 同约定：自 unit 0 起；不同 program 之间不混用编号）。
constexpr int kTexUnitSrcW = 0;
constexpr int kTexUnitQueryW = 1;
constexpr int kTexUnitSrcNormal = 2;
constexpr int kTexUnitQueryNormal = 3;
constexpr int kTexUnitQueryRough = 4;
constexpr int kTexUnitSlab = 5;
constexpr int kTexUnitColor = 6;
constexpr int kTexUnitHiZBase = 7;
// ④b 门控小波遮丑的输入（trace 之后才用；不占用上面的槽位）
constexpr int kTexUnitPostSrc = kTexUnitHiZBase + kSsrV2MaxHiZLevels;  // 20
constexpr int kTexUnitPostAux = kTexUnitPostSrc + 1;                   // 21
constexpr int kTexUnitCount = kTexUnitPostAux + 1;                     // 22
// 预算耗尽附近小波：固定 2 趟（step 1 后 2）；gate 块 8×8 像素。
constexpr int kBudgetGateTile = 8;
constexpr int kBudgetAtrousIters = 2;

void MakeTexture(unsigned int* tex, int w, int h, GLint internal_format, GLenum format,
                 GLenum type) {
    glGenTextures(1, tex);
    glBindTexture(GL_TEXTURE_2D, *tex);
    glTexImage2D(GL_TEXTURE_2D, 0, internal_format, w, h, 0, format, type, nullptr);
    // 全部 NEAREST：本模块只用 texelFetch（不插值），且 32F 在 GL 3.3 下本来就不可线滤。
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}

struct TexSize {
    int width = 0;
    int height = 0;
};

TexSize QueryTexSize(unsigned int tex) {
    GLint prev_bind = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind);
    glBindTexture(GL_TEXTURE_2D, tex);
    GLint w = 0;
    GLint h = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind));
    return TexSize{static_cast<int>(w), static_cast<int>(h)};
}

// Hi-Z 层数：level 0 = w×h；每级 ceil(/2)，直到 1×1。
int CountHiZLevels(int w, int h) {
    int lw = w;
    int lh = h;
    int levels = 1;
    while (!(lw == 1 && lh == 1)) {
        lw = std::max(1, (lw + 1) / 2);
        lh = std::max(1, (lh + 1) / 2);
        ++levels;
    }
    return levels;
}

}  // namespace

SsrV2Renderer::SsrV2Renderer() = default;
SsrV2Renderer::~SsrV2Renderer() { Finalize(); }

void SsrV2Renderer::Init(ShaderManager* shader_mgr) {
    CHECK(shader_mgr != nullptr) << "SsrV2Renderer::Init 需要非空 ShaderManager";
    if (initialized_) {
        Finalize();
    }
    shader_mgr_ = shader_mgr;

    ds_source_.Init(shader_mgr_, SsrDownsampleKind::kSource);
    ds_query_.Init(shader_mgr_, SsrDownsampleKind::kQuery);
    slab_back_.Init(shader_mgr_);
    filter_.Init(shader_mgr_);

    // 四份 FS 都是「版本头 + 公共块（V1 的射线反构/判据）+ 各自 main」拼出来的。
    const std::string seed_src = std::string(kSsrGlslVersion) + kSsrV2SeedFs;
    const std::string down_src = std::string(kSsrGlslVersion) + kSsrV2DownsampleFs;
    const std::string trace_src = std::string(kSsrGlslVersion) + kSsrCommonGlsl + kSsrV2TraceFs;
    // 门控小波：gate 建图 / 膨胀自包含；à-trous 用了 kSsrSameSurfaceGlsl + common
    const std::string gate_src = std::string(kSsrGlslVersion) + kSsrV2GateFs;
    const std::string gate_dilate_src = std::string(kSsrGlslVersion) + kSsrV2GateDilateFs;
    const std::string budget_atrous_src = std::string(kSsrGlslVersion) + kSsrSameSurfaceGlsl +
                                          kSsrCommonGlsl + kSsrV2BudgetAtrousFs;
    prog_seed_ = shader_mgr_->GetOrCreate("ssr_v2_seed", {kSsrFullscreenVs, seed_src.c_str(), {}});
    prog_down_ = shader_mgr_->GetOrCreate("ssr_v2_down", {kSsrFullscreenVs, down_src.c_str(), {}});
    prog_trace_ =
        shader_mgr_->GetOrCreate("ssr_v2_trace", {kSsrFullscreenVs, trace_src.c_str(), {}});
    prog_gate_ =
        shader_mgr_->GetOrCreate("ssr_v2_gate", {kSsrFullscreenVs, gate_src.c_str(), {}});
    prog_gate_dilate_ =
        shader_mgr_->GetOrCreate("ssr_v2_gate_dilate", {kSsrFullscreenVs, gate_dilate_src.c_str(), {}});
    prog_budget_atrous_ = shader_mgr_->GetOrCreate(
        "ssr_v2_budget_atrous", {kSsrFullscreenVs, budget_atrous_src.c_str(), {}});

    initialized_ = true;
}

void SsrV2Renderer::Finalize() {
    if (!initialized_) {
        return;
    }
    DestroyTargets();
    filter_.Finalize();
    slab_back_.Finalize();
    ds_query_.Finalize();
    ds_source_.Finalize();
    prog_seed_ = 0;   // program 归 ShaderManager（按名缓存），这里只清 id
    prog_down_ = 0;
    prog_trace_ = 0;
    prog_gate_ = 0;
    prog_gate_dilate_ = 0;
    prog_budget_atrous_ = 0;
    result_ = SsrChainResult{};
    shader_mgr_ = nullptr;
    initialized_ = false;
}

void SsrV2Renderer::DestroyTargets() {
    for (unsigned int tex : hiz_tex_) {
        if (tex != 0) {
            glDeleteTextures(1, &tex);
        }
    }
    hiz_tex_.clear();
    hiz_w_.clear();
    hiz_h_.clear();
    hiz_levels_ = 0;
    if (fbo_build_ != 0) {
        glDeleteFramebuffers(1, &fbo_build_);
        fbo_build_ = 0;
    }
    if (reflection_tex_ != 0) {
        glDeleteTextures(1, &reflection_tex_);
        reflection_tex_ = 0;
    }
    if (backface_tex_ != 0) {
        glDeleteTextures(1, &backface_tex_);
        backface_tex_ = 0;
    }
    if (hit_dist_tex_ != 0) {
        glDeleteTextures(1, &hit_dist_tex_);
        hit_dist_tex_ = 0;
    }
    if (type_tex_ != 0) {
        glDeleteTextures(1, &type_tex_);
        type_tex_ = 0;
    }
    for (int i = 0; i < 2; ++i) {
        if (gate_tex_[i] != 0) {
            glDeleteTextures(1, &gate_tex_[i]);
            gate_tex_[i] = 0;
        }
        if (denoise_tex_[i] != 0) {
            glDeleteTextures(1, &denoise_tex_[i]);
            denoise_tex_[i] = 0;
        }
    }
    if (gate_fbo_ != 0) {
        glDeleteFramebuffers(1, &gate_fbo_);
        gate_fbo_ = 0;
    }
    if (denoise_fbo_ != 0) {
        glDeleteFramebuffers(1, &denoise_fbo_);
        denoise_fbo_ = 0;
    }
    gate_w_ = 0;
    gate_h_ = 0;
    if (fbo_trace_ != 0) {
        glDeleteFramebuffers(1, &fbo_trace_);
        fbo_trace_ = 0;
    }
    width_ = 0;
    height_ = 0;
}

void SsrV2Renderer::EnsureTargets(int w, int h) {
    if (w == width_ && h == height_ && fbo_trace_ != 0 && gate_fbo_ != 0 && denoise_fbo_ != 0 &&
        hiz_levels_ > 0) {
        return;
    }
    DestroyTargets();

    const int levels = CountHiZLevels(w, h);
    CHECK_LE(levels, kSsrV2MaxHiZLevels)
        << "SSR V2：屏幕 " << w << "×" << h << " 需要 " << levels
        << " 层 Hi-Z，超过上限 " << kSsrV2MaxHiZLevels << "（采样器 if 链上限）";

    GLint prev_fbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);

    // ── Hi-Z 金字塔：每层独立纹理 ──
    hiz_tex_.assign(levels, 0);
    hiz_w_.assign(levels, 0);
    hiz_h_.assign(levels, 0);
    int lw = w;
    int lh = h;
    for (int lvl = 0; lvl < levels; ++lvl) {
        hiz_w_[lvl] = lw;
        hiz_h_[lvl] = lh;
        MakeTexture(&hiz_tex_[lvl], lw, lh, GL_RG32F, GL_RG, GL_FLOAT);
        if (!(lw == 1 && lh == 1)) {
            lw = std::max(1, (lw + 1) / 2);
            lh = std::max(1, (lh + 1) / 2);
        }
    }
    hiz_levels_ = levels;

    glGenFramebuffers(1, &fbo_build_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_build_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, hiz_tex_[0], 0);
    const GLenum build_buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &build_buf);

    // ── trace 输出（全分辨率）──
    MakeTexture(&reflection_tex_, w, h, GL_RGBA32F, GL_RGBA, GL_FLOAT);
    MakeTexture(&backface_tex_, w, h, GL_R8UI, GL_RED_INTEGER, GL_UNSIGNED_BYTE);
    MakeTexture(&hit_dist_tex_, w, h, GL_R32F, GL_RED, GL_FLOAT);
    MakeTexture(&type_tex_, w, h, GL_R8UI, GL_RED_INTEGER, GL_UNSIGNED_BYTE);
    glGenFramebuffers(1, &fbo_trace_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_trace_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           reflection_tex_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, backface_tex_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, hit_dist_tex_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT3, GL_TEXTURE_2D, type_tex_, 0);
    const GLenum trace_bufs[4] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1,
                                  GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3};
    glDrawBuffers(4, trace_bufs);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE))
        << "SSR V2 输出 FBO 不完整（" << w << "×" << h << "）";

    // ── ④b 门控小波遮丑的中间资源 ──
    // gate：1/8 粗粒度 R8（0/1），两张（建图 → 膨胀）；
    // denoise：全分辨率 RGBA32F 两张（à-trous ping-pong）。
    gate_w_ = (w + kBudgetGateTile - 1) / kBudgetGateTile;
    gate_h_ = (h + kBudgetGateTile - 1) / kBudgetGateTile;
    for (int i = 0; i < 2; ++i) {
        MakeTexture(&gate_tex_[i], gate_w_, gate_h_, GL_R8, GL_RED, GL_UNSIGNED_BYTE);
        MakeTexture(&denoise_tex_[i], w, h, GL_RGBA32F, GL_RGBA, GL_FLOAT);
    }
    glGenFramebuffers(1, &gate_fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, gate_fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gate_tex_[0], 0);
    glDrawBuffers(1, &build_buf);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE))
        << "SSR V2 gate FBO 不完整（" << gate_w_ << "×" << gate_h_ << "）";
    glGenFramebuffers(1, &denoise_fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, denoise_fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, denoise_tex_[0], 0);
    glDrawBuffers(1, &build_buf);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE))
        << "SSR V2 denoise FBO 不完整（" << w << "×" << h << "）";

    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));

    width_ = w;
    height_ = h;
}

const SsrChainResult& SsrV2Renderer::Render(const SsrSource& source, const SsrQuery& query,
                                            const SsrParams& params, const SsrV2Params& v2) {
    // ── Pre-condition（不静默退化；与 V1 同一套口径）──
    CHECK(initialized_) << "SsrV2Renderer::Render 前必须先 Init";
    CHECK_NE(source.color_tex, 0u) << "SsrSource::color_tex 未设置";
    CHECK_NE(source.depth_tex, 0u) << "SsrSource::depth_tex 未设置（窗口深度）";
    CHECK_NE(source.normal_tex, 0u) << "SsrSource::normal_tex 未设置";
    CHECK_NE(query.depth_tex, 0u) << "SsrQuery::depth_tex 未设置（窗口深度）";
    CHECK_NE(query.normal_tex, 0u) << "SsrQuery::normal_tex 未设置";
    CHECK_NE(query.rough_tex, 0u) << "SsrQuery::rough_tex 未设置（只读 .a）";
    CHECK_GT(source.width, 0) << "SsrSource::width 未设置";
    CHECK_GT(source.height, 0) << "SsrSource::height 未设置";

    CHECK_GT(params.near_plane, 0.0f) << "SsrParams::near_plane 未设置";
    CHECK_GT(params.far_plane, params.near_plane) << "SsrParams::far_plane 必须 > near_plane";
    CHECK_GT(params.tan_half_fov_y, 0.0f) << "SsrParams::tan_half_fov_y 未设置";
    CHECK_GT(params.aspect, 0.0f) << "SsrParams::aspect 未设置";
    CHECK_GT(params.thickness_pixels, 0.0f) << "SsrParams::thickness_pixels 未设置";
    CHECK_GT(params.min_thickness_m, 0.0f) << "SsrParams::min_thickness_m 未设置";
    CHECK_GT(params.max_distance_m, 0.0f) << "SsrParams::max_distance_m 未设置";
    CHECK_GT(params.max_ray_pixels, 0) << "SsrParams::max_ray_pixels 未设置";
    CHECK_GE(params.roughness_cutoff, 0.0f);
    CHECK_LE(params.roughness_cutoff, 1.0f);
    CHECK_GT(params.slab_min_thickness, 0.0f) << "SsrParams::slab_min_thickness 未设置";
    CHECK_GT(params.slab_gate_rel, 0.0f) << "SsrParams::slab_gate_rel 未设置";
    CHECK_GE(params.slab_gate_cos, 0.0f);
    CHECK_LE(params.slab_gate_cos, 1.0f);
    CHECK(params.fade_budget_pixels >= 0.0f);
    CHECK(params.fade_edge_pixels >= 0.0f);
    CHECK(params.fade_hit_edge_pixels >= 0.0f);
    CHECK_GE(v2.max_level, 0) << "SsrV2Params::max_level 必须 ≥ 0";
    CHECK_GT(v2.max_iterations, 0) << "SsrV2Params::max_iterations 必须 > 0";
    CHECK_GE(v2.budget_denoise_px, 0) << "SsrV2Params::budget_denoise_px 必须 ≥ 0";

    // 六张纹理必须与 width×height 一致（与 V1 同样的契约）。
    {
        const struct {
            unsigned int tex;
            const char* name;
        } inputs[6] = {
            {source.color_tex, "source.color_tex"},
            {source.depth_tex, "source.depth_tex"},
            {source.normal_tex, "source.normal_tex"},
            {query.depth_tex, "query.depth_tex"},
            {query.normal_tex, "query.normal_tex"},
            {query.rough_tex, "query.rough_tex"},
        };
        for (int i = 0; i < 6; ++i) {
            const TexSize sz = QueryTexSize(inputs[i].tex);
            CHECK_EQ(sz.width, source.width) << inputs[i].name << " 宽度与 Source 不一致";
            CHECK_EQ(sz.height, source.height) << inputs[i].name << " 高度与 Source 不一致";
        }
    }

    // 厚度系数：与 V1 同一份算式（ssr_math.h::DeriveParams 的 thickness_coefficient）。
    const ssr::DerivedParams derived =
        ssr::DeriveParams(1, params.max_ray_pixels, params.thickness_pixels,
                          params.tan_half_fov_y, source.height);

    // ── ① 输入准备（scale=1：全分辨率直通，只做窗口深度 → w 与副本）──
    SsrDownsample::Inputs si;
    si.color_tex = source.color_tex;
    si.depth_tex = source.depth_tex;
    si.normal_tex = source.normal_tex;
    si.full_w = source.width;
    si.full_h = source.height;
    si.scale = 1;
    si.near_plane = params.near_plane;
    si.far_plane = params.far_plane;
    ds_source_.Run(si);

    SsrDownsample::Inputs qi;
    qi.depth_tex = query.depth_tex;
    qi.normal_tex = query.normal_tex;
    qi.rough_tex = query.rough_tex;
    qi.full_w = source.width;
    qi.full_h = source.height;
    qi.scale = 1;
    qi.near_plane = params.near_plane;
    qi.far_plane = params.far_plane;
    ds_query_.Run(qi);

    // ── ② 同面并集柱体（全分辨率；判据三源之一）──
    SsrSlabBack::Inputs bi;
    bi.w_tex = ds_source_.w_tex();
    bi.normal_tex = ds_source_.normal_tex();
    bi.width = source.width;
    bi.height = source.height;
    bi.min_thickness_rel = params.slab_min_thickness;
    bi.gate_rel = params.slab_gate_rel;
    bi.gate_cos = params.slab_gate_cos;
    bi.aspect = params.aspect;
    bi.tan_half_fov_y = params.tan_half_fov_y;
    const unsigned int slab_tex = slab_back_.Run(bi);

    // ── 保存调用方 GL 状态（返回前原样恢复）──
    GLint prev_fbo = 0;
    GLint prev_viewport[4] = {0, 0, 0, 0};
    GLint prev_active = 0;
    GLint prev_blend = 0;
    GLint prev_depth = 0;
    GLint prev_cull = 0;
    GLint prev_scissor = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_VIEWPORT, prev_viewport);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    prev_blend = glIsEnabled(GL_BLEND);
    prev_depth = glIsEnabled(GL_DEPTH_TEST);
    prev_cull = glIsEnabled(GL_CULL_FACE);
    prev_scissor = glIsEnabled(GL_SCISSOR_TEST);
    GLint prev_bind[kTexUnitCount];
    for (int u = 0; u < kTexUnitCount; ++u) {
        glActiveTexture(GL_TEXTURE0 + u);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind[u]);
    }
    GLint prev_program = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_program);

    EnsureTargets(source.width, source.height);

    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);

    auto set1i = [&](unsigned int prog, const char* name, int v) {
        const int loc = shader_mgr_->GetUniform(prog, name);
        if (loc >= 0) {
            glUniform1i(loc, v);
        }
    };
    auto set1f = [&](unsigned int prog, const char* name, float v) {
        const int loc = shader_mgr_->GetUniform(prog, name);
        if (loc >= 0) {
            glUniform1f(loc, v);
        }
    };
    auto set2f = [&](unsigned int prog, const char* name, float x, float y) {
        const int loc = shader_mgr_->GetUniform(prog, name);
        if (loc >= 0) {
            glUniform2f(loc, x, y);
        }
    };
    auto set2i = [&](unsigned int prog, const char* name, int x, int y) {
        const int loc = shader_mgr_->GetUniform(prog, name);
        if (loc >= 0) {
            glUniform2i(loc, x, y);
        }
    };

    // ── ③ 建 Hi-Z ──
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_build_);
    // level 0：seed（front = w_cell，back = min(三源)）
    glViewport(0, 0, hiz_w_[0], hiz_h_[0]);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, hiz_tex_[0], 0);
    glUseProgram(prog_seed_);
    set1f(prog_seed_, "uThicknessC", derived.thickness_coefficient);
    set1f(prog_seed_, "uMinThickness", params.min_thickness_m);
    glActiveTexture(GL_TEXTURE0 + 0);
    glBindTexture(GL_TEXTURE_2D, ds_source_.w_tex());
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, slab_tex);
    set1i(prog_seed_, "uW", 0);
    set1i(prog_seed_, "uSlabBack", 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // level 1..：2×2 聚合
    glUseProgram(prog_down_);
    for (int lvl = 1; lvl < hiz_levels_; ++lvl) {
        glViewport(0, 0, hiz_w_[lvl], hiz_h_[lvl]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                               hiz_tex_[lvl], 0);
        set2i(prog_down_, "uPrevDim", hiz_w_[lvl - 1], hiz_h_[lvl - 1]);
        glActiveTexture(GL_TEXTURE0 + 0);
        glBindTexture(GL_TEXTURE_2D, hiz_tex_[lvl - 1]);
        set1i(prog_down_, "uHiZPrev", 0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    // ── ④ trace + resolve（全分辨率，每像素一条射线）──
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_trace_);
    glViewport(0, 0, source.width, source.height);
    glUseProgram(prog_trace_);
    // 公共块（V1 的 kSsrCommonGlsl）需要的 uniforms
    set2f(prog_trace_, "uRes", static_cast<float>(source.width),
          static_cast<float>(source.height));
    set1f(prog_trace_, "uNear", params.near_plane);
    set1f(prog_trace_, "uFar", params.far_plane);
    set1f(prog_trace_, "uTanHalf", params.tan_half_fov_y);
    set1f(prog_trace_, "uAspect", params.aspect);
    set1f(prog_trace_, "uMaxDistance", params.max_distance_m);
    set1f(prog_trace_, "uThicknessC", derived.thickness_coefficient);
    set1f(prog_trace_, "uInvTanHalf", 1.0f / std::max(params.tan_half_fov_y, 1.0e-6f));
    set1f(prog_trace_, "uMinThickness", params.min_thickness_m);
    set1f(prog_trace_, "uSentinel", ssr::kNoHit);
    set1i(prog_trace_, "uTile", 1);
    set1f(prog_trace_, "uSlabPixels", static_cast<float>(params.max_ray_pixels));
    set1i(prog_trace_, "uStepsPerLane", 1);
    set1f(prog_trace_, "uMaxRayPixels", static_cast<float>(params.max_ray_pixels));
    set1f(prog_trace_, "uRoughnessCutoff", params.roughness_cutoff);
    // V2 自己声明的 uniforms
    const float gf0 = std::min(std::max(params.grazing_fade_start, 0.0f), 64.0f);
    const float gf1 = std::min(std::max(params.grazing_fade_end, 0.0f), 64.0f);
    set1f(prog_trace_, "uGrazingFadeStart", gf0);
    set1f(prog_trace_, "uGrazingFadeEnd", gf1);
    // s_span 预算淡出不用（Danis 2026-12-17 定）；预算衰减由 trace 里的迭代次数淡出窗口承担；
    // 这里只保留贴边与掠射。
    set1f(prog_trace_, "uFadeBudget", 0.0f);
    set1f(prog_trace_, "uFadeEdge", params.fade_edge_pixels);
    set1f(prog_trace_, "uFadeHitEdge", params.fade_hit_edge_pixels);
    const int max_level =
        std::min(v2.max_level, std::max(hiz_levels_ - 1, 0));   // 屏幕小的时候自然钳制
    set1i(prog_trace_, "uMaxLevel", max_level);
    set1i(prog_trace_, "uMaxIterations", v2.max_iterations);

    glActiveTexture(GL_TEXTURE0 + kTexUnitSrcW);
    glBindTexture(GL_TEXTURE_2D, ds_source_.w_tex());
    glActiveTexture(GL_TEXTURE0 + kTexUnitQueryW);
    glBindTexture(GL_TEXTURE_2D, ds_query_.w_tex());
    glActiveTexture(GL_TEXTURE0 + kTexUnitSrcNormal);
    glBindTexture(GL_TEXTURE_2D, ds_source_.normal_tex());
    glActiveTexture(GL_TEXTURE0 + kTexUnitQueryNormal);
    glBindTexture(GL_TEXTURE_2D, ds_query_.normal_tex());
    glActiveTexture(GL_TEXTURE0 + kTexUnitQueryRough);
    glBindTexture(GL_TEXTURE_2D, ds_query_.rough_tex());
    glActiveTexture(GL_TEXTURE0 + kTexUnitSlab);
    glBindTexture(GL_TEXTURE_2D, slab_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitColor);
    glBindTexture(GL_TEXTURE_2D, ds_source_.color_tex());
    set1i(prog_trace_, "uSrcW", kTexUnitSrcW);
    set1i(prog_trace_, "uQueryW", kTexUnitQueryW);
    set1i(prog_trace_, "uSrcNormal", kTexUnitSrcNormal);
    set1i(prog_trace_, "uQueryNormal", kTexUnitQueryNormal);
    set1i(prog_trace_, "uQueryRough", kTexUnitQueryRough);
    set1i(prog_trace_, "uSlabBack", kTexUnitSlab);
    set1i(prog_trace_, "uColor", kTexUnitColor);

    // Hi-Z 各层：uHiZ0..uHiZ12 → unit（未建出来的层指向 level 0 作兜底；不会被采到）。
    const unsigned int hiz_fallback = hiz_tex_[0];
    for (int lvl = 0; lvl < kSsrV2MaxHiZLevels; ++lvl) {
        const int unit = kTexUnitHiZBase + lvl;
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(GL_TEXTURE_2D, (lvl < hiz_levels_) ? hiz_tex_[lvl] : hiz_fallback);
        const std::string name = "uHiZ" + std::to_string(lvl);
        set1i(prog_trace_, name.c_str(), unit);
    }

    glDrawArrays(GL_TRIANGLES, 0, 3);

    // ── ④b 预算耗尽附近的门控 à-trous 小波遮丑（budget_denoise_px > 0 才跑）──
    // ① gate0：1/8 粗 map，每个 8×8 块里有没有 type=4（Exhausted）
    // ② gate1：粗 map 按 halo=ceil(radius_px/8) 膨胀（"附近"）
    // ③ 全分辨率门控 à-trous 2 趟（step 1/2）：gate=0 像素直接复制（1 fetch），
    //    gate=1 才跑 5×5 B3 小波（同 V1 遮丑③）。输出 denoise_tex_[1] 作为 traced 反射。
    const bool denoise_on = v2.budget_denoise_px > 0;
    unsigned int post_refl_tex = reflection_tex_;
    if (denoise_on) {
        const int halo = std::max(1, (v2.budget_denoise_px + kBudgetGateTile - 1) / kBudgetGateTile);
        // ① gate0
        glBindFramebuffer(GL_FRAMEBUFFER, gate_fbo_);
        glViewport(0, 0, gate_w_, gate_h_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                               gate_tex_[0], 0);
        glUseProgram(prog_gate_);
        set2i(prog_gate_, "uFineRes", source.width, source.height);
        glActiveTexture(GL_TEXTURE0 + kTexUnitPostAux);
        glBindTexture(GL_TEXTURE_2D, type_tex_);
        set1i(prog_gate_, "uType", kTexUnitPostAux);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        // ② gate1 = dilate(gate0, halo)
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                               gate_tex_[1], 0);
        glUseProgram(prog_gate_dilate_);
        set2i(prog_gate_dilate_, "uPrevDim", gate_w_, gate_h_);
        set1i(prog_gate_dilate_, "uHalo", halo);
        glActiveTexture(GL_TEXTURE0 + kTexUnitPostSrc);
        glBindTexture(GL_TEXTURE_2D, gate_tex_[0]);
        set1i(prog_gate_dilate_, "uGatePrev", kTexUnitPostSrc);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        // ③ 门控 à-trous（2 趟；ping-pong reflection → denoise[0] → denoise[1]）
        glBindFramebuffer(GL_FRAMEBUFFER, denoise_fbo_);
        glViewport(0, 0, source.width, source.height);
        glUseProgram(prog_budget_atrous_);
        set2f(prog_budget_atrous_, "uRes", static_cast<float>(source.width),
              static_cast<float>(source.height));
        set1f(prog_budget_atrous_, "uGuideDepthTol", 0.15f);
        set1f(prog_budget_atrous_, "uGuideCosMin", 0.85f);
        set1i(prog_budget_atrous_, "uGateTile", kBudgetGateTile);
        set1i(prog_budget_atrous_, "uQueryW", kTexUnitQueryW);
        set1i(prog_budget_atrous_, "uQueryNormal", kTexUnitQueryNormal);
        glActiveTexture(GL_TEXTURE0 + kTexUnitPostAux);
        glBindTexture(GL_TEXTURE_2D, gate_tex_[1]);
        set1i(prog_budget_atrous_, "uGate", kTexUnitPostAux);
        unsigned int src_tex = reflection_tex_;
        for (int it = 0; it < kBudgetAtrousIters; ++it) {
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                                   denoise_tex_[it], 0);
            glActiveTexture(GL_TEXTURE0 + kTexUnitPostSrc);
            glBindTexture(GL_TEXTURE_2D, src_tex);
            set1i(prog_budget_atrous_, "uSrc", kTexUnitPostSrc);
            set1i(prog_budget_atrous_, "uStep", 1 << it);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            src_tex = denoise_tex_[it];
        }
        post_refl_tex = src_tex;
    }

    // ── ⑤ 恢复调用方状态 ──
    glUseProgram(static_cast<GLuint>(prev_program));
    for (int u = 0; u < kTexUnitCount; ++u) {
        glActiveTexture(GL_TEXTURE0 + u);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind[u]));
    }
    glActiveTexture(static_cast<GLenum>(prev_active));
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
    glViewport(prev_viewport[0], prev_viewport[1], prev_viewport[2], prev_viewport[3]);
    if (prev_blend != 0) {
        glEnable(GL_BLEND);
    }
    if (prev_depth != 0) {
        glEnable(GL_DEPTH_TEST);
    }
    if (prev_cull != 0) {
        glEnable(GL_CULL_FACE);
    }
    if (prev_scissor != 0) {
        glEnable(GL_SCISSOR_TEST);
    }

    // ── 遮丑三件套（可选；默认关）：复用 V1 的 SsrFilter（补洞 → 离群 → à-trous）。
    //    跑在 V2 的 SSR 分辨率（= 全分辨率）。三件套全关时不跑。
    const unsigned int traced_refl_tex = post_refl_tex;
    unsigned int final_refl_tex = traced_refl_tex;
    const bool any_filter_real =
        params.filter_hole_fill || params.filter_outlier_clamp || params.filter_atrous;
    if (any_filter_real) {
        SsrFilterGuides fg;
        fg.down_w_tex = ds_query_.w_tex();
        fg.down_normal_tex = ds_query_.normal_tex();
        SsrFilterConfig fc;
        fc.hole_fill = params.filter_hole_fill;
        fc.outlier_clamp = params.filter_outlier_clamp;
        fc.atrous = params.filter_atrous;
        fc.clamp_sigma = params.filter_clamp_sigma;
        fc.atrous_iterations = params.filter_atrous_iterations;
        filter_.Run(traced_refl_tex, type_tex_, source.width, source.height, fg, fc);
        final_refl_tex = filter_.mip_tex();   // level 0 = 过滤后的全分辨率结果
    }

    // ── 结果（全分辨率；raw_tex 指向同一张，仅调试档 4 消费）──
    result_.reflection_tex = final_refl_tex;
    result_.backface_tex = backface_tex_;
    result_.hit_dist_tex = hit_dist_tex_;
    result_.raw_tex = traced_refl_tex;
    result_.hint_debug_tex = 0;
    result_.width = source.width;
    result_.height = source.height;
    result_.ssr_width = source.width;
    result_.ssr_height = source.height;
    return result_;
}

}  // namespace jpov
