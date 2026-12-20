// JPOV SSR hint 细化（"喷雾"）GPU 测试 —— 锁住升采样那一趟的四条不变量。
//
// 为什么单独测：hint 的纯数学（圆盘∩射线、区间并、spread→alpha）在
// `ssr_hint_math_test.cc` 里；这里测的是**只有 GPU 能回答的那半边**：
// 着色器的射线反构、四个 P 核的纹理绑定、DDA 判据，以及"只改 L"这条契约。
//
// 直接驱动 SsrUpsample（hint 的实现位置），**伪造 hit_uv** —— 不需要造一个自洽场景去
// 让 march 命中，可以把"命中位置 / 窗口半径"当成输入直接摆布。基线 mip 是常量色，
// 所以任何 L 的变化都只能来自 hint。
//
// 四条用例：
//   ① 关掉时 hit_uv 被完全忽略（换一张 Q 图，输出逐字节相同）；
//   ② Q 落在射线上 ⇒ L 变成**命中格的颜色**（用梯度色卡可断言取值），且与 base 不同；
//   ③ 同一次运行里 A（覆盖率）与 backface **逐字节不变**（"只改 L"的可执行断言）；
//   ④ Q 偏离射线超过 r·N ⇒ 输出与关掉时逐字节相同（窗口真的在起作用）。
//
// 负向验证（改坏必须红，2026-12-01 实测）：
//   · 把 `uHitUv` 的 uniform 名字写成 `uHintUv`（拼错 ⇒ sampler 落到 0 号单元）
//     ⇒ ② 立刻红。这两个名字真的拼错过一次，症状是"hint 永远不生效"。
//   · 把 `rho = kHintRadiusTexels * uScale` 写成 `kHintRadiusTexels`（漏乘 N）⇒ ④ 红。
//   · 命中时顺手写 `FragReflection.a` ⇒ ③ 红。

#define GL_GLEXT_PROTOTYPES

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

#include <GL/gl.h>
#include <GL/glext.h>

#include <gtest/gtest.h>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/ssr/ssr_upsample.h"

namespace {

using jpov::ShaderManager;
using jpov::SsrUpsample;

constexpr int kFullW = 64;
constexpr int kFullH = 48;
constexpr int kScale = 2;
constexpr int kSsrW = kFullW / kScale;
constexpr int kSsrH = kFullH / kScale;
constexpr float kNear = 0.1f;
constexpr float kFar = 1000.0f;
constexpr float kTanHalf = 0.57735027f;   // 60° 垂直 FOV
constexpr float kAspect = static_cast<float>(kFullW) / kFullH;
constexpr float kSurfaceZ = 10.0f;        // 查询面：z = −10 的正面平面
constexpr float kThicknessPx = 6.0f;      // SSR 像素
constexpr float kMinThickness = 1.0e-4f;  // 米
constexpr float kMaxDistance = 1000.0f;   // 米
// r 在着色器里已固定为 2.0（kHintRadiusTexels）；这个常量只用于 CPU 端的期望值。
constexpr float kRadiusTexels = 2.0f;     // r ⇒ 全分辨率盘半径 r·N = 4 px

// ───────────────────────── GL context（headless，与 ssr_gpu_test 同款）─────────────────────────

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
        cfg.title = "SSR Hint GPU Test";
        cfg.headless = true;
        app = std::make_unique<NullApp>(cfg);
        app->Init();
    }
};

// ───────────────────────── 纹理工具 ─────────────────────────

unsigned int MakeTexture(int w, int h, GLint internal, GLenum format, GLenum type,
                         const void* pixels) {
    unsigned int tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, internal, w, h, 0, format, type, pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    return tex;
}

unsigned int UploadFloat(int w, int h, GLint internal, GLenum format, const std::vector<float>& v) {
    return MakeTexture(w, h, internal, format, GL_FLOAT, v.data());
}

std::vector<float> ReadRgba(unsigned int tex, int w, int h) {
    unsigned int fbo = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    const GLenum buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &buf);
    std::vector<float> out(static_cast<size_t>(w) * h * 4, -12345.0f);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_FLOAT, out.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    return out;
}

