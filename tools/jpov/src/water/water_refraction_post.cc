// JPOV WaterRefractionPost 实现。见 water_refraction_post.h。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/water/water_refraction_post.h"

#include <GL/gl.h>
#include <GL/glext.h>

#ifdef _WIN32
#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include "third_party/gl_loader-mingw/gl_loader.h"
#endif

#include <glog/logging.h>

#include "tools/jpov/src/fog/fog_shader.h"   // kFogVs

namespace jpov {

namespace {

constexpr const char* kFsPost = R"glsl(
#version 330 core
in vec2 vTexCoord;
uniform sampler2D uRaw;
uniform vec2 uTexel;      // 1 / 分辨率
uniform vec2 uViewport;   // 分辨率（像素）
out vec4 oColor;

vec4 Fetch(vec2 uv) { return texture(uRaw, uv); }

void main() {
    vec2 uv = vTexCoord;
    vec4 r0 = Fetch(uv);
    if (r0.r < 0.0) {
        oColor = r0;   // 无效像素原样
        return;
    }

    // smooth 1：3x3 高斯（置信度 b 加权）
    vec2 sum1 = vec2(0.0);
    float wsum1 = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec4 s = Fetch(uv + vec2(float(x), float(y)) * uTexel);
            float w = exp(-0.5 * float(x * x + y * y));
            sum1 += s.rg * (w * s.b);
            wsum1 += w * s.b;
        }
    }
    vec2 sm1 = (wsum1 > 0.0) ? (sum1 / wsum1) : r0.rg;

    // smooth 2：5x5 盒式（置信度 b 加权）
    vec2 sum2 = vec2(0.0);
    float wsum2 = 0.0;
    for (int y = -2; y <= 2; ++y) {
        for (int x = -2; x <= 2; ++x) {
            vec4 s = Fetch(uv + vec2(float(x), float(y)) * uTexel);
            sum2 += s.rg * s.b;
            wsum2 += s.b;
        }
    }
    vec2 sm2 = (wsum2 > 0.0) ? (sum2 / wsum2) : sm1;
    vec2 sm = 0.5 * (sm1 + sm2);

    // 不折叠平滑：和 4 邻域平均的差（像素）不超过 1 px/pixel。
    // 局部 Lipschitz 约束，避免连续场出现折叠/自交叠。
    vec4 n0 = Fetch(uv + vec2( uTexel.x, 0.0));
    vec4 n1 = Fetch(uv + vec2(-uTexel.x, 0.0));
    vec4 n2 = Fetch(uv + vec2(0.0,  uTexel.y));
    vec4 n3 = Fetch(uv + vec2(0.0, -uTexel.y));
    vec2 avg = 0.25 * (n0.rg + n1.rg + n2.rg + n3.rg);
    vec2 d_px = (sm - avg) * uViewport;
    const float kMaxStepPx = 1.0;
    if (length(d_px) > kMaxStepPx) {
        sm = avg + normalize(d_px) * (kMaxStepPx / uViewport);
    }

    // b（置信度）原样保留；资格仍由 raw 的 b 控制。
    oColor = vec4(sm, r0.b, 1.0);
}
)glsl";

}  // namespace

WaterRefractionPost::~WaterRefractionPost() = default;

void WaterRefractionPost::Init(ShaderManager* shader_mgr) {
    CHECK(shader_mgr != nullptr);
    shader_mgr_ = shader_mgr;
    prog_ = shader_mgr_->GetOrCreate("water_refraction_post", {kFogVs, kFsPost});
}

void WaterRefractionPost::Finalize() {
    shader_mgr_ = nullptr;
    prog_ = 0;
}

void WaterRefractionPost::Draw(unsigned int raw_tex, int w, int h) {
    CHECK(shader_mgr_ != nullptr) << "WaterRefractionPost::Init 未调用";
    CHECK_NE(raw_tex, 0u);
    CHECK_GT(w, 0);
    CHECK_GT(h, 0);

    const GLboolean prev_blend = glIsEnabled(GL_BLEND);
    const GLboolean prev_depth = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean prev_cull = glIsEnabled(GL_CULL_FACE);
    GLint prev_active = GL_TEXTURE0;
    GLint prev_bind = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind);

    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glUseProgram(prog_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, raw_tex);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uRaw"), 0);
    glUniform2f(shader_mgr_->GetUniform(prog_, "uTexel"), 1.0f / w, 1.0f / h);
    glUniform2f(shader_mgr_->GetUniform(prog_, "uViewport"),
                static_cast<float>(w), static_cast<float>(h));
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glUseProgram(0);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind));
    glActiveTexture(static_cast<GLenum>(prev_active));
    if (prev_blend != 0) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    if (prev_depth != 0) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    if (prev_cull != 0) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
}

}  // namespace jpov
