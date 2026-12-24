// JPOV — 轻型渲染窗口框架 实现
//
// 生命周期：
//   Init() → Run() 或 RunOnce() → Finalize()
//
// Run() 主循环（每帧）：
//   1. PollEvents + CaptureInput
//   2. FrameClock::Tick → 本帧 FrameTime（授时；OneIteration 内可用 GetJPOVTime 读）
//   3. RunOnceInternal(time, input, winfo)
//   4. Present(window) + SwapBuffers
//   5. 帧率控制（vsync / target_fps）
//
// RunOnce()：
//   1. RunOnceInternal(调用方给的 FrameTime, input, winfo)
//   2. SaveScreenshot(path)

#include "jpov.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <utility>
#include <vector>
#include <cstdlib>
#include <cstring>
#include <string>
#include <tuple>

#if defined(_WIN32)
// windows.h 定义 ERROR 宏，与 glog 的 ERROR 严重级别冲突 ⇒ 必须先 suppress（同
// shader_manager.cc）。本文件只需 GetModuleFileNameA / MAX_PATH。
#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include <windows.h>
#include <io.h>
#include <share.h>
#include <timeapi.h>   // timeBeginPeriod：把系统计时器粒度压到 1ms（帧率控制需要）
// winuser.h 把 DrawText 定义成 DrawTextA（Win32 GDI 的绘制文本 API），会撞上
// RenderCommandList::DrawText。本文件不用 GDI 画字，撤掉这个宏。
#ifdef DrawText
#undef DrawText
#endif
#endif

#include <fcntl.h>
#include <sys/stat.h>

#if !defined(_WIN32)
#include <unistd.h>
#endif

#include <glog/logging.h>

#include <GLFW/glfw3.h>

#include "tools/jpov/src/debug_overlay/debug_overlay_renderer.h"
#include "tools/jpov/src/gltf_loader.h"
#include "tools/jpov/src/gpu_info_query.h"
#include "tools/jpov/src/renderer.h"

#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif

#if defined(_WIN32)
// ---- 混合显卡笔记本的「优先独显」提示（唯一官方手段）----
//
// Windows + OpenGL 没有选设备的 API（见 interface/gpu_info.h 顶部注释），能让驱动
// 优先挑独显的只有这两个**全局变量**：最终 exe 的导出表里存在它们时，NVIDIA / AMD
// 驱动在创建 context 时会优先使用高性能 GPU。
//
// 两个约束决定了它们必须写在这里、而不是某个按需链接的模块里：
//   ① 必须是 __declspec(dllexport) —— 驱动直接读导出表；
//   ② 必须落在**一定会被链接进 exe 的 TU** —— 静态库里没人引用的目标文件会被丢弃，
//      导出符号会随之消失（jpov.cc 恒被链接，所以放在这里）。
//
// 注意：导出表是链接期的静态属性，运行时无法按 Config::render_preference 开关 ——
// 所以它对所有 JPOV app 都生效。用户在「设置 → 显示 → 图形」或显卡控制面板里
// 为本 exe 手动指定时，玩家的选择赢（这也是游戏引擎的通行做法）。
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 0x00000001;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

// ========== GLFW 静态回调 ==========

void JPOV::OnMouseButton(GLFWwindow* window, int button, int action, int mods) {
    (void)mods;
    CHECK(window != nullptr);
    JPOV* self = static_cast<JPOV*>(glfwGetWindowUserPointer(window));
    if (self) {
        self->HandleMouseButton(button, action, glfwGetTime());
    }
}

void JPOV::OnMouseMove(GLFWwindow* window, double xpos, double ypos) {
    CHECK(window != nullptr);
    JPOV* self = static_cast<JPOV*>(glfwGetWindowUserPointer(window));
    if (self) {
        self->HandleMouseMove(xpos, ypos);
    }
}

void JPOV::OnScroll(GLFWwindow* window, double /*xoffset*/, double yoffset) {
    CHECK(window != nullptr);
    JPOV* self = static_cast<JPOV*>(glfwGetWindowUserPointer(window));
    if (self) {
        self->HandleScroll(yoffset);
    }
}

void JPOV::OnKey(GLFWwindow* window, int key, int scancode, int action, int mods) {
    CHECK(window != nullptr);
    JPOV* self = static_cast<JPOV*>(glfwGetWindowUserPointer(window));
    if (self) {
        self->HandleKey(key, scancode, action, mods);
    }
}

// ========== 生命周期 ==========

namespace {

// 睡到绝对时刻 deadline（秒，glfwGetTime 基准）。
//
// 为什么不直接 nanosleep「剩余时长」：Windows 上 Sleep/nanosleep 的粒度默认是
// ~15.6ms，睡 11ms 可能真睡 16ms —— 60 帧的目标直接被压成 ~46 帧（实测）。
// 这里两级：先粗睡到 deadline - 1.5ms，再自旋收尾（自旋只占 1.5ms/帧，代价可控）。
// spin_tail=false 时不自旋：粗睡到 deadline 就返回（开 vsync 时够用，见 Run()）。
void SleepUntilSeconds(double deadline, bool spin_tail) {
    // spin_tail：是否用「自旋收尾」把误差压到亚毫秒。
    //   · 关 vsync ⇒ 需要精确（睡早/睡晚都直接变成帧率误差）；
    //   · 开 vsync ⇒ 只要**提前一点**到达 swap 即可（多等的那几毫秒由垂直同步吃掉），
    //     此时自旋纯属烧 CPU（1.5ms/帧 ≈ 一个核的 9%），所以用粗睡。
    const double kSpinWindow = spin_tail ? 0.0015 : 0.0;
    for (;;) {
        const double remaining = deadline - glfwGetTime();
        if (remaining <= 0.0) {
            return;
        }
        if (remaining > kSpinWindow) {
            const double coarse = remaining - kSpinWindow;
            const long us = static_cast<long>(coarse * 1e6);
            if (us > 0) {
                struct timespec ts = {0, us * 1000};
                nanosleep(&ts, nullptr);
            }
        }
        // 尾部自旋：不再 sleep，避免被系统调度走导致睡过头。
    }
}

// ───────────────────────── 标准 debug 日志（行车记录仪）─────────────────────────
//
// 设计目标（2026-12-07 Danis 定）：
//   · 每个可见窗口的 JPOV app 默认就有 exe 同级的 jpov_debug.log；
//   · 每次 Init 截断重写（不会跨启动累积）；
//   · 运行中超过上限自动截断（体积可控，而不是一直上涨）；
//   · JPOV_LOG_* / glog / 第三方库 / CHECK 栈 / 未捕获异常走同一条 stderr 通路。
namespace {

int g_saved_stderr_fd = -1;   // 原始 stderr，Finalize 时恢复
FILE* g_log_stream = nullptr; // 日志文件自己的 FILE（Finalize 时关闭）
size_t g_log_max_bytes = 0;

std::string ExeDir() {
#if defined(_WIN32)
    char exe_path[MAX_PATH] = {0};
    if (GetModuleFileNameA(nullptr, exe_path, MAX_PATH) > 0) {
        std::string exe(exe_path);
        const size_t slash = exe.find_last_of("\\/");
        if (slash != std::string::npos) {
            return exe.substr(0, slash + 1);
        }
    }
#else
    char buf[4096] = {0};
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        std::string exe(buf, static_cast<size_t>(n));
        const size_t slash = exe.find_last_of('/');
        if (slash != std::string::npos) {
            return exe.substr(0, slash + 1);
        }
    }
#endif
    return std::string();
}

// 显式路径：Windows 相对路径按 exe 目录解析；其他平台保持 CWD 语义。
std::string ResolveLogPath(const char* log_file) {
    std::string path(log_file);
#if defined(_WIN32)
    const bool is_absolute =
        (path.size() >= 3 && path[1] == ':' && (path[2] == '\\' || path[2] == '/')) ||
        (path.size() >= 2 && path[0] == '\\' && path[1] == '\\');
    if (!is_absolute) {
        path = ExeDir() + path;
    }
#endif
    return path;
}

std::string DefaultDebugLogPath() {
    const std::string dir = ExeDir();
    return dir.empty() ? std::string("jpov_debug.log") : dir + "jpov_debug.log";
}

// 安全打开日志：不跟随符号链接（避免 exe 目录被写时 jpov_debug.log -> /etc/passwd
// 之类的截断攻击）、只接受普通文件、权限 0600（日志里可能有绝对路径/机位）。
FILE* OpenSecureLogFile(const std::string& path) {
#if defined(_WIN32)
    int fd = -1;
    if (_sopen_s(&fd, path.c_str(),
                 _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY, _SH_DENYNO,
                 _S_IREAD | _S_IWRITE) != 0) {
        return nullptr;
    }
    struct _stat64 st;
    if (_fstat64(fd, &st) != 0 || (st.st_mode & _S_IFREG) == 0) {
        _close(fd);
        return nullptr;
    }
    FILE* file = _fdopen(fd, "wb");
    if (file == nullptr) {
        _close(fd);
    }
    return file;
#else
    int flags = O_WRONLY | O_CREAT | O_TRUNC;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int fd = open(path.c_str(), flags, 0600);
    if (fd < 0) {
        return nullptr;
    }
    struct stat st;
    // 只接受普通文件、且没有其他硬链接：防止攻击者在可写目录里预置
    // jpov_debug.log 的硬链接，让 O_TRUNC 截断到别的文件。
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1) {
        close(fd);
        return nullptr;
    }
    FILE* file = fdopen(fd, "wb");
    if (file == nullptr) {
        close(fd);
    }
    return file;
#endif
}