std::vector<unsigned char> ReadRgba8(unsigned int tex, int w, int h) {
    unsigned int fbo = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    const GLenum buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &buf);
    std::vector<unsigned char> out(static_cast<size_t>(w) * h * 4, 0);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    return out;
}

std::vector<unsigned char> ReadR8(unsigned int tex, int w, int h) {
    unsigned int fbo = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    const GLenum buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &buf);
    std::vector<unsigned char> out(static_cast<size_t>(w) * h, 0);
    glReadPixels(0, 0, w, h, GL_RED_INTEGER, GL_UNSIGNED_BYTE, out.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    return out;
}

// 视距（米）→ reversed-Z 窗口深度（与 shader 的 ZView 互逆）。
float WindowDepthOf(float z) {
    return kNear * (kFar - z) / (z * (kFar - kNear));
}

// ───────────────────────── 屏幕射线（与 ssr_hint_glsl.h ① / ② 逐字同式）─────────────────────────
//
// 查询法线固定 (0,1,0) ⇒ R = reflect(P, N) = (P.x, −P.y, P.z)；下半个屏幕的像素
// （P.y < 0）反射向上、远离相机，屏幕射线有足够长度可供摆放命中格。
struct ScreenRay {
    float frag_x = 0.0f;
    float frag_y = 0.0f;
    float dir_x = 0.0f;
    float dir_y = 0.0f;
    float span = 0.0f;
    float w0 = 0.0f;
    float w1 = 0.0f;
};

// Pre-condition: px ∈ [0,W)、py ∈ [0,H)（整数像素下标，内部 +0.5 变像素中心）。
ScreenRay BuildRay(int px, int py) {
    ScreenRay r;
    r.frag_x = static_cast<float>(px) + 0.5f;
    r.frag_y = static_cast<float>(py) + 0.5f;
    const float ndc_x = r.frag_x / kFullW * 2.0f - 1.0f;
    const float ndc_y = r.frag_y / kFullH * 2.0f - 1.0f;
    const float p_x = ndc_x * kAspect * kTanHalf * kSurfaceZ;
    const float p_y = ndc_y * kTanHalf * kSurfaceZ;
    const float p_z = -kSurfaceZ;
    const float d_x = p_x;     // reflect(P, (0,1,0))
    const float d_y = -p_y;
    const float d_z = p_z;
    float len = std::min(kMaxDistance, kFar);
    if (d_z > 0.0f) {
        len = std::min(len, (-kNear - p_z) / d_z);
    }
    const float e_x = p_x + d_x * len;
    const float e_y = p_y + d_y * len;
    const float e_z = p_z + d_z * len;
    const float ez = -e_z;
    const float ndc1_x = e_x / ez / (kAspect * kTanHalf);
    const float ndc1_y = e_y / ez / kTanHalf;
    const float s1_x = (ndc1_x * 0.5f + 0.5f) * kFullW;
    const float s1_y = (ndc1_y * 0.5f + 0.5f) * kFullH;
    const float dpx_x = s1_x - r.frag_x;
    const float dpx_y = s1_y - r.frag_y;
    float tau = 1.0f;
    if (dpx_x > 1.0e-6f) {
        tau = std::min(tau, (kFullW - r.frag_x) / dpx_x);
    } else if (dpx_x < -1.0e-6f) {
        tau = std::min(tau, -r.frag_x / dpx_x);
    }
    if (dpx_y > 1.0e-6f) {
        tau = std::min(tau, (kFullH - r.frag_y) / dpx_y);
    } else if (dpx_y < -1.0e-6f) {
        tau = std::min(tau, -r.frag_y / dpx_y);
    }
    tau = std::max(0.0f, std::min(tau, 1.0f));
    const float dpx_len = std::sqrt(dpx_x * dpx_x + dpx_y * dpx_y);
    r.span = dpx_len * tau;
    r.dir_x = dpx_len > 1.0e-6f ? dpx_x / dpx_len : 0.0f;
    r.dir_y = dpx_len > 1.0e-6f ? dpx_y / dpx_len : 0.0f;
    r.w0 = 1.0f / kSurfaceZ;
    r.w1 = 1.0f / std::max(-e_z, 1.0e-4f);
    return r;
}

