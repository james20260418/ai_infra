// JPOV 掩码逃逸场 L1 —— 消费侧换算（escape_field_glsl.h）的性质测试。
//
// 被测对象是**渲染器将来真正会执行的那份 GLSL**：探针把 kEscapeFieldSafePxGlsl 拼进
// 自己的片元着色器，每个像素算一组「(像素, 方向) → s_safe」，再与 CPU 的射线出口距离
// 逐组比较。测试里不另写一份公式 —— 否则测的是转录，而不是实现。
//
// 性质（见 docs/jpov_mask_escape_field_l1.md §4）：s_safe(u) = max(0, min(d, cap) / (|ux| + |uy|) − margin) 必须处处
// ≤ 沿 u 的真实射线出口 ⇒ 0 次越界；并打印 s_safe / 出口 的中位数与 p05 当基线。
//
// 反向对照：同一批样本用 margin = 0 再算一遍，必须**抓得到**越界。没有这一步，
// 「0 次越界」也可能只是因为探针恒返回 0、或者比较器写反了。

#define GL_GLEXT_PROTOTYPES

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include <GL/gl.h>
#include <GL/glext.h>

#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include <glog/logging.h>
#include <gtest/gtest.h>

#include "tools/jpov/src/escape_field/escape_field_glsl.h"
#include "tools/jpov/src/escape_field/mask_escape_field_l1_cpu.h"
#include "tools/jpov/src/fog/fog_shader.h"
#include "tools/jpov/test/escape_field/escape_field_test_masks.h"
#include "tools/jpov/test/escape_field/mask_escape_field_l1_gpu_harness.h"

namespace {

using jpov::RayExitDistancePx;
using jpov::escape_field_test::Fixture;
using jpov::escape_field_test::FullMask;
using jpov::escape_field_test::MakeStructuredMask;
using jpov::escape_field_test::ReadTexFloat;

// 生产口径：6 趟水平 + 6 趟竖向覆盖 1..63。
constexpr int kCap = 63;
// 场是「中心到中心」，射线出口是「中心到边界」：相邻非 mask 差 0.5 px，统一留 1 px。
constexpr float kMarginPx = 1.0f;
constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 2.0f * kPi;

// 探针 FS：一次绘制把 n 组样本各算一行（输出纹理宽 = n、高 = 1）。
constexpr const char* kProbeMain = R"glsl(
out vec4 oResult;

uniform sampler2D uSamples;   // RGBA32F：每个 texel = (uv.x, uv.y, dir.x, dir.y)
uniform sampler2D uField;     // MaskEscapeFieldL1::field_tex()（R16F / NEAREST）
uniform float uCap;
uniform float uMargin;

void main() {
    ivec2 i = ivec2(gl_FragCoord.xy);
    vec4 s = texelFetch(uSamples, i, 0);
    float safe_px = EscapeFieldL1SafePx(uField, s.xy, s.zw, uCap, uMargin);
    oResult = vec4(safe_px, 0.0, 0.0, 1.0);
}
)glsl";

// 一组取样：(u, v) 是场纹理坐标，(dx, dy) 是像素空间方向（契约要求已归一化）。
struct ProbeSample {
    float u = 0.0f;
    float v = 0.0f;
    float dx = 0.0f;
    float dy = 0.0f;
};

// 驱动 escape_field_glsl.h 的探针：输入场纹理 + 样本，输出每组的 s_safe（像素）。
class SafePxProbe {
public:
    explicit SafePxProbe(jpov::ShaderManager* shader_mgr) {
        // 片段源码 = 版本头 + 被测片段 + 探针主体（与渲染器接线时的拼法一致）。
        fragment_ = std::string("#version 330 core\n") + jpov::kEscapeFieldSafePxGlsl + kProbeMain;
        jpov::ShaderSource source;
        source.vertex = jpov::kFogVs;
        source.fragment = fragment_.c_str();
        program_ = shader_mgr->GetOrCreate("escape_field_l1_safe_px_probe", source);
        u_samples_ = shader_mgr->GetUniform(program_, "uSamples");
        u_field_ = shader_mgr->GetUniform(program_, "uField");
        u_cap_ = shader_mgr->GetUniform(program_, "uCap");
        u_margin_ = shader_mgr->GetUniform(program_, "uMargin");
        CHECK_NE(program_, 0u);
        CHECK_GE(u_field_, 0) << "探针 shader 里找不到 uField（片段没拼进去？）";
    }

