// JPOV 云布局实现。见 cloud_layout.h。

#include "tools/jpov/src/skydome/cloud_layout.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include <glog/logging.h>

namespace jpov {

namespace {

constexpr double kPi = 3.14159265358979323846;

float Rand01(uint32_t seed, uint32_t index) {
    uint32_t x = seed * 747796405u + index * 2891336453u;
    x ^= x >> 17;
    x *= 0xed5ad4bbu;
    x ^= x >> 11;
    x *= 0xac4c1b51u;
    x ^= x >> 15;
    return static_cast<float>(x & 0xFFFFFFu) / static_cast<float>(0x1000000);
}

float RandRange(uint32_t seed, uint32_t index, float lo, float hi) {
    return lo + (hi - lo) * Rand01(seed, index);
}

// 周期值噪声：格点索引按 period 回绕 ⇒ 世界周期 = period / frequency。
// 云量掩膜必须在**风轴**上可周期重复，否则时间回绕时云会跳变。
float PeriodicValueNoise2(float x, float z, uint32_t seed, int period) {
    CHECK_GE(period, 1);
    const float fx = std::floor(x);
    const float fz = std::floor(z);
    const int ix = static_cast<int>(fx);
    const int iz = static_cast<int>(fz);
    float tx = x - fx;
    float tz = z - fz;
    tx = tx * tx * (3.0f - 2.0f * tx);
    tz = tz * tz * (3.0f - 2.0f * tz);

    auto wrap = [period](int v) {
        const int r = v % period;
        return (r < 0) ? (r + period) : r;
    };
    auto at = [seed, &wrap](int a, int b) {
        const int wa = wrap(a);
        const int wb = wrap(b);
        const uint32_t h = seed * 73856093u ^
                           static_cast<uint32_t>(wa) * 19349663u ^
                           static_cast<uint32_t>(wb) * 83492791u;
        return Rand01(h, 0u);
    };

    const float n00 = at(ix, iz);
    const float n10 = at(ix + 1, iz);
    const float n01 = at(ix, iz + 1);
    const float n11 = at(ix + 1, iz + 1);
    const float a = n00 + (n10 - n00) * tx;
    const float b = n01 + (n11 - n01) * tx;
    return a + (b - a) * tz;
}

float WrapToRange(float value, float radius) {
    const float span = 2.0f * radius;
    return value - span * std::floor((value + radius) / span);
}

}  // namespace

void BuildCloudPuffs(const CloudLayer& layer,
                     uint32_t seed,
                     double time_s,
                     std::vector<CloudPuff>* out /*output*/) {
    CHECK(out != nullptr);
    out->clear();

    // 输入钳制：Renderer 已做语义 CHECK；这里只保证数值不产生 0/负尺寸。
    const float field_radius = std::max(layer.field_radius_m, 500.0f);
    const float field_near = std::min(6000.0f, field_radius * 0.45f);
    const float coverage = std::clamp(layer.coverage, 0.0f, 0.98f);
    const float thickness = std::max(layer.thickness_m, 40.0f);
    const float feature = std::max(layer.feature_scale_m, 40.0f);

    // 风（吹向）与风轴/横风轴。
    const float wind_rad =
        static_cast<float>(layer.wind_dir_deg * kPi / 180.0);
    const float wx = std::cos(wind_rad);
    const float wz = std::sin(wind_rad);
    const float px_axis = -wz;   // 横风轴（右手 90°）
    const float pz_axis = wx;

    // 云量掩膜：两个周期值噪声（大尺度云团 + 中尺度缝隙）。
    // 周期 = 2R（云盒在风轴上的回绕周期），保证平移回绕时图案逐位一致。
    const int big_period = 4;
    const float mask_scale = static_cast<float>(big_period) / (2.0f * field_radius);
    const int mid_period = 12;
    const float mid_scale = mask_scale * 3.0f;

    const int max_puffs = kMaxCloudPuffsPerLayer;
    const int rings = std::clamp(
        static_cast<int>(std::sqrt(static_cast<float>(max_puffs)) * 2.0f), 4, 14);
    const int per_ring = std::max(6, max_puffs * kCloudCandidateMultiplier / rings + 2);

    const float drift = static_cast<float>(
        std::fmod(static_cast<double>(layer.wind_speed_ms) * time_s,
                  static_cast<double>(2.0f * field_radius)));

    const float half_spread =
        0.5f * std::clamp(layer.field_spread_deg, 1.0f, 360.0f) *
        static_cast<float>(kPi / 180.0);
    const float azimuth_center =
        layer.field_azimuth_deg * static_cast<float>(kPi / 180.0);

    // 先把所有通过云量掩膜的候选都收下来，最后再**跨环均匀抽样**到 max_puffs。
    // 直接按环顺序截断会让云全挤在近处，地平线一带空掉。
    std::vector<CloudPuff> candidates;
    candidates.reserve(static_cast<size_t>(rings * per_ring));

    for (int r = 0; r < rings; ++r) {
        // 距离对数均匀：云海要一直退到地平线，等距圆环会让近处空一大片。
        const float t = (static_cast<float>(r) + 0.55f) / static_cast<float>(rings);
        const float radius =
            field_near * std::pow(field_radius / field_near, t);

        for (int k = 0; k < per_ring; ++k) {
            const uint32_t idx = static_cast<uint32_t>(r * 131 + k * 17);

            const float az_jitter = RandRange(seed, idx + 1, -0.35f, 0.35f);
            const float azimuth =
                azimuth_center + half_spread *
                    (-1.0f + 2.0f * ((static_cast<float>(k) + 0.5f + az_jitter) /
                                     static_cast<float>(per_ring)));
            const float rr = radius * RandRange(seed, idx + 2, 0.86f, 1.14f);

            const float base_x = std::cos(azimuth) * rr;
            const float base_z = std::sin(azimuth) * rr;

            // 风轴平流 + 回绕：u 是沿风坐标，v 是横风坐标。
            const float u0 = base_x * wx + base_z * wz;
            const float v0 = base_x * px_axis + base_z * pz_axis;
            const float u = WrapToRange(u0 - drift, field_radius);

            // 云量掩膜在**回绕后的风轴坐标**上求值（噪声本身以 2R 为周期）。
            const float n_big = PeriodicValueNoise2(
                u * mask_scale, v0 * mask_scale, seed, big_period);
            const float n_mid = PeriodicValueNoise2(
                u * mid_scale + 19.0f, v0 * mid_scale - 7.0f,
                seed + 1u, mid_period);
            const float mask = 0.68f * n_big + 0.32f * n_mid;
            // 值噪声实测分布约 [0.18, 0.82]；归一化后按阈值筛选，保留比例 ≈ coverage。
            const float mask_norm =
                std::clamp((mask - 0.18f) / 0.64f, 0.0f, 1.0f);
            if (mask_norm < 1.0f - coverage) {
                continue;
            }

            const float world_x = u * wx + v0 * px_axis;
            const float world_z = u * wz + v0 * pz_axis;

            const float size_jitter = RandRange(seed, idx + 3, 0.55f, 1.75f);
            const float dist_scale = std::clamp(radius / 12000.0f, 0.45f, 2.0f);
            const float half_w =
                feature * size_jitter * dist_scale * (1.0f + 0.55f * (n_big - 0.5f));
            const float half_h =
                std::max(thickness * 0.5f * RandRange(seed, idx + 8, 0.75f, 1.15f),
                         30.0f);

            // 高度：层中心 + 层内抖动（同层不能是一块平板上的一条线）。
            const float layer_y = layer.altitude_m + thickness * 0.5f;
            const float y_jitter =
                RandRange(seed, idx + 4, -0.18f, 0.18f) * thickness;

            CloudPuff puff;
            puff.center = Vec3f{world_x, layer_y + y_jitter, world_z};
            puff.radii = Vec3f{half_w, half_h,
                               half_w * RandRange(seed, idx + 5, 0.82f, 1.18f)};
            puff.density = layer.medium.density *
                           RandRange(seed, idx + 6, 0.82f, 1.08f) *
                           (0.85f + 0.30f * (n_mid - 0.5f));
            puff.seed = Rand01(seed, idx + 7) * 97.0f;
            puff.yaw = RandRange(seed, idx + 9, 0.0f, 2.0f * static_cast<float>(kPi));
            puff.tilt = RandRange(seed, idx + 10, -0.5f, 0.5f);
            puff.sun_visibility = 1.0f;

            candidates.push_back(puff);
        }
    }

    if (static_cast<int>(candidates.size()) <= max_puffs) {
        *out = std::move(candidates);
        return;
    }
    // 确定性等距抽样：保留环/方位分布，不用随机数（同一帧可复现）。
    out->reserve(static_cast<size_t>(max_puffs));
    for (int i = 0; i < max_puffs; ++i) {
        const size_t index = static_cast<size_t>(i) * candidates.size() /
                             static_cast<size_t>(max_puffs);
        out->push_back(candidates[index]);
    }
}

}  // namespace jpov
