// JPOV SsrRenderer 实现（屏幕空间反射 v2）。设计见 docs/jpov_ssr_v2_design.md；
// 算法算式见 src/ssr/ssr_math.h；两趟 GLSL 见 src/ssr/ssr_shader.h。
//
// 两趟，没有第三趟：
//   ① march   —— 画 (W·T)×(H·T)，每 texel = 一个 lane，写本段最早命中格内的中点 s
//   ② resolve —— 画 W×H，T² 取 min → s → 命中格 → 取色 + A（调试时顺手写原因位）
//
// 资源全部在 Init / 尺寸变化时创建：**Render 里零分配**（热路径上只有绑定 + draw）。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/ssr/ssr_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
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

#include "tools/jpov/src/ssr/ssr_math.h"
#include "tools/jpov/src/ssr/ssr_shader.h"

namespace jpov {
namespace {

// 后处理 pass 自 unit 0 起绑自己的输入（见 texture_units.h 顶部约定）。
// ⚠️ 两趟的槽位**必须分开编号**：写成"march 的 depth=0、resolve 的 slice=0"会让 resolve 的
//    `glBindTexture(unit0, depth)` 把 slice 顶掉 ⇒ uSlice 采到深度值（≈0.95 < 哨兵）
//    ⇒ **每个像素都被判成命中**。这一条是 CPU/GPU 对拍当场抓出来的（2026-10-29）。
constexpr int kTexUnitMarchSrcW = 0;
constexpr int kTexUnitMarchQueryW = 1;
constexpr int kTexUnitMarchSrcNormal = 2;
constexpr int kTexUnitMarchQueryNormal = 3;
constexpr int kTexUnitMarchQueryRough = 4;
constexpr int kTexUnitMarchSlab = 5;
constexpr int kTexUnitResolveSlice = 0;
constexpr int kTexUnitResolveSrcW = 1;
constexpr int kTexUnitResolveQueryW = 2;
constexpr int kTexUnitResolveSrcNormal = 3;
constexpr int kTexUnitResolveQueryNormal = 4;
constexpr int kTexUnitResolveColor = 5;
constexpr int kTexUnitResolveRough = 6;
constexpr int kTexUnitSize = 7;

bool IsValidTile(int tile) {
    return tile == 1 || tile == 2 || tile == 4 || tile == 8;
}

void MakeTexture(unsigned int* tex, int w, int h, GLint internal_format, GLenum format,
                 GLenum type) {
    glGenTextures(1, tex);
    glBindTexture(GL_TEXTURE_2D, *tex);
    glTexImage2D(GL_TEXTURE_2D, 0, internal_format, w, h, 0, format, type, nullptr);
    // 全部 NEAREST：本模块只用 texelFetch（不插值），且 R32F 在 GL 3.3 下本来就不可线性过滤。
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}

// 查纹理尺寸。⚠️ 自己保存/恢复绑定：本模块不改调用方的任何 GL 状态
// （进 Render 之前绑着什么是调用方的事，这里顺手改了就是真 bug）。
// 一次绑定查宽高两个参数（下面 6 张纹理 ⇒ 6 次绑定，不是 12 次）。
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

SsrRenderer::SsrRenderer() = default;

SsrRenderer::~SsrRenderer() {
    Finalize();
}

void SsrRenderer::Init(ShaderManager* shader_mgr) {
    CHECK(shader_mgr != nullptr) << "SsrRenderer::Init 需要非空的 ShaderManager";
    if (initialized_) {
        Finalize();
    }
    shader_mgr_ = shader_mgr;

    // 纹理边长上限是**驱动属性**，不写死常量（见 ssr_renderer.h 的 kMaxSliceBytes 注释）。
    GLint max_tex = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_tex);
    CHECK_GT(max_tex, 0) << "GL_MAX_TEXTURE_SIZE 查询失败（GL context 未激活？）";
    max_texture_size_ = static_cast<int>(max_tex);