    std::vector<float> Evaluate(unsigned int field_tex, const std::vector<ProbeSample>& samples,
                                float cap, float margin) {
        const int n = static_cast<int>(samples.size());
        CHECK_GT(n, 0);
        std::vector<float> data(static_cast<std::size_t>(n) * 4);
        for (int i = 0; i < n; ++i) {
            data[static_cast<std::size_t>(i) * 4 + 0] = samples[static_cast<std::size_t>(i)].u;
            data[static_cast<std::size_t>(i) * 4 + 1] = samples[static_cast<std::size_t>(i)].v;
            data[static_cast<std::size_t>(i) * 4 + 2] = samples[static_cast<std::size_t>(i)].dx;
            data[static_cast<std::size_t>(i) * 4 + 3] = samples[static_cast<std::size_t>(i)].dy;
        }

        unsigned int samples_tex = 0;
        glGenTextures(1, &samples_tex);
        glBindTexture(GL_TEXTURE_2D, samples_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, n, 1, 0, GL_RGBA, GL_FLOAT, data.data());

        unsigned int out_tex = 0;
        glGenTextures(1, &out_tex);
        glBindTexture(GL_TEXTURE_2D, out_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, n, 1, 0, GL_RED, GL_FLOAT, nullptr);

        unsigned int fbo = 0;
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, out_tex, 0);
        const GLenum buf = GL_COLOR_ATTACHMENT0;
        glDrawBuffers(1, &buf);
        CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), GL_FRAMEBUFFER_COMPLETE);

        GLint prev_viewport[4] = {0, 0, 0, 0};
        glGetIntegerv(GL_VIEWPORT, prev_viewport);
        glViewport(0, 0, n, 1);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_SCISSOR_TEST);
        glUseProgram(program_);
        glUniform1f(u_cap_, cap);
        glUniform1f(u_margin_, margin);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, field_tex);
        glUniform1i(u_field_, 0);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, samples_tex);
        glUniform1i(u_samples_, 1);
        glDrawArrays(GL_TRIANGLES, 0, 3);

        std::vector<float> out = ReadTexFloat(out_tex, n, 1);

        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(prev_viewport[0], prev_viewport[1], prev_viewport[2], prev_viewport[3]);
        glUseProgram(0);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, 0);
        glDeleteFramebuffers(1, &fbo);
        glDeleteTextures(1, &out_tex);
        glDeleteTextures(1, &samples_tex);
        return out;
    }

private:
    std::string fragment_;
    unsigned int program_ = 0;
    int u_samples_ = -1;
    int u_field_ = -1;
    int u_cap_ = -1;
    int u_margin_ = -1;
};

// 单个样本的便捷包装。
float SafePxOf(SafePxProbe* probe, unsigned int field_tex, const ProbeSample& sample, float cap,
               float margin) {
    const std::vector<float> out = probe->Evaluate(field_tex, {sample}, cap, margin);
    CHECK_EQ(out.size(), 1u);
    return out[0];
}

}  // namespace

// ─────────────────────────── 性质：0 次越界 + 基线 ───────────────────────────

