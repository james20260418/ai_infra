// JPOV DebugInfo 单元测试（纯 CPU，不渲染）
//
// 测什么：DebugString() 的**契约**——因为这份文本要被内置 8x8 点阵字体直接画到
// 屏幕上，凡是它不能表示的字符就会静默变成空白。所以这里最硬的一条断言是
// 「输出必须是纯可打印 ASCII（+ '\n'）」：任何将来往标签里塞中文/emoji 的改动
// 都会在这里挂掉，而不是在屏幕上悄悄变成空格。
//
// 断言清单：
//   1. 默认构造：kind=unknown、分辨率 0x0、帧 0、fps 0 都能被格式化出来，不崩
//   2. 字段确实进了文本（renderer/vendor/version/camera 的数值都能在输出里找到）
//   3. 纯 ASCII 且无 '\t'/'\r'，末尾不带换行
//   4. 超长 GL 字符串**换行而不截断**（一个字符都不许丢），且每行长度有界
//   5. 空 GL 字符串显示占位符（不出现空白的 "vendor  |" 这种断裂格式）

#include <algorithm>
#include <cstdint>
#include <cstdio>   // std::sscanf：机位行的 float round-trip 断言用
#include <string>
#include <vector>

#include <glog/logging.h>
#include <gtest/gtest.h>

#include "tools/jpov/interface/debug_info.h"

namespace {

// 输出里是否全为可打印 ASCII 或 '\n'。这是内置点阵字体的可渲染范围。
bool IsRenderableAscii(const std::string& s) {
    for (const char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c == '\n') {
            continue;
        }
        if (c < 32 || c > 126) {
            return false;
        }
    }
    return true;
}

TEST(DebugInfo, DefaultConstructedFormats) {
    const jpov::DebugInfo info;
    const std::string s = info.DebugString();

    EXPECT_NE(s.find("unknown"), std::string::npos)
        << "默认 kind 应为 kUnknown；实际输出：\n" << s;
    EXPECT_NE(s.find("0x0"), std::string::npos) << "未渲染时应显示 0x0；实际：\n" << s;
    EXPECT_NE(s.find("frame 0"), std::string::npos) << "实际：\n" << s;
    EXPECT_NE(s.find("fps 0.0"), std::string::npos) << "实际：\n" << s;
    EXPECT_TRUE(IsRenderableAscii(s)) << "输出含点阵字体画不出的字符：\n" << s;
}

TEST(DebugInfo, FieldsAppearInText) {
    jpov::DebugInfo info;
    info.gpu.kind = jpov::GpuKind::kCpuRaster;
    info.gpu.renderer = "llvmpipe (LLVM 15.0.7, 256 bits)";
    info.gpu.vendor = "Mesa/X.org";
    info.gpu.version = "4.5 (Core Profile) Mesa 23.0.4";
    info.gpu.glsl_version = "4.50";
    info.gpu.max_texture_size = 16384;
    info.gpu.max_vertex_attribs = 16;
    info.gpu.max_color_attachments = 8;
    info.camera.position = {1.25f, -2.5f, 3.0f};
    info.camera.target = {4.0f, 5.0f, 6.0f};
    info.camera.fov = 45.0f;
    info.camera.near = 0.5f;
    info.camera.far = 250.0f;
    info.width = 1280.0f;
    info.height = 720.0f;
    info.frame_count = 42;
    info.fps = 59.5f;

    const std::string s = info.DebugString();

    EXPECT_NE(s.find("cpu-raster"), std::string::npos) << s;
    EXPECT_NE(s.find("llvmpipe"), std::string::npos) << s;
    EXPECT_NE(s.find("Mesa/X.org"), std::string::npos) << s;
    EXPECT_NE(s.find("4.5 (Core Profile) Mesa 23.0.4"), std::string::npos) << s;
    EXPECT_NE(s.find("4.50"), std::string::npos) << s;
    EXPECT_NE(s.find("max_tex 16384"), std::string::npos) << s;
    EXPECT_NE(s.find("max_attribs 16"), std::string::npos) << s;
    EXPECT_NE(s.find("max_color_attach 8"), std::string::npos) << s;
    EXPECT_NE(s.find("1280x720"), std::string::npos) << s;
    EXPECT_NE(s.find("frame 42"), std::string::npos) << s;
    EXPECT_NE(s.find("fps 59.5"), std::string::npos) << s;
    EXPECT_NE(s.find("(1.25, -2.5, 3)"), std::string::npos) << s;
    EXPECT_NE(s.find("(4, 5, 6)"), std::string::npos) << s;
    EXPECT_NE(s.find("fov 45"), std::string::npos) << s;
    EXPECT_NE(s.find("near 0.5"), std::string::npos) << s;
    EXPECT_NE(s.find("far 250"), std::string::npos) << s;
    EXPECT_TRUE(IsRenderableAscii(s)) << s;
}

