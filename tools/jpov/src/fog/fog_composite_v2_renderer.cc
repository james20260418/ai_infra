// JPOV FogCompositeV2Renderer 实现。见 fog_composite_v2_renderer.h。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/fog/fog_composite_v2_renderer.h"

#include <GL/gl.h>
#include <GL/glext.h>

#ifdef _WIN32
#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include "third_party/gl_loader-mingw/gl_loader.h"
#endif

#include <glog/logging.h>

#include <cmath>
#include <vector>

#include "tools/jpov/src/fog/fog_shader.h"
#include "tools/jpov/src/matrix_util.h"
#include "tools/jpov/src/water/water_medium_shader.h"   // kDefaultMediumGlsl

namespace jpov {

namespace {

constexpr GLint kScatterUnit = 0;
constexpr GLint kSceneDepthUnit = 1;
constexpr GLint kLayerUnitBase = 2;   // 4 层 × 4 张
constexpr GLint kSceneColorUnit = kLayerUnitBase + kMaxTransparentLayers * 4;  // 18
constexpr GLint kRefractionUnit = kSceneColorUnit + 1;                        // 19
constexpr int kUnitsTouched = kRefractionUnit + 1;                            // 20

constexpr const char* kLayerSlotUniforms[kMaxTransparentLayers][4] = {
    {"uLayer0Accum", "uLayer0Reveal", "uLayer0Depth", "uLayer0Add"},
    {"uLayer1Accum", "uLayer1Reveal", "uLayer1Depth", "uLayer1Add"},
    {"uLayer2Accum", "uLayer2Reveal", "uLayer2Depth", "uLayer2Add"},
    {"uLayer3Accum", "uLayer3Reveal", "uLayer3Depth", "uLayer3Add"},
};

std::string AssembleCompositeShader(const char* medium_glsl, const char* body) {
    std::string s = "#version 330 core\n";
    s += kFogCommonGlsl;
    s += water::kWaterInterfaceUniformsGlsl;
    s += water::kWaterMediumUniformsGlsl;
    s += medium_glsl;
    s += body;
    return s;
}

}  // namespace

FogCompositeV2Renderer::~FogCompositeV2Renderer() {
    // GL 资源由 Finalize 释放（析构不碰 GL：context 可能已先死）。
}

void FogCompositeV2Renderer::Init(ShaderManager* shader_mgr, const char* medium_glsl) {
    CHECK(shader_mgr != nullptr);
    if (medium_glsl == nullptr) {
        medium_glsl = water::kDefaultMediumGlsl;
    }
    shader_mgr_ = shader_mgr;
    GLint max_fs_units = 0;
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &max_fs_units);
    CHECK_LE(kUnitsTouched, max_fs_units)
        << "合成器 V2 需要 " << kUnitsTouched << " 个片元纹理单元"
        << "（雾 + 深度 + 4 层×4 + 背景色 + 折射查找），本驱动只报了 " << max_fs_units;
    fs_composite_ = AssembleCompositeShader(medium_glsl, kFsComposite);
    prog_composite_ = shader_mgr_->GetOrCreate(
        "fog_composite_v2", {kFogVs, fs_composite_.c_str()});

    const float one = 1.0f;
    glGenTextures(1, &dummy_depth_tex_);
    glBindTexture(GL_TEXTURE_2D, dummy_depth_tex_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, 1, 1, 0, GL_RED, GL_FLOAT, &one);

    const float zero = 0.0f;
    glGenTextures(1, &dummy_zero_tex_);
    glBindTexture(GL_TEXTURE_2D, dummy_zero_tex_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, 1, 1, 0, GL_RED, GL_FLOAT, &zero);

