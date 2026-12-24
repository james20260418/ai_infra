#ifndef JPOV_JPOV_H_
#define JPOV_JPOV_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#ifndef _WIN32
#include <csignal>
#include <sys/types.h>
#endif

// GLFWwindow 只以指针形式出现在本类的私有成员与静态回调签名里，
// 因此这里只需要前置声明 —— 不把 GLFW 的头文件（以及它在 Windows 上间接带来的
// windows.h 宏污染）带进每一个使用者。实现文件（jpov.cc）才 include GLFW。
struct GLFWwindow;

// MinGW / MSVC 的 windows.h 把 near / far 定义成**空宏**，而 Camera 的字段就叫
// `near` / `far` ⇒ `cmds.camera.near = 0.1f` 会被展开成 `cmds.camera. = 0.1f`
// （MinGW 报 "expected unqualified-id before '='"）。
//
// 本头文件不再 include GLFW（也就不会自己引入 windows.h），但如果使用者在本文件
// 之前 include 了 <windows.h>，这两个宏依然会污染后续所有代码 —— 所以仍在入口处
// 就地撤销，让「include jpov.h 之后就能正常写 camera.near」成为稳定契约。
#ifdef near
#undef near
#endif
#ifdef far
#undef far
#endif

#include "tools/jpov/interface/cpu_texture.h"
#include "tools/jpov/interface/input_snapshot.h"
#include "tools/jpov/interface/debug_info.h"
#include "tools/jpov/interface/frame_time.h"
#include "tools/jpov/interface/gltf_object.h"
#include "tools/jpov/interface/mesh.h"
#include "tools/jpov/interface/render_command.h"
#include "tools/jpov/interface/render_preference.h"
#include "tools/jpov/interface/texture_options.h"
#include "tools/jpov/interface/windowed_stat.h"
#include "tools/jpov/interface/window_info.h"

// 蒙皮/动画的 CPU 侧公共件（2026-12-08 补齐）：上一轮公共接口去 glog/geom 重构
// （PR #291）把骨架/动画的**加载入口**留在了 src/ 里，dist 消费者拿不到。
// 这三个头是纯 CPU、GL-free 的：animation_clip（FBXClip + LoadFbxAnimation）、
// animation_sampler（SampleClipPose）、skeleton_retarget（BodyRetargetPose）。
#include "tools/jpov/interface/animation_clip.h"
#include "tools/jpov/interface/animation_sampler.h"
#include "tools/jpov/interface/skeleton_retarget.h"

// 海面「人类可读」配置（2026-12-09 补进 dist）：WaterConfig / BuildWater /
// WaterQuality / WaterReadout。纯 CPU、只依赖 render_command.h，是 water demo
// 的唯一入口 —— 没有这个头，dist 消费者只能手搓低层 WaterWaves。
#include "tools/jpov/interface/water_config.h"

// CloudServer —— C2 体积云海切片服务（用户可见类：CloudServerConfig / CloudInput /
// CloudBuildProgress / CloudServer）。通过 JPOV::CreateCloudServer() 创建。
#include "tools/jpov/interface/cloud_server.h"

// JPOVAudio —— 播放/混音/通道级控制（用户可见类）。通过 JPOV::CreateAudio() 创建
// （也可直接 jpov::Audio(config) 构造，GL-free）。
#include "tools/jpov/interface/audio.h"

namespace jpov {
// Renderer 是纯实现细节（src/renderer.h）。JPOV 以 unique_ptr 持有它，析构函数
// 在 jpov.cc 里定义，因此这里只需要前置声明 —— 公开头文件不应把后端实现目录
// （45 个头 + tinygltf + 各 pass 的渲染器）拖给使用者。
struct Renderer;
}  // namespace jpov

// ============================================================================
// JPOV — 轻型渲染窗口框架
//
// 生命周期：
//   1. Init(config)  — 创建 GL context + Renderer
//   2. Run()         — 事件循环（多帧）
//    或
//      RunOnce()    — 单帧 → 截图输出
//   3. Finalize()    — 销毁所有资源
//
//  Run() 内部每帧调用 RunOnceInternal()，与 RunOnce() 共享相同的渲染核心，
//  确保在线与离线输出一致。
//
// 用法:
//   class MyApp : public JPOV {
//       void OneIteration(int64_t frame_count,
//                         const InputSnapshot& input,
//                         const WindowInfo& winfo,
//                         RenderCommandList* cmds) override {
//           // 画东西...
//       }
//   };
//
//   int main() {
//       MyApp app(cfg);
//       app.Init();
//       app.Run();
//       app.Finalize();
//   }
// ============================================================================
class JPOV {
public:
    struct FontEntry {
        const char* path;         // TTF/TTC 文件路径，UTF-8
        int         ttc_index   = 0;  // TTC font index（单 TTF 忽略）
        const char* alias;            // 字体别名，DrawText 通过它引用
        // 最多允许注册 kMaxFonts 种字体
    };

    static constexpr int kMaxFonts = 10;

    struct Config {
        const char* title        = "JPOV";
        int         width        = 1280;
        int         height       = 720;
        bool        resizable    = true;
        bool        fullscreen   = false;

        // 最小窗口尺寸（像素，0 = 不限制，默认不限制 = 老行为）。
        //
        // 作用：glfwSetWindowSizeLimits 的最小宽高，用户把窗口拖到更小时会被挡住。
        // 为什么需要：release demo 的 UI 有「最小可读尺寸」—— 拖得太小，面板会被
        // 引擎的 F3 debug HUD 压住（HUD 永远画在最上层，应用盖不住）。给一个有
        // 排版下限的 demo 设上它，比在代码里到处写「窗口太小时不画」干净。
        // 只对可见窗口生效（headless 的隐藏窗口不设限制）。
        int         min_width    = 0;
        int         min_height   = 0;
        bool        show_console = false;  // Windows 下是否显示命令行窗口

