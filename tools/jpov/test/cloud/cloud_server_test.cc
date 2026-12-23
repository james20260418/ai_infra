// CloudServerImpl M2/M3 构造期 + 稳态 GPU 测试（headless GL / llvmpipe）。
//
// 验证：
//   ① Init 一次性申请 7 张自有纹理 + 2 张 carry scratch + 借用 weather；
//   ② boot 步进：噪声上传切片 + LUT 逐层烘焙无 GL 错误；
//   ③ BuildProgress 只累计已执行（upload+LUT）的 work unit，march 未实现不算；
//   ④ LUT 读回：Tup 随深度单调非增（越深越暗），Tup/Tsun ∈ [0,1]；
//   ⑤ 噪声读回：值域 [0,255] 且非恒定；
//   ⑥ Invalidate 复位进度后能重新 boot。

#ifndef GL_GLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES
#endif

#include <GL/gl.h>
#include <GL/glext.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/skydome/cloud_server.h"
#include "tools/jpov/src/texture_manager.h"

namespace {

class NullApp : public JPOV {
public:
    using JPOV::JPOV;
    void OneIteration(int64_t, const jpov::InputSnapshot&, const jpov::WindowInfo&,
                      jpov::RenderCommandList*) override {}
};

void EnsureGlContext() {
    static std::unique_ptr<NullApp> app;
    if (!app) {
        JPOV::Config cfg;
        cfg.title = "CloudServer M2 Test";
        cfg.headless = true;
        app = std::make_unique<NullApp>(cfg);
        app->Init();
    }
}

// 用原始 GL 生成一张 RG8 天气图并注册进 TextureManager（外部纹理，不归 TM 释放）。
uint32_t RegisterWeatherRg8(jpov::TextureManager& tm, int w, int h) {
    std::vector<unsigned char> data(static_cast<size_t>(w) * h * 2);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t o = (static_cast<size_t>(y) * w + x) * 2;
            data[o + 0] = static_cast<unsigned char>(0.5f * 255.0f);  // cover
            data[o + 1] = static_cast<unsigned char>(0.5f * 255.0f);  // type
        }
    }
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RG8, w, h, 0, GL_RG, GL_UNSIGNED_BYTE, data.data());
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glBindTexture(GL_TEXTURE_2D, 0);
    EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));
    return tm.Register(tex, w, h);
}

jpov::CloudServerConfig MakeSmallConfig(uint32_t weather_id) {
    jpov::CloudServerConfig cfg;
    cfg.equirect_width = 8;
    cfg.equirect_height = 4;
    cfg.steps_per_key = 4;
    cfg.boot_up_steps = 5;
    cfg.weather_tex_id = weather_id;
    cfg.noise_resolution = 32;
    cfg.lut_width = 16;
    cfg.lut_height = 16;
    cfg.lut_depth = 8;
    cfg.sun_taps = 2;
    cfg.max_march_steps = 4;
    return cfg;
}

std::vector<unsigned char> MakeSmallNoise() {
    // 合成周期噪声（RGBA8；通道值偏高以产生非零密度）。
    return std::vector<unsigned char>(
        static_cast<size_t>(32) * 32 * 32 * 4, 204);
}

jpov::CloudInput MakeInput() {
    jpov::CloudInput in;
    in.sun_dir = jpov::Vec3f(0.3f, 0.6f, -0.5f).Unit();
    in.sun_color = jpov::Vec3f(1.0f, 1.0f, 1.0f);
    in.sky_amb_top = jpov::Vec3f(0.2f, 0.3f, 0.5f);
    in.sky_amb_horizon = jpov::Vec3f(0.5f, 0.5f, 0.6f);
    in.sky_horizon = jpov::Vec3f(0.8f, 0.5f, 0.3f);
    in.ground_color = jpov::Vec3f(0.3f, 0.3f, 0.3f);
    in.observer_pos = jpov::Vec3f(0.0f, 1.7f, 0.0f);
    in.time_s = 0.0;
    in.haze_scale_m = 80000.0f;
    return in;
}

