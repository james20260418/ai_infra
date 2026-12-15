// JPOV 水皮 SSR 的 GPU 测试 —— 锁十一件事
//
// ① **query 趟的 depth 口径**（`QueryDepthMatchesAnalyticPlane`）：
//    平水面 + 已知机位 ⇒ 窗口深度必须等于解析射线∩平面再投影的值。
//    这是整条链路唯一的"接口换算"（欧氏 t → 1/z 窗口深度），错了 SSR 的射线
//    起点就会整体飘，倒影整体错位（而且看起来"还能用"，最难查）。
// ② **query 趟的法线口径**（`QueryNormalIsViewSpaceUp`）：
//    平水面 ⇒ 视空间法线必须是 (0,1,0) 经相机基旋转后的结果，且 .a = 1。
//    视空间约定错了会把倒影方向整体旋到别处（2026-11-24 "暗物体倒影被天光洗白"
//    就是同一类错误的另一面）。
// ③ **A = 0 ⇒ 逐字节等于纯探针**（`ZeroCoverageEqualsEnvOnly`）：
//    装置报 A = 0 的像素，着色器必须**完全**走环境探针那条路（不是"乘 0"）。
//    这条同时守住"L 在 A=0 处可能是 NaN/Inf"的防线（乘 0 会污染 env）。
// ④ **query 法线钳到地平线**（`QueryNormalClampKeepsRayAboveHorizon`）：
//    关掉钳位时必须存在反射方向低于地平线的像素（否则测不出东西），打开后必须全部 ≥ sin1°。
// ⑤ **DrawQuery 归还调用方 GL 状态**（`DrawQueryRestoresCallerGlState`）：
//    FBO / active texture / 用到的 0、2 号单元绑定必须原样；P8 review 抓到的纹理泄漏与
//    "先建目标再存状态"都在同一条链路上。
// ⑥ **query rough 恒为材质粗糙度 0**（`QueryRoughIsMaterialZero`）：
//    SSR 接口的 rough 语义是材质粗糙度；水皮是光滑水面 ⇒ query rough 必须恒 0。
// ⑦ **横向拉丝**（`StreakPerSampleShiftsSsrLookupHorizontally`）：per-S 的采样位移/零回归。
// ⑧ **水下 query 法线钳位方向**（`UnderwaterQueryNormalClampKeepsRayBelowSurface`）：
//    水上 R.y ≥ +sin1°，水下沉到 R.y ≤ −sin1°（镜像）。
// ⑨ **水下 SSR 只替换 C、不碰 α；A=0 逐字节等于深海积分**
//    （`UnderwaterSsrReplacesDeepSeaAndZeroCoverageIsIdentity`）。
// ⑩ **水下 query 与水上同配方（主波 + 细节波）**（`UnderwaterQueryIncludesDetailWaves`）：
//    MVP 先按水上 SSR 配方走（去掉横向拉丝），谱截断 T = 1/1；
//    必须保留细节波对 query 法线的影响，并与水上口径逐像素一致。
// ⑪ **水下 SSR 按 PQ 距离衰减**（`UnderwaterSsrAttenuatesByHitDistance`）：
//    打开 attenuation toggle 后，反射项 = L·T + S_deep·(1−T)，T=exp(-(σa+σs)·|PQ|)；
//    PQ→∞ 时必须落回深海积分 S_deep（不能变黑），toggle off 回到未衰减结果。
//
// 负向验证（提交前实测过）：
//   · 把 query 的 depth 写成"欧氏 t 原样"⇒ ① 红；
//   · 把视空间法线的 z 符号写反（−dot 写成 +dot）⇒ ② 红；
//   · 把 `if (ssr.a > 0)` 去掉、直接 mix ⇒ ③ 红（NaN 传播）；
//   · 把钳位函数改成直接 `return N` ⇒ ④ 红（on.first > 0）；
//   · 把 DrawQuery 的恢复段删掉 ⇒ ⑤ 红；
//   · 把 query rough 恢复成法线差分估算 ⇒ ⑥ 红。
//
// 合成输入：不需要场景/物体 —— 水皮的输入只有「相机 + 平面 + 场景深度」，
// SSR 的输入只有「L/A 两张屏幕图」，两者都能直接造出来。

#define GL_GLEXT_PROTOTYPES

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <vector>

#include <GL/gl.h>
#include <GL/glext.h>

#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include <glog/logging.h>
#include <gtest/gtest.h>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/water/water_medium_math.h"
#include "tools/jpov/src/water/water_skin_v2_renderer.h"

namespace {

using jpov::Camera;
using jpov::Vec3f;
using jpov::WaterSsrQueryTextures;
using jpov::WaterSsrQueryTuning;
using jpov::WaterSkinV2Renderer;

constexpr int kWidth = 64;
constexpr int kHeight = 48;
constexpr float kNear = 0.1f;
constexpr float kFar = 1000.0f;
constexpr float kFovDeg = 60.0f;

class NullApp : public JPOV {
public:
    using JPOV::JPOV;
    void OneIteration(int64_t, const jpov::InputSnapshot&, const jpov::WindowInfo&,
                      jpov::RenderCommandList*) override {}
};

struct GlEnv {
    std::unique_ptr<NullApp> app;

    static GlEnv& Get() {
        static GlEnv env;
        return env;
    }

    void Ensure() {
        if (app) {
            return;
        }
        JPOV::Config cfg;
        cfg.title = "Water SSR GPU Test";
        cfg.headless = true;
        app = std::make_unique<NullApp>(cfg);
        app->Init();
    }
};

constexpr float kSkyR = 0.50f;
constexpr float kSkyG = 0.60f;
constexpr float kSkyB = 1.00f;

unsigned int MakeEnvCube() {
    unsigned int tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_CUBE_MAP, tex);
    const float sky[4] = {kSkyR, kSkyG, kSkyB, 1.0f};
    const float ground[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    for (int f = 0; f < 6; ++f) {
        const GLenum face = GL_TEXTURE_CUBE_MAP_POSITIVE_X + f;
        const bool is_negative_y = (face == GL_TEXTURE_CUBE_MAP_NEGATIVE_Y);
        glTexImage2D(face, 0, GL_RGBA32F, 1, 1, 0, GL_RGBA, GL_FLOAT,
                     is_negative_y ? ground : sky);
    }
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    return tex;
}

// 全 1.0 = 背景（没有不透明几何挡住水面）。
unsigned int MakeSceneDepth() {
    const std::vector<float> values(static_cast<size_t>(kWidth) * kHeight, 1.0f);
    unsigned int tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, kWidth, kHeight, 0, GL_RED, GL_FLOAT,
                 values.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    return tex;
}

// 一整张恒值 RGBA32F（SSR 的 L/A 图）。
unsigned int MakeConstantRgba(const float rgba[4]) {
    unsigned int tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    std::vector<float> data(static_cast<size_t>(kWidth) * kHeight * 4, 0.0f);
    for (size_t i = 0; i < data.size(); i += 4) {
        data[i + 0] = rgba[0];
        data[i + 1] = rgba[1];
        data[i + 2] = rgba[2];
        data[i + 3] = rgba[3];
    }
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, kWidth, kHeight, 0, GL_RGBA, GL_FLOAT,
                 data.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    return tex;
}

// 一整张恒值 R32F（SSR 距离图）。
unsigned int MakeConstantR32(float value) {
    unsigned int tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    std::vector<float> data(static_cast<size_t>(kWidth) * kHeight, value);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, kWidth, kHeight, 0, GL_RED, GL_FLOAT,
                 data.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    return tex;
}

// 线性 ramp 的 L 图（横向拉丝的"量尺"）：L = 0.5 + 0.5·(x+0.5)/W，覆盖率恒 1。
// 为什么用它：两次渲染（拉丝开/关）里 F、ms_gain 完全相同，只有采样位置变 ⇒
// C/C0 = L(x+d)/L(x) ⇒ 位移可以直接从颜色比反算出来（不用知道 F / GGX 的任何细节）。
unsigned int MakeRampRgba() {
    unsigned int tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    std::vector<float> data(static_cast<size_t>(kWidth) * kHeight * 4, 0.0f);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const size_t i = (static_cast<size_t>(y) * kWidth + x) * 4;
            data[i + 0] = 0.5f + (static_cast<float>(x) + 0.5f) / kWidth;
            data[i + 3] = 1.0f;   // A = 1 ⇒ refl 整条被 SSR 替换（env 不参与）
        }
    }
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, kWidth, kHeight, 0, GL_RGBA, GL_FLOAT,
                 data.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    return tex;
}

