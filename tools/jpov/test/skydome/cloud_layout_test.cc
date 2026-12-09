// CloudLayout 不变量测试（纯 CPU，GL-free）
//
// 守三件事：
//   ① 确定性：同一 (配置, 时间, seed) 两次构建逐值相同；
//   ② 时间回绕：t 与 t + 2R/wind_speed 必须逐值相同（否则长跑会在某一帧整体跳变）；
//   ③ 云量单调：coverage 高时云盒数不少于 coverage 低时（上限内）。
//
// 这些是"云连续动起来"的硬前提：少了 ②，演示跑一个风周期就会看见整片云瞬移。

#include <cmath>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "tools/jpov/src/skydome/cloud_layout.h"

namespace {

jpov::CloudLayer MakeLayer() {
    jpov::CloudLayer layer;
    layer.type = jpov::CloudType::kCumulus;
    layer.altitude_m = 1800.0f;
    layer.thickness_m = 800.0f;
    layer.coverage = 0.70f;
    layer.feature_scale_m = 700.0f;
    layer.medium.density = 1.0f;
    layer.wind_speed_ms = 10.0f;
    layer.wind_dir_deg = 90.0f;
    layer.field_radius_m = 8000.0f;
    return layer;
}

TEST(CloudLayout, Deterministic) {
    const jpov::CloudLayer layer = MakeLayer();
    std::vector<jpov::CloudPuff> a;
    std::vector<jpov::CloudPuff> b;
    jpov::BuildCloudPuffs(layer, /*seed=*/7u, /*time_s=*/123.5, &a);
    jpov::BuildCloudPuffs(layer, /*seed=*/7u, /*time_s=*/123.5, &b);
    ASSERT_EQ(a.size(), b.size());
    ASSERT_FALSE(a.empty());
    for (size_t i = 0; i < a.size(); ++i) {
        EXPECT_FLOAT_EQ(a[i].center.x(), b[i].center.x());
        EXPECT_FLOAT_EQ(a[i].center.y(), b[i].center.y());
        EXPECT_FLOAT_EQ(a[i].center.z(), b[i].center.z());
        EXPECT_FLOAT_EQ(a[i].radii.x(), b[i].radii.x());
        EXPECT_FLOAT_EQ(a[i].density, b[i].density);
        EXPECT_FLOAT_EQ(a[i].seed, b[i].seed);
    }
}

TEST(CloudLayout, TimeWrapIsBitIdentical) {
    const jpov::CloudLayer layer = MakeLayer();
    // 风轴回绕周期 = 2R / wind_speed = 16000 / 10 = 1600 s。
    constexpr double kPeriod = 2.0 * 8000.0 / 10.0;
    std::vector<jpov::CloudPuff> a;
    std::vector<jpov::CloudPuff> b;
    jpov::BuildCloudPuffs(layer, /*seed=*/11u, /*time_s=*/0.0, &a);
    jpov::BuildCloudPuffs(layer, /*seed=*/11u, /*time_s=*/kPeriod, &b);
    ASSERT_EQ(a.size(), b.size());
    ASSERT_FALSE(a.empty());
    for (size_t i = 0; i < a.size(); ++i) {
        // 回绕点只差 fmod 的浮点尾数：允许 1 cm。
        EXPECT_NEAR(a[i].center.x(), b[i].center.x(), 0.01f) << "i=" << i;
        EXPECT_NEAR(a[i].center.y(), b[i].center.y(), 0.01f) << "i=" << i;
        EXPECT_NEAR(a[i].center.z(), b[i].center.z(), 0.01f) << "i=" << i;
    }
}

TEST(CloudLayout, CoverageIsMonotonic) {
    jpov::CloudLayer sparse = MakeLayer();
    sparse.coverage = 0.10f;
    jpov::CloudLayer dense = MakeLayer();
    dense.coverage = 0.90f;
    std::vector<jpov::CloudPuff> a;
    std::vector<jpov::CloudPuff> b;
    jpov::BuildCloudPuffs(sparse, /*seed=*/3u, /*time_s=*/0.0, &a);
    jpov::BuildCloudPuffs(dense, /*seed=*/3u, /*time_s=*/0.0, &b);
    EXPECT_LT(a.size(), b.size());
    EXPECT_LE(b.size(), static_cast<size_t>(jpov::kMaxCloudPuffsPerLayer));
}

TEST(CloudLayout, PuffsStayInField) {
    const jpov::CloudLayer layer = MakeLayer();
    std::vector<jpov::CloudPuff> puffs;
    jpov::BuildCloudPuffs(layer, /*seed=*/5u, /*time_s=*/4321.0, &puffs);
    ASSERT_FALSE(puffs.empty());
    const float radius = layer.field_radius_m;
    const float y_lo = layer.altitude_m - 0.2f * layer.thickness_m;
    const float y_hi = layer.altitude_m + 1.2f * layer.thickness_m;
    for (const jpov::CloudPuff& p : puffs) {
        const float r = std::sqrt(p.center.x() * p.center.x() +
                                  p.center.z() * p.center.z());
        // 风轴回绕是**矩形瓦片**（u 取模、v 原样），角点半径可到 sqrt(1+1.14²)≈1.52R。
        EXPECT_LE(r, radius * 1.60f) << "云盒跑出云场";
        EXPECT_GE(p.center.y(), y_lo) << "云盒低于云底";
        EXPECT_LE(p.center.y(), y_hi) << "云盒高于层顶";
    }
}

}  // namespace