TEST(EscapeFieldGlslTest, DiamondBoundNeverExitsMask) {
    Fixture f;
    f.Setup();
    SafePxProbe probe(&f.shader_mgr);

    const int w = 64;
    const int h = 48;
    const int kRounds = 10;
    const int kSamplesPerRound = 200;
    std::mt19937 rng(20261214u);
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);

    int samples_total = 0;
    int violations = 0;            // margin = 1 px（生产口径）
    int violations_no_margin = 0;  // margin = 0（反向对照）
    int non_zero_safe = 0;
    std::vector<float> ratios;

    for (int round = 0; round < kRounds; ++round) {
        const std::vector<uint8_t> mask = MakeStructuredMask(w, h, round, &rng);
        const unsigned int mask_tex = f.TrackMask(mask, w, h);
        f.field.Draw(mask_tex, w, h, kCap);
        const std::vector<float> field = f.ReadField(w, h);

        // 只抽离边界 ≥ 8 px 的内部像素：d ≤ 2 的边界带像素 s_safe 必然为 0（本来就该走
        // 逐像素 DDA 保底），混进来会把基线拉平，让「下界有多紧」失去意义。
        std::vector<int> candidates;
        for (int i = 0; i < w * h; ++i) {
            const bool in_mask = mask[static_cast<std::size_t>(i)] != 0;
            if (in_mask && field[static_cast<std::size_t>(i)] >= 8.0f) {
                candidates.push_back(i);
            }
        }
        ASSERT_FALSE(candidates.empty()) << "round " << round;

        std::vector<ProbeSample> samples;
        std::vector<int> sample_index;   // 该样本取自哪个像素（比射线出口要用原图 mask）
        samples.reserve(kSamplesPerRound);
        sample_index.reserve(kSamplesPerRound);
        for (int k = 0; k < kSamplesPerRound; ++k) {
            const std::size_t pick = static_cast<std::size_t>(
                uniform(rng) * static_cast<float>(candidates.size())) % candidates.size();
            const int i = candidates[pick];
            const int x = i % w;
            const int y = i / w;

            // 方向三档轮流：轴对齐（界最紧）/ 45°（界最松）/ 任意角。
            float theta = kTwoPi * uniform(rng);
            const int family = samples_total % 3;
            if (family == 0) {
                theta = std::round(theta / (kPi * 0.5f)) * (kPi * 0.5f);
            } else if (family == 1) {
                theta = std::round(theta / (kPi * 0.25f)) * (kPi * 0.25f);
            }

            ProbeSample sample;
            sample.u = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
            sample.v = (static_cast<float>(y) + 0.5f) / static_cast<float>(h);
            sample.dx = std::cos(theta);
            sample.dy = std::sin(theta);
            samples.push_back(sample);
            sample_index.push_back(i);
            ++samples_total;
        }

        const unsigned int field_tex = f.field.field_tex();
        const std::vector<float> safe = probe.Evaluate(field_tex, samples, kCap, kMarginPx);
        const std::vector<float> safe_no_margin = probe.Evaluate(field_tex, samples, kCap, 0.0f);
        ASSERT_EQ(safe.size(), samples.size());
        ASSERT_EQ(safe_no_margin.size(), samples.size());

        for (std::size_t k = 0; k < samples.size(); ++k) {
            const int i = sample_index[k];
            const float exit_px = RayExitDistancePx(mask.data(), w, h, i % w, i / w, samples[k].dx,
                                                    samples[k].dy);
            if (safe[k] > 0.0f) {
                ++non_zero_safe;
            }
            if (safe[k] > exit_px + 1.0e-3f) {
                ++violations;
                if (violations <= 5) {
                    std::printf("[glsl-diamond] 越界 at (%d,%d) u=(%.3f,%.3f) safe=%.3f exit=%.3f\n",
                                i % w, i / w, samples[k].dx, samples[k].dy, safe[k], exit_px);
                }
            }
            if (safe_no_margin[k] > exit_px + 1.0e-3f) {
                ++violations_no_margin;
            }
            if (exit_px > 0.05f) {
                ratios.push_back(safe[k] / exit_px);
            }
        }
    }

    EXPECT_EQ(violations, 0) << "s_safe 越过了真实出口（下界性质被破坏）";
    // 反向对照：margin = 0 时同一批样本必然出现越界（场差半像素 ⇒ 必须留 1 px），
    // 同时证明探针与比较器确实在测东西，而不是恒 0 / 恒通过。
    EXPECT_GT(violations_no_margin, 0);
    // 护栏：样本必须真的产出非零下界，否则上面的「0 越界」是空转。
    EXPECT_GT(non_zero_safe, samples_total / 4);
    EXPECT_GT(ratios.size(), static_cast<std::size_t>(samples_total) / 2);

    // 基线（只记录，不设阈值）：接线后调参（cap / margin / 半分辨率）与这两个数字比。
    std::sort(ratios.begin(), ratios.end());
    const float median = ratios[ratios.size() / 2];
    const float p05 = ratios[static_cast<std::size_t>(0.05f * static_cast<float>(ratios.size()))];
    std::printf("[glsl-diamond] samples=%d violations=%d violations_no_margin=%d non_zero=%d "
                "ratio_median=%.3f ratio_p05=%.3f\n",
                samples_total, violations, violations_no_margin, non_zero_safe, median, p05);
}

// ─────────────────────────── 边界语义：出屏与退化方向 ───────────────────────────

