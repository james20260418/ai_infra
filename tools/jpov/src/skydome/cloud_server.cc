// JPOV CloudServer 成员函数实现 + CPU 调度器（M1）+ 构造期上传 / LUT 烘焙（M2）
//
// M0：接口与生命周期骨架（配置校验 / Init / Finalize 的幂等约定）。
// M1：CPU 调度器（CloudWorkUnits / CloudScheduler，纯 CPU 无 GL）。
// M2：TextureManager 原语接入 + CloudServerImpl 自有纹理申请 / 噪声上传切片 /
//     LUT 逐层烘焙（Tup 用 carry 乒乓做跨层 cumsum）。
// 96 步积分与 b_out 插值见 M3；密度公式临时版见 cloud_density_glsl.h。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/skydome/cloud_server.h"
#include "tools/jpov/src/skydome/cloud_density_glsl.h"

#include <GL/gl.h>
#include <GL/glext.h>

#ifdef _WIN32
#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include "third_party/gl_loader-mingw/gl_loader.h"
#undef near
#undef far
#endif

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include <glog/logging.h>

namespace jpov {

namespace {

// CeilDiv: 无符号整数上取整除法。pre-condition: denominator > 0。
uint64_t CeilDiv(uint64_t numerator, uint64_t denominator) {
    CHECK_GT(denominator, 0u);
    if (numerator == 0) {
        return 0;
    }
    return (numerator + denominator - 1) / denominator;
}

// 半开带区间 [begin, end)，把 [0, total) 均分成 steps 份（floor 边界）。
// 保证：无缺口、无重叠；steps > total 时出现空带。
struct Band {
    int begin = 0;
    int end = 0;
};

Band ComputeBand(int total, int steps, int index) {
    CHECK_GT(total, 0);
    CHECK_GT(steps, 0);
    CHECK_GE(index, 0);
    CHECK_LT(index, steps);
    Band band;
    band.begin = static_cast<int>(static_cast<int64_t>(index) * total / steps);
    band.end = static_cast<int>(static_cast<int64_t>(index + 1) * total / steps);
    return band;
}

// 选 dirty key 的 LUT 步数 b ∈ [1, B-1]，使「单步峰值工作量」最小。
// 带宽按 ComputeBand 的 floor 划分，所以每步最多 ceil(len / steps) 条带；
// 平局取较小的 b（确定性）。
int ChooseDirtyLutSteps(const CloudServerConfig& config) {
    const int steps = config.steps_per_key;
    CHECK_GE(steps, 2);
    const uint64_t lut_layer_work =
        static_cast<uint64_t>(config.lut_width) * config.lut_height *
        static_cast<uint64_t>(1 + config.sun_taps);
    const uint64_t march_ray_work =
        static_cast<uint64_t>(config.equirect_width) * config.equirect_height;

    int best_lut_steps = 1;
    uint64_t best_peak = 0;
    for (int lut_steps = 1; lut_steps < steps; ++lut_steps) {
        const int march_steps = steps - lut_steps;
        const uint64_t lut_layers_max =
            CeilDiv(static_cast<uint64_t>(config.lut_depth), static_cast<uint64_t>(lut_steps));
        const uint64_t march_rays_max = CeilDiv(
            static_cast<uint64_t>(config.max_march_steps), static_cast<uint64_t>(march_steps));
        const uint64_t peak = std::max(lut_layers_max * lut_layer_work,
                                       march_rays_max * march_ray_work);
        if (lut_steps == 1 || peak < best_peak) {
            best_lut_steps = lut_steps;
            best_peak = peak;
        }
    }
    return best_lut_steps;
}

// ---- 3D 周期值噪声（临时版：单 R8 噪声，M4 出图后可替换为 Perlin-Worley）----

uint32_t Hash3(int x, int y, int z, int seed) {
    uint32_t h = static_cast<uint32_t>(x) * 374761393u +
                 static_cast<uint32_t>(y) * 668265263u +
                 static_cast<uint32_t>(z) * 2246822519u +
                 static_cast<uint32_t>(seed) * 2654435761u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

float Hash01(int x, int y, int z, int seed) {
    return static_cast<float>(Hash3(x, y, z, seed) & 0xFFFFFFu) / 16777215.0f;
}

int WrapCell(int v, int cells) {
    v %= cells;
    if (v < 0) {
        v += cells;
    }
    return v;
}

// 周期值噪声（单位立方坐标 u,v,w ∈ [0,1)，lattice = cells³ 且 cells 整除 res）。
float ValueNoise(float u, float v, float w, int cells, int seed) {
    const float fu = u * cells - 0.5f;
    const float fv = v * cells - 0.5f;
    const float fw = w * cells - 0.5f;
    const int x0 = static_cast<int>(std::floor(fu));
    const int y0 = static_cast<int>(std::floor(fv));
    const int z0 = static_cast<int>(std::floor(fw));
    float tx = fu - x0;
    float ty = fv - y0;
    float tz = fw - z0;
    tx = tx * tx * (3.0f - 2.0f * tx);
    ty = ty * ty * (3.0f - 2.0f * ty);
    tz = tz * tz * (3.0f - 2.0f * tz);

    const auto corner = [&](int dx, int dy, int dz) -> float {
        return Hash01(WrapCell(x0 + dx, cells), WrapCell(y0 + dy, cells),
                      WrapCell(z0 + dz, cells), seed);
    };
    const float c000 = corner(0, 0, 0);
    const float c100 = corner(1, 0, 0);
    const float c010 = corner(0, 1, 0);
    const float c110 = corner(1, 1, 0);
    const float c001 = corner(0, 0, 1);
    const float c101 = corner(1, 0, 1);
    const float c011 = corner(0, 1, 1);
    const float c111 = corner(1, 1, 1);

    const float c00 = c000 * (1 - tx) + c100 * tx;
    const float c10 = c010 * (1 - tx) + c110 * tx;
    const float c01 = c001 * (1 - tx) + c101 * tx;
    const float c11 = c011 * (1 - tx) + c111 * tx;
    const float c0 = c00 * (1 - ty) + c10 * ty;
    const float c1 = c01 * (1 - ty) + c11 * ty;
    return c0 * (1 - tz) + c1 * tz;
}

// fbm：用能整除 res 的 lattice 尺度叠加（8/16/32，退化为 res 单八度）。
float FbmNoise(float u, float v, float w, int res) {
    static constexpr int kCandidateCells[] = {8, 16, 32, 4};
    int cells[4] = {0, 0, 0, 0};
    int count = 0;
    for (int c : kCandidateCells) {
        if (res % c == 0 && count < 4) {
            cells[count++] = c;
        }
    }
    if (count == 0) {
        cells[0] = res;
        count = 1;
    }
    static constexpr float kWeights[] = {0.55f, 0.30f, 0.15f};
    float total = 0.0f;
    float weight_sum = 0.0f;
    for (int i = 0; i < count; ++i) {
        const float wgt = (i < 3) ? kWeights[i] : 0.0f;
        total += ValueNoise(u, v, w, cells[i], /*seed=*/i + 1) * wgt;
        weight_sum += wgt;
    }
    // 只有 1 个八度（res 不能整除 4/8/16/32）时也要归一到 [0,1]。
    return weight_sum > 0.0f ? std::clamp(total / weight_sum, 0.0f, 1.0f) : 0.0f;
}

// 生成噪声 3D 纹理的 z 层带 [z_begin, z_end)，每体素 1 字节（0..255）。
void GeneratePeriodicNoiseBand(int res, int z_begin, int z_end,
                               std::vector<unsigned char>* out) {
    out->assign(static_cast<size_t>(res) * res * (z_end - z_begin), 0);
    size_t idx = 0;
    const float inv = 1.0f / res;
    for (int z = z_begin; z < z_end; ++z) {
        for (int y = 0; y < res; ++y) {
            for (int x = 0; x < res; ++x) {
                const float n = FbmNoise(x * inv, y * inv, z * inv, res);
                const int b = static_cast<int>(n * 255.0f + 0.5f);
                (*out)[idx++] = static_cast<unsigned char>(std::clamp(b, 0, 255));
            }
        }
    }
}

// GL 状态快照/恢复（Step 里的 LUT 烘焙会改 viewport / 开关 / FBO / program / active
// 纹理单元，必须在结束前还原，避免污染渲染器的后续 pass）。
struct GlStateGuard {
    GLint viewport[4] = {0, 0, 0, 0};
    GLboolean depth = GL_FALSE;
    GLboolean blend = GL_FALSE;
    GLboolean scissor = GL_FALSE;
    GLboolean cull = GL_FALSE;
    GLint fbo = 0;
    GLint program = 0;
    GLint active_tex = 0;

    GlStateGuard() {
        glGetIntegerv(GL_VIEWPORT, viewport);
        depth = glIsEnabled(GL_DEPTH_TEST);
        blend = glIsEnabled(GL_BLEND);
        scissor = glIsEnabled(GL_SCISSOR_TEST);
        cull = glIsEnabled(GL_CULL_FACE);
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo);
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &active_tex);
    }