void RestoreStderrAndClose() {
    if (g_log_stream == nullptr) {
        return;
    }
    std::fflush(stderr);
    if (g_saved_stderr_fd >= 0) {
#if defined(_WIN32)
        _dup2(g_saved_stderr_fd, _fileno(stderr));
        _close(g_saved_stderr_fd);
#else
        dup2(g_saved_stderr_fd, fileno(stderr));
        close(g_saved_stderr_fd);
#endif
    }
    std::fclose(g_log_stream);
    g_log_stream = nullptr;
    g_saved_stderr_fd = -1;
    g_log_max_bytes = 0;
}

// ── 崩溃日志归档 ────────────────────────────────────────────────────────────
// 目标：崩溃现场要活到被查看；非崩溃的运行不留额外文件。
//
// 做法：下一次 Init 打开新日志之前，先看一眼旧日志的**尾部**（最后 256 KB，
// 崩溃栈一定在这里）。命中致命标记才把它改名成
//   jpov_debug.log.crash.<YYYYmmdd-HHMMSS>.log
// 并只保留最近 kMaxCrashArchives 份；没命中就让 OpenSecureLogFile 照旧截断。
//
// 覆盖范围（关键）：Init 之后 stderr 是**进程级**重定向，所以不只是 JPOV 自己：
//   · JPOV_CHECK* / JPOV_LOG_FATAL     → glog 的 F 行
//   · 用户自己的 glog CHECK / LOG(FATAL) → 同一个 stderr → 同一份日志
//   · assert()                          → "Assertion ... failed"
//   · std::terminate                    → "terminate called ..."
//   · SIGSEGV/SIGABRT/...               → glog 信号栈 "*** SIGSEGV ..."
// 不覆盖：用户把失败信息写到 stdout/自己的文件，或裸 abort() 且不留任何消息。
constexpr size_t kLogTailScanBytes = 256u * 1024u;
constexpr int kMaxCrashArchives = 5;

bool LogTailLooksCrashed(const std::string& path) {
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    std::fseek(file, 0, SEEK_END);
    const long size = std::ftell(file);
    if (size <= 0) {
        std::fclose(file);
        return false;
    }
    const size_t scan = std::min(static_cast<size_t>(size), kLogTailScanBytes);
    std::fseek(file, size - static_cast<long>(scan), SEEK_SET);
    std::string tail(scan, '\0');
    const size_t read = std::fread(&tail[0], 1, scan, file);
    std::fclose(file);
    tail.resize(read);

    static const char* kMarkers[] = {
        "*** Check failure stack trace",
        "*** SIGSEGV",
        "*** SIGABRT",
        "*** SIGBUS",
        "*** SIGFPE",
        "*** SIGILL",
        "terminate called after throwing",
        "terminate called without an active exception",
        "Assertion `",
        "Assertion failed",
    };
    for (const char* marker : kMarkers) {
        if (tail.find(marker) != std::string::npos) {
            return true;
        }
    }
    // glog 的致命行：行首 F + 8 位日期 + 空格（如 F20261211 10:37:58...）。
    for (size_t i = 0; i < tail.size(); ++i) {
        if (tail[i] != 'F' || (i != 0 && tail[i - 1] != '\n')) {
            continue;
        }
        if (i + 9 >= tail.size()) {
            break;
        }
        bool digits = true;
        for (int k = 0; k < 8; ++k) {
            if (tail[i + 1 + k] < '0' || tail[i + 1 + k] > '9') {
                digits = false;
                break;
            }
        }
        if (digits && tail[i + 9] == ' ') {
            return true;
        }
    }
    return false;
}

std::string CrashArchiveTimestamp(std::time_t t) {
    std::tm tm{};
#if defined(_WIN32)
    // Init 阶段单线程；MinGW 的 localtime_s 签名不统一，直接用 localtime。
    const std::tm* local = std::localtime(&t);
    if (local != nullptr) {
        tm = *local;
    }
#else
    localtime_r(&t, &tm);
#endif
    char buf[32] = {0};
    std::strftime(buf, sizeof(buf), "%Y%m%d-%H%M%S", &tm);
    return std::string(buf);
}

void PruneCrashArchives(const std::string& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path log_path(path);
    const fs::path dir = log_path.parent_path().empty() ? fs::path(".")
                                                        : log_path.parent_path();
    const std::string base = log_path.filename().string() + ".crash.";
    std::vector<std::pair<fs::file_time_type, fs::path>> archives;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.size() <= base.size() + 4 || name.rfind(base, 0) != 0 ||
            name.compare(name.size() - 4, 4, ".log") != 0) {
            continue;
        }
        // 单条取时间失败不影响其它条（共用 ec 会让整个目录扫描提前中止）。
        std::error_code time_ec;
        const auto mtime = fs::last_write_time(it->path(), time_ec);
        if (time_ec) {
            continue;
        }
        archives.emplace_back(mtime, it->path());
    }
    if (static_cast<int>(archives.size()) <= kMaxCrashArchives) {
        return;
    }
    std::sort(archives.begin(), archives.end(),
              [](const auto& a, const auto& b) { return a.first > b.first; });
    for (size_t i = static_cast<size_t>(kMaxCrashArchives); i < archives.size(); ++i) {
        fs::remove(archives[i].second, ec);
    }
}

void ArchivePreviousLogIfCrashed(const std::string& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    // 每次启动都顺手修剪一次（不是只在产生新档时），保证上限是硬的。
    PruneCrashArchives(path);
    if (!fs::is_regular_file(path, ec)) {
        return;
    }
#if !defined(_WIN32)
    // 不搬符号链接/多硬链接：避免把攻击者预置的链接改名。
    struct stat st;
    if (lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1) {
        return;
    }
#endif
    if (!LogTailLooksCrashed(path)) {
        return;
    }
    const auto mtime = fs::last_write_time(path, ec);
    std::time_t when = std::time(nullptr);
    if (!ec) {
        // file_time_type → system_clock（C++20 的 clock_cast 在 MinGW 上不稳，
        // 用 now() 差值换算，精度到秒足够）。
        const auto sys = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
            mtime - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
        when = std::chrono::system_clock::to_time_t(sys);
    }
    std::string dest = path + ".crash." + CrashArchiveTimestamp(when) + ".log";
    for (int i = 1; fs::exists(dest, ec) && i < 100; ++i) {
        dest = path + ".crash." + CrashArchiveTimestamp(when) + "-" + std::to_string(i) + ".log";
    }
    fs::rename(path, dest, ec);
    if (ec) {
        // 改名失败时旧日志会在下一次打开时被截断（现场丢失），至少留个提示。
        LOG(WARNING) << "崩溃日志归档失败：" << path << " -> " << dest << " (" << ec.message()
                     << ")";
        return;
    }
    PruneCrashArchives(path);
}