std::vector<float> ReadRgba(unsigned int tex) {
    unsigned int fbo = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    const GLenum buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &buf);
    std::vector<float> out(static_cast<size_t>(kWidth) * kHeight * 4, 0.0f);
    glReadPixels(0, 0, kWidth, kHeight, GL_RGBA, GL_FLOAT, out.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    return out;
}

std::vector<float> ReadRed(unsigned int tex) {
    unsigned int fbo = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    const GLenum buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &buf);
    std::vector<float> out(static_cast<size_t>(kWidth) * kHeight, 0.0f);
    glReadPixels(0, 0, kWidth, kHeight, GL_RED, GL_FLOAT, out.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    return out;
}

// 机位：正上方 4 m 俯视（phi 轴 = +Y），沿 −Z 看 ⇒ 视空间基 = 世界基（右手、z 取反）。
Camera MakeCameraLookingDown() {
    Camera cam;
    cam.position = Vec3f{0.0f, 4.0f, 0.0f};
    cam.target = Vec3f{0.0f, 0.0f, -8.0f};
    cam.up = Vec3f{0.0f, 1.0f, 0.0f};
    cam.fov = kFovDeg;
    cam.near = kNear;
    cam.far = kFar;
    return cam;
}

struct Fixture {
    GlEnv& env = GlEnv::Get();
    jpov::ShaderManager shader_mgr;
    WaterSkinV2Renderer v2;
    unsigned int cube = 0;
    unsigned int scene_depth = 0;

    void SetUp() {
        env.Ensure();
        cube = MakeEnvCube();
        scene_depth = MakeSceneDepth();
        v2.Init(&shader_mgr);
    }
    void TearDown() {
        v2.Finalize();
        if (cube != 0) {
            glDeleteTextures(1, &cube);
            cube = 0;
        }
        if (scene_depth != 0) {
            glDeleteTextures(1, &scene_depth);
            scene_depth = 0;
        }
    }

    WaterSkinV2Renderer::Inputs BaseInputs() {
        WaterSkinV2Renderer::Inputs in;
        in.camera = MakeCameraLookingDown();
        in.full_w = kWidth;
        in.full_h = kHeight;
        in.scene_depth_tex = scene_depth;
        in.env_cube_tex = cube;
        in.env_scale = 1.0f;
        in.level_y = 0.0f;
        in.ior = 1.333f;
        in.medium = nullptr;
        in.has_sun = false;
        in.waves = nullptr;     // 纯平面：query 与解析解可比
        in.wave_time_s = 0.0f;
        in.wave_debug = 0;
        return in;
    }
};

// ① depth 口径：解析射线∩平面 → 投影 → 窗口深度。
TEST(WaterSsrGpu, QueryDepthMatchesAnalyticPlane) {
    Fixture f;
    f.SetUp();
    WaterSkinV2Renderer::Inputs in = f.BaseInputs();
    WaterSsrQueryTuning tuning;
    f.v2.Begin(kWidth, kHeight);
    f.v2.DrawQuery(in, tuning);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    const WaterSsrQueryTextures q = f.v2.query();
    ASSERT_NE(q.depth_tex, 0u);
    ASSERT_EQ(q.width, kWidth);
    const std::vector<float> depth = ReadRed(q.depth_tex);

    const Vec3f pos = in.camera.position;
    const Vec3f fwd = in.camera.target - pos;
    const float fwd_len = fwd.Norm();
    ASSERT_GT(fwd_len, 1.0e-6f);
    const Vec3f fwd_n{fwd.x() / fwd_len, fwd.y() / fwd_len, fwd.z() / fwd_len};
    const Vec3f side0 = Vec3f{fwd_n.y() * in.camera.up.z() - fwd_n.z() * in.camera.up.y(),
                              fwd_n.z() * in.camera.up.x() - fwd_n.x() * in.camera.up.z(),
                              fwd_n.x() * in.camera.up.y() - fwd_n.y() * in.camera.up.x()};
    const float side_len = side0.Norm();
    ASSERT_GT(side_len, 1.0e-6f);
    const Vec3f side{side0.x() / side_len, side0.y() / side_len, side0.z() / side_len};
    const Vec3f upv{side.y() * fwd_n.z() - side.z() * fwd_n.y(),
                    side.z() * fwd_n.x() - side.x() * fwd_n.z(),
                    side.x() * fwd_n.y() - side.y() * fwd_n.x()};
    const float tan_half = std::tan(0.5f * kFovDeg * 3.14159265358979323846f / 180.0f);
    const float aspect = static_cast<float>(kWidth) / static_cast<float>(kHeight);

    int checked = 0;
    for (int py = 4; py < kHeight - 4; py += 7) {
        for (int px = 4; px < kWidth - 4; px += 9) {
            // glReadPixels 的原点在左下；像素中心 NDC。
            const float ndc_x = ((static_cast<float>(px) + 0.5f) / kWidth) * 2.0f - 1.0f;
            const float ndc_y = ((static_cast<float>(py) + 0.5f) / kHeight) * 2.0f - 1.0f;
            const Vec3f dir{side.x() * (ndc_x * tan_half * aspect) +
                                upv.x() * (ndc_y * tan_half) + fwd_n.x(),
                            side.y() * (ndc_x * tan_half * aspect) +
                                upv.y() * (ndc_y * tan_half) + fwd_n.y(),
                            side.z() * (ndc_x * tan_half * aspect) +
                                upv.z() * (ndc_y * tan_half) + fwd_n.z()};
            // 射向水面 y = 0（相机在上方 ⇒ dir.y < 0）。
            if (!(dir.y() < -1.0e-4f)) {
                continue;
            }
            const float t = (in.level_y - pos.y()) / dir.y();
            if (!(t > 0.0f)) {
                continue;
            }
            const Vec3f p{pos.x() + dir.x() * t, pos.y() + dir.y() * t, pos.z() + dir.z() * t};
            // 视轴深度（相机的 +Z 是 −fwd）。
            const float z_eye = (p.x() - pos.x()) * fwd_n.x() +
                                (p.y() - pos.y()) * fwd_n.y() +
                                (p.z() - pos.z()) * fwd_n.z();
            ASSERT_GT(z_eye, 0.0f);
            const float ndc_z = (kFar + kNear - 2.0f * kFar * kNear / z_eye) /
                                (kFar - kNear);
            const float expect = std::min(0.5f * ndc_z + 0.5f, 1.0f);
            const float got = depth[static_cast<size_t>(py) * kWidth + px];
            // 允许 0.2% 相对误差：R32F 存储 + 两条不同的算术路径。
            ASSERT_NEAR(got, expect, std::max(2.0e-3f, 0.002f * expect))
                << "px=" << px << " py=" << py << " (期望 " << expect << ")";
            ++checked;
        }
    }
    EXPECT_GT(checked, 10) << "抽查像素太少（相机/平面参数不对）";
    f.TearDown();
}

