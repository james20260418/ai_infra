// JPOV 静态集成验收 — 简版天光查看器
//
// 目的：**只用发布包（dist）里的公共头 + 静态库**构建一个真实可用的程序，
// 证明「拿走 dist 目录就能写 JPOV 应用」，不依赖 Bazel、不 include src/、
// 不下载第三方库。
//
// 功能（对齐 demo/jpov_skylight_viewer 的场景 0）：
//   · 三块不同 PBR 材质的方块（低反 / 高光 / 金属）+ 灰色地面 + 两个柱/墙
//   · 右键拖拽旋转视角、滚轮缩放（与 model viewer 同一套手感）
//   · 底部面板：浊度 / 太阳仰角 / 太阳方位 / 季节色温 / 环境镜面开关 + 消费量
//   · 天光由 CreateDefaultSkyCommand 构造，主平行光 + ambient 由它推导
//
// 模式：
//   ./minimal_skylight_viewer                       交互窗口（需 DISPLAY）
//   ./minimal_skylight_viewer --capture out.png     headless 单帧截图（CI 用）
//   ./minimal_skylight_viewer --smoke out.png       可见窗口 + 单帧（测窗口/GL）
//   ./minimal_skylight_viewer --diag                headless 单帧 + 打印 GPU 信息
//
// Windows 无控制台：构建脚本用 `-mwindows`（GUI 子系统）。所有诊断信息走
// JPOV 的标准 debug 日志（exe 同级 `jpov_debug.log`，Init 时截断、超限自动截断）；
// 本文件另外在 CRT 初始化阶段装一个未捕获异常过滤器，覆盖「main 之前就崩」的
// 极早期情况 —— 此时写同一个文件（append）。
//
// 构建：见同目录 build_and_run.sh（纯 g++ / MinGW，不经过 Bazel）。

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

#if defined(_WIN32)
#include <windows.h>

#include <csignal>
#include <fcntl.h>
#include <io.h>
#include <share.h>
#include <sys/stat.h>
#else
#include <unistd.h>
#endif

#include "jpov/jpov.h"           // 先来：它负责撤掉 windows.h 的 near/far 宏
#include "jpov/interface/ui.h"