// 打开日志并接管 stderr。返回实际路径（失败返回空串）。
std::string OpenDebugLog(const char* requested, size_t max_bytes) {
    // 一个进程只支持一份日志；重复 Init 时先把上一份收掉（避免 fd/偏移错乱）。
    if (g_log_stream != nullptr) {
        RestoreStderrAndClose();
    }
    std::string path = (requested != nullptr) ? ResolveLogPath(requested)
                                              : DefaultDebugLogPath();
    ArchivePreviousLogIfCrashed(path);
    FILE* file = OpenSecureLogFile(path);
    bool fell_back = false;
    if (file == nullptr) {
#if defined(_WIN32)
        // exe 在 \\wsl$ / 网络盘 / 只读目录时落不了盘 ⇒ 退到 %TEMP%。
        char temp_dir[MAX_PATH] = {0};
        if (GetTempPathA(MAX_PATH, temp_dir) > 0) {
            path = std::string(temp_dir) + "jpov_debug.log";
            ArchivePreviousLogIfCrashed(path);
            file = OpenSecureLogFile(path);
            fell_back = (file != nullptr);
        }
#else
        // 不用固定的 /tmp/jpov_debug.log：同名符号链接可被其他用户预先放置。
        const char* tmp = std::getenv("TMPDIR");
        path = std::string((tmp != nullptr && tmp[0] != '\0') ? tmp : "/tmp") +
               "/jpov_debug." + std::to_string(static_cast<unsigned>(getuid())) +
               ".log";
        ArchivePreviousLogIfCrashed(path);
        file = OpenSecureLogFile(path);
        fell_back = (file != nullptr);
#endif
    }
    if (file == nullptr) {
        LOG(WARNING) << "debug 日志文件打开失败（保持只写 stderr）";
        return std::string();
    }
    // 「崩溃了但找不到 log」最常见的原因就是这里悄悄换了路径：exe 所在目录
    // 不可写（CI 产物解包、只读挂载、网络盘）⇒ 日志落到了临时目录。把实际
    // 路径打到 stderr 一次，用户报告问题时不用猜。
    if (fell_back) {
        LOG(WARNING) << "debug 日志：默认路径不可写，已改用 " << path;
    }

    std::setvbuf(file, nullptr, _IONBF, 0);
#if defined(_WIN32)
    g_saved_stderr_fd = _dup(_fileno(stderr));
    if (g_saved_stderr_fd < 0) {
        std::fclose(file);
        LOG(WARNING) << "debug 日志：保存 stderr 失败（保持只写 stderr）";
        return std::string();
    }
    _dup2(_fileno(file), _fileno(stderr));
#else
    g_saved_stderr_fd = dup(fileno(stderr));
    if (g_saved_stderr_fd < 0) {
        std::fclose(file);
        LOG(WARNING) << "debug 日志：保存 stderr 失败（保持只写 stderr）";
        return std::string();
    }
    dup2(fileno(file), fileno(stderr));
#endif
    // 只给 file 设 _IONBF 不够：真正被 glog/fprintf 写的是 stderr 这个 FILE。
    // 不设的话 abort 时最后几 KB（含 Check failed 行）会丢。
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    g_log_stream = file;
    g_log_max_bytes = max_bytes;
    // 日志第一行就写清「我是谁」：报告问题时不用再猜路径/是否发生了 fallback。
    LOG(INFO) << "debug 日志: " << path;
    LOG(INFO) << "debug log: " << path
              << (max_bytes == 0 ? "（不限制大小）" : "（超限自动截断）");
    return path;
}

// 每帧检查一次：超过上限就截断并写一行 marker。
void MaybeRotateDebugLog() {
    if (g_log_stream == nullptr || g_log_max_bytes == 0) {
        return;
    }
    const int fd = fileno(g_log_stream);
#if defined(_WIN32)
    struct _stat64 st;
    if (_fstat64(fd, &st) != 0) {
        return;
    }
    if (static_cast<unsigned long long>(st.st_size) <= g_log_max_bytes) {
        return;
    }
    _chsize_s(fd, 0);
    _lseeki64(fd, 0, SEEK_SET);
#else
    struct stat st;
    if (fstat(fd, &st) != 0) {
        return;
    }
    if (static_cast<unsigned long long>(st.st_size) <= g_log_max_bytes) {
        return;
    }
    ftruncate(fd, 0);
    lseek(fd, 0, SEEK_SET);
#endif
    const char* msg =
        "\n*** debug log 超过上限，已截断（后续日志继续写入本文件）***\n";
#if defined(_WIN32)
    _write(fd, msg, static_cast<unsigned>(std::strlen(msg)));
#else
    const ssize_t ignored = write(fd, msg, std::strlen(msg));
    (void)ignored;
#endif
}

}  // namespace

#if defined(_WIN32)
// 未捕获异常兜底：把异常码 / 出错地址 / 模块内偏移 / 调用栈写进日志（= 日志文件）。
//
// 为什么必需：真正的崩溃（访问违例 / 除零）不是 LOG(FATAL)，一行日志都不会留；
// 双击运行时控制台窗口又立刻消失 ⇒ 没有这个 handler 就完全无从下手。
// 输出的 rva（相对 exe 镜像基址的偏移）可以拿二进制反查：
//   x86_64-w64-mingw32-addr2line -e <exe> -f -C 0x<rva>
// 崩溃路径上的日志输出用**裸 fd 写**（_write(2, …)）而不是 fprintf：
//   · 崩溃可能就发生在 stdio 内部（比如 glog 正在写日志）—— 那时 stderr 的
//     FILE 锁可能还握着，fprintf 会直接死锁，什么也拿不到；
//   · _write 不做缓冲、不加锁，且 stderr 已被重定向到日志文件。
void CrashLog(const char* text) {
    const int fd = _fileno(stderr);
    if (fd < 0) {
        return;
    }
    _write(fd, text, static_cast<unsigned>(std::strlen(text)));
}