// 射线在弧长 s 处的 w = 1/z（与 shader 一样在 w 空间线性插值）。
float WAt(const ScreenRay& r, float s) {
    return r.w0 + (r.w1 - r.w0) * (s / r.span);
}

// 弧长 s 处的像素（与 shader 的 floor(pos) 同式）。
void HitCellOf(const ScreenRay& r, float s, int* cx, int* cy) {
    const float x = r.frag_x + r.dir_x * s;
    const float y = r.frag_y + r.dir_y * s;
    *cx = std::min(std::max(static_cast<int>(std::floor(x)), 0), kFullW - 1);
    *cy = std::min(std::max(static_cast<int>(std::floor(y)), 0), kFullH - 1);
}

// ───────────────────────── 固定输入 ─────────────────────────

// 查询像素（全部）与它的射线：第 20 列 / 第 10 行（下半屏，反射向上）。
constexpr int kProbeX = 20;
constexpr int kProbeY = 10;
constexpr float kHitS = 12.0f;   // 命中格沿屏幕射线离起点的弧长（像素）

struct Fixture {
    unsigned int mip = 0;
    unsigned int down_w = 0;
    unsigned int down_normal = 0;
    unsigned int query_depth = 0;
    unsigned int query_normal = 0;
    unsigned int query_rough = 0;
    unsigned int backface = 0;
    unsigned int slab_back = 0;   // R32F、SSR 分辨率；全 0 = 无同面并集信息
    // 源侧：一张"只在命中格有一层薄面、其余是天空"的深度图 + 梯度色卡 + 反向法线。
    unsigned int src_color = 0;
    unsigned int src_depth = 0;
    unsigned int src_normal = 0;
    ScreenRay ray;
    int hit_cx = 0;
    int hit_cy = 0;
};

Fixture MakeFixture() {
    Fixture f;
    f.ray = BuildRay(kProbeX, kProbeY);
    HitCellOf(f.ray, kHitS, &f.hit_cx, &f.hit_cy);

    // 基线 mip：常量辐亮度 + 覆盖 1（hint 关掉时输出恒为此值）。
    std::vector<float> mip(static_cast<size_t>(kSsrW) * kSsrH * 4);
    for (size_t i = 0; i < mip.size(); i += 4) {
        mip[i + 0] = 0.2f;
        mip[i + 1] = 0.4f;
        mip[i + 2] = 0.6f;
        mip[i + 3] = 1.0f;
    }
    f.mip = UploadFloat(kSsrW, kSsrH, GL_RGBA16F, GL_RGBA, mip);

    std::vector<float> down_w(static_cast<size_t>(kSsrW) * kSsrH, 1.0f / kSurfaceZ);
    f.down_w = UploadFloat(kSsrW, kSsrH, GL_R32F, GL_RED, down_w);

    std::vector<float> down_n(static_cast<size_t>(kSsrW) * kSsrH * 4, 0.0f);
    for (size_t i = 0; i < down_n.size(); i += 4) {
        down_n[i + 1] = 1.0f;
        down_n[i + 3] = 1.0f;
    }
    f.down_normal = UploadFloat(kSsrW, kSsrH, GL_RGBA16F, GL_RGBA, down_n);

    // 查询：整屏 z = 10 的正面平面，法线 (0,1,0)、roughness 0。
    std::vector<float> q_depth(static_cast<size_t>(kFullW) * kFullH, WindowDepthOf(kSurfaceZ));
    f.query_depth = UploadFloat(kFullW, kFullH, GL_R32F, GL_RED, q_depth);
    std::vector<float> q_norm(static_cast<size_t>(kFullW) * kFullH * 4, 0.0f);
    for (size_t i = 0; i < q_norm.size(); i += 4) {
        q_norm[i + 1] = 1.0f;
        q_norm[i + 3] = 1.0f;
    }
    f.query_normal = UploadFloat(kFullW, kFullH, GL_RGBA16F, GL_RGBA, q_norm);
    std::vector<float> q_rough(static_cast<size_t>(kFullW) * kFullH * 4, 0.0f);
    f.query_rough = UploadFloat(kFullW, kFullH, GL_RGBA16F, GL_RGBA, q_rough);

    std::vector<unsigned char> bf(static_cast<size_t>(kSsrW) * kSsrH, 0);
    f.backface = MakeTexture(kSsrW, kSsrH, GL_R8UI, GL_RED_INTEGER, GL_UNSIGNED_BYTE, bf.data());
    std::vector<float> slab(static_cast<size_t>(kSsrW) * kSsrH, 0.0f);
    f.slab_back = UploadFloat(kSsrW, kSsrH, GL_R32F, GL_RED, slab);

    // 源色卡：R = x/W、G = y/H、B = 0.25（可反查"取到了哪个格子"）。
    std::vector<float> src_color(static_cast<size_t>(kFullW) * kFullH * 4);
    for (int y = 0; y < kFullH; ++y) {
        for (int x = 0; x < kFullW; ++x) {
            const size_t i = (static_cast<size_t>(y) * kFullW + x) * 4;
            src_color[i + 0] = (static_cast<float>(x) + 0.5f) / kFullW;
            src_color[i + 1] = (static_cast<float>(y) + 0.5f) / kFullH;
            src_color[i + 2] = 0.25f;
            src_color[i + 3] = 1.0f;
        }
    }
    f.src_color = UploadFloat(kFullW, kFullH, GL_RGBA16F, GL_RGBA, src_color);

    // 源深度：整张"正好落在射线上"的平面（z 由射线在 s = kHitS 处的 w 反解）。
    // 射线与这个平面只在 s ≈ kHitS 附近相交 ⇒ 命中位置由 kHitS 决定；
    // 用整张平面而不是单个 texel，是为了让"窗口半径"真的能改变结果：
    // 盘再大也只能在它与射线的交段里 DDA，交段覆盖到 s = kHitS 才会命中。
    const float z_hit = 1.0f / WAt(f.ray, kHitS);
    std::vector<float> src_depth(static_cast<size_t>(kFullW) * kFullH, WindowDepthOf(z_hit));
    f.src_depth = UploadFloat(kFullW, kFullH, GL_R32F, GL_RED, src_depth);

    // 源法线：与射线反向（dot(R,N) < 0 ⇒ 正面命中；.a = 1 表示有数据）。
    std::vector<float> src_norm(static_cast<size_t>(kFullW) * kFullH * 4, 0.0f);
    for (size_t i = 0; i < src_norm.size(); i += 4) {
        src_norm[i + 1] = -1.0f;
        src_norm[i + 3] = 1.0f;
    }
    f.src_normal = UploadFloat(kFullW, kFullH, GL_RGBA16F, GL_RGBA, src_norm);
    return f;
}