    ~GlStateGuard() {
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        depth ? glEnable(GL_DEPTH_TEST) : glDisable(GL_DEPTH_TEST);
        blend ? glEnable(GL_BLEND) : glDisable(GL_BLEND);
        scissor ? glEnable(GL_SCISSOR_TEST) : glDisable(GL_SCISSOR_TEST);
        cull ? glEnable(GL_CULL_FACE) : glDisable(GL_CULL_FACE);
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(fbo));
        glUseProgram(static_cast<GLuint>(program));
        glActiveTexture(static_cast<GLenum>(active_tex));
    }
};

}  // namespace

CloudWorkUnits ComputeCloudWorkUnits(const CloudServerConfig& config) {
    CHECK_GT(config.equirect_width, 0);
    CHECK_GT(config.equirect_height, 0);
    CHECK_GT(config.noise_resolution, 0);
    CHECK_GT(config.max_march_steps, 0);
    CHECK_GT(config.lut_width, 0);
    CHECK_GT(config.lut_height, 0);
    CHECK_GT(config.lut_depth, 0);
    CHECK_GT(config.sun_taps, 0);
    CHECK_GT(config.steps_per_key, 0);
    CHECK_GT(config.boot_up_steps, 0);

    CloudWorkUnits units;
    units.upload = static_cast<uint64_t>(config.noise_resolution) *
                   config.noise_resolution * config.noise_resolution;
    units.lut = static_cast<uint64_t>(config.lut_width) * config.lut_height *
                config.lut_depth * static_cast<uint64_t>(1 + config.sun_taps);
    units.march = static_cast<uint64_t>(config.equirect_width) *
                  config.equirect_height * config.max_march_steps;
    units.boot_total = units.upload + units.lut + units.march;
    units.key_worst = units.lut + units.march;
    units.u_boot = CeilDiv(units.boot_total, static_cast<uint64_t>(config.boot_up_steps));
    units.u_key = CeilDiv(units.key_worst, static_cast<uint64_t>(config.steps_per_key));
    return units;
}