LONG WINAPI JpovUnhandledExceptionFilter(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD* rec = (info != nullptr) ? info->ExceptionRecord : nullptr;
    const unsigned long long module_base =
        reinterpret_cast<unsigned long long>(GetModuleHandleA(nullptr));
    char line[256];
    CrashLog("\n*** FATAL: 未捕获异常 ***\n");
    if (rec != nullptr) {
        const unsigned long long addr =
            reinterpret_cast<unsigned long long>(rec->ExceptionAddress);
        std::snprintf(line, sizeof(line), "exception code = 0x%08lX\n",
                      static_cast<unsigned long>(rec->ExceptionCode));
        CrashLog(line);
        std::snprintf(line, sizeof(line),
                      "fault address  = 0x%llX  (exe rva = 0x%llX)\n",
                      addr, (module_base != 0) ? (addr - module_base) : 0ULL);
        CrashLog(line);
    }
    // 崩在哪儿：ContextRecord->Rip 是**真正**出错的那条指令（调用空指针时是 0）。
    if (info != nullptr && info->ContextRecord != nullptr) {
        const unsigned long long rip =
            static_cast<unsigned long long>(info->ContextRecord->Rip);
        std::snprintf(line, sizeof(line), "rip            = 0x%llX  (exe rva = 0x%llX)\n",
                      rip, (module_base != 0) ? (rip - module_base) : 0ULL);
        CrashLog(line);
        // 栈扫描：CaptureStackBackTrace 只能看到 handler 自己的栈，对崩溃上下文没用
        //（实测帧全是系统 DLL）。没有 dbghelp 符号时，从 Rsp 往上翻「落在本 exe
        // 镜像内、且像返回地址」的值，是最直接能拿到调用点的办法。
        const unsigned char* mod = reinterpret_cast<const unsigned char*>(
            GetModuleHandleA(nullptr));
        unsigned long long mod_size = 0;
        if (mod != nullptr) {
            const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(mod);
            const IMAGE_NT_HEADERS64* nt =
                reinterpret_cast<const IMAGE_NT_HEADERS64*>(mod + dos->e_lfanew);
            mod_size = nt->OptionalHeader.SizeOfImage;
        }
        const unsigned long long* sp =
            reinterpret_cast<const unsigned long long*>(info->ContextRecord->Rsp);
        int shown = 0;
        for (int i = 0; i < 512 && shown < 16; ++i) {
            const unsigned long long v = sp[i];
            if (v >= module_base && v < module_base + mod_size) {
                std::snprintf(line, sizeof(line), "  stack[%3d] rva = 0x%llX\n",
                              i, v - module_base);
                CrashLog(line);
                ++shown;
            }
        }
    }
    std::fflush(stderr);
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif

// 偏好落空时的告警：必须写「为什么 + 怎么办」，否则用户只会看到一个慢得很均匀的
// 窗口，无从下手。
// Pre-condition: gpu 是本次 Init 里 QueryGpuInfo() 的快照（context 已创建）。
void ReportRenderPreference(jpov::RenderPreference preference,
                            const jpov::GpuInfo& gpu) {
    const jpov::RenderPreferenceVerdict verdict =
        jpov::JudgeRenderPreference(preference, gpu.kind);
    if (verdict == jpov::RenderPreferenceVerdict::kSatisfied) {
        return;
    }
    // kUnknown 时冤枉告警比不告警更糟：glGetString 什么都没给，我们不知道真相。
    if (verdict == jpov::RenderPreferenceVerdict::kUndetermined) {
        LOG(WARNING) << "Config::render_preference="
                     << jpov::RenderPreferenceName(preference)
                     << " 无法核对：GL_RENDERER 为空（GpuKind=kUnknown）";
        return;
    }
    const char* renderer = gpu.renderer.empty() ? "?" : gpu.renderer.c_str();
    if (preference == jpov::RenderPreference::kPreferGpu) {
        LOG(WARNING)
            << "Config::render_preference=prefer-gpu，但当前 context 落在软件光栅器上"
               "（renderer=" << renderer << "）。JPOV/OpenGL 无法自行选设备，请排查："
               "① 是否在 WSLg / 远程桌面 / 虚拟机里（这些环境常常没有硬件 GL）；"
               "② 显卡驱动是否正常安装；"
               "③ Windows「设置 → 系统 → 显示 → 图形」里为本 exe 选「高性能」；"
               "④ 笔记本混合显卡用 NVIDIA 控制面板 / AMD 软件做 per-app 首选项。"
               "不中断：偏好落空只影响帧率，不影响正确性。";
        return;
    }
    LOG(WARNING)
        << "Config::render_preference=prefer-cpu，但当前 context 不是已知软件光栅器"
           "（renderer=" << renderer << "）。LIBGL_ALWAYS_SOFTWARE 只对 Mesa 系驱动"
           "生效；Windows 上「系统 opengl32.dll + 厂商 ICD」那条栈没有软件后端，"
           "需要把 Mesa 的 opengl32.dll 放到 exe 旁才可能落软光栅。";
}

}  // namespace

JPOV::JPOV(Config cfg)
    : config_(cfg),
      window_(nullptr),
      debug_overlay_visible_(cfg.debug_overlay),
      initialized_(false) {}

JPOV::~JPOV() {
    if (initialized_) {
        Finalize();
    }
}

