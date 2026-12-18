// JPOV SSR V3 实现（纯 DDA 工程加速，全分辨率）。设计与契约见 ssr_v3_renderer.h 顶部。
//
// 一趟五步（全部是"绑定 + draw"，Render 热路径零分配）：
//   ① w 准备（源 + 查询）：窗口深度 → w = 1/z_view，写 R16F
//   ② SsrSlabBack：同面并集柱体 back（复用 V1，读 R16F w）
//   ③ trace：每像素一条射线，纯 DDA march + resolve
//   ④ SsrFilter：遮丑三件套（可选）+ 覆盖率加权 mip 链
//   ⑤ glossy：按 roughness 采 mip 链 → 全分辨率反射图（RGBA32F）

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/ssr_v3/ssr_v3_renderer.h"

#include <algorithm>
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

#include <glog/logging.h>

#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/ssr/ssr_math.h"
#include "tools/jpov/src/ssr/ssr_shader.h"
#include "tools/jpov/src/ssr_v3/ssr_v3_shader.h"

namespace jpov {
namespace {

// trace 的纹理单元（自 unit 0 起；不同 program 之间不混用编号）。
constexpr int kTexUnitSrcW = 0;
constexpr int kTexUnitQueryW = 1;
constexpr int kTexUnitSrcNormal = 2;
constexpr int kTexUnitQueryNormal = 3;
constexpr int kTexUnitQueryRough = 4;
constexpr int kTexUnitSlab = 5;
constexpr int kTexUnitColor = 6;
constexpr int kTexUnitCount = 7;

// w-prep 的纹理单元。
constexpr int kTexUnitWpSrcDepth = 0;
constexpr int kTexUnitWpQueryDepth = 1;
constexpr int kTexUnitWpCount = 2;

// glossy 的纹理单元。
constexpr int kTexUnitGlMip = 0;
constexpr int kTexUnitGlRough = 1;
constexpr int kTexUnitGlCount = 2;

void MakeTexture(unsigned int* tex, int w, int h, GLint internal_format, GLenum format,
                 GLenum type) {
    glGenTextures(1, tex);
    glBindTexture(GL_TEXTURE_2D, *tex);
    glTexImage2D(GL_TEXTURE_2D, 0, internal_format, w, h, 0, format, type, nullptr);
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

}  // namespace

SsrV3Renderer::SsrV3Renderer() = default;
SsrV3Renderer::~SsrV3Renderer() { Finalize(); }

void SsrV3Renderer::Init(ShaderManager* shader_mgr) {
    CHECK(shader_mgr != nullptr) << "SsrV3Renderer::Init 需要非空 ShaderManager";
    if (initialized_) {
        Finalize();
    }
    shader_mgr_ = shader_mgr;

    slab_back_.Init(shader_mgr_);
    filter_.Init(shader_mgr_);

    // 三份 FS 都是「版本头 + 各自主体」；trace 复用 V1 的公共块（射线反构/判据只此一份）。
    const std::string w_src = std::string(kSsrGlslVersion) + kSsrV3WPrepFs;
    const std::string trace_src = std::string(kSsrGlslVersion) + kSsrCommonGlsl + kSsrV3TraceFs;
    const std::string glossy_src = std::string(kSsrGlslVersion) + kSsrV3GlossyFs;
    prog_w_ = shader_mgr_->GetOrCreate("ssr_v3_w", {kSsrFullscreenVs, w_src.c_str(), {}});
    prog_trace_ =
        shader_mgr_->GetOrCreate("ssr_v3_trace", {kSsrFullscreenVs, trace_src.c_str(), {}});
    prog_glossy_ =
        shader_mgr_->GetOrCreate("ssr_v3_glossy", {kSsrFullscreenVs, glossy_src.c_str(), {}});

    initialized_ = true;
}

void SsrV3Renderer::Finalize() {
    if (!initialized_) {
        return;
    }
    DestroyTargets();
    filter_.Finalize();
    slab_back_.Finalize();
    prog_w_ = 0;        // program 归 ShaderManager（按名缓存），这里只清 id
    prog_trace_ = 0;
    prog_glossy_ = 0;
    result_ = SsrChainResult{};
    shader_mgr_ = nullptr;
    initialized_ = false;
}

void SsrV3Renderer::DestroyTargets() {
    for (unsigned int* t : {&src_w_tex_, &query_w_tex_, &radiance_tex_, &type_tex_,
                            &backface_tex_, &hit_dist_tex_, &reflection_tex_}) {
        if (*t != 0) {
            glDeleteTextures(1, t);
            *t = 0;
        }
    }
    if (fbo_w_ != 0) {
        glDeleteFramebuffers(1, &fbo_w_);
        fbo_w_ = 0;
    }
    if (fbo_trace_ != 0) {
        glDeleteFramebuffers(1, &fbo_trace_);
        fbo_trace_ = 0;
    }
    if (fbo_glossy_ != 0) {
        glDeleteFramebuffers(1, &fbo_glossy_);
        fbo_glossy_ = 0;
    }
    width_ = 0;
    height_ = 0;
}

void SsrV3Renderer::EnsureTargets(int w, int h) {
    if (w == width_ && h == height_ && fbo_trace_ != 0) {
        return;
    }
    DestroyTargets();
    width_ = w;
    height_ = h;

    GLint prev_fbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);