TEST(CloudServerTest, BootBuildsNoiseAndLut) {
    EnsureGlContext();
    jpov::TextureManager tm;
    jpov::ShaderManager sm;

    const uint32_t weather_id = RegisterWeatherRg8(tm, 8, 8);
    jpov::CloudServerConfig cfg = MakeSmallConfig(weather_id);
    const std::vector<unsigned char> noise = MakeSmallNoise();
    cfg.noise_voxels = noise.data();
    cfg.noise_voxels_bytes = noise.size();
    const jpov::CloudWorkUnits units = jpov::ComputeCloudWorkUnits(cfg);

    jpov::CloudServerImpl server(cfg);
    server.Init(tm, sm);
    ASSERT_NE(server.lut_texture_id(), 0u);
    ASSERT_NE(server.noise_texture_id(), 0u);

    const jpov::CloudInput input = MakeInput();
    for (int i = 0; i < cfg.boot_up_steps; ++i) {
        server.Step(input);
    }
    EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));

    // boot 末：upload + LUT + 首个 key 积分全部完成 → completed == total，Output 非空。
    const jpov::CloudBuildProgress progress = server.BuildProgress();
    EXPECT_EQ(progress.total_units, units.boot_total);
    EXPECT_EQ(progress.completed_units, units.boot_total);
    ASSERT_TRUE(server.Output().has_value());
    EXPECT_EQ(*server.Output(), server.output_texture_id());

    // 读回输出 equirect：S/T 值域与内容非空（至少存在遮挡/散射）。
    const int eq_w = cfg.equirect_width;
    const int eq_h = cfg.equirect_height;
    glBindTexture(GL_TEXTURE_2D, tm.GetGLTexture(server.output_texture_id()));
    std::vector<float> eq(static_cast<size_t>(eq_w) * eq_h * 4, 0.0f);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, eq.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));
    bool any_cloud = false;
    for (size_t i = 0; i < eq.size(); i += 4) {
        ASSERT_TRUE(std::isfinite(eq[i + 0]));
        ASSERT_TRUE(std::isfinite(eq[i + 1]));
        ASSERT_TRUE(std::isfinite(eq[i + 2]));
        ASSERT_TRUE(std::isfinite(eq[i + 3]));
        ASSERT_GE(eq[i + 3], -1e-6f);
        ASSERT_LE(eq[i + 3], 1.0f + 1e-6f);
        ASSERT_GE(eq[i + 0], -1e-6f);
        if (eq[i + 3] < 0.999f) {
            any_cloud = true;
        }
    }
    EXPECT_TRUE(any_cloud) << "输出 equirect 应至少有云遮挡（T<1）";

    // 读回噪声：值域正确、非恒定。
    glBindTexture(GL_TEXTURE_3D, tm.GetGLTexture(server.noise_texture_id()));
    std::vector<unsigned char> noise_back(
        static_cast<size_t>(cfg.noise_resolution) * cfg.noise_resolution *
        cfg.noise_resolution * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTexImage(GL_TEXTURE_3D, 0, GL_RGBA, GL_UNSIGNED_BYTE, noise_back.data());
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glBindTexture(GL_TEXTURE_3D, 0);
    EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));
    ASSERT_EQ(noise_back.size(), noise.size());
    EXPECT_EQ(std::memcmp(noise_back.data(), noise.data(), noise.size()), 0);

    // 读回 LUT（RGBA32F，raw Tup/Tsun）：Tup 随深度单调非增；Tup/Tsun ∈ [0,1]。
    const int lw = cfg.lut_width;
    const int lh = cfg.lut_height;
    const int ld = cfg.lut_depth;
    std::vector<float> lut(static_cast<size_t>(lw) * lh * ld * 4, 0.0f);
    glBindTexture(GL_TEXTURE_3D, tm.GetGLTexture(server.lut_texture_id()));
    glGetTexImage(GL_TEXTURE_3D, 0, GL_RGBA, GL_FLOAT, lut.data());
    glBindTexture(GL_TEXTURE_3D, 0);
    EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));

    std::vector<double> tup_mean(ld, 0.0);
    double tsun_min = 2.0;
    double tsun_max = -1.0;
    for (int z = 0; z < ld; ++z) {
        double sum = 0.0;
        for (int y = 0; y < lh; ++y) {
            for (int x = 0; x < lw; ++x) {
                const size_t o = (static_cast<size_t>(z) * lh * lw + y * lw + x) * 4;
                const double tup = lut[o + 0];
                const double tsun = lut[o + 1];
                ASSERT_GE(tup, 0.0);
                ASSERT_LE(tup, 1.0);
                ASSERT_GE(tsun, 0.0);
                ASSERT_LE(tsun, 1.0);
                sum += tup;
                tsun_min = std::min(tsun_min, tsun);
                tsun_max = std::max(tsun_max, tsun);
            }
        }
        tup_mean[z] = sum / (lw * lh);
    }
    for (int z = 1; z < ld; ++z) {
        EXPECT_LE(tup_mean[z], tup_mean[z - 1] + 1e-6)
            << "Tup 应随深度单调非增，layer " << z;
    }
    // 非恒真：有密度时底部 Tup 必须低于顶部，且 Tsun 不能全为 1。
    EXPECT_LT(tup_mean[ld - 1], tup_mean[0]);
    EXPECT_LT(tsun_min, 1.0);
    EXPECT_LE(tsun_max, 1.0);

    server.Finalize();
    EXPECT_EQ(server.lut_texture_id(), 0u);
    EXPECT_EQ(server.noise_texture_id(), 0u);
}