void JPOV::Init() {
    // glog 必须先初始化：否则 FATAL/CHECK 只有一行消息、没有栈帧；
    // 且启动日志会带 "Logging before InitGoogleLogging()" 警告。
    jpov::internal::InitLogging();
    CHECK(!initialized_) << "JPOV already initialized. Call Finalize() first.";

    // 日志落盘必须排在所有 LOG 之前：Windows 双击运行时没有可看的控制台，
    // 崩溃（LOG(FATAL)/CHECK）时控制台窗口会立刻关闭，后面这些行就是唯一线索。
    //
    // 是否落盘：
    //   · log_file 非空 → 显式路径（"" = 关闭，兼容旧语义）；
    //   · log_file 为空 → debug_log 且（可见窗口 或 显式允许 headless）。
    const bool want_file_log =
        (config_.log_file != nullptr)
            ? (config_.log_file[0] != '\0')
            : (config_.debug_log &&
               (!config_.headless || config_.debug_log_in_headless));
    if (want_file_log) {
        size_t max_bytes = config_.debug_log_max_bytes;
        // 调试/测试用：临时压小上限，验证"超限截断"这条通路。
        if (const char* env = std::getenv("JPOV_DEBUG_LOG_MAX_BYTES")) {
            char* end = nullptr;
            const unsigned long long v = std::strtoull(env, &end, 10);
            if (end != nullptr && *end == '\0') {
                max_bytes = static_cast<size_t>(v);
            }
        }
        debug_log_path_ = OpenDebugLog(config_.log_file, max_bytes);
    }
#if defined(_WIN32)
    // 紧挨着装：Init 内部也可能崩（GL context / 着色器 / 字体）。
    SetUnhandledExceptionFilter(JpovUnhandledExceptionFilter);
#endif
    // 非法枚举值（外部 cast 出来的）会让后面的 switch 无从判断，早崩早暴露。
    CHECK(config_.render_preference == jpov::RenderPreference::kAny ||
          config_.render_preference == jpov::RenderPreference::kPreferGpu ||
          config_.render_preference == jpov::RenderPreference::kPreferCpu)
        << "Config::render_preference 非法：不是 RenderPreference 的枚举值";

    // 偏好必须在**建 context 之前**落地：Mesa 只在建 context 时读这个环境变量。
    if (jpov::ApplyRenderPreferenceEnvHint(config_.render_preference)) {
        LOG(INFO) << "Config::render_preference=prefer-cpu ⇒ 已设置 "
                     "LIBGL_ALWAYS_SOFTWARE=1（Mesa 系驱动会在建 context 时落软光栅）";
    }

    if (!glfwInit()) {
        if (!config_.headless) {
            LOG(FATAL) << "glfwInit() failed";
        }
#ifndef _WIN32
        const char* existing_display = getenv("DISPLAY");
        if (existing_display && existing_display[0] != '\0') {
            // DISPLAY 已设置（例如 CI 提前启动了 Xvfb），重试 glfwInit
            LOG(WARNING) << "glfwInit() failed but DISPLAY=" << existing_display
                         << " is set — retrying after short delay";
            sleep(1);
            if (!glfwInit()) {
                LOG(FATAL) << "glfwInit() still failed even with DISPLAY="
                           << existing_display;
            }
            started_xvfb_ = false;
        } else {
            LOG(WARNING) << "glfwInit() failed — attempting to start Xvfb on :99";
            int pid = fork();
            if (pid == 0) {
                // 子进程：启动 Xvfb
                execlp("Xvfb", "Xvfb", ":99", "-ac", "-screen", "0", "1280x720x24",
                       "-noreset", "+extension", "GLX", "+iglx", nullptr);
                _exit(1);
            }
            CHECK_GT(pid, 0) << "fork() failed";
            xvfb_pid_ = pid;
            // 设置 DISPLAY 环境变量，让 glfwInit 连到这个 display
            setenv("DISPLAY", ":99", 1);
            sleep(1);
            if (!glfwInit()) {
                LOG(FATAL) << "glfwInit() still failed after Xvfb launch";
            }
            started_xvfb_ = true;
        }
#else
        LOG(FATAL) << "glfwInit() failed — headless mode not supported on Windows without DISPLAY";
#endif
    }

    int win_w = config_.width;
    int win_h = config_.height;

    if (config_.headless) {
        // 隐藏窗口：仅用于 GL context
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    }

    window_ = glfwCreateWindow(win_w, win_h, config_.title, nullptr, nullptr);
    if (!window_) {
        glfwTerminate();
        LOG(FATAL) << "glfwCreateWindow() failed";
    }

    // 最小窗口尺寸：只对可见窗口生效（隐藏窗口没有交互，设了也没意义）。
    // 0 表示该方向不限制（GLFW_DONT_CARE）。
    if (!config_.headless &&
        (config_.min_width > 0 || config_.min_height > 0)) {
        glfwSetWindowSizeLimits(
            window_,
            config_.min_width > 0 ? config_.min_width : GLFW_DONT_CARE,
            config_.min_height > 0 ? config_.min_height : GLFW_DONT_CARE,
            GLFW_DONT_CARE, GLFW_DONT_CARE);
    }

    glfwMakeContextCurrent(window_);

    // 垂直同步：显式设置（GLFW 默认就是 1，但写出来才能和 Config::vsync 对上）。
    glfwSwapInterval(config_.vsync ? 1 : 0);
#if defined(_WIN32)
    // 帧率控制依赖 sleep 精度：默认系统计时器粒度 ~15.6ms，会把 60 帧压到 ~46。
    // 压到 1ms 后配 SleepUntilSeconds 的 1.5ms 自旋尾巴，误差 <0.5ms。
    timeBeginPeriod(1);
    timer_period_active_ = true;
#endif

    if (!config_.headless) {
        glfwSetWindowUserPointer(window_, this);
        glfwSetMouseButtonCallback(window_, OnMouseButton);
        glfwSetCursorPosCallback(window_, OnMouseMove);
        glfwSetScrollCallback(window_, OnScroll);
        glfwSetKeyCallback(window_, OnKey);
    }

    // 将 Config::fonts（FontEntry 列表）转换为 (path, ttc_index, alias) 三元组
    std::vector<std::tuple<const char*, int, const char*>> font_tuples;
    font_tuples.reserve(config_.fonts.size());
    for (const auto& fe : config_.fonts) {
        font_tuples.emplace_back(fe.path, fe.ttc_index, fe.alias);
    }

    // 内置默认字体壳（保留参数/机制，内容为空——JPOV 不提供隐式默认字体，
    // 用户必须通过 JPOV::Config::fonts 显式声明每个字体的 path/alias/ttc_index）。
    // 注意：stb_truetype 对 CFF (PostScript outline) 格式支持不稳定，
    // 仅加载 TrueType outline (.ttf/.ttc) 字体。
    const std::vector<std::tuple<const char*, int, const char*>> kDefaultFonts = {};

    // 字形放大倍数的合法区间由内置点阵字体决定（1 = 8x8 原生，上限 8 倍）。
    // 注意：follow_dpi = true 时这个字段只是"万一要覆盖"的备用值，仍然校验。
    CHECK_GE(config_.debug_overlay_scale, jpov::DebugOverlayRenderer::kGlyphScaleMin)
        << "Config::debug_overlay_scale 太小";
    CHECK_LE(config_.debug_overlay_scale, jpov::DebugOverlayRenderer::kGlyphScaleMax)
        << "Config::debug_overlay_scale 太大";

    // debug HUD 实际字号：默认跟随窗口 DPI 缩放（Windows 200% / macOS Retina 上
    // content scale = 2）。这样"看起来"永远是 8 逻辑像素 —— 100% 屏结果与固定
    // 8 物理像素完全一致，200% 屏才不会缩成 4 个逻辑像素看不清。
    // 注意这是 Init 时的快照：GLFW 不做运行中 DPI 迁移，运行期不会变。
    debug_overlay_scale_ = config_.debug_overlay_scale;
    if (config_.debug_overlay_scale_follow_dpi) {
        float sx = 1.0f;
        float sy = 1.0f;
        glfwGetWindowContentScale(window_, &sx, &sy);
        const float dpi_scale = std::max(sx, sy);
        int rounded = static_cast<int>(dpi_scale + 0.5f);   // 四舍五入，1.5 -> 2
        rounded = std::max(rounded, jpov::DebugOverlayRenderer::kGlyphScaleMin);
        rounded = std::min(rounded, jpov::DebugOverlayRenderer::kGlyphScaleMax);
        debug_overlay_scale_ = rounded;
    }

    // 先采一次 GPU/驱动信息（**必须在 Renderer::Init 之前**）：
    // Renderer::Init 里的 CHECK（例如雾合成趟要求 ≥18 个片元纹理单元）一旦失败，
    // 日志里至少要有 GL_RENDERER / GL_VERSION / 实际纹理单元数，否则只剩一句
    // "Check failure stack trace"，无法判断是驱动能力不足还是代码 bug。
    // 这也是**“卡不卡”的第一信息**：WSLg / 容器里很容易静默落到 llvmpipe。
    debug_.gpu = jpov::QueryGpuInfo();
    LOG(INFO) << "GL init: renderer=" << debug_.gpu.renderer
              << " | vendor=" << debug_.gpu.vendor
              << " | version=" << debug_.gpu.version
              << " | max_fs_tex_units=" << debug_.gpu.max_texture_image_units
              << " (雾合成趟需要 18)";

    renderer_ = std::make_unique<jpov::Renderer>();
    renderer_->Init(font_tuples, kDefaultFonts, config_.shadow);

    // 偏好核对：用 glGetString 的真话判定；不满足只告警（“偏好”不是“要求”）。
    ReportRenderPreference(config_.render_preference, debug_.gpu);

    // 先把窗口变成"有内容"再返回：应用随后要加载模型/贴图，期间窗口停在这一帧。
    if (!config_.headless) {
        DrawSplashFrame(win_w, win_h);
    }

    // 授时从零开始：重新 Init 后 GetJPOVTime() 不应残留上一次运行的 elapsed。
    frame_clock_.Reset();
    frame_time_ = jpov::FrameTime{};

    initialized_ = true;
    LOG(INFO) << "JPOV::Init() — " << (config_.headless ? "headless" : "windowed")
              << " " << win_w << "x" << win_h;
    LOG(INFO) << "GL: " << jpov::GpuKindName(debug_.gpu.kind)
              << " | renderer=" << (debug_.gpu.renderer.empty() ? "?" : debug_.gpu.renderer)
              << " | vendor=" << (debug_.gpu.vendor.empty() ? "?" : debug_.gpu.vendor)
              << " | version=" << (debug_.gpu.version.empty() ? "?" : debug_.gpu.version)
              << " | max_vertex_attribs=" << debug_.gpu.max_vertex_attribs
              << " | preference=" << jpov::RenderPreferenceName(config_.render_preference);
}

void JPOV::Finalize() {
#if defined(_WIN32)
    if (timer_period_active_) {
        timeEndPeriod(1);
        timer_period_active_ = false;
    }
#endif
    CHECK(initialized_) << "JPOV not initialized.";

    renderer_.reset();

    if (window_) {
        glfwDestroyWindow(window_);
        window_ = nullptr;
    }

    glfwTerminate();

#ifndef _WIN32
    if (started_xvfb_ && xvfb_pid_ > 0) {
        kill(xvfb_pid_, SIGTERM);
        waitpid(xvfb_pid_, nullptr, 0);
        xvfb_pid_ = 0;
        started_xvfb_ = false;
        // ⚠️ 必须把 Init() 里 setenv 的 DISPLAY 撤掉：否则同一进程再 Init() 时
        // 会走「DISPLAY 已设置 → 重试 glfwInit」分支，而那个 Xvfb 已经被我们杀了
        // ⇒ 重试必然失败并 LOG(FATAL)。（一个进程里渲两张 gold 就会踩到。）
        unsetenv("DISPLAY");
        LOG(INFO) << "JPOV: Xvfb terminated (DISPLAY unset)";
    }
#endif

    initialized_ = false;
    LOG(INFO) << "JPOV::Finalize()";
    RestoreStderrAndClose();
    debug_log_path_.clear();
}

// ========== 纹理管理 ==========