        // font_entries: 用户注册的字体列表（最多 kMaxFonts 项）
        // 每个 FontEntry 包含字体文件路径、TTC index、用户指定的别名。
        // 加载失败或别名重复时 Init() 会 LOG(FATAL) crash。
        // JPOV 不提供隐式默认字体：请在此显式声明每个字体（path/ttc_index/alias）。
        std::vector<FontEntry> fonts;

        // headless = true: 无可见窗口（适用于 CI / 后台截图）
        // headless = false: 正常窗口（Run() 进入事件循环）
        bool        headless     = false;

        // 「这一帧由谁来画」的偏好声明（默认 kAny = 完全不介入，行为与老版本一致）。
        //
        // JPOV **不能**选显卡（Windows/Linux + GL 都没有这个能力，见
        // interface/gpu_info.h 顶部注释），这个字段只做三件事：
        //   ① 建 context **之前**给驱动提示：
        //      - kPreferCpu：对 Mesa 系驱动设 LIBGL_ALWAYS_SOFTWARE=1
        //        （已显式设置则**不覆盖**，用户/CI 的环境优先）；
        //      - kPreferGpu：JPOV 在 Windows 上**恒定**导出 NvOptimusEnablement /
        //        AmdPowerXpressRequestHighPerformance —— 它们是 exe 导出表里的静态
        //        属性，只能在链接期决定，因此对所有 JPOV app 都生效（混合显卡笔记本
        //        上会优先独显）；用户可在「显示设置 → 图形」/ 控制面板 per-app 覆盖。
        //   ② 建 context **之后**用 glGetString 的真话核对偏好是否被满足；
        //   ③ 不满足时 LOG(WARNING) 写清原因与补救办法，**不中断**（这是「偏好」，
        //      不是「要求」；硬性门禁请自行检查 debug() 里的 GpuInfo）。
        //
        // 判定表与三态语义见 interface/render_preference.h。
        jpov::RenderPreference render_preference = jpov::RenderPreference::kAny;

        // 是否开垂直同步（glfwSwapInterval(1)）。默认 true。
        //
        // 关掉后帧率只由 target_fps 决定（拿来做性能测量/录制比较稳，但会有撕裂）。
        // ⚠️ 开 vsync 时帧率**由显示器刷新率给节奏**：此时如果代码还额外 sleep
        // 「凑满」一帧，就会错过下一个垂直同步 —— 实测把 60Hz 屏上的 60 帧压成
        // ~46 帧（2026-11-01 Windows RTX 5060 Ti）。见 Run() 的帧率控制。
        bool        vsync        = true;

        // OneIteration 调用帧率（Hz），默认 60。
        // Run() 按此帧率调度 OneIteration，实际帧率受 vsync 限制。
        // 设为 0 表示不限制（尽可能快）。
        int target_fps = 60;

        // 全局阴影配置（CSM）。默认 = ShadowConfig::Default()（开放世界通用）。
        // 无 sun 时该配置不生效；有 sun 时按此切分级联、每段渲染独立 shadow map。
        jpov::ShadowConfig shadow;

        // 左上角 debug HUD（硬件信息 / 相机机位 / 分辨率 / 帧号 / fps）的**初始可见性**。
        //   false（默认）：启动时不显示，按 F3 打开。
        //   true：启动即显示（想在 CI 截图里带上硬件/机位信息时用得上）。
        // `F3` 是**引擎保留键**：切换它，且应用在 InputSnapshot 里看不到这次按键。
        // 选 F3 而不是 Quake 系的 `~`：`~` 会把 grave accent 从 InputSnapshot 里
        // 吞掉，文本框（ui.cc / sp_ui.cc）就再也输不了 '`' / '~'；功能键没有这个
        // 代价，也符合「类似 Minecraft 的独立游戏」(docs/jpov_engine_integration.md:3)
        // 的惯例（F3 = debug 面板）。
        // HUD 用内置 8x8 ASCII 点阵字体绘制（白字 + 55% 黑底、左上角），**不依赖**
        // fonts 列表 —— 零字体注册的 app 也能显示。宽度契约见
        // jpov::DebugInfo::kMaxLineChars（单行 <= 500px，与窗口宽度无关；
        // 窗口更窄时右侧被裁，不会崩也不会缩字）。
        bool        debug_overlay = false;

        // ---- 标准 debug 日志（"行车记录仪"）----
        //
        // 每个可见窗口的 JPOV app **默认**把 stderr 重定向到 exe 同级
        // `jpov_debug.log`（每次 Init 截断重写，运行中超过上限自动截断）。
        // 下一次 Init 前会检查旧日志尾部：命中致命标记（JPOV_CHECK / glog CHECK /
        // assert / terminate / SIGSEGV 等）才归档成
        // `jpov_debug.log.crash.<时间戳>.log`（保留最近 5 份）；普通运行不留额外文件。
        // 所有 `JPOV_LOG_*` / glog / 第三方库输出 / CHECK 崩溃栈 / 未捕获异常
        // 都走同一条通路 —— 这是发布后定位闪退的第一入口。
        //
        // 为什么要它：Windows 双击启动的进程没有可看的控制台 —— 控制台窗口
        // 随进程退出（尤其是 CHECK/LOG(FATAL) 崩溃）瞬间关闭，关键错误行看不到。
        //
        //   log_file == nullptr（默认）→ 自动，见 debug_log / debug_log_in_headless
        //   log_file == ""             → 显式关闭落盘
        //   其他                        → 该路径（Windows 相对路径按 exe 目录解析）
        //
        // Init 一开始就把 stderr 重定向过去（截断写 + 无缓冲 ⇒ 崩溃前最后一行也落盘）。
        const char* log_file = nullptr;