void DeleteFixture(Fixture* f) {
    glDeleteTextures(1, &f->mip);
    glDeleteTextures(1, &f->down_w);
    glDeleteTextures(1, &f->down_normal);
    glDeleteTextures(1, &f->query_depth);
    glDeleteTextures(1, &f->query_normal);
    glDeleteTextures(1, &f->query_rough);
    glDeleteTextures(1, &f->backface);
    glDeleteTextures(1, &f->slab_back);
    glDeleteTextures(1, &f->src_color);
    glDeleteTextures(1, &f->src_depth);
    glDeleteTextures(1, &f->src_normal);
}

SsrUpsample::Inputs MakeUpsampleInputs(const Fixture& f, unsigned int hit_uv, bool hint_on) {
    SsrUpsample::Inputs ui;
    ui.mip_tex = f.mip;
    ui.mip_levels = 1;
    ui.down_w_tex = f.down_w;
    ui.down_normal_tex = f.down_normal;
    ui.query_depth_tex = f.query_depth;
    ui.query_normal_tex = f.query_normal;
    ui.query_rough_tex = f.query_rough;
    ui.backface_tex = f.backface;
    ui.full_w = kFullW;
    ui.full_h = kFullH;
    ui.ssr_w = kSsrW;
    ui.ssr_h = kSsrH;
    ui.scale = kScale;
    ui.near_plane = kNear;
    ui.far_plane = kFar;
    ui.roughness_to_lod = 0.0f;
    ui.depth_tolerance = 0.1f;
    ui.hard_cut = 10.0f;
    ui.weight_floor = 1.0e-3f;
    ui.hint_enabled = hint_on;
    ui.hit_uv_tex = hit_uv;
    ui.source_color_tex = f.src_color;
    ui.source_depth_tex = f.src_depth;
    ui.source_normal_tex = f.src_normal;
    ui.slab_back_tex = f.slab_back;
    ui.grazing_start = 3.0f;      // end <= start ⇒ 关闭掠射替换率衰减（本测试要 100% 替换）
    ui.grazing_end = 0.0f;
    ui.tan_half_fov_y = kTanHalf;
    ui.aspect = kAspect;
    ui.max_distance_m = kMaxDistance;
    ui.thickness_pixels = kThicknessPx;
    ui.min_thickness_m = kMinThickness;
    return ui;
}