namespace {

#if defined(_WIN32)
// ---------------------------------------------------------------------------
// 极早期崩溃兜底（main 之前；正常路径由 JPOV::Init 的 debug 日志接管）
// ---------------------------------------------------------------------------
void CrashWrite(const char* text) {
    if (text == nullptr) {
        return;
    }
    char exe_path[MAX_PATH] = {0};
    char path[MAX_PATH * 2] = {0};
    if (GetModuleFileNameA(nullptr, exe_path, MAX_PATH) > 0) {
        std::string exe(exe_path);
        const size_t slash = exe.find_last_of("\\/");
        const std::string dir =
            (slash == std::string::npos) ? std::string() : exe.substr(0, slash + 1);
        std::snprintf(path, sizeof(path), "%sjpov_debug.log", dir.c_str());
    }
    if (path[0] == '\0') {
        return;
    }
    int fd = -1;
    if (_sopen_s(&fd, path, _O_WRONLY | _O_CREAT | _O_APPEND | _O_BINARY,
                 _SH_DENYNO, _S_IREAD | _S_IWRITE) != 0) {
        return;
    }
    FILE* f = _fdopen(fd, "ab");
    if (f == nullptr) {
        _close(fd);
        return;
    }
    std::fwrite(text, 1, std::strlen(text), f);
    std::fclose(f);
}

LONG WINAPI EarlyCrashFilter(EXCEPTION_POINTERS* info) {
    char line[256];
    CrashWrite("\n*** FATAL: 未捕获异常（发生在 JPOV::Init 之前）***\n");
    const unsigned long long module_base =
        reinterpret_cast<unsigned long long>(GetModuleHandleA(nullptr));
    const EXCEPTION_RECORD* rec = (info != nullptr) ? info->ExceptionRecord : nullptr;
    if (rec != nullptr) {
        const unsigned long long addr =
            reinterpret_cast<unsigned long long>(rec->ExceptionAddress);
        std::snprintf(line, sizeof(line), "exception code = 0x%08lX\n",
                      static_cast<unsigned long>(rec->ExceptionCode));
        CrashWrite(line);
        std::snprintf(line, sizeof(line),
                      "fault address  = 0x%llX (exe rva = 0x%llX)\n", addr,
                      (module_base != 0) ? addr - module_base : 0ULL);
        CrashWrite(line);
    }
    if (info != nullptr && info->ContextRecord != nullptr) {
        const unsigned long long rip =
            static_cast<unsigned long long>(info->ContextRecord->Rip);
        std::snprintf(line, sizeof(line), "rip            = 0x%llX (exe rva = 0x%llX)\n",
                      rip, (module_base != 0) ? rip - module_base : 0ULL);
        CrashWrite(line);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

void AbortHandler(int) {
    CrashWrite("\n*** FATAL: abort() —— CHECK / LOG(FATAL) 触发（Init 之前）***\n");
    _exit(3);
}

__attribute__((constructor(101))) void EarlyCrashHooks() {
    SetUnhandledExceptionFilter(EarlyCrashFilter);
    std::signal(SIGABRT, AbortHandler);
}
#endif

// ── 天光自由度（与 skylight viewer 的场景 0 同一套语义）──
struct SkyState {
    float turbidity = 2.0f;      // [0, 8]
    float season = 0.0f;         // [-1, 1] 只染太阳能通道
    float sun_elev_deg = 35.0f;  // [-90, 90] 负 = 月亮主光
    float sun_azim_deg = 45.0f;  // [0, 360)
    bool env_specular = false;   // 环境镜面（IBL）
    float env_scale = 0.6f;      // 天光消费量 [0, 1]
};

// ── 相机：绕目标点的 y-up 球面角（与 demo/view_config.h 同手感）──
struct OrbitCamera {
    float phi = 0.35f;     // 仰角（弧度）
    float theta = 0.55f;   // 方位角（弧度）
    float radius = 9.5f;   // 距离（米）

    jpov::Vec3f Target() const { return {0.0f, 0.75f, 0.0f}; }

    jpov::Vec3f Position() const {
        const float cp = std::cos(phi);
        return {radius * cp * std::sin(theta), radius * std::sin(phi) + 0.75f,
                radius * cp * std::cos(theta)};
    }
};

constexpr float kBoxHalf = 0.5f;
constexpr float kBoxSpacing = 1.6f;
constexpr float kGroundHalf = 20.0f;

jpov::PBRMaterial SolidMaterial(float metallic, float roughness) {
    return jpov::PBRMaterial::SolidColorMR({0.55f, 0.55f, 0.55f, 1.0f}, metallic,
                                           roughness);
}

jpov::PBRMaterial GrayMaterial(float v, float metallic, float roughness) {
    return jpov::PBRMaterial::SolidColorMR({v, v, v, 1.0f}, metallic, roughness);
}

jpov::MeshData MakeGroundQuad() {
    jpov::MeshData mesh;
    mesh.flags = static_cast<jpov::MeshVertexFlags>(
        static_cast<uint8_t>(jpov::MeshVertexFlags::kPosition) |
        static_cast<uint8_t>(jpov::MeshVertexFlags::kNormal));
    const float h = kGroundHalf;
    mesh.positions = {{-h, 0.0f, h}, {h, 0.0f, h}, {h, 0.0f, -h}, {-h, 0.0f, -h}};
    mesh.normals = {{0.0f, 1.0f, 0.0f},
                    {0.0f, 1.0f, 0.0f},
                    {0.0f, 1.0f, 0.0f},
                    {0.0f, 1.0f, 0.0f}};
    mesh.indices = {0, 1, 2, 0, 2, 3};
    mesh.Validate();
    return mesh;
}

jpov::Vec3f BoxCenter(int index) {
    const float x = (static_cast<float>(index) - 1.0f) * kBoxSpacing;
    return {x, kBoxHalf, 0.0f};
}

jpov::Vec3f DirFromAngles(float elev_deg, float azim_deg) {
    constexpr float kDeg2Rad = 3.14159265358979323846f / 180.0f;
    const float e = elev_deg * kDeg2Rad;
    const float a = azim_deg * kDeg2Rad;
    const float ce = std::cos(e);
    return {ce * std::sin(a), std::sin(e), ce * std::cos(a)};
}

bool FileExists(const std::string& path) {
    std::ifstream f(path);
    return f.good();
}

// 资源查找：先按 exe 同级，再按当前工作目录。返回实际可用路径（空 = 不存在）。
// 双击启动时 CWD 不保证是 exe 目录，而字体路径会被 JPOV 按 exe 目录再解析一次，
// 所以这里直接给出**能打开的那个**路径，避免"文件明明在却注册失败"。
std::string FindAsset(const char* relative) {
    std::string exe_dir;
#if defined(_WIN32)
    char exe_path[MAX_PATH] = {0};
    if (GetModuleFileNameA(nullptr, exe_path, MAX_PATH) > 0) {
        const std::string exe(exe_path);
        const size_t slash = exe.find_last_of("\\/");
        if (slash != std::string::npos) {
            exe_dir = exe.substr(0, slash + 1);
        }
    }
#else
    char buf[4096] = {0};
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        const std::string exe(buf, static_cast<size_t>(n));
        const size_t slash = exe.find_last_of('/');
        if (slash != std::string::npos) {
            exe_dir = exe.substr(0, slash + 1);
        }
    }
    if (exe_dir.empty()) {
        return std::string();
    }
#endif
    const std::string candidate = exe_dir + relative;
    if (FileExists(candidate)) {
        return candidate;
    }
    // 不回退到当前工作目录：CWD 可能被攻击者控制，避免加载任意字体文件。
    return std::string();
}

class MinimalSkyViewer : public JPOV {
public:
    using JPOV::JPOV;

    // JPOV::Init 不是虚函数：资源注册放在显式 Setup() 里。
    void Setup(bool panel_available) {
        ground_mesh_ = RegisterMesh(MakeGroundQuad());
        box_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(kBoxHalf, kBoxHalf, kBoxHalf));
        pillar_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.35f, 1.8f, 0.35f));
        wall_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(2.4f, 0.9f, 0.18f));

        mat_low_ = SolidMaterial(/*metallic=*/0.0f, /*roughness=*/1.0f);
        mat_high_ = SolidMaterial(/*metallic=*/0.0f, /*roughness=*/0.05f);
        mat_metal_ = SolidMaterial(/*metallic=*/1.0f, /*roughness=*/0.15f);
        mat_ground_ = GrayMaterial(0.35f, 0.0f, 1.0f);
        mat_stone_ = GrayMaterial(0.45f, 0.0f, 0.85f);

        panel_enabled_ = panel_available;
        if (panel_enabled_) {
            ui_.SetTextMeasure(&MinimalSkyViewer::MeasureThunk, this);
        }
    }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        ApplyCameraInput(input, winfo);

        cmds->camera.position = camera_.Position();
        cmds->camera.target = camera_.Target();
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = 45.0f;

        const float dt_ms = 1000.0f / 60.0f;
        if (panel_enabled_) {
            DrawPanel(input, winfo, dt_ms, cmds);
        }

        // 天光：由四个自由度构造；月亮恒在反日点（与 viewer 同一约定）。
        const jpov::Vec3f sun = DirFromAngles(sky_.sun_elev_deg, sky_.sun_azim_deg);
        const jpov::Vec3f moon = {-sun.x(), -sun.y(), -sun.z()};
        constexpr float kSeasonTintSpan = 0.25f;
        const float sc = std::clamp(sky_.season, -1.0f, 1.0f);
        const jpov::Color tint = {1.0f + kSeasonTintSpan * sc, 1.0f,
                                  1.0f - kSeasonTintSpan * sc, 1.0f};
        const jpov::SkyCommand sky =
            jpov::CreateDefaultSkyCommand(sky_.turbidity, tint, sun, moon);
        cmds->sky = sky;

        if (sun.y() >= 0.0f) {
            cmds->sun = jpov::DirectionalLight{
                /*direction=*/{-sun.x(), -sun.y(), -sun.z()},
                /*color=*/sky.SunDirectionalColor(),
                /*intensity=*/sky.SunDirectionalIntensity(),
            };
        } else {
            cmds->sun = jpov::DirectionalLight{
                /*direction=*/sun,
                /*color=*/sky.MoonDirectionalColor(),
                /*intensity=*/sky.MoonDirectionalIntensity(),
            };
        }
        cmds->ambient = jpov::AmbientLight{
            .color = sky.AmbientColor(),
            .intensity = sky.AmbientIntensity(),
        };
        if (sky_.env_specular && sky_.env_scale > 0.0f) {
            cmds->env_specular = jpov::EnvSpecular{sky_.env_scale};
        }

        // ── 基础模型：地面 + 三方块 + 柱 + 墙 ──
        cmds->DrawObject3D(ground_mesh_, mat_ground_, {0.0f, 0.0f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_low_, BoxCenter(0),
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_high_, BoxCenter(1),
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_metal_, BoxCenter(2),
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(pillar_mesh_, mat_stone_, {-3.4f, 1.8f, -2.2f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(wall_mesh_, mat_stone_, {3.6f, 0.9f, -2.4f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
    }

private:
    static float MeasureThunk(const char* text, float font_size,
                              const char* font_alias, void* userdata) {
        auto* self = static_cast<MinimalSkyViewer*>(userdata);
        return self->MeasureTextWidth(font_alias ? font_alias : "",
                                      text ? text : "", font_size);
    }

    void ApplyCameraInput(const jpov::InputSnapshot& input,
                          const jpov::WindowInfo& winfo) {
        if (winfo.width <= 0.0f || winfo.height <= 0.0f) {
            return;
        }
        if (input.right.IsDrag()) {
            constexpr float kPi = 3.14159265358979323846f;
            camera_.theta += input.mouse_dx * (2.0f * kPi / winfo.width);
            camera_.phi -= input.mouse_dy * (kPi / winfo.height);
            camera_.phi = std::clamp(camera_.phi, -1.45f, 1.45f);
        }
        if (input.scroll_delta != 0.0f) {
            camera_.radius *= std::pow(std::sqrt(2.0f), -input.scroll_delta);
            camera_.radius = std::clamp(camera_.radius, 3.0f, 60.0f);
        }
    }

    void DrawPanel(const jpov::InputSnapshot& input,
                   const jpov::WindowInfo& winfo, float dt_ms,
                   jpov::RenderCommandList* cmds) {
        constexpr float kPanelW = 540.0f;
        constexpr float kRowH = 27.0f;
        constexpr float kGap = 5.0f;
        constexpr int kRows = 6;
        const float panel_h = kRows * kRowH + (kRows - 1) * kGap + 24.0f;
        const float x = (winfo.width - kPanelW) * 0.5f;
        const float y = winfo.height - panel_h - 14.0f;
        cmds->DrawRect({x, y}, {kPanelW, panel_h}, {0.02f, 0.03f, 0.04f, 0.55f});

        jpov::UiTheme theme = jpov::UiTheme::Default(16.0f);
        theme.font_alias = "ui";
        ui_.Begin(input, theme, winfo.width, winfo.height, dt_ms);

        const float left = x + 14.0f;
        const float w = kPanelW - 28.0f;
        auto row = [&](int i) {
            return jpov::UiRect{{left, y + 12.0f + static_cast<float>(i) * (kRowH + kGap)},
                                {w, kRowH}};
        };

        ui_.SliderFloat("浊度 turb", &sky_.turbidity, row(0), 0.0f, 8.0f, 1);
        ui_.SliderFloat("太阳仰角 °（负=月光）", &sky_.sun_elev_deg, row(1), -90.0f,
                        90.0f, 0);
        ui_.SliderFloat("太阳方位 °", &sky_.sun_azim_deg, row(2), 0.0f, 360.0f, 0);
        ui_.SliderFloat("季节色温（-蓝 / +红）", &sky_.season, row(3), -1.0f, 1.0f, 1);
        ui_.Checkbox("环境镜面（IBL）", &sky_.env_specular, row(4));
        ui_.SliderFloat("天光消费量", &sky_.env_scale, row(5), 0.0f, 1.0f, 2);

        ui_.Emit(cmds);
    }

    uint32_t ground_mesh_ = 0;
    uint32_t box_mesh_ = 0;
    uint32_t pillar_mesh_ = 0;
    uint32_t wall_mesh_ = 0;
    jpov::PBRMaterial mat_low_;
    jpov::PBRMaterial mat_high_;
    jpov::PBRMaterial mat_metal_;
    jpov::PBRMaterial mat_ground_;
    jpov::PBRMaterial mat_stone_;
    jpov::Ui ui_;
    SkyState sky_;
    OrbitCamera camera_;
    bool panel_enabled_ = false;
};

void PrintUsage(const char* argv0) {
    std::printf(
        "用法:\n"
        "  %s                          交互窗口（右键拖拽旋转 / 滚轮缩放）\n"
        "  %s --capture <out.png>      headless 单帧截图\n"
        "  %s --smoke   <out.png>      可见窗口 + 单帧（定位窗口/GL 问题）\n"
        "  %s --diag                   headless 单帧 + 打印 GPU 信息\n",
        argv0, argv0, argv0, argv0);
}

void PrintGpu(const JPOV& app) {
    const jpov::GpuInfo& gpu = app.debug().gpu;
    std::printf("GPU   renderer=%s\n", gpu.renderer.c_str());
    std::printf("      vendor=%s\n", gpu.vendor.c_str());
    std::printf("      version=%s\n", gpu.version.c_str());
    std::printf("      glsl=%s\n", gpu.glsl_version.c_str());
    std::printf("      kind=%d max_tex=%d max_fs_tex_units=%d max_attribs=%d "
                "max_color_attach=%d\n",
                static_cast<int>(gpu.kind), gpu.max_texture_size,
                gpu.max_texture_image_units, gpu.max_vertex_attribs,
                gpu.max_color_attachments);
    std::printf("LOG   %s\n",
                app.debug_log_path().empty() ? "(未落盘)"
                                             : app.debug_log_path().c_str());
    std::fflush(stdout);
}

// Config::FontEntry 只存 const char*：路径必须活到 Init 之后，
// 所以放在静态存储里（局部 std::string 的 c_str() 会悬垂）。
std::string g_font_ui_path;
std::string g_font_latin_path;

void RegisterFonts(JPOV::Config* cfg) {
    // 面板文字用 CJK 字体（含拉丁）；缺失时退 DejaVu；都没有就不开面板
    //（exe 单独拷走也能跑，只是没有面板）。
    g_font_ui_path = FindAsset("fonts/NotoSansCJK-Regular.ttc");
    if (g_font_ui_path.empty()) {
        g_font_ui_path = FindAsset("fonts/DejaVuSans.ttf");
    }
    g_font_latin_path = FindAsset("fonts/DejaVuSans.ttf");
    if (!g_font_ui_path.empty()) {
        cfg->fonts.push_back({g_font_ui_path.c_str(), 0, "ui"});
    }
    if (!g_font_latin_path.empty()) {
        cfg->fonts.push_back({g_font_latin_path.c_str(), 0, "latin"});
    }
}

}  // namespace

int main(int argc, char** argv) {
    const char* out_png = nullptr;
    bool smoke_visible = false;
    bool diag = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--capture") == 0 && i + 1 < argc) {
            out_png = argv[++i];
        } else if (std::strcmp(argv[i], "--smoke") == 0 && i + 1 < argc) {
            out_png = argv[++i];
            smoke_visible = true;
        } else if (std::strcmp(argv[i], "--diag") == 0) {
            diag = true;
            out_png = "jpov_diag.png";
        } else if (std::strcmp(argv[i], "-h") == 0 ||
                   std::strcmp(argv[i], "--help") == 0) {
            PrintUsage(argv[0]);
            return 0;
        } else {
            std::fprintf(stderr, "未知参数: %s\n", argv[i]);
            PrintUsage(argv[0]);
            return 2;
        }
    }

    JPOV::Config cfg;
    cfg.title = "JPOV — Minimal Skylight Viewer (static integration test)";
    cfg.width = 1280;
    cfg.height = 720;
    cfg.resizable = false;
    cfg.headless = (out_png != nullptr) && !smoke_visible;
    cfg.target_fps = 60;
    // 标准 debug 日志：可见窗口默认开；headless（capture/diag）也显式开，
    // 保证 CI/验收产物旁边始终有 jpov_debug.log。
    cfg.debug_log = true;
    cfg.debug_log_in_headless = true;
    RegisterFonts(&cfg);

    MinimalSkyViewer app(cfg);
    app.Init();
    const bool panel_available =
        !cfg.fonts.empty() &&
        !FindAsset("fonts/NotoSansCJK-Regular.ttc").empty();
    app.Setup(panel_available);

    if (diag) {
        PrintGpu(app);
    }

    if (out_png != nullptr) {
        const jpov::WindowInfo winfo{static_cast<float>(cfg.width),
                                     static_cast<float>(cfg.height)};
        app.RunOnce(JPOV::DefaultZeroFrameTime(), jpov::InputSnapshot{}, winfo,
                    out_png);
        std::printf("截图已写出: %s\n", out_png);
    } else {
        app.Run();
    }
    app.Finalize();
    return 0;
}