CloudScheduler::CloudScheduler(const CloudServerConfig& config) : config_(config) {
    CHECK_GE(config_.steps_per_key, 2)
        << "CloudScheduler: steps_per_key 至少为 2（dirty key 需 1 步 LUT + 1 步积分）";
    CHECK_GE(config_.boot_up_steps, 3)
        << "CloudScheduler: boot_up_steps 至少为 3（噪声上传 / 初始 LUT / 首 key 各 1 步）";

    units_ = ComputeCloudWorkUnits(config_);

    // boot：按工作量比例把 N 步分给上传 / 初始 LUT / 首个 key，每阶段至少 1 步。
    const int boot_steps = config_.boot_up_steps;
    int upload_steps = static_cast<int>(
        CeilDiv(static_cast<uint64_t>(boot_steps) * units_.upload, units_.boot_total));
    upload_steps = std::clamp(upload_steps, 1, boot_steps - 2);
    const int remaining_steps = boot_steps - upload_steps;
    int lut_steps = static_cast<int>(
        CeilDiv(static_cast<uint64_t>(remaining_steps) * units_.lut, units_.key_worst));
    lut_steps = std::clamp(lut_steps, 1, remaining_steps - 1);

    boot_upload_steps_ = upload_steps;
    boot_lut_steps_ = lut_steps;
    boot_march_steps_ = remaining_steps - lut_steps;
    CHECK_EQ(boot_upload_steps_ + boot_lut_steps_ + boot_march_steps_, boot_steps);

    Reset();
}

void CloudScheduler::Reset() {
    in_boot_ = true;
    boot_step_ = 0;
    key_step_ = 0;
    key_lut_dirty_ = false;
    key_lut_steps_ = 0;
    key_march_steps_ = 0;
    output_ready_ = false;
    completed_units_ = 0;
}

CloudStepPlan CloudScheduler::Advance(bool lut_dirty) {
    CloudStepPlan plan;

    if (in_boot_) {
        const int step = boot_step_;
        plan.is_boot = true;
        if (step < boot_upload_steps_) {
            const Band band = ComputeBand(config_.noise_resolution, boot_upload_steps_, step);
            plan.task = CloudStepPlan::Task::kUploadNoise;
            plan.band_begin = band.begin;
            plan.band_end = band.end;
            plan.work_units = static_cast<uint64_t>(config_.noise_resolution) *
                              config_.noise_resolution * (band.end - band.begin);
        } else if (step < boot_upload_steps_ + boot_lut_steps_) {
            const int lut_index = step - boot_upload_steps_;
            const Band band = ComputeBand(config_.lut_depth, boot_lut_steps_, lut_index);
            plan.task = CloudStepPlan::Task::kBakeLut;
            plan.band_begin = band.begin;
            plan.band_end = band.end;
            plan.work_units = static_cast<uint64_t>(config_.lut_width) *
                              config_.lut_height * (band.end - band.begin) *
                              static_cast<uint64_t>(1 + config_.sun_taps);
            plan.key_begin = (lut_index == 0);
            plan.lut_dirty = true;  // 初始 LUT 必建
        } else {
            const int march_index = step - boot_upload_steps_ - boot_lut_steps_;
            const Band band = ComputeBand(config_.max_march_steps, boot_march_steps_, march_index);
            plan.task = CloudStepPlan::Task::kMarch;
            plan.band_begin = band.begin;
            plan.band_end = band.end;
            plan.work_units = static_cast<uint64_t>(config_.equirect_width) *
                              config_.equirect_height * (band.end - band.begin);
            plan.lut_dirty = true;  // 首个 key 与初始 LUT 同一 snapshot
        }
        plan.key_end = (step == config_.boot_up_steps - 1);

        completed_units_ += plan.work_units;
        CHECK_LE(completed_units_, units_.boot_total);
        ++boot_step_;
        if (boot_step_ == config_.boot_up_steps) {
            CHECK_EQ(completed_units_, units_.boot_total);
            in_boot_ = false;
            output_ready_ = true;
            key_step_ = 0;
        }
        return plan;
    }

    // 稳态：每个 key 恰 B 步。
    if (key_step_ == 0) {
        key_lut_dirty_ = lut_dirty;
        if (key_lut_dirty_) {
            key_lut_steps_ = ChooseDirtyLutSteps(config_);
        } else {
            key_lut_steps_ = 0;
        }
        key_march_steps_ = config_.steps_per_key - key_lut_steps_;
    }

    plan.is_boot = false;
    plan.lut_dirty = key_lut_dirty_;
    plan.key_begin = (key_step_ == 0);
    plan.key_end = (key_step_ == config_.steps_per_key - 1);
    if (key_step_ < key_lut_steps_) {
        const Band band = ComputeBand(config_.lut_depth, key_lut_steps_, key_step_);
        plan.task = CloudStepPlan::Task::kBakeLut;
        plan.band_begin = band.begin;
        plan.band_end = band.end;
        plan.work_units = static_cast<uint64_t>(config_.lut_width) * config_.lut_height *
                          (band.end - band.begin) *
                          static_cast<uint64_t>(1 + config_.sun_taps);
    } else {
        const int march_index = key_step_ - key_lut_steps_;
        const Band band = ComputeBand(config_.max_march_steps, key_march_steps_, march_index);
        plan.task = CloudStepPlan::Task::kMarch;
        plan.band_begin = band.begin;
        plan.band_end = band.end;
        plan.work_units = static_cast<uint64_t>(config_.equirect_width) *
                          config_.equirect_height * (band.end - band.begin);
    }
    ++key_step_;
    if (key_step_ == config_.steps_per_key) {
        key_step_ = 0;
    }
    return plan;
}