// 每个 SSR texel 都写同一个 Q（4 个 P 核完全相同 ⇒ spread = 0）。
unsigned int UploadUniformHitUv(float u, float v) {
    std::vector<float> uv(static_cast<size_t>(kSsrW) * kSsrH * 2);
    for (size_t i = 0; i < uv.size(); i += 2) {
        uv[i + 0] = u;
        uv[i + 1] = v;
    }
    return UploadFloat(kSsrW, kSsrH, GL_RG32F, GL_RG, uv);
}

// ───────────────────────── 用例 ─────────────────────────

// ① 关闭时 hit_uv 被完全忽略：换一张完全不同的 Q 图，输出逐字节相同。
TEST(SsrHintGpu, OffIgnoresHitUv) {
    GlEnv::Get().Ensure();
    ShaderManager mgr;
    Fixture f = MakeFixture();
    SsrUpsample up;
    up.Init(&mgr);

    const unsigned int none = UploadUniformHitUv(-1.0f, -1.0f);
    const unsigned int on_ray =
        UploadUniformHitUv((f.hit_cx + 0.5f) / kFullW, (f.hit_cy + 0.5f) / kFullH);

    const SsrUpsample::Outputs& o1 = up.Run(MakeUpsampleInputs(f, none, /*hint_on=*/false));
    const std::vector<float> p1 = ReadRgba(o1.reflection_tex, kFullW, kFullH);
    const std::vector<unsigned char> b1 = ReadR8(o1.backface_tex, kFullW, kFullH);
    const SsrUpsample::Outputs& o2 = up.Run(MakeUpsampleInputs(f, on_ray, /*hint_on=*/false));
    const std::vector<float> p2 = ReadRgba(o2.reflection_tex, kFullW, kFullH);
    const std::vector<unsigned char> b2 = ReadR8(o2.backface_tex, kFullW, kFullH);

    EXPECT_EQ(0, std::memcmp(p1.data(), p2.data(), p1.size() * sizeof(float)));
    EXPECT_EQ(0, std::memcmp(b1.data(), b2.data(), b1.size()));

    glDeleteTextures(1, &none);
    glDeleteTextures(1, &on_ray);
    DeleteFixture(&f);
    up.Finalize();
}