        // 是否启用自动 debug 日志（仅 log_file == nullptr 时生效）。
        // 默认 true：可见窗口的 app 一律落盘。
        // headless 测试/拍摄默认不落盘（见下一项），避免 CI 几百个测试二进制到处留文件。
        bool debug_log = true;

        // headless（--capture / 测试）时是否也落盘。默认 false；
        // 需要在无头拍摄里保留日志的 app 显式置 true。
        bool debug_log_in_headless = false;

        // 自动日志的单文件大小上限（字节，默认 8 MiB）。
        // 运行中每帧检查一次，超过就截断并写入一行 marker——
        // 保证长时间运行时文件体积可控，而不是一直上涨。
        // 0 = 不限制。调试/测试时可用环境变量 JPOV_DEBUG_LOG_MAX_BYTES
        // 临时覆盖（只接受十进制字节数；非法值忽略）。
        size_t debug_log_max_bytes = 8u * 1024u * 1024u;

        // debug HUD 的字形放大倍数（整数倍字节点阵缩放，1 = 8x8 原生像素）。
        // 1 是「还能看清」的下限（点阵字体再小就得换 5x7 字模，中文更不可能），
        // 同时也是能塞下最多信息的档位。
        //
        // 默认值配合 debug_overlay_scale_follow_dpi：屏缩放 100% ⇒ 1，200% ⇒ 2。
        // 这个字段只在 follow_dpi = false 时生效（作为显式覆盖值）。
        // Pre-condition: 1 <= debug_overlay_scale <= 8（越界 Init() 会 CHECK 失败）
        int         debug_overlay_scale = 1;

        // 是否让 debug HUD 的字号跟随窗口的 DPI 缩放（glfwGetWindowContentScale）。
        //   true（默认）：100% 屏 = 8 物理像素（现状），200% 屏 = 16 物理像素，
        //                 也就是「看起来」一直是 8 逻辑像素 —— 视觉大小不随 DPI 变。
        //   false：严格用 debug_overlay_scale 的整数值（老行为）。
        // 为什么需要它：8 物理像素在 200% 缩放的屏上只有 4 个逻辑像素，会看不清；
        // 而「固定物理像素」在混合 DPI 环境下永远照顾不到两头。
        bool        debug_overlay_scale_follow_dpi = true;
    };

    explicit JPOV(Config cfg);
    virtual ~JPOV();

    // ---- 生命周期 ----

    // Init: 创建 GL context + Renderer。
    // headless=false 时创建可见窗口并注册 GLFW 回调。
    // headless=true  时创建隐藏窗口（仅用于 GL context）。
    // Pre-condition: 未调用过 Init() 或已调用 Finalize()
    void Init();

    // Finalize: 销毁 Renderer + GL context + 窗口。
    // 调用后可以再次 Init()。
    void Finalize();

    // ---- 运行模式 ----

    // Run: 窗口事件循环（阻塞）。
    // 每帧：PollEvents → CaptureInput → RunOnceInternal → Present → SwapBuffers。
    // Pre-condition: Init() 已调用且 window_ 非空
    void Run();

    // RunOnce: 单帧执行 + 截图输出。**时间完全由调用方给**（没有默认步长）。
    //
    // 模拟一帧的完整流程：OneIteration(time.frame_index) → RunOnceInternal →
    // SaveScreenshot。输出图片为窗口尺寸（win_w × win_h）。
    //
    // time         — input: 本帧的授时快照（帧号 / dt / elapsed / TSN）。
    //                「不需要时间推进」时传 DefaultZeroFrameTime()；
    //                需要绝对时间时自己填 tsn（jpov::NowTsn()）——JPOV 不给默认值。
    // input        — input: 模拟的输入快照（可完全伪造，见 input_snapshot.h 的编码）
    // winfo        — input: 模拟的窗口信息（宽度/高度决定截图尺寸）
    // out_png_path — output: 截图保存路径
    //
    // Pre-condition: Init() 已调用
    // Pre-condition: time.frame_index >= 0
    // Pre-condition: time.dt_seconds >= 0 && time.elapsed_seconds >= 0
    // Pre-condition: winfo.width > 0 && winfo.height > 0
    // Pre-condition: out_png_path 非空
    void RunOnce(const jpov::FrameTime& time,
                 const jpov::InputSnapshot& input,
                 const jpov::WindowInfo& winfo,
                 const char* out_png_path);

    // 零时间快照：frame_index / dt / elapsed 全 0，tsn = {0, 0}（PTP 纪元本身）。
    //
    // 用来给「不关心时间」的单帧拍摄一个显式、可读的实参：
    //   app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path);
    //
    // 需要时间推进 / 绝对时间时，**自己捏造**：从本函数拿一份再改字段，
    // 或直接构造 jpov::FrameTime。JPOV 不提供任何默认步长。
    static jpov::FrameTime DefaultZeroFrameTime() { return jpov::FrameTime{}; }

    // ---- 授时 ----

