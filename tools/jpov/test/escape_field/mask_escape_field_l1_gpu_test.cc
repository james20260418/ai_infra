// JPOV 掩码逃逸场 L1 的 GPU 测试（headless GL / llvmpipe）。
//
// 本文件只锁**工程正确性**，不锁算法数值（逐格对拍 CPU 参考在另一个 target）：
//   ① headless GL context + ShaderManager 能跑起来，FBO / R16F 颜色附件在 llvmpipe 上合法；
//   ② 恰好 12 个全屏 pass（GL_PRIMITIVES_GENERATED 计数），一个不多一个不少；
//   ③ field_tex 的契约：R16F、尺寸随 Draw 的 w/h、同尺寸重复 Draw 复用同一张纹理；
//   ④ Draw 的前后 GL 状态原样（FBO / viewport / program / 纹理单元 / 混合 / 深度 / 剔除 /
//      裁剪 / color mask），否则把它塞进渲染链路时会把调用方 silently 改坏；
//   ⑤ 读回通路本身是通的：单洞 = 0、贴边 = 1（屏外按非 mask 计）。

#define GL_GLEXT_PROTOTYPES

#include <memory>
#include <vector>

#include <GL/gl.h>
#include <GL/glext.h>

#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include <glog/logging.h>
#include <gtest/gtest.h>

#include "tools/jpov/test/escape_field/mask_escape_field_l1_gpu_harness.h"

namespace {

using jpov::escape_field_test::Fixture;

// ───────────────────────── 用例 ─────────────────────────

// 资源建立：Init 之后 Draw 一次即可得到非空 field_tex，且 R16F 颜色附件在
// llvmpipe 上被接受（FBO 完整性由 CreateTarget 的 CHECK 保证），全程无 GL 错误。
TEST(MaskEscapeFieldL1GpuTest, DrawProducesFieldTextureWithoutGlError) {
    Fixture f;
    f.Setup();
    const int w = 17;
    const int h = 13;
    const unsigned int mask = f.TrackMask(std::vector<unsigned char>(w * h, 1), w, h);
    while (glGetError() != GL_NO_ERROR) {
    }

    f.field.Draw(mask, w, h, /*cap=*/63);

    EXPECT_NE(f.field.field_tex(), 0u);
    EXPECT_EQ(glGetError(), GL_NO_ERROR);
}

// field_tex 的契约：R16F + 与 Draw 的 w/h 同尺寸；尺寸变化后重建到新尺寸。
TEST(MaskEscapeFieldL1GpuTest, FieldTextureIsR16fAndTracksDrawSize) {
    Fixture f;
    f.Setup();
    const std::vector<int> sizes = {17, 13, 64, 48};

    for (size_t i = 0; i < sizes.size(); i += 2) {
        const int w = sizes[i];
        const int h = sizes[i + 1];
        const unsigned int mask = f.TrackMask(std::vector<unsigned char>(w * h, 1), w, h);
        f.field.Draw(mask, w, h, /*cap=*/63);

        glBindTexture(GL_TEXTURE_2D, f.field.field_tex());
        GLint internal_format = 0;
        GLint tex_w = 0;
        GLint tex_h = 0;
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT,
                                 &internal_format);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &tex_w);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &tex_h);
        glBindTexture(GL_TEXTURE_2D, 0);

        EXPECT_EQ(internal_format, GL_R16F);
        EXPECT_EQ(tex_w, w);
        EXPECT_EQ(tex_h, h);

        // 同尺寸重复 Draw 只换 uniform，不重建资源（field_tex 名字不变）。
        const unsigned int first_id = f.field.field_tex();
        f.field.Draw(mask, w, h, /*cap=*/7);
        EXPECT_EQ(f.field.field_tex(), first_id);
    }
}

// 12 趟全屏是算法的趟数预算：多一趟是白花 GPU 时间，少一趟是算法不完整。
TEST(MaskEscapeFieldL1GpuTest, DrawEmitsExactlyTwelveFullscreenPasses) {
    Fixture f;
    f.Setup();
    const int w = 32;
    const int h = 24;
    const unsigned int mask = f.TrackMask(std::vector<unsigned char>(w * h, 1), w, h);

    GLuint query = 0;
    glGenQueries(1, &query);
    glBeginQuery(GL_PRIMITIVES_GENERATED, query);
    f.field.Draw(mask, w, h, /*cap=*/63);
    glEndQuery(GL_PRIMITIVES_GENERATED);
    GLuint primitives = 0;
    glGetQueryObjectuiv(query, GL_QUERY_RESULT, &primitives);
    glDeleteQueries(1, &query);

    EXPECT_EQ(primitives, static_cast<GLuint>(jpov::MaskEscapeFieldL1::kTotalPasses));
    EXPECT_EQ(jpov::MaskEscapeFieldL1::kTotalPasses, 12);
}