bool CloudScheduler::OutputReady() const {
    return output_ready_;
}

CloudBuildProgress CloudScheduler::BuildProgress() const {
    CloudBuildProgress progress;
    progress.completed_units = completed_units_;
    progress.total_units = units_.boot_total;
    return progress;
}

CloudServerImpl::CloudServerImpl(const Config& config)
    : config_(config), scheduler_(config), units_(ComputeCloudWorkUnits(config)) {
    CHECK_GT(config_.equirect_width, 0);
    CHECK_GT(config_.equirect_height, 0);
    CHECK_EQ(static_cast<int64_t>(config_.equirect_width),
             2LL * config_.equirect_height)
        << "CloudServer: equirect 必须 2:1";
    CHECK_GE(config_.steps_per_key, 2)
        << "CloudServer: steps_per_key 至少为 2（dirty key 需 1 步 LUT + 1 步积分）";
    CHECK_GE(config_.boot_up_steps, 3)
        << "CloudServer: boot_up_steps 至少为 3（噪声上传 / 初始 LUT / 首 key 各 1 步）";
    CHECK_GT(config_.noise_resolution, 0);
    CHECK_LE(config_.noise_resolution, 256)
        << "CloudServer: noise_resolution 过大（设计上限 256；默认 128）";
    CHECK_GT(config_.period_m, 0.0f);
    CHECK_GT(config_.cloud_top_m, config_.cloud_base_m);
    CHECK_GT(config_.sigma_ext_per_m, 0.0f);
    CHECK_GT(config_.max_dist_m, 0.0f);
    CHECK_GT(config_.max_march_steps, 0);
    CHECK_GT(config_.lut_width, 0);
    CHECK_GT(config_.lut_height, 0);
    CHECK_GT(config_.lut_depth, 0);
    CHECK_GT(config_.sun_taps, 0);
    CHECK_GT(config_.sun_tap_step_m, 0.0f);
}

CloudServerImpl::~CloudServerImpl() {
    Finalize();
}