    // 折射哑元：(-1,-1) = 无效（合法 uv 是 [0,1]，所以 -1 不会与任何真实查找撞上）。
    const float no_refr[2] = {-1.0f, -1.0f};
    glGenTextures(1, &dummy_refr_tex_);
    glBindTexture(GL_TEXTURE_2D, dummy_refr_tex_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RG16F, 1, 1, 0, GL_RG, GL_FLOAT, no_refr);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void FogCompositeV2Renderer::Finalize() {
    if (dummy_depth_tex_ != 0) {
        glDeleteTextures(1, &dummy_depth_tex_);
        dummy_depth_tex_ = 0;
    }
    if (dummy_zero_tex_ != 0) {
        glDeleteTextures(1, &dummy_zero_tex_);
        dummy_zero_tex_ = 0;
    }
    if (dummy_refr_tex_ != 0) {
        glDeleteTextures(1, &dummy_refr_tex_);
        dummy_refr_tex_ = 0;
    }
    shader_mgr_ = nullptr;
    prog_composite_ = 0;
    fs_composite_.clear();
}

void FogCompositeV2Renderer::Draw(const FogField& field,
                                  unsigned int scene_color_tex,
                                  unsigned int scene_depth_tex,
                                  const Camera& cam,
                                  const float view_proj[16],
                                  const FogParams& params,
                                  const TransparentLayerSet& layers,
                                  const water::WaterMediumSample* medium,
                                  int water_layer_index,
                                  const RefractionLookup& refraction) {
    CHECK(shader_mgr_ != nullptr) << "FogCompositeV2Renderer::Init 未调用";
    CHECK_NE(scene_color_tex, 0u) << "合成器 V2 需要背景颜色纹理";
    CHECK_LE(layers.count, kMaxTransparentLayers)
        << "layers.count 超过 kMaxTransparentLayers";
    CHECK_GT(params.z_near, 0.0f) << "FogParams.z_near 必须 > 0";
    CHECK_GT(params.z_far, params.z_near) << "FogParams.z_far 必须 > z_near";

    float inv_vp[16];
    CHECK(Mat4Invert(view_proj, inv_vp))
        << "FogCompositeV2Renderer: 相机矩阵不可逆（near/far 非法或退化）";

    // ── 保存调用方状态 ──
    GLint prev_blend_src = 0;
    GLint prev_blend_dst = 0;
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &prev_blend_src);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &prev_blend_dst);
    const GLboolean prev_blend_on = glIsEnabled(GL_BLEND);
    const GLboolean prev_depth_on = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean prev_cull_on = glIsEnabled(GL_CULL_FACE);
    GLint prev_vp[4] = {0, 0, 0, 0};
    GLint prev_active_tex = 0;
    glGetIntegerv(GL_VIEWPORT, prev_vp);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active_tex);
    std::vector<GLint> prev_tex_binding(static_cast<size_t>(kUnitsTouched), 0);
    for (int u = 0; u < kUnitsTouched; ++u) {
        glActiveTexture(GL_TEXTURE0 + u);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex_binding[static_cast<size_t>(u)]);
    }

    if (field.viewport_w > 0 && field.viewport_h > 0) {
        glViewport(0, 0, field.viewport_w, field.viewport_h);
    }

    glUseProgram(prog_composite_);
    glActiveTexture(GL_TEXTURE0 + kScatterUnit);
    glBindTexture(GL_TEXTURE_2D, field.valid() ? field.scatter_tex : dummy_depth_tex_);
    glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uScatter"), kScatterUnit);
    glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uHasFog"),
                field.valid() ? 1 : 0);
    glUniform1f(shader_mgr_->GetUniform(prog_composite_, "uDepthInfinityM"),
                jpov::kDepthInfinityM);
    glUniform1f(shader_mgr_->GetUniform(prog_composite_, "uWaterInfiniteZ"),
                jpov::water::kWaterInfiniteZ);
    glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uWaterLayerIndex"),
                water_layer_index);

    glActiveTexture(GL_TEXTURE0 + kSceneDepthUnit);
    glBindTexture(GL_TEXTURE_2D,
                  scene_depth_tex != 0 ? scene_depth_tex : dummy_depth_tex_);
    glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uSceneDepthTex"),
                kSceneDepthUnit);

    glActiveTexture(GL_TEXTURE0 + kSceneColorUnit);
    glBindTexture(GL_TEXTURE_2D, scene_color_tex);
    glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uSceneColor"),
                kSceneColorUnit);

    const bool refract_on =
        refraction.enabled && water_layer_index >= 0 && refraction.tex != 0;
    glActiveTexture(GL_TEXTURE0 + kRefractionUnit);
    glBindTexture(GL_TEXTURE_2D,
                  refract_on ? refraction.tex : dummy_refr_tex_);
    glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uRefractionTex"),
                kRefractionUnit);
    glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uRefractOn"),
                refract_on ? 1 : 0);
    glUniform1f(shader_mgr_->GetUniform(prog_composite_, "uRefrEdgeFadePx"),
                refraction.edge_fade_px);

    glActiveTexture(GL_TEXTURE0);
    glUniformMatrix4fv(shader_mgr_->GetUniform(prog_composite_, "uInvVP"), 1, GL_FALSE,
                       inv_vp);
    glUniform3f(shader_mgr_->GetUniform(prog_composite_, "uCamPos"), cam.position.x(),
                cam.position.y(), cam.position.z());
    glUniform1f(shader_mgr_->GetUniform(prog_composite_, "uZNear"), params.z_near);
    glUniform1f(shader_mgr_->GetUniform(prog_composite_, "uZFar"), params.z_far);
    glUniform1f(shader_mgr_->GetUniform(prog_composite_, "uZScale"),
                static_cast<float>(params.nz) / std::log(params.z_far / params.z_near));
    glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uGridCols"), field.grid_cols);
    glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uGridRows"), field.grid_rows);
    glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uNz"), params.nz);
    glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uBlockSide"), field.block_side);
    glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uTilePx"), params.tile_px);

    for (int slot = 0; slot < kMaxTransparentLayers; ++slot) {
        const bool used = slot < layers.count && layers.layers[slot].valid();
        const unsigned int accum =
            used ? layers.layers[slot].accum_tex : dummy_depth_tex_;
        const unsigned int reveal =
            used ? layers.layers[slot].reveal_tex : dummy_depth_tex_;
        const unsigned int depth =
            used ? layers.layers[slot].depth_tex : dummy_depth_tex_;
        const unsigned int add = (used && layers.layers[slot].additive_tex != 0)
                                     ? layers.layers[slot].additive_tex
                                     : dummy_zero_tex_;
        const GLint unit = kLayerUnitBase + slot * 4;
        glActiveTexture(GL_TEXTURE0 + unit + 0);
        glBindTexture(GL_TEXTURE_2D, accum);
        glUniform1i(shader_mgr_->GetUniform(prog_composite_,
                                            kLayerSlotUniforms[slot][0]),
                    unit + 0);
        glActiveTexture(GL_TEXTURE0 + unit + 1);
        glBindTexture(GL_TEXTURE_2D, reveal);
        glUniform1i(shader_mgr_->GetUniform(prog_composite_,
                                            kLayerSlotUniforms[slot][1]),
                    unit + 1);
        glActiveTexture(GL_TEXTURE0 + unit + 2);
        glBindTexture(GL_TEXTURE_2D, depth);
        glUniform1i(shader_mgr_->GetUniform(prog_composite_,
                                            kLayerSlotUniforms[slot][2]),
                    unit + 2);
        glActiveTexture(GL_TEXTURE0 + unit + 3);
        glBindTexture(GL_TEXTURE_2D, add);
        glUniform1i(shader_mgr_->GetUniform(prog_composite_,
                                            kLayerSlotUniforms[slot][3]),
                    unit + 3);
    }
    glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uLayerCount"), layers.count);
    glActiveTexture(GL_TEXTURE0);

    // 水体介质 + 界面 uniform：始终上传（无介质时置零/默认，防上帧残留）。
    const bool has_medium = (medium != nullptr);
    glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uHasWater"),
                has_medium ? 1 : 0);
    const float level_y = has_medium ? medium->level_y : refraction.level_y;
    const float ior = has_medium ? medium->ior : refraction.ior;
    glUniform1f(shader_mgr_->GetUniform(prog_composite_, "uWaterLevelY"), level_y);
    glUniform1f(shader_mgr_->GetUniform(prog_composite_, "uWaterIor"), ior);
    if (has_medium) {
        glUniform3f(shader_mgr_->GetUniform(prog_composite_, "uWaterSigmaA"),
                    medium->sigma_a.x(), medium->sigma_a.y(), medium->sigma_a.z());
        glUniform3f(shader_mgr_->GetUniform(prog_composite_, "uWaterSigmaS"),
                    medium->sigma_s.x(), medium->sigma_s.y(), medium->sigma_s.z());
        glUniform1f(shader_mgr_->GetUniform(prog_composite_, "uWaterPhaseG"),
                    medium->phase_g);
        glUniform3f(shader_mgr_->GetUniform(prog_composite_, "uWaterAmbient"),
                    medium->ambient.x(), medium->ambient.y(), medium->ambient.z());
        glUniform3f(shader_mgr_->GetUniform(prog_composite_, "uWaterSunColor"),
                    medium->sun_color.x(), medium->sun_color.y(), medium->sun_color.z());
        glUniform3f(shader_mgr_->GetUniform(prog_composite_, "uWaterSunToward"),
                    medium->sun_toward.x(), medium->sun_toward.y(),
                    medium->sun_toward.z());
        glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uWaterHasSun"),
                    medium->has_sun ? 1 : 0);
    } else {
        glUniform3f(shader_mgr_->GetUniform(prog_composite_, "uWaterSigmaA"), 0.0f, 0.0f,
                    0.0f);
        glUniform3f(shader_mgr_->GetUniform(prog_composite_, "uWaterSigmaS"), 0.0f, 0.0f,
                    0.0f);
        glUniform1f(shader_mgr_->GetUniform(prog_composite_, "uWaterPhaseG"), 0.0f);
        glUniform3f(shader_mgr_->GetUniform(prog_composite_, "uWaterAmbient"), 0.0f, 0.0f,
                    0.0f);
        glUniform3f(shader_mgr_->GetUniform(prog_composite_, "uWaterSunColor"), 0.0f, 0.0f,
                    0.0f);
        glUniform3f(shader_mgr_->GetUniform(prog_composite_, "uWaterSunToward"), 0.0f, 1.0f,
                    0.0f);
        glUniform1i(shader_mgr_->GetUniform(prog_composite_, "uWaterHasSun"), 0);
    }

    // **replace**：不混合，直接写目标。背景色是显式采样进来的，不再依赖 dst。
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // ── 复原状态 ──
    if (prev_blend_on != 0) {
        glEnable(GL_BLEND);
    } else {
        glDisable(GL_BLEND);
    }
    if (prev_depth_on != 0) {
        glEnable(GL_DEPTH_TEST);
    } else {
        glDisable(GL_DEPTH_TEST);
    }
    if (prev_cull_on != 0) {
        glEnable(GL_CULL_FACE);
    } else {
        glDisable(GL_CULL_FACE);
    }
    glBlendFunc(static_cast<GLenum>(prev_blend_src), static_cast<GLenum>(prev_blend_dst));
    glUseProgram(0);
    glViewport(prev_vp[0], prev_vp[1], prev_vp[2], prev_vp[3]);
    for (int u = 0; u < kUnitsTouched; ++u) {
        glActiveTexture(GL_TEXTURE0 + u);
        glBindTexture(GL_TEXTURE_2D,
                      static_cast<GLuint>(prev_tex_binding[static_cast<size_t>(u)]));
    }
    glActiveTexture(static_cast<GLenum>(prev_active_tex));
}

}  // namespace jpov
