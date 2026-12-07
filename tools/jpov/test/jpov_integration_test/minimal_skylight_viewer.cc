// JPOV 静态集成验收 — 简版天光查看器
//
// 目的：**只用发布包（dist）里的公共头 + 静态库**构建一个真实可用的程序，
// 证明「拿走 dist 目录就能写 JPOV 应用」，不依赖 Bazel、不 include src/、
// 不下载第三方库。
//
// 场景与 demo/jpov_skylight_viewer 的默认场景同源，但刻意砍到最小：
//   · 一个灰色地面 + 三块 1×1×1 方块（低反 / 高光 / 金属）
//   · 天光由 CreateDefaultSkyCommand 构造，主平行光 + ambient 由它推导
//   · 无模型加载、无交互面板、无字体 —— 只保留「天空 + PBR 受光」这条主链
//
// 模式：
//   ./minimal_skylight_viewer                       交互窗口（需 DISPLAY）
//   ./minimal_skylight_viewer --capture out.png     headless 单帧截图（CI 用）
//   ./minimal_skylight_viewer --smoke out.png       可见窗口 + 单帧（测窗口/GL）
//   ./minimal_skylight_viewer --diag                headless 单帧 + 打印 GPU 信息
//
// Windows 的「行车记录仪」日志：
//   · 在 **main 之前**（CRT 初始化阶段）就打开 exe 同级的
//     `jpov_integration_log.txt` 并把 stderr 重定向过去；
//   · 同时安装未捕获异常过滤器（异常码 / 出错地址 / exe RVA / 栈上的返回地址）；
//   · 落不了盘（exe 在 \\wsl$ / 网络盘 / 只读目录）时退到
//     `%TEMP%\jpov_integration_log.txt`，路径会写在日志第一行。
//   JPOV::Init 内部还有一层自己的日志/异常兜底；这一层只负责「Init 之前就崩」
//   的那一小段，两层都用同一个文件名时以先打开者为准。
//
// 构建：见同目录 build_and_run.sh（纯 g++ / MinGW，不经过 Bazel）。

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#if defined(_WIN32)
#include <windows.h>

#include <io.h>

#include <csignal>
#endif

#include "jpov/jpov.h"

