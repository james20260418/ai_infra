// JPOV WaterRefractionWarp 实现。见 water_refraction_warp.h。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/water/water_refraction_warp.h"

#include <GL/gl.h>
#include <GL/glext.h>

#ifdef _WIN32
#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include "third_party/gl_loader-mingw/gl_loader.h"
#endif

#include <glog/logging.h>

#include "tools/jpov/src/fog/fog_shader.h"   // kFogVs（全屏三角形 + vTexCoord）

namespace jpov {

namespace {

constexpr const char* kFsWarp = R"glsl(
#version 330 core
in vec2 vTexCoord;
uniform sampler2D uBgColor;  // 拷出来的背景 HDR（opaque + 实心 SSR）
uniform sampler2D uBgDepth;  // 背景场景深度（R32F，1.0 = 背景/远平面）
uniform sampler2D uRefr;     // 水皮 att4（RGBA16F）：xy = **像素偏移**；z = 有效（1/0）
uniform sampler2D uWarpMask; // 参与扭曲的 mask（R16F）：1 = 有资格
uniform vec2 uViewport;      // 3D FBO 尺寸（像素偏移 → uv）
layout(location = 0) out vec4 oColor;
layout(location = 1) out float oDepth;

// ── mask 纹素遍历（严格 texel DDA）────────────────────────────────────────
// 位移后的采样点必须仍在「参与扭曲」的 mask 内。Danis 2026-12-11 定的修法：
//
//   「twist 射线和 mask 内 texel 的 box 边界严格求交，射线头一次 touch 到非 mask
//    的像素视为越界；找到不越界的最大长度所对应的 twist uv，用它采颜色；采样
//    颜色时不能访问任何非 mask 内的像素。」
//
// 旧实现是沿射线做 4 段粗搜 + 5 次二分，且 mask 用**双线性**采样（> 0.5 判据）
// ⇒ ① 判据是「0/1 插值的等值线」，不是纹素边界；② 采样点可以落在非 mask 纹素
// 内部而判为合法；③ 取色仍用普通双线性，足迹跨过边界就采到外面的另一张表面。
//
// 现在：
//   · DDA 逐纹素步进（Amanatides–Woo），步进量是**纹素边界**，第一次进入非 mask
//     纹素立刻返回该边界的距离 —— 即「不越界的最大长度」；
//   · 取色只从 mask 纹素取：4 个双线性 tap 里非 mask 的 tap 连颜色都不取，权重
//     丢掉后重新归一化；全无效时退回最后一个 mask 纹素的 texelFetch。
//
// MVP 边界：位移场不做空间平滑、不做跨轮廓淡出 —— 收边完全交给这里的 DDA
// （需要时再加，见 Danis 2026-12-13「只做 MVP，debug/平滑回头再加」）。
const int kMaxDdaSteps = 128;   // 防御性上限（实测位移 |off| ≤ 27 px）；触顶保守截断
const float kBoundaryEpsPx = 0.01;  // 最大长度可能正好落在纹素边界上：采样点回退 0.01 px，
                                    // 避开 floor 落到越界侧

bool MaskTexel(ivec2 c, ivec2 size) {
    if (c.x < 0 || c.y < 0 || c.x >= size.x || c.y >= size.y) {
        return false;          // 出屏 = 非 mask（与"越界"同一种处理）
    }
    return texelFetch(uWarpMask, c, 0).r > 0.5;
}

// 从 uv 沿 off_px（屏幕像素）走到「第一次 touch 非 mask 纹素」为止。
// 返回 [0, |off|]：不越界的最大像素长度。last_cell 输出最后停留的 mask 纹素。
// Pre-condition: mask 纹理与视口同尺寸（warp 的 mask FBO 按视口建）。
float MaxSafeTwistPx(vec2 uv, vec2 off_px, out ivec2 last_cell) {
    ivec2 size = textureSize(uWarpMask, 0);
    float len = length(off_px);
    vec2 p0 = uv * vec2(size);        // 纹素坐标：纹素 (i,j) 覆盖 [i,i+1)
    ivec2 cell = ivec2(floor(p0));
    last_cell = cell;
    if (len < 1.0e-3) {
        return 0.0;
    }
    if (!MaskTexel(cell, size)) {
        return 0.0;                   // 源像素自己不在 mask：不扭曲
    }
    vec2 dir = off_px / len;
    ivec2 step = ivec2(dir.x > 0.0 ? 1 : -1, dir.y > 0.0 ? 1 : -1);
    // 到两条轴下一根网格线的距离，以及跨一整个纹素的步长。
    vec2 t_max;
    t_max.x = (dir.x > 0.0)   ? (float(cell.x + 1) - p0.x) / dir.x
            : (dir.x < 0.0)   ? (p0.x - float(cell.x)) / -dir.x
                              : 1.0e30;
    t_max.y = (dir.y > 0.0)   ? (float(cell.y + 1) - p0.y) / dir.y
            : (dir.y < 0.0)   ? (p0.y - float(cell.y)) / -dir.y
                              : 1.0e30;
    vec2 t_delta = vec2((dir.x != 0.0) ? abs(1.0 / dir.x) : 1.0e30,
                        (dir.y != 0.0) ? abs(1.0 / dir.y) : 1.0e30);
    float t = 0.0;
    for (int i = 0; i < kMaxDdaSteps; ++i) {
        float tn = min(t_max.x, t_max.y);   // 下一根纹素边界的距离
        if (tn >= len) {
            return len;                     // 整段都还在当前（mask）纹素里
        }
        t = tn;
        if (t_max.x < t_max.y) {
            cell.x += step.x;
            t_max.x += t_delta.x;
        } else {
            cell.y += step.y;
            t_max.y += t_delta.y;
        }
        if (!MaskTexel(cell, size)) {
            return t;                       // 第一次 touch 非 mask：最大长度就是这条边界
        }
        last_cell = cell;
    }
    return t;      // 触顶：保守停在已走到的位置（不回退到 0，也不越过已知边界）
}

// 只从 mask 纹素取颜色/深度：双线性的 4 个 tap 里，非 mask 的 tap **不取色**，
// 权重丢弃并重新归一化（等价于把该 tap 的贡献从插值里剔除）。
// fallback_cell：4 个 tap 全部无效时（采样点贴在越界侧）退回的最后一个 mask 纹素。
vec4 SampleMaskedColorDepth(vec2 pos_px, ivec2 fallback_cell) {
    ivec2 size = textureSize(uWarpMask, 0);
    vec2 s = pos_px - 0.5;          // 纹素中心在 i+0.5
    vec2 fl = floor(s);
    ivec2 base = ivec2(fl);
    vec2 f = s - fl;
    float w[4] = float[4]((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y),
                          (1.0 - f.x) * f.y, f.x * f.y);
    ivec2 o[4] = ivec2[4](ivec2(0, 0), ivec2(1, 0), ivec2(0, 1), ivec2(1, 1));
    // 先取 4 个 mask tap 判定资格（内点占绝大多数）。
    ivec2 tap[4];
    bool ok[4];
    for (int i = 0; i < 4; ++i) {
        tap[i] = base + o[i];
        ok[i] = MaskTexel(tap[i], size);
    }
    // 快路径：4 tap 全在 mask 内 ⇒ 颜色用一次双线性（与逐 tap 加权和等价，省 3 次
    // color fetch）；深度仍逐 tap（深度纹理是 NEAREST，双线性会改变语义）。
    if (ok[0] && ok[1] && ok[2] && ok[3]) {
        vec3 rgb = texture(uBgColor, pos_px / vec2(size)).rgb;
        float z = texelFetch(uBgDepth, tap[0], 0).r * w[0] +
                  texelFetch(uBgDepth, tap[1], 0).r * w[1] +
                  texelFetch(uBgDepth, tap[2], 0).r * w[2] +
                  texelFetch(uBgDepth, tap[3], 0).r * w[3];
        return vec4(rgb, z);        // 4 个权重之和 = 1
    }
    vec3 rgb = vec3(0.0);
    float z = 0.0;
    float wsum = 0.0;
    for (int i = 0; i < 4; ++i) {
        if (w[i] <= 0.0 || !ok[i]) {
            continue;               // 非 mask tap：连颜色都不访问
        }
        rgb += texelFetch(uBgColor, tap[i], 0).rgb * w[i];
        z += texelFetch(uBgDepth, tap[i], 0).r * w[i];
        wsum += w[i];
    }
    if (wsum <= 1.0e-5) {
        return vec4(texelFetch(uBgColor, fallback_cell, 0).rgb,
                    texelFetch(uBgDepth, fallback_cell, 0).r);
    }
    return vec4(rgb / wsum, z / wsum);
}

void main() {
    vec2 uv = vTexCoord;
    vec4 refr = texture(uRefr, uv);
    vec2 off = (refr.z > 0.5) ? refr.xy : vec2(0.0);

    // 默认：本像素原样（不扭曲）。
    vec3 color = texture(uBgColor, uv).rgb;
    float depth = texture(uBgDepth, uv).r;

    if (refr.z > 0.5 && dot(off, off) > 0.0) {
        ivec2 last_cell;
        float len = length(off);
        float t_limit = MaxSafeTwistPx(uv, off, last_cell);
        // 采样点再回退 kBoundaryEpsPx：最大长度可能正好落在纹素边界上，floor
        // 会落到越界侧的纹素（双线性 tap 判定也会变）。回退量远小于 1 px。
        float t_sample = max(0.0, t_limit - kBoundaryEpsPx);
        if (t_sample > 1.0e-3) {
            vec2 pos_px = uv * uViewport + off * (t_sample / len);
            vec4 cd = SampleMaskedColorDepth(pos_px, last_cell);
            color = cd.rgb;
            depth = cd.a;
        }
    }
    oColor = vec4(color, texture(uBgColor, uv).a);
    // 深度跟着同一个安全采样点走：合成器的 T/S 闭合积分用的是它。
    oDepth = depth;
}
)glsl";

}  // namespace