    // ── w-prep：R16F w（源 + 查询，一趟 MRT）──
    MakeTexture(&src_w_tex_, w, h, GL_R16F, GL_RED, GL_HALF_FLOAT);
    MakeTexture(&query_w_tex_, w, h, GL_R16F, GL_RED, GL_HALF_FLOAT);
    glGenFramebuffers(1, &fbo_w_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_w_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, src_w_tex_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, query_w_tex_, 0);
    const GLenum w_bufs[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glDrawBuffers(2, w_bufs);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE))
        << "SSR V3 w-prep FBO 不完整（" << w << "×" << h << "，R16F）";

    // ── trace 输出（全分辨率）──
    MakeTexture(&radiance_tex_, w, h, GL_RGBA16F, GL_RGBA, GL_FLOAT);
    MakeTexture(&type_tex_, w, h, GL_R8UI, GL_RED_INTEGER, GL_UNSIGNED_BYTE);
    MakeTexture(&backface_tex_, w, h, GL_R8UI, GL_RED_INTEGER, GL_UNSIGNED_BYTE);
    MakeTexture(&hit_dist_tex_, w, h, GL_R32F, GL_RED, GL_FLOAT);
    glGenFramebuffers(1, &fbo_trace_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_trace_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, radiance_tex_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, type_tex_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, backface_tex_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT3, GL_TEXTURE_2D, hit_dist_tex_, 0);
    const GLenum trace_bufs[4] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1,
                                  GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3};
    glDrawBuffers(4, trace_bufs);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE))
        << "SSR V3 trace FBO 不完整（" << w << "×" << h << "）";

    // ── 最终反射图（RGBA32F，与 V1 升采样输出同格式）──
    MakeTexture(&reflection_tex_, w, h, GL_RGBA32F, GL_RGBA, GL_FLOAT);
    glGenFramebuffers(1, &fbo_glossy_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_glossy_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, reflection_tex_,
                           0);
    const GLenum glossy_buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &glossy_buf);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE))
        << "SSR V3 glossy FBO 不完整（" << w << "×" << h << "）";

    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
}

