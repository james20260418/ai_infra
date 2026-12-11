// JPOV WaterRefractionWarpMask 实现。见 water_refraction_warp_mask.h。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/water/water_refraction_warp_mask.h"

#include <cmath>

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

namespace jpov {

namespace {

constexpr const char* kFsWarpMask = R"glsl(
#version 330 core
in vec2 vTexCoord;
uniform sampler2D uWaterReveal;   // R16F：Π(1−α)（WBO att1）
uniform sampler2D uWaterDepth;    // R32F：Σ(t·α)，射线距离（米）（WBO att3）
uniform sampler2D uSolidDepth;    // R32F：opaque 场景深度（窗口 z；1 = 远平面）
uniform vec3  uCamFwd;
uniform vec3  uCamRight;
uniform vec3  uCamUp;
uniform float uNear;
uniform float uFar;
uniform float uTanHalfFov;
uniform float uAspect;
uniform vec3  uCamPos;      // 相机世界位置（用来还原实心点的世界 y）
uniform float uLevelY;      // 水面世界高度（平整水位；波浪只改界面几何）
out float oMask;

const float kBackgroundDepth = 0.999999;

// 保守裕度（Danis：贴着阈值的像素不纳入扭曲）：
//   绝对下限 2 cm，另加 0.1% 的相对量（按水皮深度缩放）。
const float kMinMarginM = 0.02;
// 实心点必须**在水面以下**才算水下实心（杜绝"水上 box 的像素被当成折射源"）。
// 用 0 容差：y_solid >= level_y 一律不参与（宁可少扭，见文件头的保守原则）。
const float kAboveWaterEpsM = 0.0;
const float kRelMargin = 1.0e-3;

float LinearizeDepthNdc(float ndc_z, float near_plane, float far_plane) {
    float ndc = ndc_z * 2.0 - 1.0;
    return 2.0 * near_plane * far_plane /
           (far_plane + near_plane - ndc * (far_plane - near_plane));
}

void main() {
    // ① 这一像素有没有水皮：WBO 的覆盖 = 1 − reveal。
    float coverage = clamp(1.0 - texture(uWaterReveal, vTexCoord).r, 0.0, 1.0);
    if (!(coverage > 0.0)) {
        oMask = 0.0;   // 没有水皮 ⇒ 没有折射的源头
        return;
    }
    // ② 水皮的代表射线距离：depth = Σ(t·α) ⇒ t̄ = depth / coverage（单层时即 t 本身）。
    float depth_sum = texture(uWaterDepth, vTexCoord).r;
    if (!(depth_sum > 0.0)) {
        oMask = 0.0;
        return;
    }
    float t_water = depth_sum / coverage;

    // ③ 换到视空间深度（米），与实心深度同口径。同一像素的 rd 固定 ⇒ 与射线距离同序。
    vec2 n = vTexCoord * 2.0 - 1.0;
    vec3 rd = normalize(uCamFwd + n.x * uTanHalfFov * uAspect * uCamRight
                                 + n.y * uTanHalfFov * uCamUp);
    float water_view_z = t_water * max(dot(rd, uCamFwd), 1.0e-4);

    // ④ 实心背景深度：远平面（天空）当作无穷远 ⇒ 水皮一定在它前面。
    float d = texture(uSolidDepth, vTexCoord).r;
    float solid_view_z = (d >= kBackgroundDepth)
                             ? uFar
                             : LinearizeDepthNdc(d, uNear, uFar);

    // ⑤ 严格小于 + 保守裕度。
    // 裕度按**水皮**深度缩放（两者接近时才是精度问题；天空那种 uFar 不该把裕度放大）：
    //   · 绝对下限 2 cm；· 相对 0.1%（远处深度差按比例放大，避免远场误判）。
    float margin = max(kMinMarginM, kRelMargin * water_view_z);
    // ③ 实心点必须在水面以下：由该像素的 rd 与实心视轴深度还原世界 y。
    //    t_solid = solid_view_z / (rd·camFwd)；y_solid = camPos.y + t_solid · rd.y。
    float rd_fwd = max(dot(rd, uCamFwd), 1.0e-4);
    float t_solid = solid_view_z / rd_fwd;
    float y_solid = uCamPos.y + t_solid * rd.y;
    bool underwater = y_solid < (uLevelY - kAboveWaterEpsM);
    oMask = (underwater && (water_view_z + margin < solid_view_z)) ? 1.0 : 0.0;
}
)glsl";

}  // namespace