// Draw 是插进别人的渲染链路里跑的：所有被它碰过的状态必须原样还回去。
TEST(MaskEscapeFieldL1GpuTest, DrawRestoresCallerGlState) {
    Fixture f;
    f.Setup();
    const int w = 17;
    const int h = 13;
    const unsigned int mask = f.TrackMask(std::vector<unsigned char>(w * h, 1), w, h);

    // 调用方状态：非默认的 FBO / viewport / 四个纹理单元 / 混合 / 深度 / 剔除 / 裁剪 / color mask，
    // 以及当前 program（预置为 0：Draw 结束后若残留自己的 program，这里会当场红）。
    unsigned int user_tex[4] = {0, 0, 0, 0};
    glGenTextures(4, user_tex);
    for (int i = 0; i < 4; ++i) {
        glBindTexture(GL_TEXTURE_2D, user_tex[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }
    glBindTexture(GL_TEXTURE_2D, 0);

    unsigned int user_color = 0;
    glGenTextures(1, &user_color);
    glBindTexture(GL_TEXTURE_2D, user_color);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindTexture(GL_TEXTURE_2D, 0);
    unsigned int user_fbo = 0;
    glGenFramebuffers(1, &user_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, user_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, user_color, 0);

    glViewport(3, 5, 11, 13);
    glEnable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glEnable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_TRUE);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, user_tex[2]);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, user_tex[0]);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, user_tex[1]);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, user_tex[3]);
    glActiveTexture(GL_TEXTURE2);
    glUseProgram(0);

    f.field.Draw(mask, w, h, /*cap=*/63);

    GLint draw_fbo = 0;
    GLint read_fbo = 0;
    GLint viewport[4] = {0, 0, 0, 0};
    GLint active = 0;
    GLint program = -1;
    GLint bound[4] = {0, 0, 0, 0};
    GLboolean color_mask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fbo);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fbo);
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetBooleanv(GL_COLOR_WRITEMASK, color_mask);
    for (int i = 0; i < 4; ++i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound[i]);
    }
    glActiveTexture(static_cast<GLenum>(active));

    EXPECT_EQ(draw_fbo, static_cast<GLint>(user_fbo));
    EXPECT_EQ(read_fbo, static_cast<GLint>(user_fbo));
    EXPECT_EQ(viewport[0], 3);
    EXPECT_EQ(viewport[1], 5);
    EXPECT_EQ(viewport[2], 11);
    EXPECT_EQ(viewport[3], 13);
    EXPECT_EQ(active, GL_TEXTURE2);
    EXPECT_EQ(program, 0);
    for (int i = 0; i < 4; ++i) {
        EXPECT_EQ(bound[i], static_cast<GLint>(user_tex[i])) << "texture unit " << i;
    }
    EXPECT_EQ(color_mask[0], GL_TRUE);
    EXPECT_EQ(color_mask[1], GL_FALSE);
    EXPECT_EQ(color_mask[2], GL_TRUE);
    EXPECT_EQ(color_mask[3], GL_TRUE);
    EXPECT_EQ(glIsEnabled(GL_BLEND), GL_TRUE);
    EXPECT_EQ(glIsEnabled(GL_DEPTH_TEST), GL_FALSE);
    EXPECT_EQ(glIsEnabled(GL_CULL_FACE), GL_TRUE);
    EXPECT_EQ(glIsEnabled(GL_SCISSOR_TEST), GL_TRUE);

    // 收尾清掉本用例的状态，避免影响后续用例。
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &user_fbo);
    glDeleteTextures(4, user_tex);
    glDeleteTextures(1, &user_color);
}

// 状态恢复的另一面：Draw 保存/恢复的是纹理单元 0..3，但它建资源时绑的是**当前 active 单元**。
// 调用方的 active 单元在 4 以上时，那个单元原来的绑定会被偷偷清成 0 —— 帧间不报错，
// 只表现为别处采样变黑，所以必须钉住。
TEST(MaskEscapeFieldL1GpuTest, DrawRestoresBindingOnActiveUnitBeyondFour) {
    Fixture f;
    f.Setup();
    const int w = 9;
    const int h = 7;
    const unsigned int mask = f.TrackMask(std::vector<unsigned char>(w * h, 1), w, h);

    unsigned int user_tex = 0;
    glGenTextures(1, &user_tex);
    glBindTexture(GL_TEXTURE_2D, user_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindTexture(GL_TEXTURE_2D, 0);

    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D, user_tex);

    f.field.Draw(mask, w, h, /*cap=*/63);

    GLint active = 0;
    GLint bound = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    EXPECT_EQ(active, static_cast<GLint>(GL_TEXTURE5));
    EXPECT_EQ(bound, static_cast<GLint>(user_tex)) << "unit 5 的绑定被 Draw 清掉了";

    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glDeleteTextures(1, &user_tex);
}