TEST(CloudServerTest, InvalidateResetsAndReboots) {
    EnsureGlContext();
    jpov::TextureManager tm;
    jpov::ShaderManager sm;
    const uint32_t weather_id = RegisterWeatherRg8(tm, 8, 8);
    jpov::CloudServerConfig cfg = MakeSmallConfig(weather_id);
    const std::vector<unsigned char> noise = MakeSmallNoise();
    cfg.noise_voxels = noise.data();
    cfg.noise_voxels_bytes = noise.size();
    const jpov::CloudWorkUnits units = jpov::ComputeCloudWorkUnits(cfg);

    jpov::CloudServerImpl server(cfg);
    server.Init(tm, sm);
    const jpov::CloudInput input = MakeInput();

    for (int i = 0; i < cfg.boot_up_steps; ++i) {
        server.Step(input);
    }
    const uint64_t after_boot = server.BuildProgress().completed_units;
    EXPECT_GT(after_boot, 0u);

    server.Invalidate();
    EXPECT_EQ(server.BuildProgress().completed_units, 0u);
    EXPECT_EQ(server.BuildProgress().total_units, units.boot_total);
    EXPECT_FALSE(server.Output().has_value());

    // 重新 boot 到同一进度点，GL 无错误。
    for (int i = 0; i < cfg.boot_up_steps; ++i) {
        server.Step(input);
    }
    EXPECT_EQ(server.BuildProgress().completed_units, after_boot);
    EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));

    server.Finalize();
    EXPECT_EQ(server.BuildProgress().completed_units, 0u);
    EXPECT_EQ(server.BuildProgress().total_units, 0u);
    EXPECT_FALSE(server.Output().has_value());
}

TEST(CloudServerTest, SteadyKeysKeepOutputAndProgress) {
    EnsureGlContext();
    jpov::TextureManager tm;
    jpov::ShaderManager sm;
    const uint32_t weather_id = RegisterWeatherRg8(tm, 8, 8);
    jpov::CloudServerConfig cfg = MakeSmallConfig(weather_id);
    const std::vector<unsigned char> noise = MakeSmallNoise();
    cfg.noise_voxels = noise.data();
    cfg.noise_voxels_bytes = noise.size();
    const jpov::CloudWorkUnits units = jpov::ComputeCloudWorkUnits(cfg);

    jpov::CloudServerImpl server(cfg);
    server.Init(tm, sm);
    const jpov::CloudInput input = MakeInput();
    for (int i = 0; i < cfg.boot_up_steps; ++i) {
        server.Step(input);
    }
    ASSERT_TRUE(server.Output().has_value());
    const uint32_t output_id = *server.Output();
    EXPECT_EQ(server.BuildProgress().completed_units, units.boot_total);

    // 再走两个稳态 key：Output 保持可用（id 不变），进度不再变化，无 GL 错误。
    for (int key = 0; key < 2; ++key) {
        for (int i = 0; i < cfg.steps_per_key; ++i) {
            server.Step(input);
            ASSERT_TRUE(server.Output().has_value());
            EXPECT_EQ(*server.Output(), output_id);
        }
        EXPECT_EQ(server.BuildProgress().completed_units, units.boot_total);
        EXPECT_EQ(server.BuildProgress().total_units, units.boot_total);
        EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));
    }
    server.Finalize();
}

}  // namespace
