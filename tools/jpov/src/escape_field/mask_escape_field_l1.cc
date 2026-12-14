// JPOV MaskEscapeFieldL1 实现。算法与契约见 mask_escape_field_l1.h。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/escape_field/mask_escape_field_l1.h"

#include <GL/gl.h>
#include <GL/glext.h>

#ifdef _WIN32
#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include "third_party/gl_loader-mingw/gl_loader.h"
#endif

#include <glog/logging.h>

#ifdef _WIN32
// ⚠️ MinGW 的 <GL/gl.h> 会拉进 windows.h，而它把 `near` / `far` 定义成**空宏**（本项目已知坑）。
#undef near
#undef far
#endif

#include "tools/jpov/src/fog/fog_shader.h"   // kFogVs
#include "tools/jpov/src/shader_manager.h"

namespace jpov {

namespace {

// 「还没找到出口」。fp16 上限 65504 装不下 1e20，但 1e4 足够大：
// 有限值最大是 min(画面尺寸, 到屏外距离) = 几千像素，加 32 的跳距仍在 1e4 的同一数量级；
// 判定一律用 `>=`（1e4 + 32 在 fp16 里仍是 ≥ 1e4），所以「没找到出口」不会误判成有限值。
constexpr float kInf = 1.0e4f;

// 水平：left / right 同趟合并。首趟直接从 mask 播种（非 mask = 0，mask 内 = INF），
// 等价于「Pass 0 播种 + 跳距 1 的松弛」。oField = (left, right)。
constexpr const char* kFsHorizontal = R"glsl(
#version 330 core
layout(location = 0) out vec4 oField;

uniform sampler2D uSource;   // 首趟：mask（R16F 二值）；其余：上一趟的 (left, right)
uniform ivec2 uSize;
uniform int uJump;
uniform int uFirstPass;
uniform float uInf;

bool IsMask(ivec2 p) {
    if (p.x < 0 || p.y < 0 || p.x >= uSize.x || p.y >= uSize.y) {
        return false;   // 出屏 = 非 mask
    }
    return texelFetch(uSource, p, 0).r > 0.5;
}

// 上一趟该侧的读数。首趟从 mask 现算同一个播种值，两趟之后无差别。
float PrevSide(ivec2 p, int channel) {
    if (uFirstPass == 1) {
        return IsMask(p) ? uInf : 0.0;
    }
    return (channel == 0) ? texelFetch(uSource, p, 0).r : texelFetch(uSource, p, 0).g;
}

// step = -1（向左）或 +1（向右）。
float RelaxSide(ivec2 p, int channel, int step) {
    float known = PrevSide(p, channel);
    if (known < uInf) {
        return known;   // 有限值必为精确距离，early-out 安全
    }
    int bridge_x = p.x + step * uJump;
    if (bridge_x < 0) {
        return float(p.x + 1);           // 左侧出屏：屏外的 x = -1 是非 mask，距离 = x + 1
    }
    if (bridge_x >= uSize.x) {
        return float(uSize.x - p.x);     // 右侧出屏：屏外的 x = w 是非 mask，距离 = w - x
    }
    float bridge = PrevSide(ivec2(bridge_x, p.y), channel);
    return (bridge >= uInf) ? uInf : bridge + float(uJump);
}

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    oField = vec4(RelaxSide(p, 0, -1), RelaxSide(p, 1, +1), 0.0, 1.0);
}
)glsl";

// 竖扫：min-plus 松弛。首趟从水平场**全量**播种 lr = min(left, right)，
// 并叠加「竖直走出画面」两条真实路径（屏外 = 非 mask）；末趟收尾 clamp 到 cap。
// 只取 min、不 early-out：经上方/下方中继绕行的路径可能比当前值更短。
constexpr const char* kFsVertical = R"glsl(
#version 330 core
layout(location = 0) out vec4 oField;

uniform sampler2D uSource;   // 首趟：水平场（RG16F：r = left，g = right）；其余：上一趟的场
uniform ivec2 uSize;
uniform int uJump;
uniform int uFirstPass;
uniform float uInf;
uniform float uCap;
uniform int uFinalPass;