    // GetJPOVTime: 本帧的时间快照（JPOV 是宿主，时间由宿主给）。
    //
    // 在 OneIteration 内可随时调用；帧外读到的是**最近一帧**的值。
    // 返回的引用由 JPOV 持有，只保证到下一帧开始（不要跨帧缓存指针）。
    //
    // 规则：
    //   * 逻辑/动画用 dt_seconds / elapsed_seconds；不要用 TSN 差值做帧间计时
    //     （TSN 来自系统墙钟，会被校时；dt/elapsed 来自单调时钟）。
    //   * 只在 JPOV 的渲染线程（调用 OneIteration 的那条）上读；其它逻辑线程
    //     频率不同、时钟也不同，由那条线程自己携带时间。
    //   * Init() 之前 / 从未渲染过一帧时返回默认构造的快照
    //     （帧号、dt、elapsed 均为 0，tsn 为 {0, 0}）。
    const jpov::FrameTime& GetJPOVTime() const { return frame_time_; }

    // 本次 Init 实际使用的 debug 日志路径（空 = 未落盘）。
    // 用于 HUD / 启动日志 / 用户报告里直接给出"日志在哪"。
    const std::string& debug_log_path() const { return debug_log_path_; }

    // 测量文本以指定字号的绘制宽度（像素），语义与 DrawText2D 的布局推进
    // 完全一致（pen 水平终点 = 光标 X）。委托 Renderer/FontRenderer，用真实
    // 字体进宽定位——适用于 UI 输入框光标等需要与渲染层一致宽度的场景。
    //   alias: 字体别名；空串 → 首个注册字体；未知别名 → crash。
    // Pre-condition: Init() 已调用；font_size > 0
    float MeasureTextWidth(const std::string& alias, const std::string& text,
                           float font_size);

    // ---- 用户需实现的纯虚函数 ----

    // 用户实现的每帧渲染逻辑
    //
    // frame_count — input: 从 0 开始的帧计数器，单调递增
    // input       — input: 本帧输入快照（鼠标/键盘状态）
    // winfo       — input: 本帧窗口尺寸信息
    // cmds        — output: 填充渲染指令列表，帧末由框架消费。非空指针。
    //
    // Pre-condition: frame_count >= 0
    // Pre-condition: cmds != nullptr
    virtual void OneIteration(int64_t frame_count,
                              const jpov::InputSnapshot& input,
                              const jpov::WindowInfo& winfo,
                              jpov::RenderCommandList* cmds /*output*/) = 0;

    // ---- 纹理管理 ----

    // RegisterTexture: 从 PNG 文件加载纹理到 GPU。
    //
    // 返回纹理 ID 用于 DrawImage。
    // 同一文件路径仅加载一次，重复调用返回相同 ID。
    // 加载失败 → LOG(FATAL) crash。
    //
    // Pre-condition: Init() 已调用
    // Pre-condition: filepath 非空
    uint32_t RegisterTexture(const std::string& filepath);

    // RegisterTexture: 带采样选项加载 PNG 纹理到 GPU。
    //
    // opts.mipmap: true → 生成 mipmap（三线性），大透视平铺面防摩尔纹。
    // opts.repeat: true → GL_REPEAT（UV>1 周期重复平铺）。
    // 默认皆 false（等价无选项版 RegisterTexture）。
    // 同一路径以不同选项加载 → 各自独立纹理（去重 key 含选项位）。
    //
    // Pre-condition: Init() 已调用
    // Pre-condition: filepath 非空
    uint32_t RegisterTexture(const std::string& filepath,
                             const jpov::TextureOptions& opts);

    // RegisterTexture: 注册已有 GL 纹理对象。
    //
    // 调用者自行管理 GL 纹理生命周期。
    // JPOV 仅在 ReleaseTexture 时移除记录，不 delete 外部 GL 纹理。
    //
    // Pre-condition: Init() 已调用
    // Pre-condition: gl_texture_id != 0, width > 0, height > 0
    uint32_t RegisterTexture(uint32_t gl_texture_id, int width, int height);

    // RegisterTexture: 从**内存里的编码图片字节**（PNG/JPEG…）加载纹理到 GPU。
    //
    // 用于「本来就已在内存里」的图（如程序生成 / 编辑后的贴图、glb 内嵌图），无需先落盘。
    // key：去重身份（同一 key + 选项只加载一次、只上传一次）；调用方应给**内容相关**的键，
    //   （如内容哈希），不要用可能与别的图重名的东西。
    //
    // Pre-condition: Init() 已调用
    // Pre-condition: encoded 非空；key 非空
    uint32_t RegisterTextureFromMemory(const std::vector<unsigned char>& encoded,
                                       const std::string& key,
                                       const jpov::TextureOptions& opts = {});

    // RegisterUnfilledTexture: 申请一张全 0 的 RGBA8 纹理（不参与去重）。
    //
    // 显存已分配、内容清零（未填区域采样得到 0 = 黑色/alpha 0，不会 crash）。
    // 之后按 CPUTexture 的切片编号调用 FillSubTexture 逐片填充；
    // opts.mipmap=true 时，全部填完后调用 GenerateMipMap。
    // 注意：GenerateMipMap 之前 mip 链不完整，GL 规范规定采样返回黑色。
    // 不支持 opts.alpha_coverage（覆盖率保持链仅由 RegisterTexture / FromMemory 组合路径处理）。
    //
    // Pre-condition: Init() 已调用；width > 0；height > 0；
    //   opts.alpha_coverage.enabled == false。
    uint32_t RegisterUnfilledTexture(int width, int height,
                                     const jpov::TextureOptions& opts = {});