uint32_t JPOV::RegisterTexture(const std::string& filepath) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK(!filepath.empty()) << "RegisterTexture: filepath is empty";
    CHECK(renderer_ != nullptr);
    return renderer_->GetTextureManager().LoadFromFile(filepath);
}

uint32_t JPOV::RegisterTexture(const std::string& filepath,
                               const jpov::TextureOptions& opts) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK(!filepath.empty()) << "RegisterTexture: filepath is empty";
    CHECK(renderer_ != nullptr);
    return renderer_->GetTextureManager().LoadFromFile(filepath, opts);
}

uint32_t JPOV::RegisterTexture(uint32_t gl_texture_id, int width, int height) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK_NE(gl_texture_id, 0u);
    CHECK_GT(width, 0);
    CHECK_GT(height, 0);
    CHECK(renderer_ != nullptr);
    return renderer_->GetTextureManager().Register(gl_texture_id, width, height);
}

uint32_t JPOV::RegisterTextureFromMemory(const std::vector<unsigned char>& encoded,
                                         const std::string& key,
                                         const jpov::TextureOptions& opts) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK(!encoded.empty()) << "RegisterTextureFromMemory: encoded 为空";
    CHECK(!key.empty()) << "RegisterTextureFromMemory: key 为空";
    CHECK(renderer_ != nullptr);
    return renderer_->GetTextureManager().FromMemory(encoded, key, opts);
}

uint32_t JPOV::RegisterUnfilledTexture(int width, int height,
                                      const jpov::TextureOptions& opts) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK_GT(width, 0);
    CHECK_GT(height, 0);
    CHECK(!opts.alpha_coverage.enabled)
        << "RegisterUnfilledTexture: alpha_coverage 不支持切片 API"
           "（用 RegisterTexture / RegisterTextureFromMemory）";
    CHECK(renderer_ != nullptr);
    return renderer_->GetTextureManager().RegisterUnfilledTexture(width, height, opts);
}

void JPOV::FillSubTexture(uint32_t texture_id, int slice_index,
                          const jpov::CPUTexture& src) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK_GT(texture_id, 0u);
    CHECK(renderer_ != nullptr);
    renderer_->GetTextureManager().FillSubTexture(texture_id, slice_index, src);
}

uint32_t JPOV::RegisterUnfilledTextureF32(int width, int height,
                                           const jpov::TextureOptions& opts) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK_GT(width, 0);
    CHECK_GT(height, 0);
    CHECK(!opts.alpha_coverage.enabled)
        << "RegisterUnfilledTextureF32: alpha_coverage 不支持 RGBA32F";
    CHECK(renderer_ != nullptr);
    return renderer_->GetTextureManager().RegisterUnfilledTexture(
        width, height, jpov::TextureFormat::kRGBA32F, opts);
}

void JPOV::FillSubTexture(uint32_t texture_id, int slice_index,
                          const jpov::CPUTextureF32& src) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK_GT(texture_id, 0u);
    CHECK(renderer_ != nullptr);
    renderer_->GetTextureManager().FillSubTexture(texture_id, slice_index, src);
}

void JPOV::GenerateMipMap(uint32_t texture_id) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK_GT(texture_id, 0u);
    CHECK(renderer_ != nullptr);
    renderer_->GetTextureManager().GenerateMipMap(texture_id);
}

void JPOV::ReleaseTexture(uint32_t texture_id) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK_GT(texture_id, 0u);
    CHECK(renderer_ != nullptr);
    renderer_->GetTextureManager().Release(texture_id);
}

const char* JPOV::GetClipboardText() const {
    // 无窗口（headless 拍摄 / 未 Init）时剪贴板不存在：返回 nullptr 而不是空串，
    // 让调用方（UI）能把“没有剪贴板”与“剪贴板是空的”区分开（两者对粘贴都是无内容）。
    if (window_ == nullptr) {
        return nullptr;
    }
    return glfwGetClipboardString(window_);
}

void JPOV::SetClipboardText(const char* text) {
    CHECK(text != nullptr) << "SetClipboardText: text must not be null";
    if (window_ == nullptr) {
        return;  // headless：无窗口可写，静默跳过（测试/拍摄不会崩）。
    }
    glfwSetClipboardString(window_, text);
}

// ========== 网格管理 ==========

uint32_t JPOV::RegisterMesh(const jpov::MeshData& data) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK(renderer_ != nullptr);
    data.Validate();
    return renderer_->GetMeshManager().RegisterMesh(data);
}

uint32_t JPOV::RegisterUnfilledMesh(const jpov::MeshDesc& desc) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK(renderer_ != nullptr);
    return renderer_->GetMeshManager().RegisterUnfilledMesh(desc);
}

void JPOV::FillMeshSlice(uint32_t mesh_id, int slice_index,
                         const jpov::MeshData& src) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK_GT(mesh_id, 0u);
    CHECK(renderer_ != nullptr);
    renderer_->GetMeshManager().FillMeshSlice(mesh_id, slice_index, src);
}

uint32_t JPOV::RegisterUnfilledSkeletonManager(
    const jpov::SkeletonType& type, int pose_count,
    std::array<std::vector<int>, jpov::kNumThicknessGroup> thickness_scaling_config,
    std::array<std::string, jpov::kNumPartialRotation> partial_rotation_config) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK(renderer_ != nullptr);
    return renderer_->RegisterUnfilledSkeletonManager(
        type, pose_count, std::move(thickness_scaling_config),
        std::move(partial_rotation_config));
}

void JPOV::FillSkeletonManagerSlice(uint32_t skeleton_id, int slice_index,
                                    const std::vector<jpov::SkeletonPose>& poses) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK_GT(skeleton_id, 0u);
    CHECK(renderer_ != nullptr);
    renderer_->FillSkeletonManagerSlice(skeleton_id, slice_index, poses);
}

uint32_t JPOV::RegisterSkeleton(
    const jpov::SkeletonType& type, std::vector<jpov::SkeletonPose> poses,
    std::array<std::vector<int>, jpov::kNumThicknessGroup> thickness_scaling_config,
    std::array<std::string, jpov::kNumPartialRotation> partial_rotation_config) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK(renderer_ != nullptr);
    return renderer_->RegisterSkeleton(type, std::move(poses),
                                       std::move(thickness_scaling_config),
                                       std::move(partial_rotation_config));
}

void JPOV::UpdateMesh(uint32_t mesh_id, const jpov::MeshData& new_data) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK_GT(mesh_id, 0u);
    CHECK(renderer_ != nullptr);
    new_data.Validate();
    renderer_->GetMeshManager().UpdateMesh(mesh_id, new_data);
}

void JPOV::ReleaseMesh(uint32_t mesh_id) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK_GT(mesh_id, 0u);
    CHECK(renderer_ != nullptr);
    renderer_->GetMeshManager().ReleaseMesh(mesh_id);
}

void JPOV::ReleaseSkeleton(uint32_t skeleton_id) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK(renderer_ != nullptr);
    if (skeleton_id == 0) {
        return;  // 0 = "无骨架"，静默忽略（无骨架是合法常态，不同于 ReleaseMesh 的 mesh_id>0）
    }
    renderer_->ReleaseSkeleton(skeleton_id);
}

// ========== glTF 模型加载 ==========

std::unique_ptr<jpov::CloudServer> JPOV::CreateCloudServer(
    const jpov::CloudServerConfig& config) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK(renderer_ != nullptr);
    std::unique_ptr<jpov::CloudServer> server(new jpov::CloudServer(config));
    server->Init(renderer_->GetTextureManager(), renderer_->GetShaderManager());
    return server;
}

std::unique_ptr<jpov::Audio> JPOV::CreateAudio(const jpov::AudioConfig& config) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    return std::unique_ptr<jpov::Audio>(new jpov::Audio(config));
}

jpov::GltfObject JPOV::LoadGltf(const std::string& path,
                                const jpov::GltfLoadOptions& options) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK(!path.empty());
    CHECK(renderer_ != nullptr);
    return renderer_->LoadGltf(path, options);
}