void CloudServerImpl::Init(TextureManager& texture_manager, ShaderManager& shader_manager) {
    CHECK(!initialized_) << "CloudServer::Init: 只能调用一次";
    CHECK_NE(config_.weather_tex_id, 0u)
        << "CloudServer::Init: weather_tex_id 未设置（0 不是合法纹理 id）";
    int weather_w = 0;
    int weather_h = 0;
    CHECK(texture_manager.GetSize(config_.weather_tex_id, &weather_w, &weather_h))
        << "CloudServer::Init: weather_tex_id=" << config_.weather_tex_id
        << " 未在 TextureManager 注册";

    texture_manager_ = &texture_manager;
    shader_manager_ = &shader_manager;

    const int eq_w = config_.equirect_width;
    const int eq_h = config_.equirect_height;
    const int nr = config_.noise_resolution;
    noise_texture_id_ = texture_manager.CreateTexture3D(
        nr, nr, nr, TextureFormat::kR8, TextureWrap::kRepeat);
    // LUT 的 xz 周期采样用 repeat；w（高度）在 shader 里 clamp 到层中心。
    lut_texture_id_ = texture_manager.CreateTexture3D(
        config_.lut_width, config_.lut_height, config_.lut_depth, TextureFormat::kRG8,
        TextureWrap::kRepeat);
    carry_texture_ids_[0] = texture_manager.CreateRenderTarget2D(
        config_.lut_width, config_.lut_height, TextureFormat::kRGBA32F);
    carry_texture_ids_[1] = texture_manager.CreateRenderTarget2D(
        config_.lut_width, config_.lut_height, TextureFormat::kRGBA32F);
    ready_texture_ids_[0] = texture_manager.CreateRenderTarget2D(eq_w, eq_h, TextureFormat::kRGBA32F);
    ready_texture_ids_[1] = texture_manager.CreateRenderTarget2D(eq_w, eq_h, TextureFormat::kRGBA32F);
    state_texture_ids_[0] = texture_manager.CreateRenderTarget2D(eq_w, eq_h, TextureFormat::kRGBA32F);
    state_texture_ids_[1] = texture_manager.CreateRenderTarget2D(eq_w, eq_h, TextureFormat::kRGBA32F);
    output_texture_id_ = texture_manager.CreateRenderTarget2D(eq_w, eq_h, TextureFormat::kRGBA32F);

    const std::string lut_fs =
        std::string("#version 330 core\n") + kCloudDensityGlsl + kCloudLutMainGlsl;
    lut_program_ = shader_manager.GetOrCreate(
        "cloud_lut", {kCloudFullscreenVs, lut_fs.c_str()});
    const std::string march_fs =
        std::string("#version 330 core\n") + kCloudDensityGlsl + kCloudMarchMainGlsl;
    march_program_ = shader_manager.GetOrCreate(
        "cloud_march", {kCloudFullscreenVs, march_fs.c_str()});
    blend_program_ = shader_manager.GetOrCreate(
        "cloud_blend", {kCloudFullscreenVs, kCloudBlendFs});
    u_weather_ = shader_manager.GetUniform(lut_program_, "uWeather");
    u_noise_ = shader_manager.GetUniform(lut_program_, "uNoise");
    u_carry_in_ = shader_manager.GetUniform(lut_program_, "uCarryIn");
    u_period_m_ = shader_manager.GetUniform(lut_program_, "uPeriodM");
    u_base_m_ = shader_manager.GetUniform(lut_program_, "uBaseM");
    u_top_m_ = shader_manager.GetUniform(lut_program_, "uTopM");
    u_sigma_ext_ = shader_manager.GetUniform(lut_program_, "uSigmaExt");
    u_sun_dir_ = shader_manager.GetUniform(lut_program_, "uSunDir");
    u_sun_tap_step_ = shader_manager.GetUniform(lut_program_, "uSunTapStep");
    u_sun_taps_ = shader_manager.GetUniform(lut_program_, "uSunTaps");
    u_lut_w_ = shader_manager.GetUniform(lut_program_, "uLutW");
    u_lut_h_ = shader_manager.GetUniform(lut_program_, "uLutH");
    u_lut_d_ = shader_manager.GetUniform(lut_program_, "uLutD");
    u_layer_ = shader_manager.GetUniform(lut_program_, "uLayer");

    glGenFramebuffers(1, &work_fbo_);
    CHECK_NE(work_fbo_, 0u);

    scheduler_.Reset();
    build_completed_units_ = 0;
    lut_build_active_ = false;
    carry_src_ = 0;
    snapshot_ = CloudInput{};
    ready_count_ = 0;
    ready_oldest_ = 0;
    march_src_ = -1;
    key_steps_done_ = 0;
    output_ready_ = false;
    initialized_ = true;
}

void CloudServerImpl::ReleaseOwnedTextures() {
    if (texture_manager_ == nullptr) {
        return;
    }
    TextureManager& tm = *texture_manager_;
    if (output_texture_id_ != 0) {
        tm.Release(output_texture_id_);
    }
    for (uint32_t id : state_texture_ids_) {
        if (id != 0) {
            tm.Release(id);
        }
    }
    for (uint32_t id : ready_texture_ids_) {
        if (id != 0) {
            tm.Release(id);
        }
    }
    for (uint32_t id : carry_texture_ids_) {
        if (id != 0) {
            tm.Release(id);
        }
    }
    if (lut_texture_id_ != 0) {
        tm.Release(lut_texture_id_);
    }
    if (noise_texture_id_ != 0) {
        tm.Release(noise_texture_id_);
    }
    output_texture_id_ = 0;
    state_texture_ids_[0] = state_texture_ids_[1] = 0;
    ready_texture_ids_[0] = ready_texture_ids_[1] = 0;
    carry_texture_ids_[0] = carry_texture_ids_[1] = 0;
    lut_texture_id_ = 0;
    noise_texture_id_ = 0;
}

void CloudServerImpl::UploadNoiseBand(int z_begin, int z_end) {
    CHECK(texture_manager_ != nullptr);
    std::vector<unsigned char> band;
    GeneratePeriodicNoiseBand(config_.noise_resolution, z_begin, z_end, &band);
    texture_manager_->UploadTexture3DRegion(noise_texture_id_, z_begin, z_end, band.data());
}

void CloudServerImpl::BeginLutBake(const CloudInput& input) {
    CHECK(texture_manager_ != nullptr);
    sun_dir_ = input.sun_dir.Unit();

    // 清空两张 carry（光深 τ 从 0 开始），carry_src_ = 0 作为第一个读源。
    glBindFramebuffer(GL_FRAMEBUFFER, work_fbo_);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glViewport(0, 0, config_.lut_width, config_.lut_height);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, 0, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    for (uint32_t id : carry_texture_ids_) {
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                               texture_manager_->GetGLTexture(id), 0);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    carry_src_ = 0;
    lut_build_active_ = true;
}

