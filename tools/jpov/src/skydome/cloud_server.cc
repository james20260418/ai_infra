// JPOV CloudServer 成员函数实现 + CPU 调度器（M1）
//
// M0：接口与生命周期骨架（配置校验 / Init / Finalize 的幂等约定）。
// M1：CPU 调度器（CloudWorkUnits / CloudScheduler，纯 CPU 无 GL）。
// 纹理申请、切片、LUT 烘焙与 96 步积分见
// tools/jpov/docs/jpov_cloud_server_design.md（§6 生命周期、§7 切片）。

#include "tools/jpov/src/skydome/cloud_server.h"

#include <algorithm>
#include <cmath>
#include <memory>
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

CloudServerImpl::CloudServerImpl(const Config& config) : config_(config) {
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
    CHECK_GT(config_.period_m, 0.0f);
    CHECK_GT(config_.cloud_top_m, config_.cloud_base_m);
    CHECK_GT(config_.sigma_ext_per_m, 0.0f);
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

void CloudServerImpl::Init(TextureManager& texture_manager) {
    CHECK(!initialized_) << "CloudServer::Init: 只能调用一次";
    CHECK_NE(config_.weather_tex_id, 0u)
        << "CloudServer::Init: weather_tex_id 未设置（0 不是合法纹理 id）";
    int weather_w = 0;
    int weather_h = 0;
    CHECK(texture_manager.GetSize(config_.weather_tex_id, &weather_w, &weather_h))
        << "CloudServer::Init: weather_tex_id=" << config_.weather_tex_id
        << " 未在 TextureManager 注册";

    texture_manager_ = &texture_manager;
    initialized_ = true;
    // M2：向 TextureManager 申请全部自有纹理（空存储）：
    //   1x 3D R8 噪声  noise_resolution^3
    //   1x 3D RG8 LUT   lut_width x lut_height x lut_depth
    //   5x 2D equirect  equirect_width x equirect_height
    //     （2 ready + 2 ping-pong state + b_out；默认 RGBA32F，16F 待对比）
    //   并校验 weather_tex_id 已注册；随后由 Step() 切片推进数据上传与烘焙。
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
    // M2 / M3：按 CloudScheduler 的计划推进一个 step：
    //   构造期 → 噪声 3D 上传切片 / 初始 LUT 烘焙切片；
    //   稳态期 → 当前 key 的工作清单（LUT 脏则先 LUT，后 equirect 射线带积分），
    //            并更新 b_out 的跨 key 插值。
    (void)input;
}

std::optional<uint32_t> CloudServerImpl::Output() const {
    if (!initialized_) {
        return std::nullopt;
    }
    // M2 / M3：首个 key 完成后返回 b_out 的纹理 id；Invalidate() 后回到 nullopt。
    return std::nullopt;
}

CloudBuildProgress CloudServerImpl::BuildProgress() const {
    if (!initialized_) {
        return CloudBuildProgress{};
    }
    // M2：按 work unit 统计构建期（噪声上传 + 初始 LUT 烘培 + 首个 key）的
    // completed_units / total_units；第一个 key 发布时 completed_units == total_units。
    return CloudBuildProgress{};
}

void CloudServerImpl::Invalidate() {
    CHECK(initialized_) << "CloudServer::Invalidate: 需先 Init()";
    // M2：丢弃全部 ready key / 进行中的写缓冲，Output() 回到 nullopt。
}

void CloudServerImpl::Finalize() {
    if (!initialized_) {
        return;
    }
    // M2：逆序 tm.Release(...) 归还 Init() 申请的全部 7 张自有纹理；
    //   不释放借用的 weather 纹理。
    texture_manager_ = nullptr;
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

void CloudServer::Init(TextureManager& texture_manager) {
    CHECK(impl_ != nullptr);
    impl_->Init(texture_manager);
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
