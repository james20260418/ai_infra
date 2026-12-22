// JPOV CloudServer 成员函数实现（框架脚手架）
//
// 本 PR 只落接口与生命周期骨架（配置校验 / Init / Finalize 的幂等约定）。
// 纹理申请、切片、LUT 烘焙与 96 步积分见
// tools/jpov/docs/jpov_cloud_server_design.md（§6 生命周期、§7 切片）。

#include "tools/jpov/src/skydome/cloud_server.h"

#include <cmath>
#include <glog/logging.h>

namespace jpov {

CloudServer::CloudServer(const Config& config) : config_(config) {
    CHECK_GT(config_.equirect_width, 0);
    CHECK_GT(config_.equirect_height, 0);
    CHECK_EQ(config_.equirect_width, 2 * config_.equirect_height)
        << "CloudServer: equirect 必须 2:1";
    CHECK_GT(config_.steps_per_key, 0);
    CHECK_GT(config_.boot_up_steps, 0);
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

CloudServer::~CloudServer() {
    Finalize();
}

void CloudServer::Init(TextureManager& texture_manager) {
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
    // M1：向 TextureManager 申请全部自有纹理（空存储）：
    //   1x 3D R8 噪声  noise_resolution^3
    //   1x 3D RG8 LUT   lut_width x lut_height x lut_depth
    //   5x 2D equirect  equirect_width x equirect_height
    //     （2 ready + 2 ping-pong state + b_out；默认 RGBA32F，16F 待对比）
    //   并校验 weather_tex_id 已注册；随后由 Step() 切片推进数据上传与烘焙。
}

void CloudServer::Step(const CloudInput& input) {
    CHECK(initialized_) << "CloudServer::Step: 需先 Init()";
    CHECK_GT(input.sun_dir.Norm(), 0.0f)
        << "CloudServer::Step: sun_dir 不能为零向量";
    CHECK(std::isfinite(input.time_s)) << "CloudServer::Step: time_s 必须有限";
    CHECK_GT(input.haze_scale_m, 0.0f)
        << "CloudServer::Step: haze_scale_m 未设置（0 不是合法尺度，必须 > 0）";
    CHECK_GE(input.amb_gain, 0.0f) << "CloudServer::Step: amb_gain 不能为负";
    CHECK_GE(input.bounce_gain, 0.0f) << "CloudServer::Step: bounce_gain 不能为负";
    // M1：按工作量预算推进一个 step：
    //   构造期 → 噪声 3D 上传切片 / 初始 LUT 烘焙切片；
    //   稳态期 → 当前 key 的工作清单（LUT 脏则先 LUT，后 equirect 像素带积分），
    //            并更新 b_out 的跨 key 插值。
    (void)input;
}

std::optional<uint32_t> CloudServer::Output() const {
    if (!initialized_) {
        return std::nullopt;
    }
    // M1：首个 key 完成后返回 b_out 的纹理 id；Invalidate() 后回到 nullopt。
    return std::nullopt;
}

CloudServer::Progress CloudServer::BuildProgress() const {
    if (!initialized_) {
        return Progress{};
    }
    // M1：按 work unit 统计构建期（噪声上传 + 初始 LUT 烘培 + 首个 key）的
    // completed_units / total_units；第一个 key 发布时 completed_units == total_units。
    return Progress{};
}

void CloudServer::Invalidate() {
    CHECK(initialized_) << "CloudServer::Invalidate: 需先 Init()";
    // M1：丢弃全部 ready key / 进行中的写缓冲，Output() 回到 nullopt。
}

void CloudServer::Finalize() {
    if (!initialized_) {
        return;
    }
    // M1：逆序 tm.Release(...) 归还 Init() 申请的全部 7 张自有纹理；
    //   不释放借用的 weather 纹理。
    texture_manager_ = nullptr;
    initialized_ = false;
}

}  // namespace jpov