void CloudServerImpl::BakeLutBand(int z_begin, int z_end) {
    CHECK(lut_build_active_) << "BakeLutBand: 需先 BeginLutBake";
    CHECK(texture_manager_ != nullptr);
    CHECK_NE(lut_program_, 0u);

    const unsigned int weather_gl = texture_manager_->GetGLTexture(config_.weather_tex_id);
    const unsigned int noise_gl = texture_manager_->GetGLTexture(noise_texture_id_);
    const unsigned int lut_gl = texture_manager_->GetGLTexture(lut_texture_id_);
    CHECK_NE(weather_gl, 0u);
    CHECK_NE(noise_gl, 0u);
    CHECK_NE(lut_gl, 0u);

    glUseProgram(lut_program_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, weather_gl);
    glUniform1i(u_weather_, 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_3D, noise_gl);
    glUniform1i(u_noise_, 1);
    glUniform1f(u_period_m_, config_.period_m);
    glUniform1f(u_base_m_, config_.cloud_base_m);
    glUniform1f(u_top_m_, config_.cloud_top_m);
    glUniform1f(u_sigma_ext_, config_.sigma_ext_per_m);
    glUniform3f(u_sun_dir_, sun_dir_.x(), sun_dir_.y(), sun_dir_.z());
    glUniform1f(u_sun_tap_step_, config_.sun_tap_step_m);
    glUniform1i(u_sun_taps_, config_.sun_taps);
    glUniform1i(u_lut_w_, config_.lut_width);
    glUniform1i(u_lut_h_, config_.lut_height);
    glUniform1i(u_lut_d_, config_.lut_depth);

    glBindFramebuffer(GL_FRAMEBUFFER, work_fbo_);
    glViewport(0, 0, config_.lut_width, config_.lut_height);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);

    const GLenum bufs[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    for (int z = z_begin; z < z_end; ++z) {
        // 每层都重绑 carry_in：carry_src_ 上一轮已切换，读的是「上一层刚写出的」τ。
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D,
                      texture_manager_->GetGLTexture(carry_texture_ids_[carry_src_]));
        glUniform1i(u_carry_in_, 2);
        const unsigned int carry_out_gl =
            texture_manager_->GetGLTexture(carry_texture_ids_[1 - carry_src_]);
        glFramebufferTexture3D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_3D, lut_gl, 0, z);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, carry_out_gl, 0);
        glDrawBuffers(2, bufs);
        CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), GL_FRAMEBUFFER_COMPLETE)
            << "CloudServer LUT bake FBO 不完整";
        glUniform1i(u_layer_, z);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        carry_src_ = 1 - carry_src_;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_3D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);

    GLenum err = glGetError();
    CHECK_EQ(err, GL_NO_ERROR) << "CloudServer: GL error after BakeLutBand, code=" << err;
}