// 机位行必须是 **float round-trip** 精度（%.9g）：把打印出来的数字原样 scanf 回去，
// 必须得到**同一个 float**。这是「看 HUD 就能复现别人那台相机」的唯一依据，
// 也是 %.2f 时代做不到的事（0.04214537 → "0.04"，掠射角根本复现不出来）。
TEST(DebugInfo, CameraLineRoundTripsFloats) {
    jpov::DebugInfo info;
    info.camera.position = {0.042145371f, -2.5000001f, 3.0000002f};
    info.camera.target = {0.0f, 0.0f, 0.0f};
    info.camera.up = {0.0f, 1.0f, 0.0f};
    info.camera.fov = 60.0f;
    info.camera.near = 0.05f;
    info.camera.far = 1000.0f;
    const std::string s = info.DebugString();

    float px = 0.0f, py = 0.0f, pz = 0.0f;
    const std::size_t at = s.find("CAM  pos");
    ASSERT_NE(at, std::string::npos) << "输出里没有机位行：\n" << s;
    ASSERT_EQ(std::sscanf(s.c_str() + at, "CAM  pos (%f, %f, %f)", &px, &py, &pz), 3)
        << "机位行解析失败，实际输出：\n" << s;
    EXPECT_EQ(px, info.camera.position.x());
    EXPECT_EQ(py, info.camera.position.y());
    EXPECT_EQ(pz, info.camera.position.z());
}

TEST(DebugInfo, NoTrailingNewlineAndNoControlChars) {
    jpov::DebugInfo info;
    info.gpu.renderer = "x";
    const std::string s = info.DebugString();

    ASSERT_FALSE(s.empty());
    EXPECT_NE(s.back(), '\n') << "末尾不该带换行（调用方按行切分更省事）";
    EXPECT_EQ(s.find('\r'), std::string::npos);
    EXPECT_EQ(s.find('\t'), std::string::npos);
    // 多行：至少 6 行（第一行 + 硬件 6 行 + 相机 2 行 = 9 行）
    int lines = 1;
    for (const char ch : s) {
        if (ch == '\n') {
            ++lines;
        }
    }
    EXPECT_GE(lines, 6) << "期望多行 HUD；实际：\n" << s;
}

TEST(DebugInfo, LongGlStringWrapsWithoutLosingChars) {
    jpov::DebugInfo info;
    const std::string blob(500, 'R');   // 远超一行
    info.gpu.renderer = blob;
    const std::string s = info.DebugString();

    // 1) 不截断：500 个 R 一个都不能少（"..." 会掩盖真信息，已废弃）。
    EXPECT_EQ(s.find("..."), std::string::npos) << "不该再出现截断标记；实际：\n" << s;
    std::size_t r_count = 0;
    for (const char ch : s) {
        if (ch == 'R') {
            ++r_count;
        }
    }
    EXPECT_EQ(r_count, blob.size()) << "换行过程丢了字符（" << r_count << "/"
                                     << blob.size() << "）：\n" << s;

    // 2) 每行仍受宽度契约约束。
    std::size_t line_len = 0;
    for (const char ch : s) {
        if (ch == '\n') {
            line_len = 0;
            continue;
        }
        ++line_len;
        EXPECT_LE(line_len, static_cast<std::size_t>(jpov::DebugInfo::kMaxLineChars))
            << "单行过长，HUD 会被撑出屏幕";
    }
}