namespace {

#if defined(_WIN32)
// ---------------------------------------------------------------------------
// 早启动日志（CRT init 阶段就执行，早于任何 C++ 静态初始化）
// ---------------------------------------------------------------------------
FILE* g_log_file = nullptr;
char g_log_path[MAX_PATH * 2] = {0};

void BootWrite(const char* text) {
    if (text == nullptr) {
        return;
    }
    const int fd = (g_log_file != nullptr) ? _fileno(g_log_file) : 2;
    _write(fd, text, static_cast<unsigned>(std::strlen(text)));
}

void OpenBootLog() {
    char exe_path[MAX_PATH] = {0};
    const DWORD exe_len = GetModuleFileNameA(nullptr, exe_path, MAX_PATH);
    char path[MAX_PATH * 2] = {0};

    if (exe_len > 0) {
        const std::string exe(exe_path, exe_len);
        const size_t slash = exe.find_last_of("\\/");
        const std::string dir = (slash == std::string::npos)
                                    ? std::string()
                                    : exe.substr(0, slash + 1);
        const std::string candidate = dir + "jpov_integration_log.txt";
        std::snprintf(path, sizeof(path), "%s", candidate.c_str());
    }

    FILE* file = (path[0] != '\0') ? std::fopen(path, "w") : nullptr;
    if (file == nullptr) {
        char temp_dir[MAX_PATH] = {0};
        if (GetTempPathA(MAX_PATH, temp_dir) > 0) {
            std::snprintf(path, sizeof(path), "%sjpov_integration_log.txt",
                          temp_dir);
            file = std::fopen(path, "w");
        }
    }
    if (file == nullptr) {
        return;
    }

    std::setvbuf(file, nullptr, _IONBF, 0);
    _dup2(_fileno(file), _fileno(stderr));
    // stderr 自身也必须无缓冲：否则 abort 时最后几 KB（含 CHECK failed 行）会丢。
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    g_log_file = file;
    std::snprintf(g_log_path, sizeof(g_log_path), "%s", path);
    std::fprintf(stderr, "[boot] log file: %s\n", g_log_path);
    std::fprintf(stderr, "[boot] exe     : %s\n", exe_path);
}

// 未捕获异常：把「异常码 / 出错地址 / exe RVA / 栈上落在本镜像内的返回地址」
// 写成纯 ASCII（崩溃时最不容易再出问题的写法）。没有 dbghelp 也能反查：
//   x86_64-w64-mingw32-addr2line -e minimal_skylight_viewer.exe -f -C 0x<RVA>
LONG WINAPI EarlyCrashFilter(EXCEPTION_POINTERS* info) {
    char line[256];
    BootWrite("\n*** FATAL: unhandled exception (before JPOV::Init) ***\n");
    const unsigned long long module_base =
        reinterpret_cast<unsigned long long>(GetModuleHandleA(nullptr));
    const EXCEPTION_RECORD* rec = (info != nullptr) ? info->ExceptionRecord : nullptr;
    if (rec != nullptr) {
        const unsigned long long addr =
            reinterpret_cast<unsigned long long>(rec->ExceptionAddress);
        std::snprintf(line, sizeof(line), "exception code = 0x%08lX\n",
                      static_cast<unsigned long>(rec->ExceptionCode));
        BootWrite(line);
        std::snprintf(line, sizeof(line),
                      "fault address  = 0x%llX (exe rva = 0x%llX)\n", addr,
                      (module_base != 0) ? addr - module_base : 0ULL);
        BootWrite(line);
    }
    if (info != nullptr && info->ContextRecord != nullptr) {
        const unsigned long long rip =
            static_cast<unsigned long long>(info->ContextRecord->Rip);
        std::snprintf(line, sizeof(line), "rip            = 0x%llX (exe rva = 0x%llX)\n",
                      rip, (module_base != 0) ? rip - module_base : 0ULL);
        BootWrite(line);
    }
    std::fflush(stderr);
    return EXCEPTION_EXECUTE_HANDLER;
}

void AbortHandler(int) {
    BootWrite("\n*** FATAL: abort() —— CHECK / LOG(FATAL) 触发（不是访问违例）***\n");
    _exit(3);
}

__attribute__((constructor(101))) void EarlyBoot() {
    OpenBootLog();
    SetUnhandledExceptionFilter(EarlyCrashFilter);
    std::signal(SIGABRT, AbortHandler);
    BootWrite("[boot] CRT init reached\n");
}
#else
void BootWrite(const char*) {}
#endif

constexpr float kBoxHalf = 0.5f;
constexpr float kBoxSpacing = 1.6f;
constexpr float kGroundHalf = 20.0f;

jpov::PBRMaterial SolidMaterial(float metallic, float roughness) {
    return jpov::PBRMaterial::SolidColorMR({0.55f, 0.55f, 0.55f, 1.0f}, metallic,
                                           roughness);
}

jpov::PBRMaterial GroundMaterial() {
    return jpov::PBRMaterial::SolidColorMR({0.35f, 0.35f, 0.35f, 1.0f}, 0.0f, 1.0f);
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

// 简版天光 App：一次装配、所有模式共用同一份 OneIteration。
class MinimalSkyViewer : public JPOV {
public:
    using JPOV::JPOV;

    // JPOV::Init 不是虚函数：资源注册放在显式 Setup() 里，由 main 在 Init() 之后调用。
    void Setup() {
        ground_mesh_ = RegisterMesh(MakeGroundQuad());
        box_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(kBoxHalf, kBoxHalf, kBoxHalf));
        mat_low_ = SolidMaterial(/*metallic=*/0.0f, /*roughness=*/1.0f);
        mat_high_ = SolidMaterial(/*metallic=*/0.0f, /*roughness=*/0.05f);
        mat_metal_ = SolidMaterial(/*metallic=*/1.0f, /*roughness=*/0.15f);
        mat_ground_ = GroundMaterial();
    }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        (void)input;
        (void)winfo;

        // 固定机位：三块方块斜前方，地面占画面下半。
        cmds->camera.position = {4.2f, 2.6f, 7.5f};
        cmds->camera.target = {0.0f, 0.6f, 0.0f};
        cmds->camera.fov = 45.0f;

        // 标准天光的四大自由度：浊度 2（默认晴天）、季节中性、太阳 45° 仰角 /
        // 45° 方位，月亮固定在反日点。其余字段全走 SkyCommand 默认值。
        const jpov::Vec3f sun_dir = {0.35f, 0.65f, 0.35f};
        const float inv = 1.0f / std::sqrt(sun_dir.x() * sun_dir.x() +
                                           sun_dir.y() * sun_dir.y() +
                                           sun_dir.z() * sun_dir.z());
        const jpov::Vec3f sun = {sun_dir.x() * inv, sun_dir.y() * inv,
                                 sun_dir.z() * inv};
        const jpov::Vec3f moon = {-sun.x(), -sun.y(), -sun.z()};
        const jpov::SkyCommand sky =
            jpov::CreateDefaultSkyCommand(/*turbidity=*/2.0f,
                                          /*daylight_season_tint=*/{1.0f, 1.0f, 1.0f, 1.0f},
                                          sun, moon);

        cmds->sky = sky;
        // 主平行光 = 太阳（仰角为正）；ambient 与天色同源，避免两套参数漂移。
        cmds->sun = jpov::DirectionalLight{
            /*direction=*/{-sun.x(), -sun.y(), -sun.z()},
            /*color=*/sky.SunDirectionalColor(),
            /*intensity=*/sky.SunDirectionalIntensity(),
        };
        cmds->ambient = jpov::AmbientLight{
            .color = sky.AmbientColor(),
            .intensity = sky.AmbientIntensity(),
        };

        cmds->DrawObject3D(ground_mesh_, mat_ground_, {0.0f, 0.0f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_low_, BoxCenter(0),
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_high_, BoxCenter(1),
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_metal_, BoxCenter(2),
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
    }

private:
    uint32_t ground_mesh_ = 0;
    uint32_t box_mesh_ = 0;
    jpov::PBRMaterial mat_low_;
    jpov::PBRMaterial mat_high_;
    jpov::PBRMaterial mat_metal_;
    jpov::PBRMaterial mat_ground_;
};

void PrintUsage(const char* argv0) {
    std::printf(
        "用法:\n"
        "  %s                          交互窗口（需 DISPLAY）\n"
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
    std::printf("      kind=%d max_tex=%d max_fs_tex_units=%d max_attribs=%d max_color_attach=%d\n",
                static_cast<int>(gpu.kind), gpu.max_texture_size,
                gpu.max_texture_image_units, gpu.max_vertex_attribs,
                gpu.max_color_attachments);
#if defined(_WIN32)
    std::printf("LOG   %s\n", (g_log_path[0] != '\0') ? g_log_path : "(未落盘)");
#endif
    std::fflush(stdout);
}

}  // namespace

int main(int argc, char** argv) {
    BootWrite("[boot] main enter\n");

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
#if defined(_WIN32)
    // 早启动日志已经接管 stderr；这里显式关掉 JPOV 的第二层重定向，
    // 避免同一目录出现两个日志文件。为空串 = 显式关闭。
    if (g_log_file != nullptr) {
        cfg.log_file = "";
    }
#endif

    std::fprintf(stderr, "[stage] config: headless=%d smoke=%d diag=%d\n",
                 cfg.headless ? 1 : 0, smoke_visible ? 1 : 0, diag ? 1 : 0);

    MinimalSkyViewer app(cfg);
    std::fprintf(stderr, "[stage] before Init()\n");
    app.Init();
    std::fprintf(stderr, "[stage] after Init()\n");
    app.Setup();
    std::fprintf(stderr, "[stage] after Setup()\n");

    if (diag) {
        PrintGpu(app);
    }

    if (out_png != nullptr) {
        const jpov::WindowInfo winfo{static_cast<float>(cfg.width),
                                     static_cast<float>(cfg.height)};
        std::fprintf(stderr, "[stage] before RunOnce()\n");
        app.RunOnce(JPOV::DefaultZeroFrameTime(), jpov::InputSnapshot{}, winfo,
                    out_png);
        std::fprintf(stderr, "[stage] after RunOnce()\n");
        std::printf("截图已写出: %s\n", out_png);
    } else {
        std::fprintf(stderr, "[stage] before Run()\n");
        app.Run();
        std::fprintf(stderr, "[stage] after Run()\n");
    }

    std::fprintf(stderr, "[stage] before Finalize()\n");
    app.Finalize();
    std::fprintf(stderr, "[stage] exit 0\n");
    return 0;
}