float PrevValue(ivec2 p) {
    if (uFirstPass == 1) {
        vec2 lr = texelFetch(uSource, p, 0).rg;
        float horizontal = min(lr.x, lr.y);
        float vertical = min(float(p.y + 1), float(uSize.y - p.y));
        return min(horizontal, vertical);
    }
    return texelFetch(uSource, p, 0).r;
}

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    float v = PrevValue(p);
    if (p.y - uJump >= 0) {
        v = min(v, PrevValue(ivec2(p.x, p.y - uJump)) + float(uJump));
    }
    if (p.y + uJump < uSize.y) {
        v = min(v, PrevValue(ivec2(p.x, p.y + uJump)) + float(uJump));
    }
    if (v >= uInf) {
        v = uInf;   // 归一化哨兵（+ 跳距后的值仍是"没找到出口"，别让它漂）
    }
    if (uFinalPass == 1) {
        v = min(v, uCap);
    }
    oField = vec4(v, 0.0, 0.0, 1.0);
}
)glsl";

}  // namespace

void MaskEscapeFieldL1::Init(ShaderManager* shader_mgr) {
    CHECK(shader_mgr != nullptr) << "MaskEscapeFieldL1::Init: shader_mgr 为空";
    CHECK(shader_mgr_ == nullptr) << "MaskEscapeFieldL1::Init 重复调用";
    shader_mgr_ = shader_mgr;
    horizontal_ = BuildProgram("escape_field_l1_horizontal", kFsHorizontal);
    vertical_ = BuildProgram("escape_field_l1_vertical", kFsVertical);
}

MaskEscapeFieldL1::Program MaskEscapeFieldL1::BuildProgram(const char* name,
                                                           const char* fragment_glsl) {
    Program prog;
    ShaderSource source;
    source.vertex = kFogVs;
    source.fragment = fragment_glsl;
    prog.program = shader_mgr_->GetOrCreate(name, source);
    prog.u_source = shader_mgr_->GetUniform(prog.program, "uSource");
    prog.u_size = shader_mgr_->GetUniform(prog.program, "uSize");
    prog.u_jump = shader_mgr_->GetUniform(prog.program, "uJump");
    prog.u_first_pass = shader_mgr_->GetUniform(prog.program, "uFirstPass");
    prog.u_inf = shader_mgr_->GetUniform(prog.program, "uInf");
    prog.u_cap = shader_mgr_->GetUniform(prog.program, "uCap");
    prog.u_final_pass = shader_mgr_->GetUniform(prog.program, "uFinalPass");
    return prog;
}

void MaskEscapeFieldL1::Finalize() {
    Destroy();
    shader_mgr_ = nullptr;
    horizontal_ = Program{};
    vertical_ = Program{};
}

void MaskEscapeFieldL1::CreateTexture(unsigned int* tex, unsigned int internal_format,
                                      unsigned int format, int w, int h) {
    // 只在单元 0 上建：Draw 只存档/恢复纹理单元 0..3（趟数固定，不需要更多），
    // 若在这里沿用调用方的 active 单元，active 在 4 以上时那个单元的绑定会被清成 0。
    glActiveTexture(GL_TEXTURE0);
    glGenTextures(1, tex);
    glBindTexture(GL_TEXTURE_2D, *tex);
    glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(internal_format), w, h, 0, format,
                 GL_FLOAT, nullptr);
    // NEAREST + CLAMP（出屏由着色器显式判界，wrap 模式只在驱动内部兜底）。
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void MaskEscapeFieldL1::CreateTarget(unsigned int* fbo, unsigned int tex) {
    glGenFramebuffers(1, fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    // draw buffers 是 **per-FBO** 状态：只在这里给自己的 FBO 设一次，
    // 调用方 FBO 的那份状态全程不被触碰 ⇒ 天然无需恢复。
    const GLenum buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &buf);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    CHECK_EQ(status, GL_FRAMEBUFFER_COMPLETE)
        << "MaskEscapeFieldL1 FBO incomplete, status=" << status;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void MaskEscapeFieldL1::Ensure(int w, int h) {
    if (fbo_[0] != 0 && w_ == w && h_ == h) {
        return;
    }
    CHECK_GT(w, 0) << "MaskEscapeFieldL1::Ensure: width 必须 > 0";
    CHECK_GT(h, 0) << "MaskEscapeFieldL1::Ensure: height 必须 > 0";
    // 哨兵 kInf 必须大于任何可能的有限值，否则「没找到出口」会被当成有限值传播。
    // 有限值的上界：到最近非 mask 的 L1 距离 ≤ ⌈w/2⌉ + ⌈h/2⌉（最坏在画面正中、四周都是
    // mask），松弛时最多再加一个跳距（≤ kCapMax）；fp16 在 2048 以上只是不再逐格精确，
    // 而那一档的值一律会被 clamp 到 cap（≤ 63，fp16 精确），不参与最终结果。
    const long long max_finite = (w + 1) / 2 + (h + 1) / 2 + kCapMax;
    CHECK_LT(max_finite, static_cast<long long>(kInf))
        << "MaskEscapeFieldL1::Ensure: 尺寸超出哨兵可分辨范围（有限值上界 " << max_finite << "）";
    {
        GLint max_tex = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_tex);
        CHECK_LE(w, max_tex) << "MaskEscapeFieldL1::Ensure: width 超过 GL_MAX_TEXTURE_SIZE";
        CHECK_LE(h, max_tex) << "MaskEscapeFieldL1::Ensure: height 超过 GL_MAX_TEXTURE_SIZE";
    }

    Destroy();
    // 先写尺寸再建纹理：w_/h_ 既是 CreateTexture 的入参，也是「资源已按这个尺寸建好」的
    // 标记（Ensure 的幂等判断与 uniform 都读它）。
    w_ = w;
    h_ = h;
    // 双缓冲：RG16F 一趟同时写 left / right；竖扫阶段只用 .r。
    for (int i = 0; i < 2; ++i) {
        CreateTexture(&tex_[i], GL_RG16F, GL_RG, w, h);
        CreateTarget(&fbo_[i], tex_[i]);
    }
    // 输出：只要标量（出口坐标明确不做 —— 路径长度 ≠ 直线距离，反算会变成上界）。
    CreateTexture(&tex_out_, GL_R16F, GL_RED, w, h);
    CreateTarget(&fbo_out_, tex_out_);
}