// 换行必须发生在空格处（不把单词切两半），并给续行挂缩进。
TEST(DebugInfo, LongDriverStringWrapsAtSpacesWithHangingIndent) {
    jpov::DebugInfo info;
    // 57 字符、含空格：一整行放不下（61 - 5 缩进 - 3 "GL " = 53 可用）
    info.gpu.version = "4.5 (Compatibility Profile) Mesa 25.2.8-0ubuntu0.24.04.4";

    const std::string s = info.DebugString();
    std::vector<std::string> lines;
    std::string cur;
    for (const char ch : s) {
        if (ch == '\n') {
            lines.push_back(cur);
            cur.clear();
            continue;
        }
        cur += ch;
    }
    lines.push_back(cur);

    // 找以 "     GL " 开头的那条，它后面必须紧跟至少一条续行。
    std::size_t idx = lines.size();
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].rfind("     GL ", 0) == 0) {
            idx = i;
            break;
        }
    }
    ASSERT_LT(idx, lines.size()) << "没找到 GL 行；实际：\n" << s;
    ASSERT_LT(idx + 1, lines.size()) << "这条 GL 行应该被折成两行；实际：\n" << s;

    // 续行 = 5(原缩进) + 5(挂缩进) 个空格开头。
    EXPECT_EQ(lines[idx + 1].rfind("          ", 0), 0u)
        << "续行缺挂缩进：[" << lines[idx + 1] << "]";
    // 断点落在空格处：两段拼回来必须等于原串（只多一个空格）。
    const std::string merged = lines[idx].substr(8) + " " + lines[idx + 1].substr(10);
    EXPECT_EQ(merged, info.gpu.version)
        << "换行没有在空格处断开（把单词切两半了）：\n" << merged << "\nvs\n"
        << info.gpu.version;
}

// 宽度契约（= 「debug 文字固定 500px」）：**每一条 GL 字段都撑到上限 + 世界坐标
// 上万 + 远平面 100000** 这种最坏组合下，单行仍然 <= kMaxLineChars。
// 这是唯一能保证「HUD 占地确定」的断言 —— 光靠"截断字段"管不住 snprintf 出来的
// 数字宽度（一度以为 5 空格缩进 + 56 字符就够了，实测 -12345.67 会顶破）。
TEST(DebugInfo, EveryLineFitsWidthContractEvenInWorstCase) {
    jpov::DebugInfo info;
    info.gpu.renderer = std::string(500, 'R');
    info.gpu.vendor = std::string(500, 'V');
    info.gpu.version = std::string(500, 'G');
    info.gpu.glsl_version = std::string(500, 'S');
    info.gpu.max_texture_size = 1073741824;
    info.gpu.max_vertex_attribs = 123456789;
    info.gpu.max_color_attachments = 987654321;
    info.camera.position = {-99999.99f, -88888.88f, -77777.77f};
    info.camera.target = {99999.99f, 88888.88f, 77777.77f};
    info.camera.up = {-1.0f, 0.5f, -0.5f};
    info.camera.fov = 179.9f;
    info.camera.near = 0.01f;
    info.camera.far = 100000.0f;
    info.width = 4294967295.0f;
    info.height = 4294967295.0f;
    info.frame_count = 9223372036854775807LL;
    info.fps = 9999.9f;
    info.log_warning = std::string(500, 'W');

    const std::string s = info.DebugString();
    std::size_t line_len = 0;
    int line_no = 0;
    for (const char ch : s) {
        if (ch == '\n') {
            ++line_no;
            line_len = 0;
            continue;
        }
        ++line_len;
        EXPECT_LE(line_len, static_cast<std::size_t>(jpov::DebugInfo::kMaxLineChars))
            << "第 " << line_no << " 行超过 kMaxLineChars（= 500px 预算）：\n" << s;
    }
    EXPECT_TRUE(IsRenderableAscii(s)) << s;
}

// 日志写不了时（exe 目录不可写 / 只能走 stderr），F3 HUD 必须直接报警。
// 告警文本可能带中文路径（Windows 用户名）：必须清洗成 ASCII，否则点阵字体
// 画不出来、还可能撑破 500px 版面契约。
TEST(DebugInfo, LogWarningAppearsAndStaysAscii) {
    jpov::DebugInfo info;
    EXPECT_EQ(info.DebugString().find("LOG!"), std::string::npos)
        << "正常（无告警）时不该出现 LOG! 行";

    info.log_warning = "log path not writable: C:\\Users\\中文\\jpov_debug.log; using C:\\Temp\\jpov_debug.log";
    const std::string s = info.DebugString();
    EXPECT_NE(s.find("LOG! log path not writable"), std::string::npos) << s;
    EXPECT_TRUE(IsRenderableAscii(s)) << "告警行必须清洗成可打印 ASCII：\n" << s;
    EXPECT_EQ(s.find("中文"), std::string::npos) << "非 ASCII 应被替换：\n" << s;
}