    // FillSubTexture: 按 CPUTexture 的切片编号，把一片行带写入纹理 level 0。
    //
    // 切片方式（512 KiB 行带）由 CPUTexture 唯一决定：
    //   for (int i = 0; i < cpu.slice_count(); ++i) FillSubTexture(id, i, cpu);
    // 允许乱序、重复填同一片（后写覆盖先写）。
    //
    // Pre-condition: Init() 已调用；texture_id 是 RegisterUnfilledTexture 返回的 id；
    //   src 的宽高与注册时一致；0 <= slice_index < src.slice_count()。
    void FillSubTexture(uint32_t texture_id, int slice_index,
                        const jpov::CPUTexture& src);

    // RegisterUnfilledTextureF32: 申请一张全 0 的 RGBA32F 纹理（4 float/像素）。
    //
    // 切片规则与 RGBA8 完全相同（512 KiB 行带；CPUTextureF32::slice_count()/slice(i)）；
    // 用 FillSubTexture 的 CPUTextureF32 重载逐片填充。不支持 alpha_coverage。
    //
    // Pre-condition: Init() 已调用；width > 0；height > 0；
    //   opts.alpha_coverage.enabled == false。
    uint32_t RegisterUnfilledTextureF32(int width, int height,
                                        const jpov::TextureOptions& opts = {});

    // FillSubTexture（RGBA32F 重载）：按 CPUTextureF32 的切片编号写入 level 0 一片。
    //
    // Pre-condition: Init() 已调用；texture_id 是 RegisterUnfilledTextureF32 返回的 id；
    //   src 的宽高与注册时一致；0 <= slice_index < src.slice_count()。
    void FillSubTexture(uint32_t texture_id, int slice_index,
                        const jpov::CPUTextureF32& src);

    // GenerateMipMap: 由 level 0 生成完整 mip 链（填完所有切片后再调）。
    //
    // Pre-condition: Init() 已调用；texture_id 是该纹理的 id；
    //   注册时 opts.mipmap == true；opts.alpha_coverage.enabled == false。
    void GenerateMipMap(uint32_t texture_id);

    // ReleaseTexture: 释放纹理。
    //
    // 纹理 ID 不存在 → 静默忽略。
    // Pre-condition: Init() 已调用
    void ReleaseTexture(uint32_t texture_id);

    // ---- 剪贴板（窗口系统级，UTF-8）----
    //
    // 给 UI 控件（如 SpUi::InputText 的 Ctrl+C/V）读写系统剪贴板。
    // 文本编码一律 UTF-8（与 GLFW 一致）：中文/emoji 都能原样进出。
    //
    // GetClipboardText：当前剪贴板文本；无窗口（headless / 未 Init）或剪贴板为空
    //   时返回 nullptr。返回的指针由窗口库持有，**只保证到下一次剪贴板调用之前
    //   有效** —— 需要留存请自行拷贝成 std::string。
    // SetClipboardText：写入剪贴板；无窗口时无操作（headless 拍摄/测试不会崩）。
    //
    // Pre-condition: text != nullptr（允许空串 = 清空剪贴板）
    const char* GetClipboardText() const;
    void SetClipboardText(const char* text);

    // ---- 网格管理 ----

    // RegisterMesh: 将 CPU MeshData 上传为 GPU mesh，返回 mesh_id。
    //
    // 用户自行构造 MeshData（positions/normals/uvs/...），本方法负责
    // 校验数据、创建 VAO + 按属性分离的 VBO + EBO，返回可被 DrawObject3D
    // 引用的 mesh_id。
    // 数据不合规（数组长度不一致 / flags 与数据不符）→ LOG(FATAL) crash。
    //
    // Pre-condition: Init() 已调用
    // Pre-condition: data.Validate() 通过（数组对齐、flags 与数据一致）
    uint32_t RegisterMesh(const jpov::MeshData& data);

    // RegisterUnfilledMesh: 按 MeshDesc 申请 GPU mesh 资源（VAO + 属性 VBO + EBO），内容清零。
    //
    // 不参与去重。之后按 MeshData::UploadSliceCount() 的切片编号调用 FillMeshSlice 逐片填充；
    // 全部切片至少填过一遍后自动变为可绘制（计算 bounds / 生成 wind 关节表纹理）。
    // 未完整之前引用该 mesh 的 Draw 调用会被跳过（不报错、不 crash）。
    // 注意：MeshDesc 只含布局与数量，顶点数据在 FillMeshSlice 时给。
    //
    // Pre-condition: Init() 已调用；desc 合法（vertex_count > 0、kPosition 必有、
    //   flags 组合约束同 MeshData::Validate、2*wind_joint_count <= 16384）。
    uint32_t RegisterUnfilledMesh(const jpov::MeshDesc& desc);

    // FillMeshSlice: 按 MeshData 的切片编号（md.UploadSliceCount() 决定数量）写入一片。
    //
    // 切片 = 顶点带（覆盖所有已启用顶点属性，含合成 aux）或索引带；切法由 mesh.h
    // 的 MeshUploadSliceCount/MeshUploadSliceAt 唯一决定（与 MeshData 方法同源）。
    // 允许乱序、重复填同一片（在完整之前）；完整之后不能再填（更新走 UpdateMesh）。
    // src 的 flags / 各数组长度必须与注册时一致（否则 LOG(FATAL)）。
    //
    // Pre-condition: Init() 已调用；mesh_id 是 RegisterUnfilledMesh 返回且尚未完整的 id；
    //   0 <= slice_index < src.UploadSliceCount()；src.Validate() 已通过
    //   （每片只做 O(1) 长度检查，不重复做逐顶点校验）。
    void FillMeshSlice(uint32_t mesh_id, int slice_index, const jpov::MeshData& src);