WaterRefractionWarpMask::~WaterRefractionWarpMask() = default;

void WaterRefractionWarpMask::Init(ShaderManager* shader_mgr) {
    CHECK(shader_mgr != nullptr);
    shader_mgr_ = shader_mgr;
    prog_ = shader_mgr_->GetOrCreate("water_refraction_warp_mask", {kFogVs, kFsWarpMask});
}

void WaterRefractionWarpMask::Finalize() {
    shader_mgr_ = nullptr;
    prog_ = 0;
}

void WaterRefractionWarpMask::Draw(unsigned int water_reveal_tex,
                                   unsigned int water_depth_tex,
                                   unsigned int solid_depth_tex, const Camera& cam,
                                   float level_y, int w, int h) {
    CHECK(shader_mgr_ != nullptr) << "WaterRefractionWarpMask::Init 未调用";
    CHECK_NE(water_reveal_tex, 0u);
    CHECK_NE(water_depth_tex, 0u);
    CHECK_NE(solid_depth_tex, 0u);
    CHECK_GT(w, 0);
    CHECK_GT(h, 0);

    // 相机基（与 Primitives3DRenderer::BuildMVP 同源）：fwd = normalize(target − pos)。
    const float fx = cam.target.x() - cam.position.x();
    const float fy = cam.target.y() - cam.position.y();
    const float fz = cam.target.z() - cam.position.z();
    float flen = std::sqrt(fx * fx + fy * fy + fz * fz);
    if (flen < 1.0e-6f) {
        flen = 1.0f;
    }
    const float fwd_x = fx / flen;
    const float fwd_y = fy / flen;
    const float fwd_z = fz / flen;
    const float ux = cam.up.x();
    const float uy = cam.up.y();
    const float uz = cam.up.z();
    float sx = fwd_y * uz - fwd_z * uy;
    float sy = fwd_z * ux - fwd_x * uz;
    float sz = fwd_x * uy - fwd_y * ux;
    float slen = std::sqrt(sx * sx + sy * sy + sz * sz);
    if (slen < 1.0e-6f) {
        slen = 1.0f;
    }
    sx /= slen;
    sy /= slen;
    sz /= slen;
    const float upx = sy * fwd_z - sz * fwd_y;
    const float upy = sz * fwd_x - sx * fwd_z;
    const float upz = sx * fwd_y - sy * fwd_x;
    const float tan_half_fov =
        std::tan(0.5f * cam.fov * 3.14159265358979323846f / 180.0f);
    const float aspect = static_cast<float>(w) / static_cast<float>(h);

    const GLboolean prev_blend = glIsEnabled(GL_BLEND);
    const GLboolean prev_depth = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean prev_cull = glIsEnabled(GL_CULL_FACE);
    GLint prev_active = GL_TEXTURE0;
    GLint prev_bind0 = 0;
    GLint prev_bind1 = 0;
    GLint prev_bind2 = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind0);
    glActiveTexture(GL_TEXTURE1);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind1);
    glActiveTexture(GL_TEXTURE2);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind2);
    glActiveTexture(static_cast<GLenum>(prev_active));

    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glUseProgram(prog_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, water_reveal_tex);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uWaterReveal"), 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, water_depth_tex);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uWaterDepth"), 1);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, solid_depth_tex);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uSolidDepth"), 2);
    glUniform3f(shader_mgr_->GetUniform(prog_, "uCamFwd"), fwd_x, fwd_y, fwd_z);
    glUniform3f(shader_mgr_->GetUniform(prog_, "uCamRight"), sx, sy, sz);
    glUniform3f(shader_mgr_->GetUniform(prog_, "uCamUp"), upx, upy, upz);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uNear"), cam.near);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uFar"), cam.far);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uTanHalfFov"), tan_half_fov);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uAspect"), aspect);
    // 这两个以前漏传（默认 0）：y_solid 的「实心点是否在水面以下」判据会用到相机 y 与水位，
    // 漏传等于把相机当成在水面原点 ⇒ 水线附近的 mask 判反。P8 review 2026-12-11 修。
    glUniform3f(shader_mgr_->GetUniform(prog_, "uCamPos"),
                cam.position.x(), cam.position.y(), cam.position.z());
    glUniform1f(shader_mgr_->GetUniform(prog_, "uLevelY"), level_y);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glUseProgram(0);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind0));
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind1));
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind2));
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