// ② 视空间法线：平水面 ⇒ N_view = (0,1,0) 在相机基上的坐标，且 .a = 1。
TEST(WaterSsrGpu, QueryNormalIsViewSpaceUp) {
    Fixture f;
    f.SetUp();
    WaterSkinV2Renderer::Inputs in = f.BaseInputs();
    WaterSsrQueryTuning tuning;
    f.v2.Begin(kWidth, kHeight);
    f.v2.DrawQuery(in, tuning);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    const WaterSsrQueryTextures q = f.v2.query();
    ASSERT_NE(q.normal_tex, 0u);
    const std::vector<float> nrm = ReadRgba(q.normal_tex);

    // 相机基（与 BuildLookAt 同源：行 = side / up / −fwd）。
    const Vec3f pos = in.camera.position;
    const Vec3f fwd0 = in.camera.target - pos;
    const float fl = fwd0.Norm();
    const Vec3f fwd{fwd0.x() / fl, fwd0.y() / fl, fwd0.z() / fl};
    const Vec3f side0{fwd.y() * in.camera.up.z() - fwd.z() * in.camera.up.y(),
                      fwd.z() * in.camera.up.x() - fwd.x() * in.camera.up.z(),
                      fwd.x() * in.camera.up.y() - fwd.y() * in.camera.up.x()};
    const float sl = side0.Norm();
    const Vec3f side{side0.x() / sl, side0.y() / sl, side0.z() / sl};
    const Vec3f upv{side.y() * fwd.z() - side.z() * fwd.y(),
                    side.z() * fwd.x() - side.x() * fwd.z(),
                    side.x() * fwd.y() - side.y() * fwd.x()};
    // 世界法线 (0,1,0) 在 (side, upv, −fwd) 上的坐标：dot(N,side)=side.y 等。
    const float expect_x = side.y();
    const float expect_y = upv.y();
    const float expect_z = -fwd.y();

    int checked = 0;
    for (int py = 6; py < kHeight - 6; py += 9) {
        for (int px = 6; px < kWidth - 6; px += 11) {
            const size_t i = (static_cast<size_t>(py) * kWidth + px) * 4;
            if (nrm[i + 3] < 0.5f) {
                continue;   // 水面之外（本机位不该有，但别在这里断言）
            }
            EXPECT_NEAR(nrm[i + 0], expect_x, 1.0e-3);
            EXPECT_NEAR(nrm[i + 1], expect_y, 1.0e-3);
            EXPECT_NEAR(nrm[i + 2], expect_z, 1.0e-3);
            ++checked;
        }
    }
    EXPECT_GT(checked, 10) << "抽查像素太少";
    f.TearDown();
}