    // 三份 FS 都是「公共头 + 各自的 main」拼出来的（公共头只此一份，见 ssr_shader.h）。
    // resolve 有带/不带调试附件两个变体（SSR_DEBUG 宏）。
    // 拼装顺序：版本头 → 公共块 → 各自的 main。`#version` 必须在第一行，所以它单独一串。
    const std::string march_src = std::string(kSsrGlslVersion) + kSsrCommonGlsl + kSsrMarchFs;
    const std::string resolve_src = std::string(kSsrGlslVersion) + kSsrCommonGlsl + kSsrResolveFs;
    prog_march_ = shader_mgr_->GetOrCreate("ssr_march", {kSsrFullscreenVs, march_src.c_str(), {}});
    prog_resolve_ = shader_mgr_->GetOrCreate(
        "ssr_resolve", {kSsrFullscreenVs, resolve_src.c_str(), {}});
    prog_resolve_debug_ = shader_mgr_->GetOrCreate(
        "ssr_resolve_debug", {kSsrFullscreenVs, resolve_src.c_str(), {"SSR_DEBUG"}});

    initialized_ = true;
}

void SsrRenderer::Finalize() {
    DestroyTargets();
    // program 由 ShaderManager 统一释放（它按名字缓存，不归本类所有）。
    prog_march_ = 0;
    prog_resolve_ = 0;
    prog_resolve_debug_ = 0;
    shader_mgr_ = nullptr;
    initialized_ = false;
}

void SsrRenderer::DestroyTargets() {
    if (slice_fbo_ != 0) {
        glDeleteFramebuffers(1, &slice_fbo_);
        slice_fbo_ = 0;
    }
    if (slice_tex_ != 0) {
        glDeleteTextures(1, &slice_tex_);
        slice_tex_ = 0;
    }
    if (fbo_ != 0) {
        glDeleteFramebuffers(1, &fbo_);
        fbo_ = 0;
    }
    if (outputs_.radiance_tex != 0) {
        glDeleteTextures(1, &outputs_.radiance_tex);
        outputs_.radiance_tex = 0;
    }
    if (outputs_.type_tex != 0) {
        glDeleteTextures(1, &outputs_.type_tex);
        outputs_.type_tex = 0;
    }
    if (outputs_.hit_s_tex != 0) {
        glDeleteTextures(1, &outputs_.hit_s_tex);
        outputs_.hit_s_tex = 0;
    }
    if (outputs_.backface_tex != 0) {
        glDeleteTextures(1, &outputs_.backface_tex);
        outputs_.backface_tex = 0;
    }
    if (outputs_.hit_uv_tex != 0) {
        glDeleteTextures(1, &outputs_.hit_uv_tex);
        outputs_.hit_uv_tex = 0;
    }
    if (outputs_.hit_dist_tex != 0) {
        glDeleteTextures(1, &outputs_.hit_dist_tex);
        outputs_.hit_dist_tex = 0;
    }
    width_ = 0;
    height_ = 0;
    tile_ = 0;
    debug_ = false;
}

void SsrRenderer::EnsureTargets(int w, int h, int tile, bool debug) {
    if (w == width_ && h == height_ && tile == tile_ && debug == debug_ && fbo_ != 0) {
        return;
    }
    DestroyTargets();
    width_ = w;
    height_ = h;
    tile_ = tile;
    debug_ = debug;

    const int sw = w * tile;
    const int sh = h * tile;

    // ① march 目标：每 texel 一个 lane 的 s（R32F；**不能**用 R16F，s 可到几千像素，
    //    半精度在 2048 处步长已经 2 px，会跳格取错颜色）。
    MakeTexture(&slice_tex_, sw, sh, GL_R32F, GL_RED, GL_FLOAT);
    glGenFramebuffers(1, &slice_fbo_);
    GLint prev_fbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, slice_fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, slice_tex_, 0);
    const GLenum slice_buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &slice_buf);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE))
        << "SSR slice FBO 不完整（" << sw << "×" << sh << "，R32F）";

    // ② resolve 目标：radiance（rgb + ray_ratio）+ **总是**输出的类型图（+ 调试用的 hit_s）。
    MakeTexture(&outputs_.radiance_tex, w, h, GL_RGBA16F, GL_RGBA, GL_FLOAT);
    glGenFramebuffers(1, &fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           outputs_.radiance_tex, 0);
    // R8UI：一个纹素一个字节，正好装一个 SsrResult（枚举值 0..4）。
    MakeTexture(&outputs_.type_tex, w, h, GL_R8UI, GL_RED_INTEGER, GL_UNSIGNED_BYTE);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D,
                           outputs_.type_tex, 0);
    // R8UI：bit0 = 本次命中是背面命中（2026-11-13）。**总是**输出 —— 融合层用它决定
    // 背面像素该用 env 还是用这个颜色、要不要压暗（两个正交 flag，全在融合层）。
    // 放在 location 3：location 2 是 SSR_DEBUG 的 hit_s（调试档专用，可能不存在）。
    MakeTexture(&outputs_.backface_tex, w, h, GL_R8UI, GL_RED_INTEGER, GL_UNSIGNED_BYTE);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT3, GL_TEXTURE_2D,
                           outputs_.backface_tex, 0);
    // RG32F，**总是**输出：命中点 Q 的屏幕 uv（2026-12-01，SSR hint 细化用）。
    // 尺寸只有 SSR 分辨率（N=2 时 640×360×8B ≈ 1.8 MB），代价可以忽略。
    MakeTexture(&outputs_.hit_uv_tex, w, h, GL_RG32F, GL_RG, GL_FLOAT);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT4, GL_TEXTURE_2D,
                           outputs_.hit_uv_tex, 0);
    // R32F，**总是输出**：P→Q 世界距离（米；未命中 0）。水下衰减用。
    MakeTexture(&outputs_.hit_dist_tex, w, h, GL_R32F, GL_RED, GL_FLOAT);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT5, GL_TEXTURE_2D,
                           outputs_.hit_dist_tex, 0);
    std::vector<GLenum> bufs{GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    if (debug) {
        MakeTexture(&outputs_.hit_s_tex, w, h, GL_R32F, GL_RED, GL_FLOAT);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D,
                               outputs_.hit_s_tex, 0);
        bufs.push_back(GL_COLOR_ATTACHMENT2);
    } else {
        bufs.push_back(GL_NONE);   // 占位：attachment 2 在非调试档不存在
    }
    bufs.push_back(GL_COLOR_ATTACHMENT3);
    bufs.push_back(GL_COLOR_ATTACHMENT4);
    bufs.push_back(GL_COLOR_ATTACHMENT5);
    glDrawBuffers(static_cast<GLsizei>(bufs.size()), bufs.data());
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE))
        << "SSR 输出 FBO 不完整（" << w << "×" << h << "，debug=" << debug << "）";
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
}