void JPOV::ReleaseGltf(const jpov::GltfObject& gltf) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK(renderer_ != nullptr);
    renderer_->ReleaseGltf(gltf);
}

// ========== 文本宽度测量（UI 光标等需要与渲染层一致宽度） ==========

float JPOV::MeasureTextWidth(const std::string& alias, const std::string& text,
                             float font_size) {
    CHECK(initialized_) << "JPOV not initialized. Call Init() first.";
    CHECK(renderer_ != nullptr);
    return renderer_->MeasureTextWidth(alias, text, font_size);
}

// ========== 核心渲染步骤 ==========

void JPOV::RunOnceInternal(const jpov::FrameTime& time,
                            const jpov::InputSnapshot& input,
                            const jpov::WindowInfo& winfo) {
    // 日志体积上限：每帧检查一次（长跑 app 不会无限涨）。
    MaybeRotateDebugLog();
    CHECK(initialized_);
    CHECK_GE(time.frame_index, 0);

    // 本帧的授时快照：OneIteration 内通过 GetJPOVTime() 读到的就是这一份。
    frame_time_ = time;
    // 本帧总耗时 = 从进来到 Render() 返回（含 OneIteration 用户逻辑 + 渲染，
    // **不含 HUD**：HUD 的内容依赖下面这张耗时表，只能画在快照之后）。
    // 与各 pass 的 CPU 时间不是简单求和（异步交错），只是给一个「这一帧卡了多少 ms」的锚点。
    const auto frame_start = std::chrono::steady_clock::now();

    jpov::RenderCommandList cmds;
    OneIteration(time.frame_index, input, winfo, &cmds);

    // ---- 更新 debug 状态（引擎自己的状态，不进 RenderCommandList）----
    debug_.camera      = cmds.camera;
    debug_.width       = winfo.width;
    debug_.height      = winfo.height;
    debug_.frame_count = time.frame_index;
    {
        // fps：每 0.5 秒统计一次，结果保持到下一个统计窗口结束（读得出来、可比）。
        // 首个窗口结束前 has_result() 为 false ⇒ 读数保持 0。
        const double now = glfwGetTime();
        fps_stat_.Tick(now);
        if (fps_stat_.has_result()) {
            debug_.fps = static_cast<float>(fps_stat_.rate_per_second());
        }
    }

    renderer_->BeginFrame(
        static_cast<int>(winfo.width),
        static_cast<int>(winfo.height));
    renderer_->Render(cmds, winfo);

    // ---- per-pass 耗时快照 + 本帧总耗时（供 DebugString 画表）----
    debug_.timing = renderer_->frame_timing();
    debug_.timing.total_ms = std::chrono::duration<double, std::milli>(
                                 std::chrono::steady_clock::now() - frame_start)
                                 .count();

    // ---- debug HUD：必须在 Render() 之后画（落在主 FBO 最上层，
    //      Present 与 SaveScreenshot 都会带上它）----
    if (debug_overlay_visible_) {
        renderer_->DrawDebugOverlay(debug_.DebugString(), debug_overlay_scale_);
    }
}


void JPOV::DrawSplashFrame(int width, int height) {
    CHECK(renderer_ != nullptr);
    CHECK(window_ != nullptr);
    CHECK_GT(width, 0);
    CHECK_GT(height, 0);

    jpov::RenderCommandList cmds;
    cmds.Clear();
    // 深灰底：比纯黑更像"已经起来了"，也不会被误认成白屏/花屏故障。
    const jpov::Color background = {0.10f, 0.11f, 0.13f, 1.0f};
    cmds.DrawRect({0.0f, 0.0f},
                  {static_cast<float>(width), static_cast<float>(height)}, background);
    if (!config_.fonts.empty()) {
        // 只画 ASCII：任何注册字体都含 ASCII 字形，而 CJK 字体不一定被注册。
        const char* kSplashText = "JPOV - starting...";
        const float font_size = 20.0f;
        cmds.DrawText(kSplashText,
                      {static_cast<float>(width) * 0.5f, static_cast<float>(height) * 0.5f},
                      font_size, jpov::kColorWhite,
                      /*alignment=*/jpov::TextAlignment::kCenter,
                      /*font_alias=*/config_.fonts.front().alias);
    }
    const jpov::WindowInfo winfo = {static_cast<float>(width), static_cast<float>(height)};
    renderer_->BeginFrame(width, height);
    renderer_->Render(cmds, winfo);
    renderer_->Present(window_, width, height);
    LOG(INFO) << "启动画面已绘制（加载资源期间窗口保持这一帧）";
}

// ========== 运行模式 ==========

void JPOV::Run() {
    CHECK(initialized_);
    CHECK(!config_.headless) << "Run() requires a visible window. "
                                "Use headless=false or call RunOnce() instead.";
    CHECK(window_ != nullptr);

    double frame_interval = FrameInterval();
    frame_start_time_ = glfwGetTime();
    frame_clock_.Reset();
    int64_t frame = 0;

    while (true) {
        if (glfwWindowShouldClose(window_)) {
            break;
        }

        // 1. 采集输入 + 窗口信息
        jpov::InputSnapshot input{};
        CaptureInput(&input);

        int fb_w, fb_h;
        glfwGetFramebufferSize(window_, &fb_w, &fb_h);
        jpov::WindowInfo winfo;
        winfo.width  = static_cast<float>(fb_w);
        winfo.height = static_cast<float>(fb_h);

        // 2. 授时：由宿主时钟推进（单调时钟 + 墙钟），帧内恒定。
        const jpov::FrameTime now_time = frame_clock_.Tick(
            /*monotonic_now_seconds=*/glfwGetTime(),
            /*tsn=*/jpov::NowTsn(),
            /*frame_index=*/frame);

        // 3. 核心渲染（OneIteration + BeginFrame + Render）
        RunOnceInternal(now_time, input, winfo);

        // 4. Present 到窗口
        renderer_->Present(window_, fb_w, fb_h);

        glfwSwapBuffers(window_);
        glfwPollEvents();

        // 5. 帧率控制
        //
        // 睡到「本帧开始 + 目标间隔」这个**绝对时刻**（不是「睡剩余时长」，两者在
        // 有抖动时会越差越多）。
        //
        // ⚠️ 开了 vsync 时必须**提前几毫秒**到达 swap（这里取 3ms）：swap 会阻塞到下一个垂直同步，
        // 如果我们正好睡到 16.67ms 才去 swap，就会错过最近的那次刷新、白等到再下
        // 一次 —— 实测把 60Hz 屏上的 60 帧压成 ~46 帧（2026-11-01 真卡）。
        // 关掉 vsync 时则严格睡到 deadline（此时 swap 不阻塞，睡早就是白丢帧）。
        if (config_.target_fps > 0) {
            // 提前 3ms 到达 swap：留给系统调度抖动一点余量（偶尔被抢占 2~3ms 也不会
            // 错过垂直同步；实测提前 2ms 时仍会零星掉到 ~57 帧）。
            constexpr double kVsyncArriveEarly = 0.003;
            const double deadline = frame_start_time_ + frame_interval -
                                    (config_.vsync ? kVsyncArriveEarly : 0.0);
            SleepUntilSeconds(deadline, /*spin_tail=*/!config_.vsync);
        }
        ++frame;
    }

    LOG(INFO) << "JPOV::Run() — exiting (" << frame << " frames)";
}

void JPOV::RunOnce(const jpov::FrameTime& time,
                    const jpov::InputSnapshot& input,
                    const jpov::WindowInfo& winfo,
                    const char* out_png_path) {
    CHECK(initialized_);
    CHECK_GE(time.frame_index, 0);
    CHECK_GE(time.dt_seconds, 0.0);
    CHECK_GE(time.elapsed_seconds, 0.0);
    CHECK_GT(winfo.width, 0);
    CHECK_GT(winfo.height, 0);
    CHECK(out_png_path != nullptr);

    // 1. 核心渲染（与 Run() 完全一致）
    RunOnceInternal(time, input, winfo);

    // 2. 保存窗口尺寸截图
    int win_w = static_cast<int>(winfo.width);
    int win_h = static_cast<int>(winfo.height);
    renderer_->SaveScreenshot(win_w, win_h, out_png_path);
}