void MaskEscapeFieldL1::Destroy() {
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
    if (fbo_out_ != 0) {
        glDeleteFramebuffers(1, &fbo_out_);
        fbo_out_ = 0;
    }
    if (tex_out_ != 0) {
        glDeleteTextures(1, &tex_out_);
        tex_out_ = 0;
    }
    w_ = 0;
    h_ = 0;
}

void MaskEscapeFieldL1::RunPass(const Program& prog, unsigned int src_tex, unsigned int dst_fbo,
                                int jump, bool first_pass, bool final_pass, int cap) {
    // 双缓冲是本类唯一「错一次就悄悄错」的地方：同一趟读写同一张纹理是 UB。
    CHECK(!(dst_fbo == fbo_[0] && src_tex == tex_[0]) &&
          !(dst_fbo == fbo_[1] && src_tex == tex_[1]) &&
          !(dst_fbo == fbo_out_ && src_tex == tex_out_))
        << "MaskEscapeFieldL1::RunPass: 同一趟读写了同一张纹理";
    glBindFramebuffer(GL_FRAMEBUFFER, dst_fbo);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, src_tex);
    glUseProgram(prog.program);
    glUniform1i(prog.u_source, 0);
    glUniform2i(prog.u_size, w_, h_);
    glUniform1i(prog.u_jump, jump);
    glUniform1i(prog.u_first_pass, first_pass ? 1 : 0);
    glUniform1f(prog.u_inf, kInf);
    glUniform1f(prog.u_cap, static_cast<float>(cap));
    glUniform1i(prog.u_final_pass, final_pass ? 1 : 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

void MaskEscapeFieldL1::Draw(unsigned int mask_tex, int w, int h, int cap) {
    CHECK(shader_mgr_ != nullptr) << "MaskEscapeFieldL1::Draw: 未 Init";
    CHECK_NE(mask_tex, 0u) << "MaskEscapeFieldL1::Draw: mask_tex 为空";
    CHECK_GE(cap, 1) << "MaskEscapeFieldL1::Draw: cap 必须 ≥ 1";
    CHECK_LE(cap, kCapMax) << "MaskEscapeFieldL1::Draw: cap 必须 ≤ " << kCapMax
                           << "（6 + 6 趟的覆盖上限）";

    // ── 状态存档 ──
    // 必须在 Ensure **之前**：Ensure 首建时会绑 FBO / 纹理，先建后存会把那些绑定
    // 当成调用方的状态存下来（会把调用方的 FBO 和当前纹理单元静默清成 0）。
    GLint prev_fbo_draw = 0;
    GLint prev_fbo_read = 0;
    GLint prev_viewport[4] = {0, 0, 0, 0};
    GLint prev_program = 0;
    GLint prev_active = GL_TEXTURE0;
    GLint prev_tex[4] = {0, 0, 0, 0};
    GLboolean prev_color_mask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prev_fbo_draw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev_fbo_read);
    glGetIntegerv(GL_VIEWPORT, prev_viewport);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_program);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glGetBooleanv(GL_COLOR_WRITEMASK, prev_color_mask);
    for (int i = 0; i < 4; ++i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex[i]);
    }
    glActiveTexture(static_cast<GLenum>(prev_active));
    const GLboolean prev_blend = glIsEnabled(GL_BLEND);
    const GLboolean prev_depth = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean prev_cull = glIsEnabled(GL_CULL_FACE);
    const GLboolean prev_scissor = glIsEnabled(GL_SCISSOR_TEST);
    // Ensure 可能删掉旧纹理重新建（尺寸变化）：旧名字要单独记下来 ——
    // 既用于拒绝「拿自己的纹理当输入」，也用于恢复绑定时跳过刚被删掉的名字。
    const unsigned int prev_own_tex[3] = {tex_out_, tex_[0], tex_[1]};
    const bool rebuilds =
        (fbo_[0] == 0 || w_ != w || h_ != h);   // Ensure 是否真的会删旧建新

    Ensure(w, h);
    // 同一趟读写同一张纹理是 UB：拒绝把本类的纹理当输入（包括上一帧的输出）。
    CHECK(mask_tex != tex_out_ && mask_tex != tex_[0] && mask_tex != tex_[1] &&
          mask_tex != prev_own_tex[0] && mask_tex != prev_own_tex[1] &&
          mask_tex != prev_own_tex[2])
        << "MaskEscapeFieldL1::Draw: mask 不能是本类自己的场纹理";

    // 契约：mask 必须与 w × h 同尺寸。尺寸不符时 texelFetch 越界读成 0（= 非 mask），
    // 整幅场静默塌成 0，所以在这里当场拦下。
    {
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, mask_tex);
        GLint mask_w = 0;
        GLint mask_h = 0;
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &mask_w);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &mask_h);
        CHECK_EQ(mask_w, w) << "MaskEscapeFieldL1::Draw: mask 宽度与 w 不一致";
        CHECK_EQ(mask_h, h) << "MaskEscapeFieldL1::Draw: mask 高度与 h 不一致";
    }

    // ── 全屏趟的前置状态：无混合、不测深度、不剔除、不裁剪 ──
    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    // 每趟的目标取「当前源之外」的那一张，不按趟数奇偶推目标：改了趟数（尤其水平阶段
    // 的奇偶）也不会变成同一趟读写同一张纹理。RunPass 里有断言兜底。
    auto other_fbo = [this](unsigned int src_tex) {
        return (src_tex == tex_[0]) ? fbo_[1] : fbo_[0];
    };
    auto other_tex = [this](unsigned int dst_fbo) {
        return (dst_fbo == fbo_[0]) ? tex_[0] : tex_[1];
    };

    // ── 水平 6 趟：mask → 双缓冲交替 ──
    unsigned int src = mask_tex;
    for (int pass = 0; pass < kHorizontalPasses; ++pass) {
        const unsigned int dst_fbo = other_fbo(src);
        RunPass(horizontal_, src, dst_fbo, 1 << pass, /*first_pass=*/pass == 0,
                /*final_pass=*/false, cap);
        src = other_tex(dst_fbo);
    }

    // ── 竖扫 6 趟：首趟读水平场（全量 lr 播种），末趟写输出并 clamp ──
    for (int pass = 0; pass < kVerticalPasses; ++pass) {
        const bool last = (pass == kVerticalPasses - 1);
        const unsigned int dst_fbo = last ? fbo_out_ : other_fbo(src);
        RunPass(vertical_, src, dst_fbo, 1 << pass, /*first_pass=*/pass == 0,
                /*final_pass=*/last, cap);
        src = last ? tex_out_ : other_tex(dst_fbo);
    }

    // ── 状态还原 ──
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(prev_fbo_draw));
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(prev_fbo_read));
    glViewport(prev_viewport[0], prev_viewport[1], prev_viewport[2], prev_viewport[3]);
    glUseProgram(static_cast<GLuint>(prev_program));
    glColorMask(prev_color_mask[0], prev_color_mask[1], prev_color_mask[2], prev_color_mask[3]);
    for (int i = 0; i < 4; ++i) {
        GLuint restored = static_cast<GLuint>(prev_tex[i]);
        if (rebuilds && (restored == prev_own_tex[0] || restored == prev_own_tex[1] ||
                         restored == prev_own_tex[2])) {
            // 这个名字刚在 Ensure 里被删掉：绑回去等于让 GL 用已释放的名字复活一张
            // 空纹理，调用方随后采样它会静默变黑。
            restored = 0;
        }
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, restored);
    }
    glActiveTexture(static_cast<GLenum>(prev_active));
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
    if (prev_scissor != 0) {
        glEnable(GL_SCISSOR_TEST);
    } else {
        glDisable(GL_SCISSOR_TEST);
    }
}

}  // namespace jpov