void CloudServerImpl::RenderMarchSlice(int ray_begin, int ray_end, bool init_state) {
    CHECK(texture_manager_ != nullptr);
    CHECK(shader_manager_ != nullptr);
    CHECK_NE(march_program_, 0u);
    const int out_idx = (init_state || march_src_ < 0) ? 0 : (1 - march_src_);
    const int in_idx = 1 - out_idx;
    const unsigned int out_gl =
        texture_manager_->GetGLTexture(state_texture_ids_[out_idx]);
    const unsigned int in_gl = texture_manager_->GetGLTexture(state_texture_ids_[in_idx]);
    const unsigned int weather_gl =
        texture_manager_->GetGLTexture(config_.weather_tex_id);
    const unsigned int noise_gl = texture_manager_->GetGLTexture(noise_texture_id_);
    const unsigned int lut_gl = texture_manager_->GetGLTexture(lut_texture_id_);
    CHECK_NE(out_gl, 0u);
    CHECK_NE(in_gl, 0u);
    CHECK_NE(weather_gl, 0u);
    CHECK_NE(noise_gl, 0u);
    CHECK_NE(lut_gl, 0u);

    ShaderManager& sm = *shader_manager_;
    const auto loc = [&](const char* name) { return sm.GetUniform(march_program_, name); };
    glUseProgram(march_program_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, in_gl);
    glUniform1i(loc("uStateIn"), 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, weather_gl);
    glUniform1i(loc("uWeather"), 1);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_3D, noise_gl);
    glUniform1i(loc("uNoise"), 2);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_3D, lut_gl);
    glUniform1i(loc("uLut"), 3);

    const CloudInput& in = snapshot_;
    const Vec3f sun = in.sun_dir.Unit();
    glUniform3f(loc("uObserver"), in.observer_pos.x(), in.observer_pos.y(),
                in.observer_pos.z());
    glUniform1i(loc("uEqW"), config_.equirect_width);
    glUniform1i(loc("uEqH"), config_.equirect_height);
    glUniform1i(loc("uMaxSteps"), config_.max_march_steps);
    glUniform1i(loc("uRayBegin"), ray_begin);
    glUniform1i(loc("uRayEnd"), ray_end);
    glUniform1i(loc("uInit"), init_state ? 1 : 0);
    glUniform1f(loc("uMaxDistM"), config_.max_dist_m);
    glUniform3f(loc("uSunDir"), sun.x(), sun.y(), sun.z());
    glUniform3f(loc("uSunColor"), in.sun_color.x(), in.sun_color.y(), in.sun_color.z());
    glUniform3f(loc("uSkyAmbTop"), in.sky_amb_top.x(), in.sky_amb_top.y(),
                in.sky_amb_top.z());
    glUniform3f(loc("uSkyAmbHorizon"), in.sky_amb_horizon.x(), in.sky_amb_horizon.y(),
                in.sky_amb_horizon.z());
    glUniform3f(loc("uGroundColor"), in.ground_color.x(), in.ground_color.y(),
                in.ground_color.z());
    glUniform1f(loc("uAmbGain"), in.amb_gain);
    glUniform1f(loc("uBounceGain"), in.bounce_gain);
    glUniform1f(loc("uHazeScaleM"), in.haze_scale_m);
    glUniform1f(loc("uPeriodM"), config_.period_m);
    glUniform1f(loc("uBaseM"), config_.cloud_base_m);
    glUniform1f(loc("uTopM"), config_.cloud_top_m);
    glUniform1f(loc("uSigmaExt"), config_.sigma_ext_per_m);

    glBindFramebuffer(GL_FRAMEBUFFER, work_fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, out_gl, 0);
    // 显式解绑 attachment1：LUT 阶段遗留的 carry 是 256×256，llvmpipe 会把有效渲染区
    // 裁到所有已挂附件的交集尺寸（不同附件尺寸会缩成 256×256）。
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, 0, 0);
    const GLenum buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &buf);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), GL_FRAMEBUFFER_COMPLETE)
        << "CloudServer march FBO 不完整";
    glViewport(0, 0, config_.equirect_width, config_.equirect_height);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_3D, 0);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_3D, 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glUseProgram(0);

    GLenum err = glGetError();
    CHECK_EQ(err, GL_NO_ERROR) << "CloudServer: GL error after RenderMarchSlice, code=" << err;
    march_src_ = out_idx;
}

void CloudServerImpl::UpdateBlendOutput(float alpha, bool two_ready) {
    CHECK(ready_count_ >= 1);
    CHECK(texture_manager_ != nullptr);
    CHECK(shader_manager_ != nullptr);
    CHECK_NE(blend_program_, 0u);
    const uint32_t a_id = ready_texture_ids_[ready_oldest_];
    const uint32_t b_id = ready_texture_ids_[ready_oldest_ ^ 1];
    const unsigned int a_gl = texture_manager_->GetGLTexture(a_id);
    const unsigned int b_gl = texture_manager_->GetGLTexture(b_id);
    const unsigned int out_gl = texture_manager_->GetGLTexture(output_texture_id_);
    CHECK_NE(a_gl, 0u);
    CHECK_NE(b_gl, 0u);
    CHECK_NE(out_gl, 0u);

    ShaderManager& sm = *shader_manager_;
    const auto loc = [&](const char* name) { return sm.GetUniform(blend_program_, name); };
    glUseProgram(blend_program_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, a_gl);
    glUniform1i(loc("uA"), 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, b_gl);
    glUniform1i(loc("uB"), 1);
    glUniform1f(loc("uAlpha"), alpha);
    glUniform1i(loc("uTwo"), two_ready ? 1 : 0);

    glBindFramebuffer(GL_FRAMEBUFFER, work_fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, out_gl, 0);
    // 同 march：解绑 LUT 遗留的 attachment1（尺寸不同会裁渲染区）。
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, 0, 0);
    const GLenum buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &buf);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), GL_FRAMEBUFFER_COMPLETE)
        << "CloudServer blend FBO 不完整";
    glViewport(0, 0, config_.equirect_width, config_.equirect_height);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glUseProgram(0);

    GLenum err = glGetError();
    CHECK_EQ(err, GL_NO_ERROR) << "CloudServer: GL error after UpdateBlendOutput, code=" << err;
}

void CloudServerImpl::FinishKey() {
    CHECK_GE(march_src_, 0);
    CHECK_LT(march_src_, 2);
    const int src = march_src_;
    if (ready_count_ == 0) {
        std::swap(state_texture_ids_[src], ready_texture_ids_[0]);
        ready_count_ = 1;
        ready_oldest_ = 0;
    } else if (ready_count_ == 1) {
        std::swap(state_texture_ids_[src], ready_texture_ids_[1]);
        ready_count_ = 2;
        // ready_oldest_ 仍为 0：K0 较旧、K1 较新。
    } else {
        const int slot = ready_oldest_;
        std::swap(state_texture_ids_[src], ready_texture_ids_[slot]);
        ready_oldest_ = 1 - ready_oldest_;
    }
    march_src_ = -1;
}