    // RegisterUnfilledSkeletonManager: 流式注册一种骨架（只申请显存 + 记 pose 总数）。
    //
    // 之后按 interface/skeleton_types.h 的 SkeletonUploadSliceCount(bone_count, pose_count)
    // 的切片编号逐片调用 FillSkeletonManagerSlice；全部切片至少填过一遍后自动可绘制。
    // 未完整前引用该骨架的 Draw 调用被跳过（不报错、不 crash）。
    //
    // type / pose_count / thickness_scaling_config / partial_rotation_config 语义同
    // RegisterSkeleton（后者为旧的一次性接口，保留作安全检查附件）。
    //
    // Pre-condition: Init() 已调用；type.Validate() 通过；pose_count > 0。
    uint32_t RegisterUnfilledSkeletonManager(
        const jpov::SkeletonType& type, int pose_count,
        std::array<std::vector<int>, jpov::kNumThicknessGroup> thickness_scaling_config = {},
        std::array<std::string, jpov::kNumPartialRotation> partial_rotation_config = {});

    // FillSkeletonManagerSlice: 烘焙并上传第 slice_index 个切片（512 KiB 行带）。
    //   poses 传全部 poses（size 必须 == 注册时 pose_count；实现只读本片的 pose 区间）。
    //   完整之前允许乱序、重复填；完整之后不能再填（LOG(FATAL)）。
    // Pre-condition: Init() 已调用；skeleton_id 由 RegisterUnfilledSkeletonManager 返回
    //   且未完整；0 <= slice_index < SkeletonUploadSliceCount(bone_count, pose_count)。
    void FillSkeletonManagerSlice(uint32_t skeleton_id, int slice_index,
                                  const std::vector<jpov::SkeletonPose>& poses);

    // RegisterSkeleton: 一次性将一种骨架（SkeletonType + 一整包 pose）注册为可蒙皮渲染的
    // 骨架资源（SkeletonManager），返回 skeleton_id（非 0）。
    //   【安全检查附件】保留的旧接口；新代码请用 RegisterUnfilledSkeletonManager +
    //   逐片 FillSkeletonManagerSlice。内部等价于新接口的组合实现。
    //
    // type  : 骨架定义（joints 树 + rest_offset + bind_rotation，见 LoadGltfSkeleton /
    //         Mixamo23Skeleton 产出）。inverse_bind 是派生量，不再作为字段（需时 ComputeInverseBind）。
    // poses : 该骨架的全部静态位姿关键帧（烘焙成 pose atlas）。静态退化门传
    //         SkeletonPose::Identity(bone_count)（全恒等 = 该骨架的 bind/T-pose）。
    // thickness_scaling_config: 骨架级「部位粗细」全局配置（可选）：至多
    //         kNumThicknessGroup(=8) 个**关节组**，每组一串**关节 index**（= type.joints 下标）；
    //         同组关节共用一个 per-instance 缩放系数，由 SkinnedInstanceState::thickness_scales
    //         按**组号**给出（用来调该部位胖瘦，例：腿一组 / 手臂一组 / Hips 一组）。
    //         index 合法性在注册时立即校验（越界、一骨两组 → LOG(FATAL)）；空组 = 不用；
    //         全空 = 该骨架不做粗细（渲染侧整段跳过，旧场景零回归）。
    //         默认 {} 即"不做粗细"，不是隐藏的魔术默认（"没有配置"就表达"不做"）。
    // partial_rotation_config: 骨架级「部位额外旋转」全局配置（可选）：至多
    //         kNumPartialRotation(=2) 个**关节名**，每个定义一条旋转通道 —— 该关节及其**整个
    //         子树**会被 SkinnedInstanceState::partial_rotations 里同下标的四元数 R
    //         **在模型系**绕该关节的**当前 pose 位置**整体旋转（先摆 pose、再叠加 R；用途：扭腰 / 仰头等）。
    //         “R 相对什么、定义在哪个系”的完整语义（含 TPose 歪头边界）见 interface/skeleton_types.h
    //         的 partial_rotations 字段注释。骨名合法性在注册时立即校验（空 = 该通道不用；
    //         查不到 / 两通道同指一骨 → LOG(FATAL)）；全空 = 不做额外旋转（渲染侧整段跳过，
    //         旧场景零回归）。默认 {} 即"不做"。
    // 返回 skeleton_id 供 cmds->DrawMeshWithSkeleton(mesh_id, skeleton_id, instances) 引用。
    //
    // Pre-condition: Init() 已调用；type.Validate() 通过；poses 非空。
    uint32_t RegisterSkeleton(
        const jpov::SkeletonType& type, std::vector<jpov::SkeletonPose> poses,
        std::array<std::vector<int>, jpov::kNumThicknessGroup> thickness_scaling_config = {},
        std::array<std::string, jpov::kNumPartialRotation> partial_rotation_config = {});

    // UpdateMesh: 更新已有 mesh 的顶点数据。
    //
    // new_data.flags 必须与注册时一致（VBO 布局不能变）。
    // 实验期（约一周）：与 RegisterMesh 一致，走切片组合路径（新建完整 GPUMesh 后替换，
    // mesh_id 不变）；稳定后计划切回一次性直接上传路径。
    //
    // Pre-condition: Init() 已调用
    // Pre-condition: mesh_id 已注册
    void UpdateMesh(uint32_t mesh_id, const jpov::MeshData& new_data);

    // ReleaseMesh: 释放 mesh 的 GL 资源。
    //
    // mesh_id 不存在 → 静默忽略。
    // Pre-condition: Init() 已调用
    void ReleaseMesh(uint32_t mesh_id);