// 场之外（uv 落在 [0,1) 外面）⇒ 0：屏外按非 mask 处理，那里没有可走的路。
// 这里故意用 CLAMP_TO_EDGE 的纹理 + 越界 uv —— 若实现靠 wrap 模式兜底就会拿到边缘值，
// 从而给出非零步长，本用例会红。
TEST(EscapeFieldGlslTest, SafePxRejectsOutOfFieldAndDegenerateDirection) {
    Fixture f;
    f.Setup();
    SafePxProbe probe(&f.shader_mgr);

    const int w = 17;
    const int h = 13;
    const unsigned int mask_tex = f.TrackMask(FullMask(w, h), w, h);
    f.field.Draw(mask_tex, w, h, kCap);
    const unsigned int field_tex = f.field.field_tex();
    while (glGetError() != GL_NO_ERROR) {
    }

    // 全 mask：中心像素 (8,6) 的 d = min(9, 9, 7, 7) = 7 ⇒ 轴对齐方向 s_safe = 7 − 1 = 6。
    const float center_x = (8.0f + 0.5f) / static_cast<float>(w);
    const float center_y = (6.0f + 0.5f) / static_cast<float>(h);
    EXPECT_NEAR(SafePxOf(&probe, field_tex, {center_x, center_y, 1.0f, 0.0f}, kCap, kMarginPx), 6.0f,
                1.0e-3f);

    const ProbeSample out_left = {-0.5f / static_cast<float>(w), center_y, 1.0f, 0.0f};
    const float past_right = (static_cast<float>(w) + 0.5f) / static_cast<float>(w);
    const float past_top = (static_cast<float>(h) + 0.5f) / static_cast<float>(h);
    const ProbeSample out_right = {past_right, center_y, 1.0f, 0.0f};
    const ProbeSample out_bottom = {center_x, -0.5f / static_cast<float>(h), 0.0f, 1.0f};
    const ProbeSample out_top = {center_x, past_top, 0.0f, 1.0f};
    EXPECT_EQ(SafePxOf(&probe, field_tex, out_left, kCap, kMarginPx), 0.0f);
    EXPECT_EQ(SafePxOf(&probe, field_tex, out_right, kCap, kMarginPx), 0.0f);
    EXPECT_EQ(SafePxOf(&probe, field_tex, out_bottom, kCap, kMarginPx), 0.0f);
    EXPECT_EQ(SafePxOf(&probe, field_tex, out_top, kCap, kMarginPx), 0.0f);

    // 方向退化（|dir| ≈ 0）⇒ 0，不猜。
    EXPECT_EQ(SafePxOf(&probe, field_tex, {center_x, center_y, 0.0f, 0.0f}, kCap, kMarginPx), 0.0f);
    EXPECT_EQ(SafePxOf(&probe, field_tex, {center_x, center_y, 1.0e-8f, 0.0f}, kCap, kMarginPx), 0.0f);
    EXPECT_EQ(glGetError(), GL_NO_ERROR);
}

// ─────────────────────────── cap：换算侧自己再压一次 ───────────────────────────

// 换算函数对场值再取一次 min(d, cap)：即使场按更大的 cap 算好，消费侧传更小的 cap
// 也必须守住（接线时 cap 由 warp 的 max_offset_px 决定，可能小于场的封顶）。
TEST(EscapeFieldGlslTest, SafePxClampsFieldToCap) {
    Fixture f;
    f.Setup();
    SafePxProbe probe(&f.shader_mgr);

    const int w = 64;
    const int h = 64;
    const unsigned int mask_tex = f.TrackMask(FullMask(w, h), w, h);
    f.field.Draw(mask_tex, w, h, kCap);   // 场按 63 封顶 ⇒ 中心 d = 32
    const unsigned int field_tex = f.field.field_tex();

    const float center_u = 32.5f / static_cast<float>(w);
    const float center_v = 32.5f / static_cast<float>(h);
    const ProbeSample center = {center_u, center_v, 1.0f, 0.0f};
    EXPECT_NEAR(SafePxOf(&probe, field_tex, center, 63.0f, kMarginPx), 31.0f, 1.0e-3f);
    EXPECT_NEAR(SafePxOf(&probe, field_tex, center, 8.0f, kMarginPx), 7.0f, 1.0e-3f);
    // cap = 1 px：连 1 px 余量都吃掉了 ⇒ 0（负数必须被 max(0, ·) 截掉）。
    EXPECT_EQ(SafePxOf(&probe, field_tex, center, 1.0f, kMarginPx), 0.0f);
}

// ─────────────────────────── 前置条件：场必须 NEAREST ───────────────────────────

// 换算函数用 texelFetch 取场，插值出来的距离没有意义（还会高估 ⇒ 越过出口）。
// 这条锁住「场纹理的过滤方式」这个隐性契约，接线时有人把它改成 LINEAR 会立刻红。
TEST(EscapeFieldGlslTest, FieldTextureIsNearestFiltered) {
    Fixture f;
    f.Setup();
    const int w = 17;
    const int h = 13;
    const unsigned int mask_tex = f.TrackMask(FullMask(w, h), w, h);
    f.field.Draw(mask_tex, w, h, kCap);

    glBindTexture(GL_TEXTURE_2D, f.field.field_tex());
    GLint min_filter = 0;
    GLint mag_filter = 0;
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &min_filter);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &mag_filter);
    glBindTexture(GL_TEXTURE_2D, 0);
    EXPECT_EQ(min_filter, static_cast<GLint>(GL_NEAREST));
    EXPECT_EQ(mag_filter, static_cast<GLint>(GL_NEAREST));
}