TEST(DebugInfo, EmptyGlStringsUsePlaceholder) {
    jpov::DebugInfo info;   // 所有 GL 字符串为空
    const std::string s = info.DebugString();

    EXPECT_NE(s.find("(unavailable)"), std::string::npos)
        << "renderer 为空应显示占位符；实际：\n" << s;
    // 占位符为 "?"：一个 GL 字段一行，空串不产生断裂格式
    EXPECT_NE(s.find("vendor ?"), std::string::npos) << "实际：\n" << s;
    EXPECT_NE(s.find("GL ?"), std::string::npos) << "实际：\n" << s;
}

// ---- per-pass 耗时表（docs/jpov_pass_timing_design.md）----
// 表头 + 每个 pass 一行；active 的显示数字、没跑的显示 '-'；末尾有 TOTAL。
// 用「按行找 + 子串断言」而非硬编码空格：列对齐由 %-11s/%7s 格式保证（确定性），
// 测试只锁语义（数字在不在、'-' 在不在、有没有数字泄漏），不被空格数绑死。
namespace {
std::vector<std::string> SplitLines(const std::string& s) {
    std::vector<std::string> lines;
    std::string cur;
    for (const char ch : s) {
        if (ch == '\n') {
            lines.push_back(cur);
            cur.clear();
        } else {
            cur += ch;
        }
    }
    lines.push_back(cur);
    return lines;
}
}  // namespace

TEST(DebugInfo, TimingTableShowsActiveAndInactivePasses) {
    jpov::DebugInfo info;
    info.timing.total_ms = 16.71;
    // shadow：active + 有 GPU 数据；strip：active 但还没 GPU 数据。
    auto& sh = info.timing.pass[static_cast<int>(jpov::PassId::kShadow)];
    sh.active = true;
    sh.cpu_ms = 0.12;
    sh.gpu_ms = 0.88;
    sh.has_gpu = true;
    auto& st = info.timing.pass[static_cast<int>(jpov::PassId::kStrip)];
    st.active = true;
    st.cpu_ms = 0.18;

    const std::string s = info.DebugString();
    const std::vector<std::string> lines = SplitLines(s);

    auto find = [&](const std::string& prefix) {
        return std::find_if(lines.begin(), lines.end(),
                            [&](const std::string& l) { return l.rfind(prefix, 0) == 0; });
    };

    const auto header = find("PASS");
    ASSERT_NE(header, lines.end()) << "没找到表头：\n" << s;
    EXPECT_NE(header->find("CPU"), std::string::npos);
    EXPECT_NE(header->find("GPU"), std::string::npos);

    const auto shadow_line = find("shadow");
    ASSERT_NE(shadow_line, lines.end()) << s;
    EXPECT_NE(shadow_line->find("0.12"), std::string::npos) << *shadow_line;
    EXPECT_NE(shadow_line->find("0.88"), std::string::npos) << *shadow_line;

    const auto strip_line = find("strip");
    ASSERT_NE(strip_line, lines.end()) << s;
    EXPECT_NE(strip_line->find("0.18"), std::string::npos) << *strip_line;
    EXPECT_NE(strip_line->find('-'), std::string::npos)
        << "strip 还没 GPU 数据，GPU 列应显示 '-'：" << *strip_line;

    const auto bloom_line = find("bloom");
    ASSERT_NE(bloom_line, lines.end()) << s;
    EXPECT_EQ(bloom_line->find_first_of("0123456789"), std::string::npos)
        << "没跑的 pass 整行不该有数字：" << *bloom_line;

    const auto total_line = find("TOTAL");
    ASSERT_NE(total_line, lines.end()) << s;
    EXPECT_NE(total_line->find("16.71"), std::string::npos) << *total_line;
    EXPECT_TRUE(IsRenderableAscii(s)) << s;
}

// 16 个 pass 全部出现在表里（枚举完整性：加新 pass 忘了进 PassName 会在这里暴露）。
TEST(DebugInfo, TimingTableListsAllPasses) {
    jpov::DebugInfo info;
    const std::string s = info.DebugString();
    for (int i = 0; i < jpov::kNumPasses; ++i) {
        const char* name = jpov::PassName(static_cast<jpov::PassId>(i));
        EXPECT_NE(std::string(name), "?") << "PassId " << i << " 没有名字";
        EXPECT_NE(s.find(name), std::string::npos)
            << "pass " << name << " 没出现在表里；实际：\n" << s;
    }
    EXPECT_EQ(jpov::kNumPasses, 16) << "pass 数量变了要同步设计文档";
}

}  // namespace