    // ReleaseSkeleton: 释放骨架资源（回收 pose atlas 等纹理；槽位回收，后续注册复用）。
    // skeleton_id 可来自 RegisterUnfilledSkeletonManager 或旧 RegisterSkeleton。
    //
    // skeleton_id 为 0 / 不存在 → 静默忽略；释放后该 id 不可再用于 DrawMeshWithSkeleton
    // （否则 LOG(FATAL)）。
    // Pre-condition: Init() 已调用
    void ReleaseSkeleton(uint32_t skeleton_id);

    // ---- CloudServer（C2 体积云海切片服务）----

    // CreateCloudServer: 创建并初始化一个 CloudServer（一次性申请 7 张自有纹理，
    // 借用 config.weather_tex_id 指向的天气纹理）。
    //
    // 返回对象由调用方以 unique_ptr 持有，生命周期内 JPOV 必须存活、同一 GL context
    // 的渲染线程调用；析构时自动 Finalize（归还自有纹理，不释放 weather 纹理）。
    // 用法与契约见 interface/cloud_server.h。
    // Pre-condition: Init() 已调用；config.weather_tex_id 已通过 RegisterTexture 注册。
    std::unique_ptr<jpov::CloudServer> CreateCloudServer(
        const jpov::CloudServerConfig& config);

    // ---- JPOVAudio ----

    // CreateAudio: 创建 Audio（M1 仅 null_device 后端）。返回对象由调用方 unique_ptr 持有；
    // 析构自动 Shutdown。契约见 interface/audio.h。
    std::unique_ptr<jpov::Audio> CreateAudio(const jpov::AudioConfig& config);

    // ---- glTF 模型加载 ----

    // LoadGltf: 从 .gltf/.glb 文件加载整个模型并上传 GPU 资源。
    //
    // 内部走纯净 loader（无 GL），再用本框架的 MeshManager / TextureManager
    // 上传几何与贴图（自动去重 + ORM 拆包）。返回的 GltfObject 资源独占。
    //
    // 渲染: 在 OneIteration 里用 cmds->DrawGltfObject(obj, ...) 绘制。
    // 释放: 调 ReleaseGltf(obj)。
    //
    // Pre-condition: Init() 已调用
    // 失败返回空 GltfObject（empty()）。
    // options.unit_meters：源文件长度单位 → 米（<=0 = 按文件自述 / 规范默认米）。
    jpov::GltfObject LoadGltf(const std::string& path,
                              const jpov::GltfLoadOptions& options = {});

    // ReleaseGltf: 释放一个 GltfObject 占用的全部 GPU 资源。
    //
    // Pre-condition: Init() 已调用
    void ReleaseGltf(const jpov::GltfObject& gltf);

    // 上一次拾取查询的结果（方法甲：渲染时填入，供下帧 OneIteration 读取）。
    //
    // 用户在 OneIteration 里发起拾取查询（设 cmds->pick.enabled=true + 屏幕坐标），
    // 本帧 Render() 内部跑 color-ID pass 并填好结果；下一帧 OneIteration 调本方法
    // 读到命中内容（hit + picking_id）。因查询结果要等渲染完成才能得出，故有
    // 一帧延迟——需求方按下帧读即可。
    //
    // 未发起过 pick 查询时返回初始状态（hit=false, picking_id=0）。
    // 实现放在 jpov.cc：Renderer 在本头文件里只有前置声明。
    const jpov::PickResult& last_pick() const;

    // ---- Debug 信息 ----

    // 引擎持有的 debug 状态快照（硬件信息 / 本帧相机 / 分辨率 / 帧号 / fps）。
    //
    // 更新时机：Init() 填 gpu（此后不变）；每帧 RunOnceInternal 填其余字段。
    // 用途：app 想在 UI 里显示“当前用哪块 GPU”时直接读它，无需自己写
    // glGetString（也无需自己解析软件光栅器名字）。
    const jpov::DebugInfo& debug() const { return debug_; }

    // 左上角 debug HUD 实际使用的字形放大倍数（Init 时定：跟随 DPI 或取
    // Config::debug_overlay_scale）。headless 的 Xvfb / 普通 100% 屏上通常 = 1。
    int debug_overlay_effective_scale() const { return debug_overlay_scale_; }

    // 左上角 debug HUD 当前是否可见（F3 切换；初值 = Config::debug_overlay）。
    bool is_debug_overlay_visible() const { return debug_overlay_visible_; }

    // 程序设置 debug HUD 可见性（与按 F3 等价；Config::debug_overlay 只是初值）。
    // 典型用法：CI 逐像素对比前 SetDebugOverlayVisible(false)，让截图里没有 HUD。
    // 用途：想把 HUD 写进截图/录像的自动化、或者给 app 自己的“设置”项接一个开关。
    void SetDebugOverlayVisible(bool visible) { debug_overlay_visible_ = visible; }

private:
    // 启动画面：窗口 + 渲染器就绪后立刻出一帧（纯 2D：深灰底 + 一行提示）并 Present。
    //
    // 为什么要它：应用接下来要加载 glb / 4K 贴图（几百毫秒到几秒），这期间窗口
    // 什么都不画就是一片空白。先画一帧静态内容再返回，加载期间窗口就停在这一帧上。
    // Pre-condition: renderer_ / window_ 已创建；仅 windowed 模式调用
    void DrawSplashFrame(int width, int height);