void CloudServerImpl::Step(const CloudInput& input) {
    CHECK(initialized_) << "CloudServer::Step: 需先 Init()";
    CHECK_GT(input.sun_dir.Norm(), 0.0f)
        << "CloudServer::Step: sun_dir 不能为零向量";
    CHECK(std::isfinite(input.time_s)) << "CloudServer::Step: time_s 必须有限";
    CHECK_GT(input.haze_scale_m, 0.0f)
        << "CloudServer::Step: haze_scale_m 未设置（0 不是合法尺度，必须 > 0）";
    CHECK_GE(input.amb_gain, 0.0f) << "CloudServer::Step: amb_gain 不能为负";
    CHECK_GE(input.bounce_gain, 0.0f) << "CloudServer::Step: bounce_gain 不能为负";

    GlStateGuard gl_state;
    // M3：LUT 暂按每个 key 都 dirty（最坏预算）执行；太阳量化懒更新留后续优化。
    const CloudStepPlan plan = scheduler_.Advance(/*lut_dirty=*/true);
    if (plan.key_begin) {
        snapshot_ = input;
        key_steps_done_ = 0;
    }

    switch (plan.task) {
        case CloudStepPlan::Task::kUploadNoise:
            UploadNoiseBand(plan.band_begin, plan.band_end);
            break;
        case CloudStepPlan::Task::kBakeLut:
            if (plan.key_begin) {
                BeginLutBake(snapshot_);
            }
            BakeLutBand(plan.band_begin, plan.band_end);
            break;
        case CloudStepPlan::Task::kMarch:
            RenderMarchSlice(plan.band_begin, plan.band_end, plan.band_begin == 0);
            break;
        case CloudStepPlan::Task::kNone:
            break;
    }

    if (plan.is_boot) {
        build_completed_units_ += plan.work_units;
        if (plan.key_end) {
            FinishKey();  // K0 -> ready[0]
            output_ready_ = true;
            UpdateBlendOutput(0.0f, /*two_ready=*/false);
        }
        return;
    }

    // 稳态：每步按当前 key 进度更新 b_out；key 完成后再轮转 ready。
    ++key_steps_done_;
    if (ready_count_ >= 1) {
        const float alpha = std::clamp(
            static_cast<float>(key_steps_done_) / static_cast<float>(config_.steps_per_key),
            0.0f, 1.0f);
        UpdateBlendOutput(alpha, /*two_ready=*/ready_count_ >= 2);
    }
    if (plan.key_end) {
        FinishKey();
    }
}

std::optional<uint32_t> CloudServerImpl::Output() const {
    if (!initialized_ || !output_ready_) {
        return std::nullopt;
    }
    return output_texture_id_;
}

CloudBuildProgress CloudServerImpl::BuildProgress() const {
    if (!initialized_) {
        return CloudBuildProgress{};
    }
    return CloudBuildProgress{build_completed_units_, units_.boot_total};
}

void CloudServerImpl::Invalidate() {
    CHECK(initialized_) << "CloudServer::Invalidate: 需先 Init()";
    scheduler_.Reset();
    build_completed_units_ = 0;
    lut_build_active_ = false;
    carry_src_ = 0;
    ready_count_ = 0;
    ready_oldest_ = 0;
    march_src_ = -1;
    key_steps_done_ = 0;
    output_ready_ = false;
}

void CloudServerImpl::Finalize() {
    if (!initialized_) {
        return;
    }
    if (work_fbo_ != 0) {
        glDeleteFramebuffers(1, &work_fbo_);
        work_fbo_ = 0;
    }
    ReleaseOwnedTextures();
    shader_manager_ = nullptr;
    texture_manager_ = nullptr;
    scheduler_.Reset();
    build_completed_units_ = 0;
    lut_build_active_ = false;
    carry_src_ = 0;
    ready_count_ = 0;
    ready_oldest_ = 0;
    march_src_ = -1;
    key_steps_done_ = 0;
    output_ready_ = false;
    initialized_ = false;
}

// ---- 用户可见的 CloudServer（interface/cloud_server.h）：pimpl 转发到 CloudServerImpl ----

class CloudServer::Impl final : public CloudServerImpl {
public:
    using CloudServerImpl::CloudServerImpl;
};

CloudServer::CloudServer(const CloudServerConfig& config)
    : impl_(std::make_unique<Impl>(config)) {}

CloudServer::~CloudServer() = default;

void CloudServer::Init(TextureManager& texture_manager, ShaderManager& shader_manager) {
    CHECK(impl_ != nullptr);
    impl_->Init(texture_manager, shader_manager);
}

void CloudServer::Step(const CloudInput& input) {
    CHECK(impl_ != nullptr);
    impl_->Step(input);
}

std::optional<uint32_t> CloudServer::Output() const {
    if (impl_ == nullptr) {
        return std::nullopt;
    }
    return impl_->Output();
}

CloudBuildProgress CloudServer::BuildProgress() const {
    if (impl_ == nullptr) {
        return CloudBuildProgress{};
    }
    return impl_->BuildProgress();
}

void CloudServer::Invalidate() {
    CHECK(impl_ != nullptr);
    impl_->Invalidate();
}

void CloudServer::Finalize() {
    if (impl_ != nullptr) {
        impl_->Finalize();
    }
}

}  // namespace jpov