const SsrChainResult& SsrV3Renderer::Render(const SsrSource& source, const SsrQuery& query,
                                            const SsrParams& params) {
    // ── Pre-condition（与 V1 同一套口径，不静默退化）──
    CHECK(initialized_) << "SsrV3Renderer::Render 前必须先 Init";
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
    CHECK_GT(params.filter_clamp_sigma, 0.0f);
    CHECK_GE(params.filter_atrous_iterations, 1);
    CHECK_LE(params.filter_atrous_iterations, 3);
    CHECK_GE(params.roughness_to_lod, 0.0f);

    // 六张纹理必须与 width×height 一致（屏幕参数化只在同一张网格上成立）。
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

    // 反馈环（契约：不改输入、不读自身输出）。
    CHECK(source.color_tex != reflection_tex_ && source.depth_tex != reflection_tex_ &&
              source.normal_tex != reflection_tex_ && query.depth_tex != reflection_tex_ &&
              query.normal_tex != reflection_tex_ && query.rough_tex != reflection_tex_)
        << "输入纹理是本装置上一帧的输出（反馈环）";

    // 厚度系数：与 V1 同一份算式（ssr_math.h::DeriveParams；tile=1 只影响 lane 数，不影响 c）。
    const ssr::DerivedParams derived =
        ssr::DeriveParams(1, params.max_ray_pixels, params.thickness_pixels,
                          params.tan_half_fov_y, source.height);
    const int max_steps = static_cast<int>(std::ceil(1.41421356f * params.max_ray_pixels)) + 3;

    // ── 保存调用方 GL 状态（返回前原样恢复）──
    GLint prev_fbo = 0;
    GLint prev_viewport[4] = {0, 0, 0, 0};
    GLint prev_active = 0;
    GLint prev_program = 0;
    GLint prev_blend = 0;
    GLint prev_depth = 0;
    GLint prev_cull = 0;
    GLint prev_scissor = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_VIEWPORT, prev_viewport);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_program);
    prev_blend = glIsEnabled(GL_BLEND);
    prev_depth = glIsEnabled(GL_DEPTH_TEST);
    prev_cull = glIsEnabled(GL_CULL_FACE);
    prev_scissor = glIsEnabled(GL_SCISSOR_TEST);
    GLint prev_bind[kTexUnitCount] = {0, 0, 0, 0, 0, 0, 0};
    for (int u = 0; u < kTexUnitCount; ++u) {
        glActiveTexture(GL_TEXTURE0 + u);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind[u]);
    }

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

    // ── ① w-prep（源 + 查询，一趟 MRT）──
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_w_);
    glViewport(0, 0, source.width, source.height);
    glUseProgram(prog_w_);
    glActiveTexture(GL_TEXTURE0 + kTexUnitWpSrcDepth);
    glBindTexture(GL_TEXTURE_2D, source.depth_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitWpQueryDepth);
    glBindTexture(GL_TEXTURE_2D, query.depth_tex);
    set1i(prog_w_, "uSrcDepth", kTexUnitWpSrcDepth);
    set1i(prog_w_, "uQueryDepth", kTexUnitWpQueryDepth);
    set1f(prog_w_, "uNear", params.near_plane);
    set1f(prog_w_, "uFar", params.far_plane);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // ── ② 同面并集柱体（全分辨率；判据三源之一）──
    SsrSlabBack::Inputs bi;
    bi.w_tex = src_w_tex_;
    bi.normal_tex = source.normal_tex;
    bi.width = source.width;
    bi.height = source.height;
    bi.min_thickness_rel = params.slab_min_thickness;
    bi.gate_rel = params.slab_gate_rel;
    bi.gate_cos = params.slab_gate_cos;
    bi.aspect = params.aspect;
    bi.tan_half_fov_y = params.tan_half_fov_y;
    const unsigned int slab_tex = slab_back_.Run(bi);

    // ── ③ trace（纯 DDA march + resolve）──
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_trace_);
    glViewport(0, 0, source.width, source.height);
    glUseProgram(prog_trace_);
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
    set1i(prog_trace_, "uMaxSteps", max_steps);
    set1f(prog_trace_, "uGrazingFadeStart",
          std::min(std::max(params.grazing_fade_start, 0.0f), 64.0f));
    set1f(prog_trace_, "uGrazingFadeEnd",
          std::min(std::max(params.grazing_fade_end, 0.0f), 64.0f));
    set1f(prog_trace_, "uFadeBudget", params.fade_budget_pixels);
    set1f(prog_trace_, "uFadeEdge", params.fade_edge_pixels);
    set1f(prog_trace_, "uFadeHitEdge", params.fade_hit_edge_pixels);
    glActiveTexture(GL_TEXTURE0 + kTexUnitSrcW);
    glBindTexture(GL_TEXTURE_2D, src_w_tex_);
    glActiveTexture(GL_TEXTURE0 + kTexUnitQueryW);
    glBindTexture(GL_TEXTURE_2D, query_w_tex_);
    glActiveTexture(GL_TEXTURE0 + kTexUnitSrcNormal);
    glBindTexture(GL_TEXTURE_2D, source.normal_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitQueryNormal);
    glBindTexture(GL_TEXTURE_2D, query.normal_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitQueryRough);
    glBindTexture(GL_TEXTURE_2D, query.rough_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitSlab);
    glBindTexture(GL_TEXTURE_2D, slab_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitColor);
    glBindTexture(GL_TEXTURE_2D, source.color_tex);
    set1i(prog_trace_, "uSrcW", kTexUnitSrcW);
    set1i(prog_trace_, "uQueryW", kTexUnitQueryW);
    set1i(prog_trace_, "uSrcNormal", kTexUnitSrcNormal);
    set1i(prog_trace_, "uQueryNormal", kTexUnitQueryNormal);
    set1i(prog_trace_, "uQueryRough", kTexUnitQueryRough);
    set1i(prog_trace_, "uSlabBack", kTexUnitSlab);
    set1i(prog_trace_, "uColor", kTexUnitColor);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // ── ④ 遮丑三件套 + 覆盖率加权 mip 链（复用 V1 的 SsrFilter）──
    SsrFilterGuides fg;
    fg.down_w_tex = query_w_tex_;
    fg.down_normal_tex = query.normal_tex;
    SsrFilterConfig fc;
    fc.hole_fill = params.filter_hole_fill;
    fc.outlier_clamp = params.filter_outlier_clamp;
    fc.atrous = params.filter_atrous;
    fc.clamp_sigma = params.filter_clamp_sigma;
    fc.atrous_iterations = params.filter_atrous_iterations;
    filter_.Run(radiance_tex_, type_tex_, source.width, source.height, fg, fc);

    // ── ⑤ glossy：roughness→LOD 采 mip 链 → 全分辨率反射图 ──
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_glossy_);
    glViewport(0, 0, source.width, source.height);
    glUseProgram(prog_glossy_);
    glActiveTexture(GL_TEXTURE0 + kTexUnitGlMip);
    glBindTexture(GL_TEXTURE_2D, filter_.mip_tex());
    glActiveTexture(GL_TEXTURE0 + kTexUnitGlRough);
    glBindTexture(GL_TEXTURE_2D, query.rough_tex);
    set1i(prog_glossy_, "uMip", kTexUnitGlMip);
    set1i(prog_glossy_, "uQueryRough", kTexUnitGlRough);
    set1f(prog_glossy_, "uMipMaxLod", static_cast<float>(filter_.level_count() - 1));
    set1f(prog_glossy_, "uRoughToLod", params.roughness_to_lod);
    set2f(prog_glossy_, "uInvRes", 1.0f / static_cast<float>(source.width),
          1.0f / static_cast<float>(source.height));
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // ── 恢复调用方 GL 状态 ──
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

    // ── 结果（全分辨率；backface / hit_dist 直接用 trace 的）──
    result_.reflection_tex = reflection_tex_;
    result_.backface_tex = backface_tex_;
    result_.hit_dist_tex = hit_dist_tex_;
    result_.raw_tex = radiance_tex_;
    result_.hint_debug_tex = 0;
    result_.width = source.width;
    result_.height = source.height;
    result_.ssr_width = source.width;
    result_.ssr_height = source.height;
    return result_;
}

}  // namespace jpov