    // ---- 核心渲染步骤（Run 和 RunOnce 共享） ----
    //
    // 1. 调用 OneIteration → cmds
    // 2. BeginFrame(render_resolution)
    // 3. Render(cmds)  → 绘制到 FBO
    //
    // Pre-condition: renderer_ 已初始化
    void RunOnceInternal(const jpov::FrameTime& time,
                         const jpov::InputSnapshot& input,
                         const jpov::WindowInfo& winfo);

    // ---- GLFW 输入状态 ----
    struct MouseButtonState {
        bool is_down = false;
        bool released_this_frame = false;
        double press_time = 0.0;
        bool moved_since_press = false;
        // 本次按下的起点（窗口像素坐标）。GLFW_PRESS 时从 mouse_x_/mouse_y_ 记录，
        // 供 InputSnapshot::left_press_x/y 输出（拖拽锚点）。
        double press_x = 0.0;
        double press_y = 0.0;
    };
    struct KeyButtonState {
        bool is_down = false;
        bool released_this_frame = false;
        int  click_count = 0;
    };
    struct FrameEvents {
        int left_clicks   = 0;
        int right_clicks  = 0;
        int middle_clicks = 0;
        jpov::ClickEvent left_clicks_detail[jpov::kMaxClicksPerFrame];
        jpov::ClickEvent right_clicks_detail[jpov::kMaxClicksPerFrame];
        jpov::ClickEvent middle_clicks_detail[jpov::kMaxClicksPerFrame];
    };

    double mouse_x_       = 0.0;
    double mouse_y_       = 0.0;
    double mouse_last_x_  = 0.0;
    double mouse_last_y_  = 0.0;
    double scroll_delta_  = 0.0;

    MouseButtonState left_btn_;
    MouseButtonState right_btn_;
    MouseButtonState middle_btn_;
    KeyButtonState keys_[jpov::kMaxKeyCode];
    jpov::KeyMods  mods_;   // 本帧修饰键状态（HandleKey 从事件 mods 刷新）
    FrameEvents frame_;
    double frame_start_time_ = 0.0;
    Config config_;
    GLFWwindow* window_ = nullptr;
    std::unique_ptr<jpov::Renderer> renderer_;

    // ---- 授时（宿主时钟）----
    // Run() 用 FrameClock 按单调时钟推进；RunOnce 由调用方直接给 FrameTime。
    // frame_time_ 在每帧开头写入，帧内恒定 ⇒ GetJPOVTime() 返回的引用在本帧内稳定。
    jpov::FrameClock frame_clock_;
    jpov::FrameTime frame_time_;

    // 本次 Init 实际落盘的 debug 日志路径（空 = 未落盘）。
    std::string debug_log_path_;

    // ---- Debug HUD 状态 ----
    // DebugInfo 是**引擎自己的一份状态**（不是渲染指令）：Init 填 gpu，每帧填相机/fps。
    jpov::DebugInfo debug_;
    // debug HUD 实际生效的字形放大倍数。Init() 里定一次（DPI 在这之后不会变：
    // GLFW 不做运行中 DPI 迁移，换屏也不会回调）。绘制用它，不直接读 Config。
    int debug_overlay_scale_ = 1;

    // 是否显示左上角 debug HUD。初值来自 Config::debug_overlay（默认 false），
    // 运行时由 F3 切换。
    bool debug_overlay_visible_ = false;
    // 上一帧的墙钟时刻（glfwGetTime），用来算瞬时 fps；0 = 还没有上一帧。
    // HUD 的 fps 读数：每 0.5 秒统计一次，结果在下一个 0.5 秒内保持不变。
    // 用瞬时帧率（1/相邻两帧间隔）时数字每帧都在跳，屏幕上根本读不出来；
    // 分窗统计还顺带回答了"这半秒到底多少帧"。见 interface/windowed_stat.h。
    jpov::WindowedStat fps_stat_{0.5};

#if defined(_WIN32)
    // Init 里调了 timeBeginPeriod(1)（帧率控制要 1ms 粒度），Finalize 必须还原，
    // 否则会把整台机器的计时器精度一直钉在 1ms（费电，且影响其它进程）。
    bool timer_period_active_ = false;
#endif
#ifndef _WIN32
    // 自动拉起的 Xvfb 子进程（仅 Linux headless）；Windows 分支没有该逻辑。
    pid_t xvfb_pid_    = 0;
    bool  started_xvfb_ = false;
#endif
    bool  initialized_  = false;

    // ---- GLFW 回调（静态转发） ----
    static void OnMouseButton(GLFWwindow* window, int button, int action, int mods);
    static void OnMouseMove(GLFWwindow* window, double xpos, double ypos);
    static void OnScroll(GLFWwindow* window, double xoffset, double yoffset);
    static void OnKey(GLFWwindow* window, int key, int scancode, int action, int mods);

    void HandleMouseButton(int button, int action, double now);
    void HandleMouseMove(double xpos, double ypos);
    void HandleScroll(double yoffset);
    void HandleKey(int key, int scancode, int action, int mods);

    void CaptureInput(jpov::InputSnapshot* input /*output*/);
    void RenderCommands(const jpov::RenderCommandList& cmds /*input*/);
    double FrameInterval() const;

    static void FlushMouseButton(const MouseButtonState& btn /*input*/,
                                 int click_count /*input*/,
                                 const jpov::ClickEvent* click_detail /*input*/,
                                 jpov::MouseState* out /*output*/,
                                 jpov::ClickEvent* out_clicks /*output*/);
    void FlushKeyboard(jpov::InputSnapshot* input /*output*/);

    static constexpr double kClickDelta = 0.3;
};

#endif  // JPOV_JPOV_H_