// ========== 输入采集 ==========

void JPOV::FlushMouseButton(const MouseButtonState& btn,
                              int click_count,
                              const jpov::ClickEvent* click_detail,
                              jpov::MouseState* out,
                              jpov::ClickEvent* out_clicks) {
    int8_t raw;
    if (click_count > 0) {
        raw = static_cast<int8_t>(click_count);
        for (int i = 0; i < click_count && i < jpov::kMaxClicksPerFrame; ++i) {
            out_clicks[i] = click_detail[i];
        }
    } else if (btn.is_down) {
        raw = btn.moved_since_press ? -1 : -2;
    } else {
        raw = 0;
    }
    out->raw = raw;
}

void JPOV::CaptureInput(jpov::InputSnapshot* input) {
    CHECK_NOTNULL(input);
    input->mouse_x = static_cast<float>(mouse_x_);
    input->mouse_y = static_cast<float>(mouse_y_);
    input->mouse_dx = static_cast<float>(mouse_x_ - mouse_last_x_);
    input->mouse_dy = static_cast<float>(mouse_y_ - mouse_last_y_);
    mouse_last_x_ = mouse_x_;
    mouse_last_y_ = mouse_y_;
    input->scroll_delta = static_cast<float>(scroll_delta_);
    // 左键按下的起点（仅左键；本帧按住时有效，松开后是残留值）。
    input->left_press_x = static_cast<float>(left_btn_.press_x);
    input->left_press_y = static_cast<float>(left_btn_.press_y);
    frame_start_time_ = glfwGetTime();

    FlushMouseButton(left_btn_,   frame_.left_clicks,   frame_.left_clicks_detail,
                     &input->left,   input->left_clicks);
    FlushMouseButton(right_btn_,  frame_.right_clicks,  frame_.right_clicks_detail,
                     &input->right,  input->right_clicks);
    FlushMouseButton(middle_btn_, frame_.middle_clicks, frame_.middle_clicks_detail,
                     &input->middle, input->middle_clicks);
    FlushKeyboard(input);

    frame_.left_clicks = 0;
    frame_.right_clicks = 0;
    frame_.middle_clicks = 0;
    scroll_delta_ = 0.0;
    left_btn_.released_this_frame = false;
    right_btn_.released_this_frame = false;
    middle_btn_.released_this_frame = false;

    for (int i = 1; i < jpov::kMaxKeyCode; ++i) {
        keys_[i].click_count = 0;
        keys_[i].released_this_frame = false;
    }
}

void JPOV::RenderCommands(const jpov::RenderCommandList&) {}

// ========== GLFW 事件处理 ==========

void JPOV::HandleMouseButton(int button, int action, double now) {
    struct Slot {
        MouseButtonState* s;
        int* cc;
        jpov::ClickEvent* pool;
    };
    Slot slot;
    switch (button) {
        case GLFW_MOUSE_BUTTON_LEFT:
            slot = {&left_btn_, &frame_.left_clicks, frame_.left_clicks_detail};
            break;
        case GLFW_MOUSE_BUTTON_RIGHT:
            slot = {&right_btn_, &frame_.right_clicks, frame_.right_clicks_detail};
            break;
        case GLFW_MOUSE_BUTTON_MIDDLE:
            slot = {&middle_btn_, &frame_.middle_clicks, frame_.middle_clicks_detail};
            break;
        default:
            return;
    }
    if (action == GLFW_PRESS) {
        slot.s->press_time = now;
        slot.s->is_down = true;
        slot.s->moved_since_press = false;
        slot.s->press_x = mouse_x_;
        slot.s->press_y = mouse_y_;
    } else if (action == GLFW_RELEASE) {
        slot.s->released_this_frame = true;
        bool should_click = !slot.s->moved_since_press;
        if (should_click && *slot.cc < jpov::kMaxClicksPerFrame) {
            int idx = *slot.cc;
            slot.pool[idx].x = static_cast<float>(mouse_x_);
            slot.pool[idx].y = static_cast<float>(mouse_y_);
            double ti = FrameInterval();
            double fe = now - frame_start_time_;
            slot.pool[idx].time_ratio = static_cast<float>(std::min(fe / ti, 1.0));
            ++(*slot.cc);
        }
        slot.s->is_down = false;
    }
}

void JPOV::HandleMouseMove(double xpos, double ypos) {
    if (xpos != mouse_x_ || ypos != mouse_y_) {
        mouse_x_ = xpos;
        mouse_y_ = ypos;
        if (left_btn_.is_down) {
            left_btn_.moved_since_press = true;
        }
        if (right_btn_.is_down) {
            right_btn_.moved_since_press = true;
        }
        if (middle_btn_.is_down) {
            middle_btn_.moved_since_press = true;
        }
    }
}

void JPOV::HandleScroll(double yoffset) {
    scroll_delta_ += yoffset;
}

double JPOV::FrameInterval() const {
    if (config_.target_fps > 0) {
        return 1.0 / config_.target_fps;
    }
    return 1.0 / 60.0;
}

void JPOV::HandleKey(int key, int, int action, int mods) {
    // 修饰键状态：每次按键事件都从 mods 位掩码刷新（GLFW 在事件里携带当前
    // 修饰键快照，shift 为左右任一按下）。文本输入框用它决定上档符号/大小写。
    mods_.shift = (mods & GLFW_MOD_SHIFT) != 0;
    mods_.ctrl  = (mods & GLFW_MOD_CONTROL) != 0;
    mods_.alt   = (mods & GLFW_MOD_ALT) != 0;
    mods_.super = (mods & GLFW_MOD_SUPER) != 0;

    if (key < 0 || key >= jpov::kMaxKeyCode) {
        return;
    }

    // `F3` 是**引擎保留键**：切换左上角 debug HUD。
    // 在这里 return，不再写进 keys_ —— 即应用在 InputSnapshot 里**看不到**这次按键。
    // 只在按下时切换（REPEAT 不重复切）。
    //
    // 为什么不是 Quake 系的 `~`：那个键会把 grave accent 从 InputSnapshot 里吞掉，
    // ui.cc / sp_ui.cc 的文本框**就再也输不了 '`' 和 '~'**。功能键不进任何文本
    // 输入路径，代价为零；F3 = debug 面板也是「类似 Minecraft 的独立游戏」
    // 这个目标体量的通行惯例。
    if (key == static_cast<int>(jpov::KeyCode::F3) && action == GLFW_PRESS) {
        debug_overlay_visible_ = !debug_overlay_visible_;
        return;
    }

    KeyButtonState& k = keys_[key];
    if (action == GLFW_PRESS || action == GLFW_REPEAT) {
        if (!k.is_down) {
            k.is_down = true;
        }
    } else if (action == GLFW_RELEASE) {
        k.released_this_frame = true;
        ++k.click_count;
        k.is_down = false;
    }
}

void JPOV::FlushKeyboard(jpov::InputSnapshot* input) {
    for (int i = 1; i < jpov::kMaxKeyCode; ++i) {
        const KeyButtonState& k = keys_[i];
        int8_t raw;
        if (k.click_count > 0) {
            int count = std::min(k.click_count, jpov::kMaxClicksPerFrame);
            raw = static_cast<int8_t>(count);
        } else if (k.is_down) {
            raw = -2;
        } else {
            raw = 0;
        }
        input->keys[i].raw = raw;
    }
    input->mods = mods_;
}

// ---- 拾取结果 ----
//
// 定义放在这里（而不是头文件里的 inline）：jpov.h 对 Renderer 只有前置声明，
// 不能解引用 renderer_。语义与旧版 inline 一致：返回 Renderer 持有的最近一次
// pick 结果引用（未发起过查询时是初始状态）。
const jpov::PickResult& JPOV::last_pick() const {
    return renderer_->last_pick();
}