// ② + ③ Q 在射线上 ⇒ 取到命中格的颜色；A 与 backface 逐字节不变。
TEST(SsrHintGpu, HitOnRayWritesHitColorAndKeepsA) {
    GlEnv::Get().Ensure();
    ShaderManager mgr;
    Fixture f = MakeFixture();
    SsrUpsample up;
    up.Init(&mgr);

    const unsigned int hit_uv =
        UploadUniformHitUv((f.hit_cx + 0.5f) / kFullW, (f.hit_cy + 0.5f) / kFullH);

    SsrUpsample::Inputs ui = MakeUpsampleInputs(f, hit_uv, /*hint_on=*/false);
    const SsrUpsample::Outputs& off = up.Run(ui);
    const std::vector<float> base = ReadRgba(off.reflection_tex, kFullW, kFullH);
    const std::vector<unsigned char> base_bf = ReadR8(off.backface_tex, kFullW, kFullH);

    ui.hint_enabled = true;
    const SsrUpsample::Outputs& on = up.Run(ui);
    const std::vector<float> hinted = ReadRgba(on.reflection_tex, kFullW, kFullH);
    const std::vector<unsigned char> hinted_bf = ReadR8(on.backface_tex, kFullW, kFullH);

    const size_t p = (static_cast<size_t>(kProbeY) * kFullW + kProbeX) * 4;
    ASSERT_GT(base[p + 3], 0.5f)
        << "探针像素必须是有覆盖的查询像素，否则 hint 早退，测试测的是空气";
    // 命中色 = 命中格的色卡值（hint 在连续 pos 上双线性取样，容差留 1/64 半格）。
    EXPECT_NEAR(hinted[p + 0], (static_cast<float>(f.hit_cx) + 0.5f) / kFullW, 2.0e-2f);
    EXPECT_NEAR(hinted[p + 1], (static_cast<float>(f.hit_cy) + 0.5f) / kFullH, 2.0e-2f);
    EXPECT_NEAR(hinted[p + 2], 0.25f, 1.0e-2f);
    // 与基线不同 ⇒ 证明真的改写（不是"恰好相等"）。
    EXPECT_GT(std::fabs(hinted[p + 0] - base[p + 0]) + std::fabs(hinted[p + 1] - base[p + 1]),
              1.0e-2f);

    // ③ "只改 L"：A 与 backface 逐字节不变。
    EXPECT_EQ(0, std::memcmp(base_bf.data(), hinted_bf.data(), base_bf.size()));
    for (size_t i = 3; i < base.size(); i += 4) {
        ASSERT_EQ(base[i], hinted[i]) << "A 必须逐字节不变（像素 " << i / 4 << "）";
    }

    glDeleteTextures(1, &hit_uv);
    DeleteFixture(&f);
    up.Finalize();
}

// ④ 窗口真的在起作用：Q 偏离射线 40 全分辨率像素（≫ r·N = 4 px）⇒ 与关掉时相同。
TEST(SsrHintGpu, OffRayWindowDoesNothing) {
    GlEnv::Get().Ensure();
    ShaderManager mgr;
    Fixture f = MakeFixture();
    SsrUpsample up;
    up.Init(&mgr);

    // 沿射线法向偏移 40 px（朝 +x，保证 uv 仍在 [0,1] 内；朝 −x 会被"无命中"的
    // `uv.x < 0` 早退吃掉，测试就变成真空的了）。
    const float off_x = (static_cast<float>(f.hit_cx) + 0.5f + f.ray.dir_y * 40.0f) / kFullW;
    const float off_y = (static_cast<float>(f.hit_cy) + 0.5f - f.ray.dir_x * 40.0f) / kFullH;
    const unsigned int hit_uv = UploadUniformHitUv(off_x, off_y);

    SsrUpsample::Inputs ui = MakeUpsampleInputs(f, hit_uv, /*hint_on=*/false);
    const SsrUpsample::Outputs& off = up.Run(ui);
    const std::vector<float> base = ReadRgba(off.reflection_tex, kFullW, kFullH);
    ui.hint_enabled = true;
    const SsrUpsample::Outputs& on = up.Run(ui);
    const std::vector<float> hinted = ReadRgba(on.reflection_tex, kFullW, kFullH);

    // 只断言**探针像素**（及其 3×3）不变：伪造的 Q 落在这个 Q 点自己的射线上，
    // 别的像素本来就应该命中 —— 全图比较在这里没有意义。
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            const size_t i =
                (static_cast<size_t>(kProbeY + dy) * kFullW + (kProbeX + dx)) * 4;
            EXPECT_EQ(base[i + 0], hinted[i + 0]) << "(dx,dy)=" << dx << "," << dy;
            EXPECT_EQ(base[i + 1], hinted[i + 1]) << "(dx,dy)=" << dx << "," << dy;
            EXPECT_EQ(base[i + 2], hinted[i + 2]) << "(dx,dy)=" << dx << "," << dy;
            EXPECT_EQ(base[i + 3], hinted[i + 3]) << "(dx,dy)=" << dx << "," << dy;
        }
    }

    glDeleteTextures(1, &hit_uv);
    DeleteFixture(&f);
    up.Finalize();
}