// ③ A = 0 ⇒ 与"没有 SSR"逐字节相同（并且 NaN 的 L 不许污染 env）。
TEST(WaterSsrGpu, ZeroCoverageEqualsEnvOnly) {
    Fixture f;
    f.SetUp();
    WaterSkinV2Renderer::Inputs in = f.BaseInputs();
    WaterSsrQueryTuning tuning;

    // 基线：完全没有 SSR 纹理。
    f.v2.Begin(kWidth, kHeight);
    f.v2.Draw(in, /*sample_count=*/4);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    const std::vector<float> base = ReadRgba(f.v2.layer().accum_tex);

    // A = 0，L 里塞 **NaN**（模拟"未覆盖像素的 rgb 无意义"）⇒ 必须逐字节不变。
    // 用 1e30 测不出问题（有限值乘 0 仍是 0）；NaN 乘 0 才是 NaN —— 那才是这条防线
    // 真正要挡的东西（升采样在空区域可能产出 NaN/Inf）。
    const float kNaN = std::numeric_limits<float>::quiet_NaN();
    const float zero_a[4] = {kNaN, kNaN, kNaN, 0.0f};
    const unsigned int zero_tex = MakeConstantRgba(zero_a);
    const unsigned int dist_zero_tex = MakeConstantR32(0.0f);
    WaterSkinV2Renderer::Inputs in_zero = in;
    in_zero.ssr_reflection_tex = zero_tex;
    in_zero.ssr_hit_dist_tex = dist_zero_tex;
    f.v2.Begin(kWidth, kHeight);
    f.v2.Draw(in_zero, /*sample_count=*/4);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    const std::vector<float> got = ReadRgba(f.v2.layer().accum_tex);

    ASSERT_EQ(got.size(), base.size());
    size_t differing = 0;
    for (size_t i = 0; i < got.size(); ++i) {
        if (got[i] != base[i]) {
            ++differing;
        }
    }
    EXPECT_EQ(differing, 0u) << "A=0 时必须逐字节等于纯探针（否则 L 的垃圾值在污染 env）";

    // 正向对照：A = 1 + 纯黑 L ⇒ 反射项被整条替换掉，画面必须明显变暗。
    //（只判方向，不判具体数值：F/多散射口径不在本测试的职责范围内。）
    const float black_full[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    const unsigned int black_tex = MakeConstantRgba(black_full);
    WaterSkinV2Renderer::Inputs in_black = in;
    in_black.ssr_reflection_tex = black_tex;
    f.v2.Begin(kWidth, kHeight);
    f.v2.Draw(in_black, /*sample_count=*/4);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    const std::vector<float> dark = ReadRgba(f.v2.layer().accum_tex);

    double sum_base = 0.0;
    double sum_dark = 0.0;
    for (size_t i = 0; i < base.size(); ++i) {
        sum_base += base[i];
        sum_dark += dark[i];
    }
    EXPECT_LT(sum_dark, 0.9 * sum_base) << "A=1 且 L=0 时反射项必须真的被替换掉";

    glDeleteTextures(1, &zero_tex);
    glDeleteTextures(1, &black_tex);
    f.TearDown();
}

// ④ 法线钳位：开 ⇒ 每个被查询像素的**反射方向** y ≥ sin(1°)；关 ⇒ 一定存在低于它的像素。
//    这是"魔改法线让 PQ 的 y 半正定"这条逻辑的唯一判据（着色器里的其余行为不变）。
TEST(WaterSsrGpu, QueryNormalClampKeepsRayAboveHorizon) {
    Fixture f;
    f.SetUp();
    WaterSkinV2Renderer::Inputs in = f.BaseInputs();
    // 掠射机位 + 波浪：不钳位时必然有一批法线把反射方向打到水面以下。
    in.camera.position = Vec3f{0.0f, 1.5f, 9.0f};
    in.camera.target = Vec3f{0.0f, 0.0f, -20.0f};
    jpov::WaterWaves waves;
    waves.v2 = true;
    waves.enabled = true;
    waves.num_waves = 3;
    waves.waves[0] = jpov::WaterWave{1.0f, 0.0f, 9.0f, 0.6f, 0.2f};
    waves.waves[1] = jpov::WaterWave{0.4f, 0.9f, 5.0f, 0.35f, 1.4f};
    waves.waves[2] = jpov::WaterWave{-0.7f, 0.7f, 3.0f, 0.2f, 2.2f};
    in.waves = &waves;

    // 相机基（= BuildLookAt 的行：side / upv / −fwd），用来把视空间法线转回世界。
    const Vec3f pos = in.camera.position;
    const Vec3f fwd0 = in.camera.target - pos;
    const float fl = fwd0.Norm();
    const Vec3f fwd{fwd0.x() / fl, fwd0.y() / fl, fwd0.z() / fl};
    const Vec3f side0{fwd.y() * in.camera.up.z() - fwd.z() * in.camera.up.y(),
                      fwd.z() * in.camera.up.x() - fwd.x() * in.camera.up.z(),
                      fwd.x() * in.camera.up.y() - fwd.y() * in.camera.up.x()};
    const float sl = side0.Norm();
    const Vec3f side{side0.x() / sl, side0.y() / sl, side0.z() / sl};
    const Vec3f upv{side.y() * fwd.z() - side.z() * fwd.y(),
                    side.z() * fwd.x() - side.x() * fwd.z(),
                    side.x() * fwd.y() - side.y() * fwd.x()};
    const float tan_half = std::tan(0.5f * kFovDeg * 3.14159265358979323846f / 180.0f);
    const float aspect = static_cast<float>(kWidth) / static_cast<float>(kHeight);
    const float kSin1 = std::sin(1.0f * 3.14159265358979323846f / 180.0f);

    const auto count_below = [&](bool clamp_on) {
        WaterSsrQueryTuning tuning;
        tuning.clamp_normal_above_horizon = clamp_on;
        f.v2.Begin(kWidth, kHeight);
        f.v2.DrawQuery(in, tuning);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        const std::vector<float> nrm = ReadRgba(f.v2.query().normal_tex);
        int below = 0;
        int checked = 0;
        for (int py = 0; py < kHeight; ++py) {
            for (int px = 0; px < kWidth; ++px) {
                const size_t i = (static_cast<size_t>(py) * kWidth + px) * 4;
                if (nrm[i + 3] < 0.5f) {
                    continue;
                }
                // 视空间法线 → 世界；再和世界视线方向做反射。
                const Vec3f n{nrm[i] * side.x() + nrm[i + 1] * upv.x() - nrm[i + 2] * fwd.x(),
                              nrm[i] * side.y() + nrm[i + 1] * upv.y() - nrm[i + 2] * fwd.y(),
                              nrm[i] * side.z() + nrm[i + 1] * upv.z() - nrm[i + 2] * fwd.z()};
                const float ndc_x = ((static_cast<float>(px) + 0.5f) / kWidth) * 2.0f - 1.0f;
                const float ndc_y = ((static_cast<float>(py) + 0.5f) / kHeight) * 2.0f - 1.0f;
                Vec3f rd{side.x() * (ndc_x * tan_half * aspect) + upv.x() * (ndc_y * tan_half) +
                             fwd.x(),
                         side.y() * (ndc_x * tan_half * aspect) + upv.y() * (ndc_y * tan_half) +
                             fwd.y(),
                         side.z() * (ndc_x * tan_half * aspect) + upv.z() * (ndc_y * tan_half) +
                             fwd.z()};
                const float rl = rd.Norm();
                rd = Vec3f{rd.x() / rl, rd.y() / rl, rd.z() / rl};
                const float dn = rd.x() * n.x() + rd.y() * n.y() + rd.z() * n.z();
                const float ry = rd.y() - 2.0f * dn * n.y();
                ++checked;
                if (ry < kSin1 - 2.0e-3f) {
                    ++below;
                }
            }
        }
        return std::pair<int, int>{below, checked};
    };

    const std::pair<int, int> off = count_below(false);
    EXPECT_GT(off.first, 0) << "关掉钳位时必须有反射方向低于地平线的像素（否则本测试测不出东西）";
    const std::pair<int, int> on = count_below(true);
    EXPECT_GT(on.second, 100);
    EXPECT_EQ(on.first, 0) << "开钳位后反射方向的 y 必须半正定（≥ sin1°），实际有 "
                           << on.first << "/" << on.second << " 个像素低于它";
    f.TearDown();
}




// ⑤ DrawQuery 必须**原样归还**调用方的 GL 状态（P8 review 2026-11-30 的回归锁）。
//    历史坑：EnsureQueryTarget 在建纹理/FBO 时会把 FBO 绑到 0、把当前纹理单元改掉；
//    如果先建再存状态，就会把"它的临时状态"当成调用方状态恢复回去（首帧/改窗口尺寸时
//    后面的 pass 会画到默认 framebuffer）。这条测试把 FBO / active texture / 0/2 号单元
//    的绑定都钉住。
TEST(WaterSsrGpu, DrawQueryRestoresCallerGlState) {
    Fixture f;
    f.SetUp();
    WaterSkinV2Renderer::Inputs in = f.BaseInputs();
    WaterSsrQueryTuning tuning;

    // Begin 是"本帧目标准备"，不属于 DrawQuery 的要归还范围；先 Begin，再摆调用方状态。
    f.v2.Begin(kWidth, kHeight);

    // 调用方状态：自己的 FBO + 5 号单元 + 0/2 号单元各绑一张哨兵纹理。
    unsigned int caller_fbo = 0;
    glGenFramebuffers(1, &caller_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, caller_fbo);
    unsigned int sentinel[3] = {0, 0, 0};
    glGenTextures(3, sentinel);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, sentinel[0]);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, sentinel[1]);
    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D, sentinel[2]);
    GLint caller_active = GL_TEXTURE0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &caller_active);   // = GL_TEXTURE5
    EXPECT_EQ(caller_active, static_cast<GLint>(GL_TEXTURE5));

    // 前置：确认哨兵真的在 0 号单元上（否则测的是 setup，不是 DrawQuery）。
    GLint before_bind0 = 0;
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &before_bind0);
    EXPECT_EQ(before_bind0, static_cast<GLint>(sentinel[0]));
    glActiveTexture(static_cast<GLenum>(caller_active));

    f.v2.DrawQuery(in, tuning);

    GLint after_fbo = 0;
    GLint after_active = GL_TEXTURE0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &after_fbo);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &after_active);
    EXPECT_EQ(after_fbo, static_cast<GLint>(caller_fbo));
    EXPECT_EQ(after_active, caller_active);

    const GLenum units[3] = {GL_TEXTURE0, GL_TEXTURE2, GL_TEXTURE5};
    for (int i = 0; i < 3; ++i) {
        GLint bound = 0;
        glActiveTexture(units[i]);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
        EXPECT_EQ(bound, static_cast<GLint>(sentinel[i])) << "unit " << units[i];
    }

    // 收尾：把状态还原到测试自己的基线，避免污染同一进程里的后续 case。
    for (GLenum unit : units) {
        glActiveTexture(unit);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    glActiveTexture(GL_TEXTURE0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteTextures(3, sentinel);
    glDeleteFramebuffers(1, &caller_fbo);
    f.TearDown();
}

// ⑥ SSR 接口的 rough 语义 = 材质粗糙度；水皮是光滑水面 ⇒ query rough 必须恒 0。
//    （旧实现用 dFdx(法线) 估屏幕空间差分 rough；会把已解析波的像素间变化误当粗糙度。）
TEST(WaterSsrGpu, QueryRoughIsMaterialZero) {
    Fixture f;
    f.SetUp();
    WaterSkinV2Renderer::Inputs in = f.BaseInputs();
    in.camera.position = Vec3f{0.0f, 1.5f, 9.0f};
    in.camera.target = Vec3f{0.0f, 0.0f, -20.0f};
    jpov::WaterWaves waves;
    waves.v2 = true;
    waves.enabled = true;
    waves.num_waves = 3;
    waves.waves[0] = jpov::WaterWave{1.0f, 0.0f, 9.0f, 0.6f, 0.2f};
    waves.waves[1] = jpov::WaterWave{0.4f, 0.9f, 5.0f, 0.35f, 1.4f};
    waves.waves[2] = jpov::WaterWave{-0.7f, 0.7f, 0.8f, 0.15f, 2.2f};
    in.waves = &waves;

    WaterSsrQueryTuning tuning;
    f.v2.Begin(kWidth, kHeight);
    f.v2.DrawQuery(in, tuning);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    const std::vector<float> rgh = ReadRgba(f.v2.query().rough_tex);
    float m = 0.0f;
    for (size_t i = 0; i < rgh.size(); i += 4) {
        m = std::max(m, rgh[i + 3]);
    }
    EXPECT_EQ(m, 0.0f) << "query rough 必须恒为水皮材质粗糙度 0";
    const std::vector<float> nrm = ReadRgba(f.v2.query().normal_tex);
    int valid = 0;
    for (size_t i = 0; i < nrm.size(); i += 4) {
        if (nrm[i + 3] >= 0.25f) {
            ++valid;
        }
    }
    EXPECT_GT(valid, 100) << "查询像素太少；本测试测不到东西";
    f.TearDown();
}

// ── 相机基 + 逐像素视线（拉丝测试用；约定与既有用例里的同构代码一致）──
//   side = normalize(fwd × up)；upv = side × fwd；
//   rd = normalize(fwd + ndc.x·tanHalf·aspect·side + ndc.y·tanHalf·upv)
struct CamBasis {
    Vec3f side;
    Vec3f upv;
    Vec3f fwd;
    float tan_half = 0.0f;
    float aspect = 1.0f;

    Vec3f RayAt(int px, int py) const {
        const float ndc_x = ((static_cast<float>(px) + 0.5f) / kWidth) * 2.0f - 1.0f;
        const float ndc_y = ((static_cast<float>(py) + 0.5f) / kHeight) * 2.0f - 1.0f;
        Vec3f d{side.x() * (ndc_x * tan_half * aspect) + upv.x() * (ndc_y * tan_half) + fwd.x(),
                side.y() * (ndc_x * tan_half * aspect) + upv.y() * (ndc_y * tan_half) + fwd.y(),
                side.z() * (ndc_x * tan_half * aspect) + upv.z() * (ndc_y * tan_half) + fwd.z()};
        const float l = d.Norm();
        return Vec3f{d.x() / l, d.y() / l, d.z() / l};
    }
};

CamBasis MakeCamBasis(const Camera& cam) {
    const Vec3f pos = cam.position;
    const Vec3f fwd0 = cam.target - pos;
    const float fl = fwd0.Norm();
    const Vec3f fwd{fwd0.x() / fl, fwd0.y() / fl, fwd0.z() / fl};
    const Vec3f side0{fwd.y() * cam.up.z() - fwd.z() * cam.up.y(),
                      fwd.z() * cam.up.x() - fwd.x() * cam.up.z(),
                      fwd.x() * cam.up.y() - fwd.y() * cam.up.x()};
    const float sl = side0.Norm();
    const Vec3f side{side0.x() / sl, side0.y() / sl, side0.z() / sl};
    const Vec3f upv{side.y() * fwd.z() - side.z() * fwd.y(),
                    side.z() * fwd.x() - side.x() * fwd.z(),
                    side.x() * fwd.y() - side.y() * fwd.x()};
    CamBasis b;
    b.side = side;
    b.upv = upv;
    b.fwd = fwd;
    b.tan_half = std::tan(0.5f * kFovDeg * 3.14159265358979323846f / 180.0f);
    b.aspect = static_cast<float>(kWidth) / static_cast<float>(kHeight);
    return b;
}

// ⑦ 横向拉丝（2026-11-30 第二版 = **per-S**）：
//    口径：d_i = f_px·(R_i − R_trunc)·û/(R_trunc·F̂)，R_i = R(g_trunc + Δg_i)，
//      g_trunc = query 法线的梯度（−N.xz/N.y）、Δg_i = 该样本位置上**主波**被谱截断丢掉的斜率。
//    锁四件事：
//    ① 残差为 0（无波浪 / T = 0 / 关开关 / 没挂纹理）⇒ 输出与关掉**逐字节**相同；
//    ② 有截断时用"线性 ramp 的 L 图"把位移量测出来（C/C0 直接反算 d），与 CPU 端独立算出的
//       期望值对上 —— 这条同时锁住符号、f_px、2 倍系数与"只取主波"；
//    ③ S = 1 时 per-S 与单采样**逐字节**相同（同一个样本 ⇒ 同一个位移）；
//    ④ S = 4 时两者必须不同（证明 per-S 路径真的在用每个样本自己的残差）。
//    负向验证（提交前实测）：把 û 换成 (1,0,0) ⇒ ② 红；把 per-S 分支删掉（永远走共享）⇒ ④ 红。
TEST(WaterSsrGpu, StreakPerSampleShiftsSsrLookupHorizontally) {
    Fixture f;
    f.SetUp();
    WaterSkinV2Renderer::Inputs in = f.BaseInputs();
    // 掠射一点（中心 e ≈ 11°，反射射线仍在视锥内）：中心 footprint ≈ 2.5 m
    //   ⇒ λ = 2 m 的主波整条落在 3~8 px 线以内（lod = 0 = 全被截掉）。
    in.camera.position = Vec3f{0.0f, 4.0f, 0.0f};
    in.camera.target = Vec3f{0.0f, 0.0f, -20.0f};
    jpov::WaterWaves waves;
    waves.v2 = true;
    waves.enabled = true;
    // 关位移：采样点的 xz 才能由"射线∩平面"解析给出（残差相位要能独立算）。
    waves.displacement = false;
    waves.num_waves = 1;
    // 沿 +x 传播 = 中心像素的 û 方向；t = 0 且 phase = 0 ⇒ 相位 = k·p.x（不需要复刻色散）。
    waves.waves[0] = jpov::WaterWave{1.0f, 0.0f, 2.0f, 0.05f, 0.0f};
    in.waves = &waves;
    in.wave_time_s = 0.0f;

    // 位移的"量尺"：L(x) = 0.5 + 0.5·(x+0.5)/W，覆盖率恒 1。
    // 这样两次渲染（拉丝开/关）的 C 之比直接等于 L(x+d)/L(x) ⇒ 能反算出 d。
    // L(x) = 0.5 + (x+0.5)/W：斜率 1/W/px（再乘 kWidth 就是像素位移）。
    const auto l_at = [](float x_px) { return 0.5f + (x_px + 0.5f) / kWidth; };
    const unsigned int ramp = MakeRampRgba();
    const auto read_query_normal = [&](float truncate_px) {
        WaterSsrQueryTuning tuning;
        tuning.normal_truncate_main_px = truncate_px;
        tuning.normal_truncate_detail_px = truncate_px;
        f.v2.Begin(kWidth, kHeight);
        f.v2.DrawQuery(in, tuning);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return ReadRgba(f.v2.query().normal_tex);
    };
    const auto render = [&](unsigned int streak_tex, float truncate_px, int sample_count) {
        WaterSkinV2Renderer::Inputs draw_in = in;
        draw_in.ssr_reflection_tex = ramp;
        draw_in.ssr_streak_tex = streak_tex;
        draw_in.ssr_streak_truncate_main_px = truncate_px;
        f.v2.Begin(kWidth, kHeight);
        f.v2.Draw(draw_in, sample_count);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return ReadRgba(f.v2.layer().accum_tex);
    };
    const auto differing = [](const std::vector<float>& a, const std::vector<float>& b) {
        size_t n = 0;
        for (size_t i = 0; i < a.size(); ++i) {
            if (a[i] != b[i]) {
                ++n;
            }
        }
        return n;
    };

    // ① 逐字节零回归的四种情形。
    const std::vector<float> nrm_px = read_query_normal(1.0f);
    const unsigned int nrm = f.v2.query().normal_tex;   // 纹理句柄（DrawQuery 之后仍有效）
    const std::vector<float> base = render(/*streak_tex=*/0u, 1.0f, 1);
    EXPECT_EQ(differing(base, render(/*streak_tex=*/0u, 1.0f, 1)), 0u)
        << "没有驱动纹理时必须与旧行为完全相同";
    EXPECT_EQ(differing(base, render(nrm, /*truncate_px=*/0.0f, 1)), 0u)
        << "T = 0（主波不截断）时没有残差 ⇒ 位移必须为 0";
    {
        // 无波浪：残差恒 0（纹理挂着也一样）。
        WaterSkinV2Renderer::Inputs flat = in;
        flat.waves = nullptr;
        flat.ssr_reflection_tex = ramp;
        f.v2.Begin(kWidth, kHeight);
        f.v2.Draw(flat, 1);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        const std::vector<float> a = ReadRgba(f.v2.layer().accum_tex);
        WaterSkinV2Renderer::Inputs flat2 = flat;
        flat2.ssr_streak_tex = nrm;   // 纹理在，但水面是平的 ⇒ Δg ≡ 0
        flat2.ssr_streak_truncate_main_px = 1.0f;
        f.v2.Begin(kWidth, kHeight);
        f.v2.Draw(flat2, 1);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        const std::vector<float> b = ReadRgba(f.v2.layer().accum_tex);
        EXPECT_EQ(differing(a, b), 0u) << "无波浪时残差恒 0 ⇒ 位移必须为 0";
    }

    // ② 位移量：用 ramp 把 d 测出来，与 CPU 期望对账。
    const std::vector<float> on = render(nrm, 1.0f, 1);
    const CamBasis cb = MakeCamBasis(in.camera);
    const float f_px = 0.5f * static_cast<float>(kHeight) / cb.tan_half;
    const float k_wave = 2.0f * 3.14159265358979323846f / 2.0f;
    const float amp_slope = k_wave * 0.05f;
    const float pixel_angle = 2.0f * cb.tan_half / static_cast<float>(kHeight);
    const float sin1 = std::sin(1.0f * 3.14159265358979323846f / 180.0f);
    const auto clamp_dir = [&](Vec3f d) {
        if (d.y() >= sin1) {
            const float l = d.Norm();
            return Vec3f{d.x() / l, d.y() / l, d.z() / l};
        }
        const float xz = std::sqrt(d.x() * d.x() + d.z() * d.z());
        if (xz < 1.0e-6f) {
            return Vec3f{0.0f, 1.0f, 0.0f};
        }
        const float s = std::sqrt(1.0f - sin1 * sin1) / xz;
        return Vec3f{d.x() * s, sin1, d.z() * s};
    };
    int checked = 0;
    for (int py = 0; py < kHeight; ++py) {
        for (int px = 0; px < kWidth; ++px) {
            const size_t i = (static_cast<size_t>(py) * kWidth + px) * 4;
            if (nrm_px[i + 3] < 0.5f) {
                continue;
            }
            if (px < 9 || px > kWidth - 10) {
                continue;   // 屏幕两侧留余量：位移被"不许出屏"的缩回逻辑夹住时量尺量不出来
                            //（产品上那只是贴边几 px 的饱和带）。
            }
            const Vec3f rd = cb.RayAt(px, py);
            if (!(rd.y() < -0.12f)) {
                continue;   // 地平线附近：法线钳位把基准压成近似 (0,1,0)，见 §5.4（跳过）
            }
            const float t_plane = (0.0f - in.camera.position.y()) / rd.y();
            const float footprint =
                std::min(t_plane * pixel_angle / std::fabs(rd.y()), 1.0e6f);
            // 复刻 WaveLodAmp（3T~8T 的 smoothstep）：λ = 2 m。
            const float wl_px = (6.283185307179586f / k_wave) / footprint;
            float lod = 1.0f;
            if (wl_px <= 3.0f) {
                lod = 0.0f;
            } else if (wl_px < 8.0f) {
                const float u = (wl_px - 3.0f) / 5.0f;
                lod = u * u * (3.0f - 2.0f * u);
            }
            const float dg_x = amp_slope * (1.0f - lod) *
                               std::cos(k_wave * (rd.x() * t_plane));
            // query 法线（视空间 → 世界）⇒ 基准梯度与基准射线。
            const Vec3f nq{nrm_px[i + 0] * cb.side.x() + nrm_px[i + 1] * cb.upv.x() -
                               nrm_px[i + 2] * cb.fwd.x(),
                           nrm_px[i + 0] * cb.side.y() + nrm_px[i + 1] * cb.upv.y() -
                               nrm_px[i + 2] * cb.fwd.y(),
                           nrm_px[i + 0] * cb.side.z() + nrm_px[i + 1] * cb.upv.z() -
                               nrm_px[i + 2] * cb.fwd.z()};
            const float nq_len = nq.Norm();
            const Vec3f nq_u{nq.x() / nq_len, nq.y() / nq_len, nq.z() / nq_len};
            const auto reflect_dir = [&](const Vec3f& n) {
                const float dn = rd.x() * n.x() + rd.y() * n.y() + rd.z() * n.z();
                return Vec3f{rd.x() - 2.0f * dn * n.x(), rd.y() - 2.0f * dn * n.y(),
                             rd.z() - 2.0f * dn * n.z()};
            };
            const Vec3f r_trunc = reflect_dir(nq_u);
            const float gx = -nq_u.x() / std::max(nq_u.y(), 1.0e-3f) + dg_x;
            const float gz = -nq_u.z() / std::max(nq_u.y(), 1.0e-3f);
            Vec3f n_t{-gx, 1.0f, -gz};
            const float nt_len = n_t.Norm();
            n_t = Vec3f{n_t.x() / nt_len, n_t.y() / nt_len, n_t.z() / nt_len};
            const Vec3f r_t = clamp_dir(reflect_dir(n_t));
            const float vh_len = std::sqrt(rd.x() * rd.x() + rd.z() * rd.z());
            if (!(vh_len > 1.0e-4f)) {
                continue;
            }
            const Vec3f u_hat{-rd.z() / vh_len, 0.0f, rd.x() / vh_len};
            const float denom = std::max(r_trunc.x() * cb.fwd.x() + r_trunc.y() * cb.fwd.y() +
                                             r_trunc.z() * cb.fwd.z(),
                                         0.5f);
            const float expected = f_px * ((r_t.x() - r_trunc.x()) * u_hat.x() +
                                           (r_t.z() - r_trunc.z()) * u_hat.z()) /
                                   denom;
            // 从两次渲染反算位移：C ∝ F·ms_gain·L(x + d) ⇒ C/C0 = L(x+d)/L(x)。
            const float c0 = base[i + 0];
            const float c1 = on[i + 0];
            if (!(c0 > 1.0e-4f)) {
                continue;
            }
            const float lx = l_at(static_cast<float>(px));
            const float measured = static_cast<float>(kWidth) * lx * (c1 / c0 - 1.0f);
            if (std::fabs(expected) < 1.5f) {
                // 位移太小的像素反算不出来：accum 是 RGBA16F，1 px 的 ramp 位移只让
                // C 变 ~1.5%（≈ 十几 LSB），再小就被量化吃掉（实测 0.46 px 时 c1==c0）。
                continue;
            }
            EXPECT_NEAR(measured, expected, 0.12f * std::fabs(expected) + 0.12f)
                << "px=" << px << " py=" << py;
            ++checked;
        }
    }
    EXPECT_GT(checked, 100) << "可用于对账的像素太少（机位/波浪参数不对）";

    // ③ 采样数必须真的改变结果：S=1 与 S=4 在有波浪时不能逐字节相同
    //    （per-S 的位移随样本位置变化；S=1 只有中心那一条）。
    {
        const std::vector<float> s1 = render(nrm, 1.0f, 1);
        const std::vector<float> s4 = render(nrm, 1.0f, 4);
        const size_t diff = differing(s1, s4);
        EXPECT_GT(diff, 100u) << "S 从 1 到 4 必须改变结果（差异像素 " << diff << "）";
    }
    // ④ 关掉拉丝（不挂纹理）必须与"零位移"逐字节相同 —— 反向锁住"per-S 路径只在有残差时生效"。
    {
        const std::vector<float> off4 = render(/*streak_tex=*/0u, 1.0f, 4);
        const std::vector<float> zero_t =
            render(nrm, /*truncate_px=*/0.0f, 4);
        EXPECT_EQ(differing(off4, zero_t), 0u);
    }

    glDeleteTextures(1, &ramp);
    f.TearDown();
}


// ⑧ 水下 query 法线的钳位方向：水上抬到地平线以上，水下沉到水面以下。
//    开 ⇒ 每个被查询像素的反射方向 y ≤ −sin(1°)；关 ⇒ 一定存在高于它的像素。
//    负向验证：把 underwater 分支换回 ClampNormalAboveHorizon ⇒ on 的违规像素 > 0（红）；
//    把 underwater 一忽略（都走 below 分支的 no-clamp）⇒ off 仍然 > 0（不会误红）。
TEST(WaterSsrGpu, UnderwaterQueryNormalClampKeepsRayBelowSurface) {
    Fixture f;
    f.SetUp();
    WaterSkinV2Renderer::Inputs in = f.BaseInputs();
    // 水下向上看（Rd.y > 0）；掠射的那些行反射方向接近水平，正好检验钳位方向。
    in.camera.position = Vec3f{0.0f, -2.0f, 0.0f};
    in.camera.target = Vec3f{0.0f, 0.2f, -5.0f};
    jpov::WaterWaves waves;
    waves.v2 = true;
    waves.enabled = true;
    waves.num_waves = 3;
    waves.waves[0] = jpov::WaterWave{1.0f, 0.0f, 9.0f, 0.6f, 0.2f};
    waves.waves[1] = jpov::WaterWave{0.4f, 0.9f, 5.0f, 0.35f, 1.4f};
    waves.waves[2] = jpov::WaterWave{-0.7f, 0.7f, 3.0f, 0.2f, 2.2f};
    in.waves = &waves;

    const CamBasis b = MakeCamBasis(in.camera);
    const float kSin1 = std::sin(1.0f * 3.14159265358979323846f / 180.0f);
    const auto count_above = [&](bool clamp_on) {
        WaterSsrQueryTuning tuning;
        tuning.clamp_normal_above_horizon = clamp_on;
        tuning.underwater = true;
        f.v2.Begin(kWidth, kHeight);
        f.v2.DrawQuery(in, tuning);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        const std::vector<float> nrm = ReadRgba(f.v2.query().normal_tex);
        int above = 0;
        int checked = 0;
        for (int py = 0; py < kHeight; ++py) {
            for (int px = 0; px < kWidth; ++px) {
                const size_t i = (static_cast<size_t>(py) * kWidth + px) * 4;
                if (nrm[i + 3] < 0.5f) {
                    continue;
                }
                const Vec3f n{nrm[i] * b.side.x() + nrm[i + 1] * b.upv.x() - nrm[i + 2] * b.fwd.x(),
                              nrm[i] * b.side.y() + nrm[i + 1] * b.upv.y() - nrm[i + 2] * b.fwd.y(),
                              nrm[i] * b.side.z() + nrm[i + 1] * b.upv.z() - nrm[i + 2] * b.fwd.z()};
                const Vec3f rd = b.RayAt(px, py);
                const float dn = rd.x() * n.x() + rd.y() * n.y() + rd.z() * n.z();
                const float ry = rd.y() - 2.0f * dn * n.y();
                ++checked;
                if (ry > -kSin1 + 2.0e-3f) {
                    ++above;
                }
            }
        }
        return std::pair<int, int>{above, checked};
    };

    const std::pair<int, int> off = count_above(false);
    EXPECT_GT(off.first, 0)
        << "关掉钳位时必须存在反射方向高于水面以下的像素（否则本测试测不出东西）";
    const std::pair<int, int> on = count_above(true);
    EXPECT_GT(on.second, 100);
    EXPECT_EQ(on.first, 0)
        << "开钳位后水下反射方向的 y 必须 ≤ −sin1°，实际有 " << on.first << "/"
        << on.second << " 个像素违反";
    f.TearDown();
}

// ⑨ 水下着色：SSR 只替换「反射辐亮度」，不碰 α；A = 0 时逐字节等于纯深海积分。
//    负向验证：把 below 的 mix 写成直接替换（不判 A）⇒ A=0+NaN 的用例变 NaN（红）；
//    把 SSR 加在 S_deep 上（叠加而不是替换）⇒ 全遮盖红色总和增量对不上（方向仍可能过，
//    但 A=0 逐字节那条仍要求分支正确）；把 α 也乘 A ⇒ alpha 不再逐字节相同（红）。
TEST(WaterSsrGpu, UnderwaterSsrReplacesDeepSeaAndZeroCoverageIsIdentity) {
    Fixture f;
    f.SetUp();
    WaterSkinV2Renderer::Inputs in = f.BaseInputs();
    in.camera.position = Vec3f{0.0f, -2.0f, 0.0f};
    in.camera.target = Vec3f{0.0f, 0.6f, -5.0f};
    jpov::water::WaterMediumSample medium;
    medium.level_y = in.level_y;
    medium.ior = in.ior;
    medium.sigma_a = {0.35f, 0.054f, 0.014f};
    medium.sigma_s = {0.05f, 0.05f, 0.05f};
    medium.phase_g = 0.35f;
    medium.ambient = {0.45f, 0.55f, 0.70f};
    medium.sun_color = {2.0f, 1.9f, 1.7f};
    medium.sun_toward = {0.5f, 0.7071f, 0.5f};
    medium.has_sun = true;
    in.medium = &medium;

    // 基线：没有 SSR（uSsrOn = 0）。
    f.v2.Begin(kWidth, kHeight);
    f.v2.Draw(in, /*sample_count=*/4);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    const std::vector<float> base = ReadRgba(f.v2.layer().accum_tex);

    // A = 0 + NaN 的 L ⇒ 必须逐字节不变（L 的垃圾值不许污染 S_deep）。
    const float kNaN = std::numeric_limits<float>::quiet_NaN();
    const float zero_a[4] = {kNaN, kNaN, kNaN, 0.0f};
    const unsigned int zero_tex = MakeConstantRgba(zero_a);
    const unsigned int dist_zero_tex = MakeConstantR32(0.0f);
    WaterSkinV2Renderer::Inputs in_zero = in;
    in_zero.ssr_reflection_tex = zero_tex;
    in_zero.ssr_hit_dist_tex = dist_zero_tex;
    f.v2.Begin(kWidth, kHeight);
    f.v2.Draw(in_zero, /*sample_count=*/4);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    const std::vector<float> got_zero = ReadRgba(f.v2.layer().accum_tex);
    ASSERT_EQ(got_zero.size(), base.size());
    size_t differing = 0;
    for (size_t i = 0; i < got_zero.size(); ++i) {
        if (got_zero[i] != base[i]) {
            ++differing;
        }
    }
    EXPECT_EQ(differing, 0u) << "水下 A=0 时必须逐字节等于纯深海积分";

    // A = 1 + 品红的 L ⇒ 反射项被整条替换：红通道总和必须显著增加，α 必须逐字节不变。
    const float magenta[4] = {4.0f, 0.0f, 4.0f, 1.0f};
    const unsigned int mag_tex = MakeConstantRgba(magenta);
    WaterSkinV2Renderer::Inputs in_full = in;
    in_full.ssr_reflection_tex = mag_tex;
    in_full.ssr_hit_dist_tex = dist_zero_tex;
    f.v2.Begin(kWidth, kHeight);
    f.v2.Draw(in_full, /*sample_count=*/4);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    const std::vector<float> got_full = ReadRgba(f.v2.layer().accum_tex);

    double sum_r_base = 0.0;
    double sum_r_full = 0.0;
    double sum_b_full = 0.0;
    double sum_g_full = 0.0;
    double max_alpha_diff = 0.0;
    for (size_t i = 0; i < base.size(); i += 4) {
        sum_r_base += base[i + 0];
        sum_r_full += got_full[i + 0];
        sum_b_full += got_full[i + 2];
        sum_g_full += got_full[i + 1];
        max_alpha_diff = std::max(max_alpha_diff,
                                  static_cast<double>(std::fabs(got_full[i + 3] - base[i + 3])));
    }
    EXPECT_GT(sum_r_full, sum_r_base + 100.0)
        << "A=1 的品红 L 必须真正替换掉深海积分（红通道总和没有明显增加）";
    // "替换"不是"叠加"：品红 L 的 G=0 ⇒ 替换后绿通道必须归零（叠加会把 S_deep 的绿留下来）。
    EXPECT_LT(sum_g_full, 1.0e-3) << "A=1 且 L.G=0 时输出仍带绿通道 ⇒ 写成了相加而不是替换";
    EXPECT_NEAR(sum_r_full, sum_b_full, 1.0e-3 * std::max(1.0, sum_r_full))
        << "品红 L 的 R=B ⇒ 替换后输出 R/B 总和应相等";
    EXPECT_LT(max_alpha_diff, 1.0e-5) << "SSR 只该改 C，不该改 α";

    glDeleteTextures(1, &zero_tex);
    glDeleteTextures(1, &mag_tex);
    glDeleteTextures(1, &dist_zero_tex);
    f.TearDown();
}

// ⑪ 水下 SSR 按 P→Q 距离做介质衰减：反射项 = L·T + S_deep·(1−T)，
//    T = exp(-(σa+σs)·|PQ|)。PQ=0 ⇒ 未衰减；PQ 足够大 ⇒ 落回 S_deep（不能黑）。
TEST(WaterSsrGpu, UnderwaterSsrAttenuatesByHitDistance) {
    Fixture f;
    f.SetUp();
    WaterSkinV2Renderer::Inputs in = f.BaseInputs();
    in.camera.position = Vec3f{0.0f, -2.0f, 0.0f};
    in.camera.target = Vec3f{0.0f, 0.6f, -5.0f};
    jpov::water::WaterMediumSample medium;
    medium.level_y = in.level_y;
    medium.ior = in.ior;
    medium.sigma_a = {0.35f, 0.054f, 0.014f};
    medium.sigma_s = {0.05f, 0.05f, 0.05f};
    medium.phase_g = 0.35f;
    medium.ambient = {0.45f, 0.55f, 0.70f};
    medium.sun_color = {2.0f, 1.9f, 1.7f};
    medium.sun_toward = {0.5f, 0.7071f, 0.5f};
    medium.has_sun = true;
    in.medium = &medium;

    const float magenta[4] = {4.0f, 0.0f, 4.0f, 1.0f};
    const unsigned int mag_tex = MakeConstantRgba(magenta);
    const unsigned int dist_zero = MakeConstantR32(0.0f);
    const unsigned int dist_near = MakeConstantR32(2.0f);
    const unsigned int dist_far = MakeConstantR32(1.0e4f);
    const auto draw_sum_r = [&](bool ssr_on, unsigned int dist) {
        WaterSkinV2Renderer::Inputs cur = in;
        if (ssr_on) {
            cur.ssr_reflection_tex = mag_tex;
            cur.ssr_hit_dist_tex = dist;
        }
        f.v2.Begin(kWidth, kHeight);
        f.v2.Draw(cur, /*sample_count=*/4);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        const std::vector<float> got = ReadRgba(f.v2.layer().accum_tex);
        double sum_r = 0.0;
        for (size_t i = 0; i < got.size(); i += 4) {
            sum_r += got[i + 0];
        }
        return sum_r;
    };
    const double sum_r_deep = draw_sum_r(/*ssr_on=*/false, 0);
    const double sum_r_zero = draw_sum_r(/*ssr_on=*/true, dist_zero);
    const double sum_r_near = draw_sum_r(/*ssr_on=*/true, dist_near);
    const double sum_r_far = draw_sum_r(/*ssr_on=*/true, dist_far);

    ASSERT_GT(sum_r_deep, 0.0);
    ASSERT_GT(sum_r_zero, sum_r_deep + 100.0);
    EXPECT_LT(sum_r_near, sum_r_zero - 1.0) << "PQ>0 应衰减（比未衰减更暗）";
    EXPECT_GT(sum_r_near, sum_r_deep + 1.0) << "近距衰减后应仍高于纯深海积分";
    EXPECT_NEAR(sum_r_far, sum_r_deep, 1.0e-3 * sum_r_deep)
        << "PQ 极大时 T→0，必须落回 S_deep（不能衰减成黑色）";

    glDeleteTextures(1, &mag_tex);
    glDeleteTextures(1, &dist_zero);
    glDeleteTextures(1, &dist_near);
    glDeleteTextures(1, &dist_far);
    f.TearDown();
}

// ⑩ 水下 query 与水上同配方：主波 + 细节波都参与，谱截断 1/1（2026-12-15 MVP）：
//    同一组「弱主波 + 强细节波」下，underwater=true 的 query 法线必须明显偏离平面法线
//    （证明细节波仍参与），且与 underwater=false 的口径逐像素一致（同一份配方，
//    只有法线钳位方向不同；本测试关掉钳位以隔离这一差异）。
TEST(WaterSsrGpu, UnderwaterQueryIncludesDetailWaves) {
    Fixture f;
    f.SetUp();
    WaterSkinV2Renderer::Inputs in = f.BaseInputs();
    in.camera.position = Vec3f{0.0f, -2.0f, 0.0f};
    in.camera.target = Vec3f{0.0f, 0.2f, -5.0f};
    jpov::WaterWaves waves;
    waves.v2 = true;
    waves.enabled = true;
    waves.num_waves = 1;
    // 主波近乎平面（高度/坡度都可忽略）：把法线变化的来源隔离到细节波。
    waves.waves[0] = jpov::WaterWave{1.0f, 0.0f, 100.0f, 0.001f, 0.0f};
    waves.num_detail_waves = 4;
    const float kDetailLam[4] = {0.5f, 0.8f, 1.2f, 2.0f};
    const float kDetailDirX[4] = {1.0f, 0.0f, 0.6f, -0.8f};
    const float kDetailDirZ[4] = {0.0f, 1.0f, 0.8f, 0.6f};
    for (int i = 0; i < 4; ++i) {
        const float lam = kDetailLam[i];
        const float steep = 0.07f;   // 与 BuildWater 的细节波等陡度一致
        const float amp = steep * lam / 6.28318530717958647692f;
        waves.detail_waves[i] =
            jpov::WaterWave{kDetailDirX[i], kDetailDirZ[i], lam, amp, 0.3f * i};
    }
    in.waves = &waves;
    in.wave_time_s = 0.0f;

    const CamBasis b = MakeCamBasis(in.camera);
    // 平面世界法线 (0,1,0) 在视空间（side / upv / −fwd）的坐标。
    const Vec3f flat_view{b.side.y(), b.upv.y(), -b.fwd.y()};
    const auto mean_dev = [&](bool underwater) {
        WaterSsrQueryTuning tuning;
        tuning.underwater = underwater;
        tuning.clamp_normal_above_horizon = false;   // 隔离：只测细节波是否被排除
        f.v2.Begin(kWidth, kHeight);
        f.v2.DrawQuery(in, tuning);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        const std::vector<float> nrm = ReadRgba(f.v2.query().normal_tex);
        double sum = 0.0;
        int n = 0;
        for (int py = 0; py < kHeight; ++py) {
            for (int px = 0; px < kWidth; ++px) {
                const size_t i = (static_cast<size_t>(py) * kWidth + px) * 4;
                if (nrm[i + 3] < 0.5f) {
                    continue;
                }
                const double dx = nrm[i + 0] - flat_view.x();
                const double dy = nrm[i + 1] - flat_view.y();
                const double dz = nrm[i + 2] - flat_view.z();
                sum += std::sqrt(dx * dx + dy * dy + dz * dz);
                ++n;
            }
        }
        return std::pair<double, int>{sum / std::max(n, 1), n};
    };

    const std::pair<double, int> off = mean_dev(/*underwater=*/false);
    EXPECT_GT(off.second, 100) << "查询像素太少（机位/波浪参数不对）";
    EXPECT_GT(off.first, 0.02)
        << "underwater=false 时细节波必须让 query 法线明显偏离平面（否则测不出东西）";
    const std::pair<double, int> on = mean_dev(/*underwater=*/true);
    EXPECT_GT(on.first, 0.02)
        << "underwater=true 时细节波也必须参与 query 法线（与水上同配方）";
    EXPECT_NEAR(on.first, off.first, 1.0e-6)
        << "水下与水上 query 法线口径应一致（同一份谱截断配方，仅钳位方向不同）";
    f.TearDown();
}

}  // namespace