WaterRefractionWarp::~WaterRefractionWarp() = default;

void WaterRefractionWarp::Init(ShaderManager* shader_mgr) {
    CHECK(shader_mgr != nullptr);
    shader_mgr_ = shader_mgr;
    prog_ = shader_mgr_->GetOrCreate("water_refraction_warp", {kFogVs, kFsWarp});
}

void WaterRefractionWarp::Finalize() {
    shader_mgr_ = nullptr;
    prog_ = 0;
}

void WaterRefractionWarp::Draw(unsigned int bg_color_tex, unsigned int bg_depth_tex,
                               unsigned int refr_tex, unsigned int warp_mask_tex, int w,
                               int h) {
    CHECK(shader_mgr_ != nullptr) << "WaterRefractionWarp::Init 未调用";
    CHECK_NE(bg_color_tex, 0u);
    CHECK_NE(bg_depth_tex, 0u);
    CHECK_NE(refr_tex, 0u);
    CHECK_NE(warp_mask_tex, 0u);
    CHECK_GT(w, 0);
    CHECK_GT(h, 0);

    const GLboolean prev_blend = glIsEnabled(GL_BLEND);
    const GLboolean prev_depth = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean prev_cull = glIsEnabled(GL_CULL_FACE);
    GLint prev_active = GL_TEXTURE0;
    GLint prev_bind0 = 0;
    GLint prev_bind1 = 0;
    GLint prev_bind2 = 0;
    GLint prev_bind3 = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind0);
    glActiveTexture(GL_TEXTURE1);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind1);
    glActiveTexture(GL_TEXTURE2);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind2);
    glActiveTexture(GL_TEXTURE3);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind3);
    glActiveTexture(static_cast<GLenum>(prev_active));

    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glUseProgram(prog_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, bg_color_tex);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uBgColor"), 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, bg_depth_tex);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uBgDepth"), 1);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, refr_tex);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uRefr"), 2);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, warp_mask_tex);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uWarpMask"), 3);
    glUniform2f(shader_mgr_->GetUniform(prog_, "uViewport"),
                static_cast<float>(w), static_cast<float>(h));
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glUseProgram(0);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind0));
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind1));
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind2));
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind3));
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
}

}  // namespace jpov