const SsrOutputs& SsrRenderer::Render(const SsrInputs& in) {
    // ── Pre-condition（见头文件；不静默退化）──
    CHECK(initialized_) << "SsrRenderer::Render 前必须先 Init";
    CHECK_NE(in.color_tex, 0u) << "SsrInputs::color_tex 未设置";
    CHECK_NE(in.source_w_tex, 0u) << "SsrInputs::source_w_tex 未设置（w = 1/z）";
    // 2026-11-13 起柱体是命中判据的一部分（三源取最厚）⇒ back 纹理是**必需输入**，
    // 不再"可选"。缺了会采到未绑定纹理 → 结果不可预期，所以这里直接炸。
    CHECK_NE(in.slab_back_tex, 0u) << "SsrInputs::slab_back_tex 未设置（同面并集柱体）";
    CHECK_NE(in.source_normal_tex, 0u) << "SsrInputs::source_normal_tex 未设置";
    CHECK_NE(in.query_w_tex, 0u) << "SsrInputs::query_w_tex 未设置（射线起点）";
    CHECK_NE(in.query_normal_tex, 0u) << "SsrInputs::query_normal_tex 未设置（反射方向）";
    CHECK_NE(in.query_rough_tex, 0u) << "SsrInputs::query_rough_tex 未设置（逐像素 roughness）";
    CHECK_GT(in.width, 0) << "SsrInputs::width 未设置";
    CHECK_GT(in.height, 0) << "SsrInputs::height 未设置";
    CHECK_GT(in.near_plane, 0.0f) << "SsrInputs::near_plane 未设置";
    CHECK_GT(in.far_plane, in.near_plane) << "SsrInputs::far_plane 必须 > near_plane";
    CHECK_GT(in.tan_half_fov_y, 0.0f) << "SsrInputs::tan_half_fov_y 未设置";
    CHECK_GT(in.aspect, 0.0f) << "SsrInputs::aspect 未设置";
    CHECK_GT(in.thickness_pixels, 0.0f) << "SsrInputs::thickness_pixels 未设置";
    CHECK_GT(in.min_thickness_m, 0.0f) << "SsrInputs::min_thickness_m 未设置";
    CHECK_GT(in.max_distance_m, 0.0f) << "SsrInputs::max_distance_m 未设置";
    CHECK_GT(in.max_ray_pixels, 0) << "SsrInputs::max_ray_pixels 未设置";
    CHECK(IsValidTile(in.tile_size))
        << "SsrInputs::tile_size 必须是 1/2/4/8（tile 须为偶数且是 2 的幂，"
           "否则 2×2 quad 会跨 tile，隐式 LOD 出错），得到 " << in.tile_size;
    // 三个淡出带宽：允许 0（= 关闭），但负值/NaN 一律炸 —— NaN 会让淡出静默恒 0。
    CHECK(in.fade_budget_pixels >= 0.0f)
        << "SsrInputs::fade_budget_pixels 必须 ≥ 0（0 = 关闭），得到 " << in.fade_budget_pixels;
    CHECK(in.fade_edge_pixels >= 0.0f)
        << "SsrInputs::fade_edge_pixels 必须 ≥ 0（0 = 关闭），得到 " << in.fade_edge_pixels;
    CHECK(in.fade_hit_edge_pixels >= 0.0f)
        << "SsrInputs::fade_hit_edge_pixels 必须 ≥ 0（0 = 关闭），得到 "
        << in.fade_hit_edge_pixels;

    // 输入尺寸必须与声明的分辨率一致（不一致会静默采到别的像素）。
    {
        const TexSize c = QueryTexSize(in.color_tex);
        const TexSize sw = QueryTexSize(in.source_w_tex);
        const TexSize sn = QueryTexSize(in.source_normal_tex);
        const TexSize qw = QueryTexSize(in.query_w_tex);
        const TexSize qn = QueryTexSize(in.query_normal_tex);
        const TexSize qr = QueryTexSize(in.query_rough_tex);
        CHECK(c.width == in.width && c.height == in.height)
            << "SsrInputs::color_tex 实际 " << c.width << "×" << c.height << "，声明的 " << in.width
            << "×" << in.height;
        CHECK(sw.width == in.width && sw.height == in.height)
            << "SsrInputs::source_w_tex 尺寸与 width/height 不一致";
        CHECK(sn.width == in.width && sn.height == in.height)
            << "SsrInputs::source_normal_tex 尺寸与 width/height 不一致";
        // 查询纹理必须与源**同尺寸**：屏幕参数化（σ、w 对屏幕仿射）只有在同一张屏幕网格上
        // 才成立；尺寸不同会让射线落点与柱子坐标对不上（症状像"倒影整体平移"）。
        CHECK(qw.width == in.width && qw.height == in.height)
            << "SsrInputs::query_w_tex 尺寸与 width/height 不一致";
        CHECK(qn.width == in.width && qn.height == in.height)
            << "SsrInputs::query_normal_tex 尺寸与 width/height 不一致";
        CHECK(qr.width == in.width && qr.height == in.height)
            << "SsrInputs::query_rough_tex 尺寸与 width/height 不一致";
    }

    // 纹理边长 / 显存预算（动态，不写死）。
    const long long slice_texels =
        static_cast<long long>(in.width) * in.tile_size * in.height * in.tile_size;
    CHECK_LE(in.width * in.tile_size, max_texture_size_)
        << "width×tile = " << in.width * in.tile_size << " 超 GL_MAX_TEXTURE_SIZE "
        << max_texture_size_ << "（调小 tile 或分辨率）";
    CHECK_LE(in.height * in.tile_size, max_texture_size_)
        << "height×tile = " << in.height * in.tile_size << " 超 GL_MAX_TEXTURE_SIZE "
        << max_texture_size_ << "（调小 tile 或分辨率）";
    CHECK_LE(slice_texels * 4, kMaxSliceBytes)
        << "slice 缓冲 " << (slice_texels * 4) / (1024 * 1024) << " MB 超上限 "
        << kMaxSliceBytes / (1024 * 1024) << " MB（W·T×H·T 个 R32F）";

    // ⚠️ 这里**故意没有任何 LOG(WARNING)**（2026-10-29 Danis 定）：
    //   · 预算超过屏幕对角线、段长过短，都只影响性能、不改变画面 —— 不是错误。
    //   · 而 warning 没人看：真出问题时它只会和真正严重的输出混在一起。
    //   · 预算填多大都不会挂：段尾是 `end = min(start + L, ray.exit)`
    //     （裁剪后 ≤ 屏幕对角线），DDA 走到段尾就 return ⇒ 循环次数自限，
    //     与 uStepsPerLane 这个上限无关。见 test/ssr:ssr_gpu_test 的 HugeBudgetIsHarmless。
    //   · tile 与预算的搭配（tile² ≤ max_ray_pixels/4）写在 ssr_renderer.h 的字段注释里，
    //     要查的人会去查那里，而不是在运行时日志里捞。
    const ssr::DerivedParams derived =
        ssr::DeriveParams(in.tile_size, in.max_ray_pixels, in.thickness_pixels,
                          in.tan_half_fov_y, in.height);

    // 皮肤检查（契约 6）：不许把本模块自己的输出再喂回来。
    CHECK(in.color_tex != outputs_.radiance_tex && in.source_w_tex != outputs_.radiance_tex &&
              in.source_normal_tex != outputs_.radiance_tex &&
              in.query_w_tex != outputs_.radiance_tex &&
              in.query_normal_tex != outputs_.radiance_tex &&
              in.query_rough_tex != outputs_.radiance_tex)
        << "输入纹理是本模块自己的 radiance_tex（反馈环）";
    CHECK(in.color_tex != outputs_.hit_s_tex && in.source_w_tex != outputs_.hit_s_tex &&
              in.source_normal_tex != outputs_.hit_s_tex &&
              in.query_w_tex != outputs_.hit_s_tex &&
              in.query_normal_tex != outputs_.hit_s_tex &&
              in.query_rough_tex != outputs_.hit_s_tex &&
              in.color_tex != outputs_.hit_dist_tex &&
              in.source_w_tex != outputs_.hit_dist_tex &&
              in.source_normal_tex != outputs_.hit_dist_tex &&
              in.query_w_tex != outputs_.hit_dist_tex &&
              in.query_normal_tex != outputs_.hit_dist_tex &&
              in.query_rough_tex != outputs_.hit_dist_tex)
        << "输入纹理是本模块自己的输出（反馈环）";

    // ── 保存调用方的 GL 状态（返回前原样恢复）──
    // ⚠️ 必须在 EnsureTargets / 尺寸查询**之前**：它们会临时绑纹理与 FBO，
    //    先保存就会把"被临时绑过的值"当成调用方状态再恢复回去。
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
    GLint prev_bind[kTexUnitSize] = {0, 0, 0, 0, 0, 0};
    for (int u = 0; u < kTexUnitSize; ++u) {
        glActiveTexture(GL_TEXTURE0 + u);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind[u]);
    }
    GLint prev_program = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_program);

    EnsureTargets(in.width, in.height, in.tile_size, in.debug_reason);

    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);   // 调用方开着 scissor 会把全屏 pass 裁成一小块

    // ── ① march：(W·T)×(H·T)，每 texel 一个 lane ──
    glBindFramebuffer(GL_FRAMEBUFFER, slice_fbo_);
    glViewport(0, 0, in.width * in.tile_size, in.height * in.tile_size);
    glUseProgram(prog_march_);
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
    auto upload_common = [&](unsigned int prog) {
        set2f(prog, "uRes", static_cast<float>(in.width), static_cast<float>(in.height));
        set1f(prog, "uNear", in.near_plane);
        set1f(prog, "uFar", in.far_plane);
        set1f(prog, "uTanHalf", in.tan_half_fov_y);
        set1f(prog, "uAspect", in.aspect);
        set1f(prog, "uMaxDistance", in.max_distance_m);
        set1f(prog, "uThicknessC", derived.thickness_coefficient);
        // 预算量（2026-11-13）：内层热路径上的两处除法挪到宿主。
        set1f(prog, "uInvTanHalf", 1.0f / std::max(in.tan_half_fov_y, 1.0e-6f));
        set1f(prog, "uMinThickness", in.min_thickness_m);
        set1f(prog, "uSentinel", ssr::kNoHit);
        set1i(prog, "uTile", in.tile_size);
        set1f(prog, "uSlabPixels", derived.slab_pixels);
        set1i(prog, "uStepsPerLane", derived.steps_per_lane);
        set1f(prog, "uMaxRayPixels", static_cast<float>(in.max_ray_pixels));
        set1f(prog, "uRoughnessCutoff", in.roughness_cutoff);
    };
    upload_common(prog_march_);
    glActiveTexture(GL_TEXTURE0 + kTexUnitMarchSrcW);
    glBindTexture(GL_TEXTURE_2D, in.source_w_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitMarchQueryW);
    glBindTexture(GL_TEXTURE_2D, in.query_w_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitMarchSrcNormal);
    glBindTexture(GL_TEXTURE_2D, in.source_normal_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitMarchQueryNormal);
    glBindTexture(GL_TEXTURE_2D, in.query_normal_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitMarchQueryRough);
    glBindTexture(GL_TEXTURE_2D, in.query_rough_tex);
    // 同面并集柱体 back（2026-11-12）：总是由调用方准备好（2026-11-13 起是命中判据的一部分）。
    glActiveTexture(GL_TEXTURE0 + kTexUnitMarchSlab);
    glBindTexture(GL_TEXTURE_2D, in.slab_back_tex);
    set1i(prog_march_, "uSrcW", kTexUnitMarchSrcW);
    set1i(prog_march_, "uQueryW", kTexUnitMarchQueryW);
    set1i(prog_march_, "uSrcNormal", kTexUnitMarchSrcNormal);
    set1i(prog_march_, "uQueryNormal", kTexUnitMarchQueryNormal);
    set1i(prog_march_, "uQueryRough", kTexUnitMarchQueryRough);
    set1i(prog_march_, "uSlabBack", kTexUnitMarchSlab);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // ── ② resolve：W×H，T² 取 min → 命中格颜色 + A ──
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, in.width, in.height);
    const unsigned int prog_resolve = in.debug_reason ? prog_resolve_debug_ : prog_resolve_;
    glUseProgram(prog_resolve);
    upload_common(prog_resolve);
    glActiveTexture(GL_TEXTURE0 + kTexUnitResolveSlice);
    glBindTexture(GL_TEXTURE_2D, slice_tex_);
    glActiveTexture(GL_TEXTURE0 + kTexUnitResolveSrcW);
    glBindTexture(GL_TEXTURE_2D, in.source_w_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitResolveQueryW);
    glBindTexture(GL_TEXTURE_2D, in.query_w_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitResolveSrcNormal);
    glBindTexture(GL_TEXTURE_2D, in.source_normal_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitResolveQueryNormal);
    glBindTexture(GL_TEXTURE_2D, in.query_normal_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitResolveColor);
    glBindTexture(GL_TEXTURE_2D, in.color_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitResolveRough);
    glBindTexture(GL_TEXTURE_2D, in.query_rough_tex);
    set1i(prog_resolve, "uSlice", kTexUnitResolveSlice);
    set1i(prog_resolve, "uSrcW", kTexUnitResolveSrcW);
    set1i(prog_resolve, "uQueryW", kTexUnitResolveQueryW);
    set1i(prog_resolve, "uSrcNormal", kTexUnitResolveSrcNormal);
    set1i(prog_resolve, "uQueryNormal", kTexUnitResolveQueryNormal);
    set1i(prog_resolve, "uColor", kTexUnitResolveColor);
    set1i(prog_resolve, "uQueryRough", kTexUnitResolveRough);
    // 掠射淡出（2026-11-13）：只改 resolve 输出的 A，march 不受影响。
    // 钳位到 [0, 64]：end <= start 由着色器解释为"关闭"（面板把它拖到很大即可）。
    const float gf0 = std::min(std::max(in.grazing_fade_start, 0.0f), 64.0f);
    const float gf1 = std::min(std::max(in.grazing_fade_end, 0.0f), 64.0f);
    set1f(prog_resolve, "uGrazingFadeStart", gf0);
    set1f(prog_resolve, "uGrazingFadeEnd", gf1);
    // A 的三个淡出（2026-11-13）：只改 resolve 输出的 A。单位已经是 SSR 像素。
    set1f(prog_resolve, "uFadeBudget", in.fade_budget_pixels);
    set1f(prog_resolve, "uFadeEdge", in.fade_edge_pixels);
    set1f(prog_resolve, "uFadeHitEdge", in.fade_hit_edge_pixels);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // ── 恢复调用方的状态 ──
    glUseProgram(static_cast<GLuint>(prev_program));
    for (int u = 0; u < kTexUnitSize; ++u) {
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

    return outputs_;
}

}  // namespace jpov