// ⑤ 抽样叠加（调试档 5）：只产出一张独立叠加图，**不改**反射图/backface。
//   状态选 3（窗口内命中）⇒ fixture 里探针像素一定会被抽到（ratio = 2 ⇒ 约一半像素）。
//     · overlay 非 0，且确实有像素 alpha = 1（真的画了东西）；
//     · reflection / backface 与 debug = 0 逐字节相同（"只影响显示"的可执行断言）。
//   负向验证：把 FragDebugState 或叠加绘制误写进 FragReflection ⇒ 第二条会红；
//   把 uDbgCount 置 0 ⇒ 第一条会红。
TEST(SsrHintGpu, DebugSampleOverlayDoesNotChangeImage) {
    GlEnv::Get().Ensure();
    ShaderManager mgr;
    Fixture f = MakeFixture();
    SsrUpsample up;
    up.Init(&mgr);

    const unsigned int hit_uv =
        UploadUniformHitUv((f.hit_cx + 0.5f) / kFullW, (f.hit_cy + 0.5f) / kFullH);

    SsrUpsample::Inputs ui = MakeUpsampleInputs(f, hit_uv, /*hint_on=*/false);
    const SsrUpsample::Outputs& base = up.Run(ui);
    const std::vector<float> base_rgba = ReadRgba(base.reflection_tex, kFullW, kFullH);
    const std::vector<unsigned char> base_bf = ReadR8(base.backface_tex, kFullW, kFullH);
    EXPECT_EQ(0u, base.debug_overlay_tex) << "非调试档不应该产出叠加图";

    ui.hint_debug = 5;
    ui.hint_debug_ratio = 2;
    ui.hint_debug_state = 3;
    const SsrUpsample::Outputs& dbg = up.Run(ui);
    ASSERT_NE(0u, dbg.debug_overlay_tex) << "有绿色像素却没有叠加图";
    const std::vector<float> dbg_rgba = ReadRgba(dbg.reflection_tex, kFullW, kFullH);
    const std::vector<unsigned char> dbg_bf = ReadR8(dbg.backface_tex, kFullW, kFullH);
    EXPECT_EQ(0, std::memcmp(base_rgba.data(), dbg_rgba.data(), base_rgba.size() * sizeof(float)))
        << "调试叠加不许改反射图";
    EXPECT_EQ(0, std::memcmp(base_bf.data(), dbg_bf.data(), base_bf.size()))
        << "调试叠加不许改 backface";

    const std::vector<unsigned char> ov = ReadRgba8(dbg.debug_overlay_tex, kFullW, kFullH);
    int painted = 0;
    for (size_t i = 3; i < ov.size(); i += 4) {
        if (ov[i] != 0) {
            ++painted;
        }
    }
    EXPECT_GT(painted, 0) << "叠加图上一个像素都没画（对象列表为空或绘制没跑）";

    // 没有候选对象时（Q 全无效 ⇒ 状态 4，没有状态 5 的像素）⇒ 不产出叠加图，
    // 且消费端看到的是 0（tone map 不混合），而不是一张全 0 的叠加图。
    const unsigned int no_hit_uv = UploadUniformHitUv(-1.0f, -1.0f);
    SsrUpsample::Inputs no_hit = MakeUpsampleInputs(f, no_hit_uv, /*hint_on=*/false);
    no_hit.hint_debug = 5;
    no_hit.hint_debug_ratio = 2;
    no_hit.hint_debug_state = 5;
    const SsrUpsample::Outputs& none = up.Run(no_hit);
    EXPECT_EQ(0u, none.debug_overlay_tex) << "没有候选对象时不该产出叠加图";

    glDeleteTextures(1, &hit_uv);
    glDeleteTextures(1, &no_hit_uv);
    DeleteFixture(&f);
    up.Finalize();
}