// 读回通路 + 两条边界语义：单洞（唯一的非 mask 像素）= 0；画面四边 = 1（出屏算非 mask）。
// 完整数值矩阵与 CPU 参考逐格对拍在另一个 target。
TEST(MaskEscapeFieldL1GpuTest, SingleHoleIsZeroAndScreenEdgeIsOne) {
    Fixture f;
    f.Setup();
    const int w = 17;
    const int h = 13;
    const int hole_x = 8;
    const int hole_y = 6;
    std::vector<unsigned char> mask(static_cast<size_t>(w) * h, 1);
    mask[static_cast<size_t>(hole_y) * w + hole_x] = 0;
    const unsigned int mask_tex = f.TrackMask(mask, w, h);

    f.field.Draw(mask_tex, w, h, /*cap=*/63);
    const std::vector<float> values = f.ReadField(w, h);

    EXPECT_EQ(values[static_cast<size_t>(hole_y) * w + hole_x], 0.0f);
    // 洞的正上方 1 px：到洞的 L1 距离 = 1，且比到任何屏边都近。
    EXPECT_EQ(values[static_cast<size_t>(hole_y - 1) * w + hole_x], 1.0f);
    // 四边：到屏外的距离恒为 1（角上也是 1，min(1,1)）。
    EXPECT_EQ(values[0], 1.0f);
    EXPECT_EQ(values[w - 1], 1.0f);
    EXPECT_EQ(values[static_cast<size_t>(h - 1) * w], 1.0f);
    EXPECT_EQ(values[static_cast<size_t>(h - 1) * w + w - 1], 1.0f);
}

// 尺寸变化会删掉旧的 ping-pong / 场纹理。调用方（例如接了线的 warp）上一帧可能正把场纹理
// 绑在某个单元上采样；Draw 恢复绑定的时候**不能把已经删掉的名字绑回去** —— GL 会用一个
// 已释放的名字复活一张空纹理，别处采样悄悄变黑，帧间不报错。
TEST(MaskEscapeFieldL1GpuTest, SizeChangeDoesNotResurrectCallerBoundOldFieldTexture) {
    Fixture f;
    f.Setup();
    const int small_w = 9;
    const int small_h = 7;
    const unsigned int small_mask =
        f.TrackMask(std::vector<unsigned char>(small_w * small_h, 1), small_w, small_h);
    f.field.Draw(small_mask, small_w, small_h, /*cap=*/63);
    const unsigned int old_field = f.field.field_tex();
    ASSERT_NE(old_field, 0u);

    // 模拟上一帧的消费方：场纹理绑在单元 2 上没解绑。
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, old_field);
    glActiveTexture(GL_TEXTURE0);

    const int w = 17;
    const int h = 13;
    const unsigned int mask = f.TrackMask(std::vector<unsigned char>(w * h, 1), w, h);
    f.field.Draw(mask, w, h, /*cap=*/63);   // 尺寸变化 ⇒ 旧纹理在 Ensure 里被删掉

    GLint bound = -1;
    glActiveTexture(GL_TEXTURE2);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);

    // 契约：旧名字已经不存在了，恢复成 0 —— 不能把上一帧的场纹理名字绑回调用方的单元。
    // （名字本身不能当信号：删掉的名字常被随后新建的纹理合法复用，所以这里只看绑定。）
    EXPECT_EQ(bound, 0) << "已删除的旧场纹理被绑回了单元 2";
}

// 生命周期契约：Draw 之前没有场纹理；Finalize 真释放（名字不再是纹理）；可重复调用；
// 同一个对象重新 Init 后还能算出同一张场。否则接线方会在 context 重建 / 切分辨率时漏资源。
TEST(MaskEscapeFieldL1GpuTest, FinalizeReleasesResourcesAndReinitReproducesField) {
    Fixture f;
    f.Setup();
    const int w = 17;
    const int h = 13;
    const int hole_x = 8;
    const int hole_y = 6;
    std::vector<unsigned char> mask(static_cast<size_t>(w) * h, 1);
    mask[static_cast<size_t>(hole_y) * w + hole_x] = 0;
    const unsigned int mask_tex = f.TrackMask(mask, w, h);

    EXPECT_EQ(f.field.field_tex(), 0u) << "Draw 之前不该有场纹理";

    f.field.Draw(mask_tex, w, h, /*cap=*/63);
    const unsigned int field = f.field.field_tex();
    ASSERT_NE(field, 0u);
    EXPECT_EQ(glIsTexture(field), GL_TRUE);

    f.field.Finalize();
    EXPECT_EQ(glIsTexture(field), GL_FALSE) << "Finalize 没有释放场纹理";
    f.field.Finalize();   // 契约：可重复调用

    f.field.Init(&f.shader_mgr);
    f.field.Draw(mask_tex, w, h, /*cap=*/63);
    const std::vector<float> values = f.ReadField(w, h);
    EXPECT_EQ(values[static_cast<size_t>(hole_y) * w + hole_x], 0.0f);
    EXPECT_EQ(values[static_cast<size_t>(hole_y - 1) * w + hole_x], 1.0f);
    EXPECT_EQ(values[0], 1.0f);
}

}  // namespace