// ⑥ 邻居法线为 0（属性 pass 没覆盖到的几何，例如 instanced 物体）：
//    降采样法线在那些 texel 上是 (0,0,0) ⇒ `normalize(0)` = NaN。
//    ⚠️ 这是**跨驱动的可移植性守卫**，不是本地回归网：Mesa 的 fmax 会把 NaN 吃掉
//    （max(NaN, floor) 返回 floor），所以 llvmpipe 上"有没有守卫"都过；但 GLSL 规范
//    允许 max/min 传播 NaN，在别的驱动上就会变成"整像素丢倒影"（A=NaN→0）。
//    期望：A 有限且 > 0（该 tap 退化成 weight floor）。
TEST(SsrHintGpu, ZeroNeighbourNormalKeepsCoverageFinite) {
    GlEnv::Get().Ensure();
    ShaderManager mgr;
    Fixture f = MakeFixture();
    SsrUpsample up;
    up.Init(&mgr);

    // 复制 fixture 的法线图，把探针所在 2×2 网格里的一个 texel 置 0。
    std::vector<float> dn(static_cast<size_t>(kSsrW) * kSsrH * 4, 0.0f);
    for (size_t i = 0; i < dn.size(); i += 4) {
        dn[i + 1] = 1.0f;
        dn[i + 3] = 1.0f;
    }
    const int tx = kProbeX / kScale;
    const int ty = kProbeY / kScale;
    const size_t idx0 = (static_cast<size_t>(ty) * kSsrW + tx) * 4;
    for (int c = 0; c < 4; ++c) {
        dn[idx0 + c] = 0.0f;
    }
    const unsigned int zero_normal = UploadFloat(kSsrW, kSsrH, GL_RGBA16F, GL_RGBA, dn);
    const unsigned int hit_uv = UploadUniformHitUv(-1.0f, -1.0f);

    SsrUpsample::Inputs ui = MakeUpsampleInputs(f, hit_uv, /*hint_on=*/false);
    ui.down_normal_tex = zero_normal;
    const SsrUpsample::Outputs& o = up.Run(ui);
    const std::vector<float> rgba = ReadRgba(o.reflection_tex, kFullW, kFullH);
    const size_t p = (static_cast<size_t>(kProbeY) * kFullW + kProbeX) * 4;
    EXPECT_TRUE(std::isfinite(rgba[p + 3])) << "A 被 NaN 污染（normalize(0)）";
    EXPECT_GT(rgba[p + 3], 0.0f) << "整像素丢了覆盖（法线为 0 的邻居把权重打成 NaN）";
    for (size_t i = 0; i < rgba.size(); ++i) {
        ASSERT_TRUE(std::isfinite(rgba[i])) << "反射图出现 NaN/Inf（第 " << i << " 个分量）";
    }

    glDeleteTextures(1, &zero_normal);
    glDeleteTextures(1, &hit_uv);
    DeleteFixture(&f);
    up.Finalize();
}

// ⑦ 源深度整张是空（reversed-Z：0 = 天空/无几何）⇒ hint 必须完全不命中
//    （= 与关掉 hint 的输出逐字节相同）。
//    回归（2026-12-20）：旧判据 `depth < 1.0` 在 reversed-Z 下把天空格当成 far 处的
//    几何 ⇒ 长射线在屏幕上"命中"天空格（就是 2026-12-03 修过的那条假命中）。
TEST(SsrHintGpu, EmptySourceDepthNeverHits) {
    GlEnv::Get().Ensure();
    ShaderManager mgr;
    Fixture f = MakeFixture();
    SsrUpsample up;
    up.Init(&mgr);

    // 源深度整张置 0（reversed-Z 的背景/天空）。
    glDeleteTextures(1, &f.src_depth);
    const std::vector<float> empty_depth(static_cast<size_t>(kFullW) * kFullH, 0.0f);
    f.src_depth = UploadFloat(kFullW, kFullH, GL_R32F, GL_RED, empty_depth);

    const unsigned int hit_uv =
        UploadUniformHitUv((f.hit_cx + 0.5f) / kFullW, (f.hit_cy + 0.5f) / kFullH);
    SsrUpsample::Inputs ui = MakeUpsampleInputs(f, hit_uv, /*hint_on=*/false);
    const SsrUpsample::Outputs& off = up.Run(ui);
    const std::vector<float> base = ReadRgba(off.reflection_tex, kFullW, kFullH);

    ui.hint_enabled = true;
    const SsrUpsample::Outputs& on = up.Run(ui);
    const std::vector<float> hinted = ReadRgba(on.reflection_tex, kFullW, kFullH);

    ASSERT_EQ(base.size(), hinted.size());
    for (size_t i = 0; i < base.size(); ++i) {
        ASSERT_EQ(base[i], hinted[i])
            << "天空格被当成几何命中（第 " << i << " 个分量）";
    }

    glDeleteTextures(1, &hit_uv);
    DeleteFixture(&f);
    up.Finalize();
}

}  // namespace
