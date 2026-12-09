// JPOV Feature Demo — 即时模式 UI（jpov::Ui）
//
// 这个 demo 回答的问题是：**一个调试面板该怎么搭？** 它把 Ui 的常用控件摆在一块面板上：
// 滑条 / 复选 / 下拉 / 文本输入 / 按钮 / 状态行，外带两个「电机」子面板
// （同一组控件复用两次 —— 这就是即时模式 UI 最常用的写法）。
//
// 两个教学点：
//   ① **最小面板 vs 完整调试台**：80% 的用户只需要 5 个控件。按面板上的按钮切换两种布局，
//      对照「够用」和「全都要」的差别。
//   ② **布局是你自己的事**：Ui 不做自动布局，每个控件都要给 UiRect。
//      窗口拉伸时重算面板宽/列布局 —— 本 demo 的做法就是标准答案。
//
// 交互：右键拖拽 = 转视角，滚轮 = 缩放，Tab = 面板，F3 = JPOV 调试面板（默认开）；
//       M = 切换最小/完整布局。
//
// 构建：tools/jpov/release_demos/sp_ui/build_demo.sh

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// ── demo 自带外壳（命令行 / 字体 / 相机 / 面板骨架）──────────────────────────
// 这不是 JPOV 公共 API，也不是给别的 demo 复用的「kit」：这段代码只属于本 demo，
// 直接在本 .cc 里就地定义。demo 之间唯一共享的是 JPOV 发布包本身（公共头 + libjpov.a）。
// 外壳代码不是教学内容；要读的是下面标了 `★ 本 demo 的核心就这 N 行` 的那一段。
// 依赖：jpov/jpov.h + jpov/interface/ui.h（都来自 JPOV 发布包）。

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>

#include <fcntl.h>
#include <io.h>

// Win32 的 DrawText 是宏（→ DrawTextA），会把 JPOV::RenderCommandList::DrawText
// 的调用改写掉（链接期报 undefined reference to DrawTextA）。这里撤掉它。
#ifdef DrawText
#undef DrawText
#endif
#else
#include <unistd.h>
#endif

// 顺序重要：jpov.h 会撤掉 windows.h 的 near/far 宏，而 ui.h 会间接带进
// interface/camera.h（里面有 near/far 字段）—— 必须先 jpov.h 再 ui.h。
#include "jpov/jpov.h"
#include "jpov/interface/ui.h"

namespace demo_shell {

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kDeg2Rad = kPi / 180.0f;

enum class Lang { kZh, kEn };

// ── 命令行：本 demo 自带的一组开关（不跨 demo 共享）────────────────────────
//   <demo>_demo                          交互窗口
//   <demo>_demo --capture out.png        headless 单帧（默认状态，无面板）
//   <demo>_demo --ui-capture out.png     headless 单帧，保留面板（验 UI 布局）
//   <demo>_demo --collapsed              配合 --ui-capture：面板起始折叠
//   <demo>_demo --size 900x600           窗口/截图尺寸
//   <demo>_demo --lang en                启动语言
//   <demo>_demo --smoke out.png          可见窗口 + 单帧（定位窗口/GL 问题）
//   <demo>_demo --diag                   headless 单帧 + 打印 GPU 信息
//   <demo>_demo --selfcheck              确定性自检（stdout JSON，失败非零退出）
//   <demo>_demo --console                Windows：挂控制台看 printf
//   <demo>_demo --no-panel               强制不画面板（出干净图）
struct Cli {
    const char* capture_png = nullptr;
    bool ui_capture = false;
    bool collapsed = false;
    bool smoke = false;
    bool diag = false;
    bool selfcheck = false;
    bool panel_off = false;
    bool bench = false;
    int width = 1280;
    int height = 720;
    Lang lang = Lang::kZh;

    bool headless() const { return capture_png != nullptr && !smoke; }
};

// 返回 false = 参数错误或 --help（usage 已打印）。
inline bool ParseCli(int argc, char** argv, Cli* out, const char* usage) {
    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
#if defined(_WIN32)
        if (std::strcmp(arg, "--console") == 0) {
            if (GetConsoleWindow() == nullptr && AllocConsole() == 0) {
                continue;
            }
            FILE* file = nullptr;
            freopen_s(&file, "CONOUT$", "w", stdout);
            freopen_s(&file, "CONOUT$", "w", stderr);
            SetConsoleOutputCP(CP_UTF8);
            continue;
        }
#endif
        auto next = [&](const char** value) {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "%s 缺少参数\n", arg);
                return false;
            }
            *value = argv[++i];
            return true;
        };
        const char* value = nullptr;
        if (std::strcmp(arg, "--capture") == 0) {
            if (!next(&value)) return false;
            out->capture_png = value;
        } else if (std::strcmp(arg, "--ui-capture") == 0) {
            if (!next(&value)) return false;
            out->capture_png = value;
            out->ui_capture = true;
        } else if (std::strcmp(arg, "--collapsed") == 0) {
            out->collapsed = true;
        } else if (std::strcmp(arg, "--smoke") == 0) {
            if (!next(&value)) return false;
            out->capture_png = value;
            out->smoke = true;
        } else if (std::strcmp(arg, "--diag") == 0) {
            out->diag = true;
            out->capture_png = "jpov_diag.png";
        } else if (std::strcmp(arg, "--selfcheck") == 0) {
            out->selfcheck = true;
            out->capture_png = "jpov_selfcheck.png";
        } else if (std::strcmp(arg, "--bench") == 0) {
            out->bench = true;
        } else if (std::strcmp(arg, "--no-panel") == 0) {
            out->panel_off = true;
        } else if (std::strcmp(arg, "--lang") == 0) {
            if (!next(&value)) return false;
            if (std::strcmp(value, "zh") == 0) {
                out->lang = Lang::kZh;
            } else if (std::strcmp(value, "en") == 0) {
                out->lang = Lang::kEn;
            } else {
                std::fprintf(stderr, "非法 --lang: %s（zh / en）\n", value);
                return false;
            }
        } else if (std::strcmp(arg, "--size") == 0) {
            if (!next(&value)) return false;
            if (std::sscanf(value, "%dx%d", &out->width, &out->height) != 2 ||
                out->width <= 0 || out->height <= 0) {
                std::fprintf(stderr, "非法 --size: %s（示例 900x600）\n", value);
                return false;
            }
        } else if (std::strcmp(arg, "-h") == 0 ||
                   std::strcmp(arg, "--help") == 0) {
            std::printf("%s", usage);
            return false;
        } else {
            std::fprintf(stderr, "未知参数: %s\n", arg);
            std::printf("%s", usage);
            return false;
        }
    }
    return true;
}

// ── 资源查找：只按 exe 同级目录找（双击启动时 CWD 不保证是 exe 目录）──
inline std::string ExeDir() {
#if defined(_WIN32)
    char exe_path[MAX_PATH] = {0};
    if (GetModuleFileNameA(nullptr, exe_path, MAX_PATH) <= 0) {
        return std::string();
    }
    const std::string exe(exe_path);
    const size_t slash = exe.find_last_of("\\/");
    return slash == std::string::npos ? std::string() : exe.substr(0, slash + 1);
#else
    char buffer[4096] = {0};
    const ssize_t n = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (n <= 0) {
        return std::string();
    }
    const std::string exe(buffer, static_cast<size_t>(n));
    const size_t slash = exe.find_last_of('/');
    return slash == std::string::npos ? std::string() : exe.substr(0, slash + 1);
#endif
}

inline bool FileExists(const std::string& path) {
    FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    std::fclose(file);
    return true;
}

// 返回空串 = 不存在（调用方据此决定优雅降级还是报错）。
inline std::string FindAsset(const char* relative) {
    const std::string dir = ExeDir();
    if (dir.empty()) {
        return std::string();
    }
    const std::string candidate = dir + relative;
    return FileExists(candidate) ? candidate : std::string();
}

// 字体是 UI 的硬依赖：缺 CJK 时面板整体关掉（而不是画出方块字）。
// 返回 false = 只有 DejaVu / 什么都没有。
inline bool RegisterFonts(JPOV::Config* cfg) {
    // 优先用 demo 子集（6.4 MB，覆盖 GB2312 + 全部 CJK BMP），旧包回退完整 TTC。
    std::string cjk = FindAsset("fonts/NotoSansCJK-Regular.otf");
    if (cjk.empty()) {
        cjk = FindAsset("fonts/NotoSansCJK-Regular.ttc");
    }
    const std::string latin = FindAsset("fonts/DejaVuSans.ttf");
    // Config::FontEntry 只存 const char*，路径必须活到 Init 之后 ⇒ 静态存储。
    static std::string cjk_path;
    static std::string latin_path;
    cjk_path = cjk;
    latin_path = latin;
    if (!cjk_path.empty()) {
        cfg->fonts.push_back({cjk_path.c_str(), 0, "ui"});
    } else if (!latin_path.empty()) {
        cfg->fonts.push_back({latin_path.c_str(), 0, "ui"});
    }
    if (!latin_path.empty()) {
        cfg->fonts.push_back({latin_path.c_str(), 0, "latin"});
    }
    return !cjk.empty();
}

inline void PrintGpu(const JPOV& app) {
    const jpov::GpuInfo& gpu = app.debug().gpu;
    std::printf("GPU   renderer=%s\n", gpu.renderer.c_str());
    std::printf("      vendor=%s\n", gpu.vendor.c_str());
    std::printf("      version=%s\n", gpu.version.c_str());
    std::printf("      glsl=%s\n", gpu.glsl_version.c_str());
    std::printf("      max_fs_tex_units=%d max_texture_size=%d\n",
                gpu.max_texture_image_units, gpu.max_texture_size);
    std::fflush(stdout);
}

// ── 相机：绕目标点的 y-up 球面角（所有 demo 同一套手感）──
struct OrbitCamera {
    float phi = 0.30f;    // 仰角（弧度，>0 = 相机高于目标、俯视）
    float theta = 0.60f;  // 方位角（弧度）
    float radius = 9.0f;  // 距离（米）
    float fov = 45.0f;    // 垂直视野（度）：release demo 约定 35–50°

    jpov::Vec3f target = {0.0f, 1.0f, 0.0f};

    jpov::Vec3f Position() const {
        const float cp = std::cos(phi);
        return {target.x() + radius * cp * std::sin(theta),
                target.y() + radius * std::sin(phi),
                target.z() + radius * cp * std::cos(theta)};
    }

    void ApplyInput(const jpov::InputSnapshot& input,
                    const jpov::WindowInfo& winfo, float min_radius,
                    float max_radius) {
        if (winfo.width <= 0.0f || winfo.height <= 0.0f) {
            return;
        }
        if (input.right.IsDrag()) {
            theta += input.mouse_dx * (2.0f * kPi / winfo.width);
            phi -= input.mouse_dy * (kPi / winfo.height);
            phi = std::clamp(phi, -1.45f, 1.45f);
        }
        if (input.scroll_delta != 0.0f) {
            radius *= std::pow(std::sqrt(2.0f), -input.scroll_delta);
            radius = std::clamp(radius, min_radius, max_radius);
        }
    }
};

// ── 面板骨架 ────────────────────────────────────────────────────────────────
// 面板底板主题：默认是三层黑底；给了材质就是 sp_ui 那种「流水板材」外观
// （Plate2D：圆角 + 边框剖面 + 材质翻书/平铺，一次 draw call）。
struct PanelPlateTheme {
    bool enabled = false;
    uint32_t texture = 0;
    int tiles_x = 1;
    int tiles_y = 1;
    float fps = 0.0f;
    float tiling_x = 1.0f;
    float tiling_y = 1.0f;
    jpov::Color body_tint = {0.10f, 0.12f, 0.17f, 0.95f};
    jpov::Color title_tint = {0.05f, 0.06f, 0.09f, 0.97f};
    jpov::Color border_color = {0.72f, 0.76f, 0.86f, 1.0f};
    float border_width = 9.0f;
    float radius = 18.0f;
};

// 按钮皮肤：与 sp_ui 的 SpButtonSkin（kFlipbook 整键皮）同一套语义。
// 整块按钮 = 一张 4×4 翻书材质；hover / pressed 不换图，只按「延迟渐变」换 tint。
struct PanelButtonSkin {
    bool enabled = false;
    uint32_t texture = 0;
    int tiles_x = 4;
    int tiles_y = 4;
    float fps = 10.0f;
    float radius = 6.0f;
    // normal → hover 的 tint 渐变时长（秒）；反向同长。0 = 立即切换。
    float normal_to_hover_delay = 0.35f;
    jpov::Color normal_tint = {0.62f, 0.63f, 0.65f, 1.0f};
    jpov::Color hover_tint = {1.06f, 1.00f, 0.90f, 1.0f};
    jpov::Color pressed_tint = {0.30f, 0.31f, 0.34f, 1.0f};
};

class Panel {
public:
    void SetPlateTheme(const PanelPlateTheme& theme) { plate_theme_ = theme; }
    void SetButtonSkin(const PanelButtonSkin& skin) { button_skin_ = skin; }

    void Setup(JPOV* app, bool available) {
        app_ = app;
        available_ = available;
        visible_ = available;
        if (available_) {
            ui_.SetTextMeasure(&Panel::MeasureThunk, this);
        }
    }

    bool available() const { return available_; }
    bool visible() const { return available_ && visible_; }
    void set_visible(bool visible) { visible_ = available_ && visible; }
    bool collapsed() const { return collapsed_; }
    void set_collapsed(bool collapsed) { collapsed_ = collapsed; }
    Lang lang() const { return lang_; }
    void set_lang(Lang lang) { lang_ = lang; }
    const char* Tr(const char* zh, const char* en) const {
        return lang_ == Lang::kZh ? zh : en;
    }
    jpov::Ui& ui() { return ui_; }

    // 画外壳 + 计算布局。返回 true = 面板展开（调用方可以往行里放控件）。
    // content_rows = 内容网格行数（不含标题条）；每行可放 1–2 列。
    bool Begin(const jpov::InputSnapshot& input, const jpov::WindowInfo& winfo,
               const char* title_zh, const char* title_en, int content_rows,
               float max_width = 940.0f) {
        expanded_ = false;
        if (!visible_) {
            return false;
        }
        if (winfo.width < 320.0f || winfo.height < 220.0f) {
            return false;
        }
        constexpr float kMargin = 16.0f;
        constexpr float kTitleH = 30.0f;
        const float panel_w = std::min(max_width, winfo.width - 2.0f * kMargin);

        compact_ = (winfo.height < 460.0f);
        row_h_ = compact_ ? 23.0f : 27.0f;
        row_gap_ = compact_ ? 4.0f : 6.0f;
        pad_ = compact_ ? 10.0f : 14.0f;
        const float expanded_h =
            pad_ * 2.0f + kTitleH + 8.0f +
            static_cast<float>(content_rows) * row_h_ +
            static_cast<float>(std::max(0, content_rows - 1)) * row_gap_;
        const float panel_h = collapsed_ ? kTitleH : expanded_h;
        const float x = (winfo.width - panel_w) * 0.5f;
        float y = winfo.height - panel_h - kMargin;
        if (y < kMargin) {
            y = kMargin;
        }
        panel_x_ = x;
        panel_y_ = y;
        panel_w_ = panel_w;
        title_h_ = kTitleH;

        jpov::RenderCommandList* unused = nullptr;
        (void)unused;
        chrome_ = {};
        plates_ = {};
        if (plate_theme_.enabled) {
            // sp_ui 主题：一块圆角板材（材质翻书/平铺）+ 银边剖面 + 投影。
            // Plate2D 的 radius 受「短边一半」约束（非法值会直接 CHECK 崩溃）。
            // 折叠后底板高度只有标题条那么高，主题半径 18 会超过 15 —— 按每块板
            // 自己的尺寸夹一次，展开/折叠/窗口缩放都不会踩线。
            const auto plate_radius = [&](float w, float h) {
                return std::min(plate_theme_.radius, 0.5f * std::min(w, h));
            };
            const float t = static_cast<float>(app_->GetJPOVTime().elapsed_seconds);
            jpov::Plate2DCommand shadow;
            shadow.pos = {x + 4.0f, y + 5.0f};
            shadow.size = {panel_w, panel_h};
            shadow.radius = plate_radius(panel_w, panel_h);
            shadow.fill_color = {0.0f, 0.0f, 0.0f, 0.42f};
            plates_.push_back(shadow);

            jpov::Plate2DCommand body;
            body.pos = {x, y};
            body.size = {panel_w, panel_h};
            body.radius = plate_radius(panel_w, panel_h);
            body.fill.texture_id = plate_theme_.texture;
            body.fill.tiling = {plate_theme_.tiling_x, plate_theme_.tiling_y};
            body.fill.flipbook = {plate_theme_.tiles_x, plate_theme_.tiles_y,
                                  plate_theme_.fps};
            body.fill_color = plate_theme_.body_tint;
            body.border_width = plate_theme_.border_width;
            body.border_bump = 1.0f;
            body.border_fade = 3.0f;
            body.border_color = plate_theme_.border_color;
            body.time_seconds = t;
            plates_.push_back(body);

            // 标题条：同材质、更暗的 tint（保证白字可读）。
            jpov::Plate2DCommand title;
            title.pos = {x, y};
            title.size = {panel_w, kTitleH + 6.0f};
            title.radius = plate_radius(panel_w, kTitleH + 6.0f) * 0.6f;
            title.fill.texture_id = plate_theme_.texture;
            title.fill.tiling = {plate_theme_.tiling_x, plate_theme_.tiling_y};
            title.fill.flipbook = {plate_theme_.tiles_x, plate_theme_.tiles_y,
                                   plate_theme_.fps};
            title.fill_color = plate_theme_.title_tint;
            title.time_seconds = t;
            plates_.push_back(title);
            PushChrome({x, y + kTitleH - 1.0f}, {panel_w, 1.0f},
                       {0.55f, 0.60f, 0.70f, 0.55f});
        } else {
            // 三层黑底（外框 / 底板 / 标题条 + 分隔线）。
            PushChrome({x - 1.0f, y - 1.0f}, {panel_w + 2.0f, panel_h + 2.0f},
                       {0.26f, 0.26f, 0.28f, 1.0f});
            PushChrome({x, y}, {panel_w, panel_h}, {0.015f, 0.015f, 0.018f, 0.96f});
            PushChrome({x, y}, {panel_w, kTitleH}, {0.075f, 0.075f, 0.085f, 1.0f});
            PushChrome({x, y + kTitleH - 1.0f}, {panel_w, 1.0f},
                       {0.22f, 0.22f, 0.25f, 1.0f});
        }

        jpov::UiTheme theme = jpov::UiTheme::Default(16.0f);
        theme.font_alias = "ui";
        // sp_ui 的配色：深蓝灰底 + 银边 + 暖铜强调（不再是默认的扁平蓝）。
        theme.background = {0.055f, 0.070f, 0.095f, 0.96f};
        theme.foreground = {0.90f, 0.92f, 0.96f, 1.0f};
        theme.accent = {0.93f, 0.72f, 0.42f, 1.0f};
        theme.selected = {0.30f, 0.24f, 0.16f, 1.0f};
        theme.hover = {0.14f, 0.17f, 0.22f, 1.0f};
        theme.border = {0.62f, 0.67f, 0.76f, 0.95f};
        theme.corner_radius_px = 8.0f;
        theme.border_width_px = 1.5f;
        const float dt_seconds =
            static_cast<float>(app_->GetJPOVTime().dt_seconds);
        const float dt_ms = dt_seconds * 1000.0f;
        input_ = &input;
        dt_seconds_ = dt_seconds;
        elapsed_seconds_ = static_cast<float>(app_->GetJPOVTime().elapsed_seconds);
        ++frame_;
        ui_.Begin(input, theme, winfo.width, winfo.height, dt_ms);

        // 标题条：标题 + [中文]/[EN] + 收起/展开。
        const float btn_h = kTitleH - 8.0f;
        const float btn_y = y + 4.0f;
        const float collapse_w = 74.0f;
        const float lang_w = 58.0f;
        constexpr float kInnerGap = 8.0f;
        const float collapse_x = x + panel_w - pad_ - collapse_w;
        const float en_x = collapse_x - kInnerGap - lang_w;
        const float zh_x = en_x - 4.0f - lang_w;
        const float title_max_w = std::max(60.0f, zh_x - (x + pad_) - 8.0f);
        const char* title = Tr(title_zh, title_en);
        const float title_w =
            std::min(MeasureTextWidth(title, 16.0f), title_max_w);
        if (title_w > 0.0f) {
            ui_.Text(title, {{x + pad_, btn_y}, {title_w, btn_h}}, false, false);
        }
        if (ButtonRect((lang_ == Lang::kZh) ? "[中文]" : "中文",
                       {{zh_x, btn_y}, {lang_w, btn_h}})) {
            lang_ = Lang::kZh;
        }
        if (ButtonRect((lang_ == Lang::kEn) ? "[EN]" : "EN",
                       {{en_x, btn_y}, {lang_w, btn_h}})) {
            lang_ = Lang::kEn;
        }
        if (ButtonRect(collapsed_ ? Tr("展开", "Show") : Tr("收起", "Hide"),
                       {{collapse_x, btn_y}, {collapse_w, btn_h}})) {
            collapsed_ = !collapsed_;
        }

        if (collapsed_) {
            return false;
        }
        expanded_ = true;
        two_columns_ = (panel_w >= 620.0f);
        with_hint_ = (panel_w >= 860.0f);
        col_gap_ = 18.0f;
        inner_x_ = x + pad_;
        inner_w_ = panel_w - pad_ * 2.0f;
        col_w_ = two_columns_ ? (inner_w_ - col_gap_) * 0.5f : inner_w_;
        if (with_hint_) {
            label_w_ = col_w_ * 0.32f;
            hint_w_ = col_w_ * 0.27f;
            slider_w_ = col_w_ - label_w_ - hint_w_ - 2.0f * kInnerGap;
        } else {
            label_w_ = col_w_ * 0.40f;
            hint_w_ = 0.0f;
            slider_w_ = col_w_ - label_w_ - kInnerGap;
        }
        inner_gap_ = kInnerGap;
        rows_y_ = y + title_h_ + 8.0f;
        return true;
    }

    // 外壳的 2D 指令要排在控件之前：Begin 里先存着，End 时统一追加。
    void End(jpov::RenderCommandList* cmds) {
        for (const auto& plate : plates_) {
            cmds->DrawPlate(plate);
        }
        for (const auto& rect : chrome_) {
            cmds->DrawRect(rect.pos, rect.size, rect.color);
        }
        ui_.Emit(cmds);
    }

    // ── 行/列布局查询 ──
    float RowY(int row) const {
        return rows_y_ + static_cast<float>(row) * (row_h_ + row_gap_);
    }
    float ColX(int col) const {
        return inner_x_ + (col == 0 ? 0.0f : col_w_ + col_gap_);
    }
    float ColW() const { return col_w_; }
    float RowH() const { return row_h_; }
    float InnerX() const { return inner_x_; }
    float InnerW() const { return inner_w_; }
    jpov::UiRect Cell(int row, int col) const {
        return {{ColX(col), RowY(row)}, {col_w_, row_h_}};
    }

    void Label(const std::string& text, float px, float py, float max_w) {
        const float width = std::min(MeasureTextWidth(text.c_str(), 16.0f), max_w);
        if (width > 0.0f) {
            ui_.Text(text.c_str(), {{px, py}, {width, row_h_}}, false, false);
        }
    }

    // 一行滑条：标签带数值 + 轨道 + 右侧短注释。label 传空给 SliderFloat
    //（它默认把 "label: value" 画在轨道正中，会被句柄压住）。
    void Slider(int row, int col, const char* zh, const char* en, float* value,
                float min_v, float max_v, int decimals, const char* zh_hint,
                const char* en_hint) {
        const float px = ColX(col);
        const float py = RowY(row);
        char text[128];
        std::snprintf(text, sizeof(text), "%s: %.*f", Tr(zh, en), decimals,
                      *value);
        Label(text, px, py, label_w_);
        const float sx = px + label_w_ + inner_gap_;
        ui_.SliderFloat("", value, {{sx, py}, {slider_w_, row_h_}}, min_v, max_v,
                        decimals);
        if (with_hint_) {
            Label(Tr(zh_hint, en_hint), sx + slider_w_ + inner_gap_, py,
                  hint_w_);
        }
    }

    bool Check(int row, int col, const char* zh, const char* en, bool* value) {
        return ui_.Checkbox(Tr(zh, en), value, Cell(row, col));
    }

    bool Button(int row, int col, const char* zh, const char* en) {
        return ButtonRect(Tr(zh, en), Cell(row, col));
    }

    // 自绘按钮：Plate2D 整键皮 + ui_.Text 居中文字。
    // hover / pressed 只改 tint；normal → hover 用跨帧 ratio + delay 做延迟渐变
    //（与 tools/jpov/sp_ui 的 SpButtonSkin 同一行为）。
    bool ButtonRect(const char* label, const jpov::UiRect& box) {
        if (!button_skin_.enabled || button_skin_.texture == 0) {
            return ui_.Button(label, box);
        }
        const bool mouse_in = input_ != nullptr &&
                              input_->mouse_x >= box.pos.x() &&
                              input_->mouse_x <= box.pos.x() + box.size.x() &&
                              input_->mouse_y >= box.pos.y() &&
                              input_->mouse_y <= box.pos.y() + box.size.y();
        const bool pressed =
            mouse_in && input_ != nullptr &&
            (input_->left.IsHold() || input_->left.IsDrag());
        const float ratio = AdvanceHover(box, mouse_in && !pressed);

        jpov::Color tint = pressed ? button_skin_.pressed_tint
                                   : LerpColor(button_skin_.normal_tint,
                                               button_skin_.hover_tint, ratio);
        jpov::Plate2DCommand plate;
        plate.pos = box.pos;
        plate.size = box.size;
        // Plate2D 的半径受短边一半约束：按钮只有 22px 高，先夹一次。
        plate.radius = std::min(button_skin_.radius,
                                0.5f * std::min(box.size.x(), box.size.y()));
        plate.fill.texture_id = button_skin_.texture;
        plate.fill.tiling = {1.0f, 1.0f};
        plate.fill.flipbook = {button_skin_.tiles_x, button_skin_.tiles_y,
                               button_skin_.fps};
        plate.fill_color = tint;
        plate.border_width = 0.0f;  // 整键皮自己画好了倒角/高光
        plate.time_seconds = elapsed_seconds_;
        plates_.push_back(plate);

        ui_.Text(label, box);  // 文本居中，不画 Ui 自己的按钮底
        return mouse_in && input_ != nullptr && input_->left.IsClick();
    }

    bool Combo(int row, int col, const char* zh, const char* en, int* selected,
               const std::vector<const char*>& items) {
        return ui_.Combo(Tr(zh, en), selected, items, Cell(row, col));
    }

    void TextRow(int row, int col, const char* zh, const char* en) {
        const jpov::UiRect cell = Cell(row, col);
        Label(Tr(zh, en), cell.pos.x(), cell.pos.y(), cell.size.x());
    }

    float MeasureTextWidth(const char* text, float font_size) const {
        return app_ ? app_->MeasureTextWidth("ui", text ? text : "", font_size)
                    : 0.0f;
    }

    static jpov::Color LerpColor(const jpov::Color& a, const jpov::Color& b,
                                 float t) {
        return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
                a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
    }

    // 按按钮 box 识别跨帧 hover 轨道（同 sp_ui：同 box 视为同一颗按钮）。
    float AdvanceHover(const jpov::UiRect& box, bool hovering) {
        HoverTrack* track = nullptr;
        for (HoverTrack& t : hover_tracks_) {
            if (t.x == box.pos.x() && t.y == box.pos.y() &&
                t.w == box.size.x() && t.h == box.size.y()) {
                track = &t;
                break;
            }
        }
        if (track == nullptr) {
            hover_tracks_.push_back(
                {box.pos.x(), box.pos.y(), box.size.x(), box.size.y(), 0.0f, 0});
            track = &hover_tracks_.back();
        }
        const float delay = button_skin_.normal_to_hover_delay;
        if (dt_seconds_ <= 0.0f || delay <= 0.0f) {
            track->ratio = hovering ? 1.0f : 0.0f;
        } else {
            const float step = dt_seconds_ / delay;
            track->ratio += hovering ? step : -step;
            track->ratio = std::clamp(track->ratio, 0.0f, 1.0f);
        }
        track->last_frame = frame_;
        const float ratio = track->ratio;
        hover_tracks_.erase(
            std::remove_if(hover_tracks_.begin(), hover_tracks_.end(),
                           [this](const HoverTrack& t) {
                               return t.last_frame + 2 < frame_;
                           }),
            hover_tracks_.end());
        return ratio;
    }

private:
    struct ChromeRect {
        jpov::Vec2f pos;
        jpov::Vec2f size;
        jpov::Color color;
    };

    void PushChrome(jpov::Vec2f pos, jpov::Vec2f size, jpov::Color color) {
        chrome_.push_back({pos, size, color});
    }

    static float MeasureThunk(const char* text, float font_size,
                              const char* font_alias, void* userdata) {
        Panel* self = static_cast<Panel*>(userdata);
        (void)font_alias;
        return self->MeasureTextWidth(text, font_size);
    }

    JPOV* app_ = nullptr;
    jpov::Ui ui_;
    bool available_ = false;
    bool visible_ = false;
    bool collapsed_ = false;
    bool expanded_ = false;
    bool compact_ = false;
    bool two_columns_ = false;
    bool with_hint_ = false;
    Lang lang_ = Lang::kZh;
    float panel_x_ = 0.0f;
    float panel_y_ = 0.0f;
    float panel_w_ = 0.0f;
    float title_h_ = 0.0f;
    float pad_ = 14.0f;
    float row_h_ = 27.0f;
    float row_gap_ = 6.0f;
    float inner_x_ = 0.0f;
    float inner_w_ = 0.0f;
    float col_w_ = 0.0f;
    float col_gap_ = 18.0f;
    float label_w_ = 0.0f;
    float hint_w_ = 0.0f;
    float slider_w_ = 0.0f;
    float inner_gap_ = 8.0f;
    float rows_y_ = 0.0f;
    std::vector<ChromeRect> chrome_;
    std::vector<jpov::Plate2DCommand> plates_;
    PanelPlateTheme plate_theme_;
    PanelButtonSkin button_skin_;
    struct HoverTrack {
        float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
        float ratio = 0.0f;
        int last_frame = 0;
    };
    std::vector<HoverTrack> hover_tracks_;
    const jpov::InputSnapshot* input_ = nullptr;
    float dt_seconds_ = 0.0f;
    float elapsed_seconds_ = 0.0f;
    int frame_ = 0;
};

// ── 场景小工具（所有 demo 共用同一套「中性灰 + 一个强调色」美术约定）──
inline jpov::PBRMaterial GrayMaterial(float value, float metallic,
                                      float roughness) {
    return jpov::PBRMaterial::SolidColorMR({value, value, value, 1.0f}, metallic,
                                           roughness);
}

inline jpov::MeshData GroundQuad(float half) {
    jpov::MeshData mesh;
    mesh.flags = static_cast<jpov::MeshVertexFlags>(
        static_cast<uint8_t>(jpov::MeshVertexFlags::kPosition) |
        static_cast<uint8_t>(jpov::MeshVertexFlags::kNormal));
    mesh.positions = {{-half, 0.0f, half},  {half, 0.0f, half},
                      {half, 0.0f, -half},  {-half, 0.0f, -half}};
    mesh.normals = {{0.0f, 1.0f, 0.0f},
                    {0.0f, 1.0f, 0.0f},
                    {0.0f, 1.0f, 0.0f},
                    {0.0f, 1.0f, 0.0f}};
    mesh.indices = {0, 1, 2, 0, 2, 3};
    mesh.Validate();
    return mesh;
}

inline jpov::Vec3f DirFromAngles(float elev_deg, float azim_deg) {
    const float elev = elev_deg * kDeg2Rad;
    const float azim = azim_deg * kDeg2Rad;
    const float ce = std::cos(elev);
    return {ce * std::sin(azim), std::sin(elev), ce * std::cos(azim)};
}

// 统一光照：天光 + 平行光（太阳）+ 环境光 + 可选环境镜面。
// 本 demo 自带；同款入口保证各 demo 的归档图看起来是一套产品。
inline void ApplyDefaultSky(jpov::RenderCommandList* cmds, float elev_deg,
                            float azim_deg, float turbidity, float intensity,
                            float env_scale) {
    jpov::SkyParams params;
    params.turbidity = turbidity;
    params.sun_dir = DirFromAngles(elev_deg, azim_deg);
    params.moon_dir = {-params.sun_dir.x(), -params.sun_dir.y(),
                       -params.sun_dir.z()};
    params.intensity = intensity;
    const jpov::SkyCommand sky = jpov::CreateSkyCommand(params);
    cmds->sky = sky;
    cmds->sun = jpov::DirectionalLight{
        /*direction=*/{-params.sun_dir.x(), -params.sun_dir.y(),
                       -params.sun_dir.z()},
        /*color=*/sky.SunDirectionalColor(),
        /*intensity=*/sky.SunDirectionalIntensity(),
    };
    cmds->ambient = jpov::AmbientLight{
        .color = sky.AmbientColor(),
        .intensity = sky.AmbientIntensity(),
    };
    if (env_scale > 0.0f) {
        cmds->env_specular = jpov::EnvSpecular{env_scale};
    }
}

// 单帧截图 / 交互循环（各 demo 的 main 尾部统一走这里）。
template <typename App>
int RunApp(App& app, const Cli& cli) {
    if (cli.diag) {
        PrintGpu(app);
    }
    const jpov::WindowInfo winfo{static_cast<float>(cli.width),
                                 static_cast<float>(cli.height)};
    if (cli.bench) {
        // 连跑 6 帧取最后一帧的总墙钟耗时（前几帧含 shader 编译/首帧分配，不具代表性）。
        jpov::FrameTime time = JPOV::DefaultZeroFrameTime();
        for (int i = 0; i < 6; ++i) {
            time.frame_index = i;
            app.RunOnce(time, jpov::InputSnapshot{}, winfo, "jpov_bench.png");
        }
        std::printf("bench frame_total_ms=%.1f size=%dx%d\n",
                    app.debug().timing.total_ms, cli.width, cli.height);
        std::fflush(stdout);
        return 0;
    }
    if (cli.capture_png != nullptr) {
        jpov::FrameTime time = JPOV::DefaultZeroFrameTime();
        app.RunOnce(time, jpov::InputSnapshot{}, winfo, cli.capture_png);
        std::printf("截图已写出: %s\n", cli.capture_png);
        std::fflush(stdout);
    } else {
        app.Run();
    }
    return 0;
}

// 自检输出：`{"ok":true,"checks":{...},"stats":{...}}`，失败时进程非零退出。
class SelfCheck {
public:
    explicit SelfCheck(const char* demo) : demo_(demo) {}

    void Check(const char* name, bool ok, const std::string& detail = "") {
        ok_ = ok_ && ok;
        std::printf("  \"%s\": %s%s%s%s", name, ok ? "true" : "false",
                    detail.empty() ? "" : ", \"detail\": \"",
                    detail.c_str(), detail.empty() ? "" : "\"");
        // 逗号由调用方补：这里只在同一次输出里成对打印，简单起见统一加尾逗号。
        std::printf(",\n");
    }

    void Stat(const char* name, double value) {
        std::printf("  \"%s\": %.3f,\n", name, value);
    }

    int Finish() {
        std::printf("{\"demo\": \"%s\", \"ok\": %s}\n", demo_,
                    ok_ ? "true" : "false");
        std::fflush(stdout);
        return ok_ ? 0 : 1;
    }

    // 渲染产物存在且非空 —— 只证明「画出来了」，不判像素对错（那是 gold 图的事）。
    void CheckRendered(const char* png) {
        const std::string dir = ExeDir();
        FILE* file = std::fopen(png, "rb");
        long size = 0;
        if (file != nullptr) {
            std::fseek(file, 0, SEEK_END);
            size = std::ftell(file);
            std::fclose(file);
        }
        Check("rendered", file != nullptr && size > 1024,
              std::string(png) + " " + std::to_string(size) + " bytes");
    }

private:
    const char* demo_;
    bool ok_ = true;
};

}  // namespace demo_shell

#include "jpov/jpov.h"

namespace {

using demo_shell::Lang;

struct MotorState {
    float speed = 40.0f;   // [0, 100] %
    bool inverted = false;
};

struct State {
    float spin = 0.8f;        // 弧度/秒
    float metallic = 0.35f;   // [0,1]
    bool auto_rotate = true;
    int preset = 1;           // 0 哑光 / 1 半光 / 2 镜面
    char name[64] = "cube";
    bool minimal = false;
    MotorState motor_a;
    MotorState motor_b;
    int last_action = 0;  // 0 就绪 / 1 记录了名字 / 2 电机超速
};

class UiDemo : public JPOV {
public:
    using JPOV::JPOV;

    void Setup(bool panel_available) {
        cube_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.6f, 0.6f, 0.6f));
        platform_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(1.6f, 0.12f, 1.6f));
        ground_mesh_ = RegisterMesh(demo_shell::GroundQuad(40.0f));
        platform_material_ = demo_shell::GrayMaterial(0.34f, 0.0f, 0.85f);
        ground_material_ = demo_shell::GrayMaterial(0.26f, 0.0f, 0.95f);
        // sp_ui 主题：面板底板就是一块「流水板材」（4×4 波形翻书 + 银边剖面）。
        const std::string wave =
            demo_shell::FindAsset("assets/plate_wave_ripple_4x4.png");
        jpov::TextureOptions opts;
        opts.repeat = true;
        wave_tex_ = wave.empty() ? 0 : RegisterTexture(wave, opts);
        // 按钮整键皮（4×4 扫光翻书，无烘字）：与 sp_ui 的 baked button 同一张。
        const std::string button =
            demo_shell::FindAsset("assets/button_steel_4x4.png");
        button_tex_ = button.empty() ? 0 : RegisterTexture(button);

        panel_.Setup(this, panel_available);
        if (wave_tex_ != 0) {
            demo_shell::PanelPlateTheme theme;
            theme.enabled = true;
            theme.texture = wave_tex_;
            theme.tiles_x = 4;
            theme.tiles_y = 4;
            theme.fps = 8.0f;          // 流水速度
            theme.tiling_x = 2.0f;     // 横向平铺两次
            theme.tiling_y = 1.0f;
            theme.body_tint = {0.10f, 0.13f, 0.18f, 0.955f};
            theme.title_tint = {0.05f, 0.07f, 0.10f, 0.97f};
            theme.border_color = {0.74f, 0.78f, 0.88f, 1.0f};
            panel_.SetPlateTheme(theme);
        }
        if (button_tex_ != 0) {
            demo_shell::PanelButtonSkin skin;
            skin.enabled = true;
            skin.texture = button_tex_;
            skin.tiles_x = 4;
            skin.tiles_y = 4;
            skin.fps = 10.0f;
            skin.radius = 6.0f;
            skin.normal_to_hover_delay = 0.35f;
            // 常态压暗，hover 回到本色并偏暖，pressed 沉下去（与 sp_ui 一致）。
            skin.normal_tint = {0.62f, 0.63f, 0.65f, 1.0f};
            skin.hover_tint = {1.06f, 1.00f, 0.90f, 1.0f};
            skin.pressed_tint = {0.30f, 0.31f, 0.34f, 1.0f};
            panel_.SetButtonSkin(skin);
        }
    }

    void SetPanelVisible(bool visible) { panel_.set_visible(visible); }
    void SetPanelCollapsed(bool collapsed) { panel_.set_collapsed(collapsed); }
    void SetLanguage(Lang lang) { panel_.set_lang(lang); }
    void SetState(const State& state) { state_ = state; }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        camera_.ApplyInput(input, winfo, 3.0f, 40.0f);
        if (input.GetKey(jpov::KeyCode::Tab).IsClick()) {
            panel_.set_visible(!panel_.visible());
        }
        if (input.GetKey(jpov::KeyCode::M).IsClick()) {
            state_.minimal = !state_.minimal;
        }
        if (state_.auto_rotate) {
            angle_ += static_cast<float>(GetJPOVTime().dt_seconds) * state_.spin;
        }
        if (panel_.visible()) {
            DrawPanel(input, winfo, cmds);
        }

        cmds->camera.position = camera_.Position();
        cmds->camera.target = camera_.target;
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = camera_.fov;
        demo_shell::ApplyDefaultSky(cmds, /*elev=*/38.0f, /*azim=*/215.0f,
                                  /*turbidity=*/2.2f, /*intensity=*/1.0f,
                                  /*env_scale=*/0.55f);

        cmds->DrawObject3D(ground_mesh_, ground_material_, {0.0f, 0.0f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(platform_mesh_, platform_material_, {0.0f, 0.12f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        // 两个小方块 + 一堵矮墙：给画面一点层次和影子，不然只有一个方块太空。
        cmds->DrawObject3D(cube_mesh_, platform_material_, {-1.35f, 0.42f, 0.9f},
                           {0.0f, 1.0f, 0.0f}, {0.6f, 0.0f, 0.8f}, 0.42f);
        cmds->DrawObject3D(cube_mesh_, platform_material_, {1.4f, 0.33f, -0.8f},
                           {0.0f, 1.0f, 0.0f}, {-0.8f, 0.0f, 0.6f}, 0.30f);
        cmds->DrawObject3D(platform_mesh_, platform_material_, {0.0f, 0.75f, -3.4f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, 1.25f);
        const float roughness = (state_.preset == 0) ? 0.85f
                                : (state_.preset == 1) ? 0.35f : 0.05f;
        cube_material_ = jpov::PBRMaterial::SolidColorMR(
            {0.16f, 0.47f, 0.86f, 1.0f}, state_.metallic, roughness);
        // ★ 本 demo 的核心就这 20 行 ────────────────────────────────────────
        cmds->DrawObject3D(cube_mesh_, cube_material_, {0.0f, 0.84f, 0.0f},
                           {0.0f, 1.0f, 0.0f},
                           {std::sin(angle_), 0.0f, std::cos(angle_)});
        // ★ 核心结束（面板代码在下面，属于「怎么搭 UI」，不是渲染教学内容）
    }

private:
    // 一个「电机」子面板：同一段代码画两次（A/B），状态各一份。
    void DrawMotor(int row, MotorState* motor, const char* zh, const char* en) {
        const jpov::UiRect cell = panel_.Cell(row, 0);
        const float label_w = cell.size.x() * 0.30f;
        char text[64];
        std::snprintf(text, sizeof(text), "%s %.0f%%", panel_.Tr(zh, en), motor->speed);
        panel_.Label(text, cell.pos.x(), cell.pos.y(), label_w);
        const float sx = cell.pos.x() + label_w + 8.0f;
        panel_.ui().SliderFloat("", &motor->speed,
                                {{sx, cell.pos.y()},
                                 {cell.size.x() - label_w - 8.0f, cell.size.y()}},
                                0.0f, 100.0f, 0);
        panel_.ui().Checkbox(panel_.Tr("反转", "reverse"), &motor->inverted,
                             panel_.Cell(row, 1));
        if (motor->speed > 90.0f) {
            state_.last_action = 2;
        }
    }

    void DrawPanel(const jpov::InputSnapshot& input, const jpov::WindowInfo& winfo,
                   jpov::RenderCommandList* cmds) {
        const int rows = state_.minimal ? 3 : 6;
        if (!panel_.Begin(input, winfo, "JPOV SP-UI Demo", "JPOV SP-UI Demo", rows,
                          /*max_width=*/780.0f)) {
            panel_.End(cmds);
            return;
        }
        const std::vector<const char*> presets = {
            panel_.Tr("哑光", "matte"), panel_.Tr("半光", "satin"),
            panel_.Tr("镜面", "mirror")};

        panel_.Slider(0, 0, "自转速度", "Spin", &state_.spin, 0.0f, 3.0f, 2,
                      "弧度/秒", "rad/s");
        panel_.Check(0, 1, "自动旋转", "Auto rotate", &state_.auto_rotate);
        if (state_.minimal) {
            panel_.Combo(1, 0, "材质预设", "Preset", &state_.preset, presets);
            if (panel_.Button(1, 1, "完整面板（M）", "Full panel (M)")) {
                state_.minimal = false;
            }
            panel_.ui().InputText(panel_.Tr("名字", "Name"), state_.name,
                                  sizeof(state_.name), panel_.Cell(2, 0));
            panel_.Label(state_.last_action == 2 ? panel_.Tr("电机超速警告",
                                                             "motor overspeed")
                                                 : panel_.Tr("就绪", "ready"),
                         panel_.ColX(1), panel_.RowY(2), panel_.ColW());
        } else {
            panel_.Slider(1, 0, "金属度", "Metallic", &state_.metallic, 0.0f, 1.0f,
                          2, "0 塑料 / 1 金属", "0 plastic / 1 metal");
            panel_.Combo(1, 1, "材质预设", "Preset", &state_.preset, presets);
            // 按钮放左列：材质预设下拉在右列展开时不会盖到按钮（避免点击穿透）。
            if (panel_.Button(2, 0, "最小面板（M）", "Minimal panel (M)")) {
                state_.minimal = true;
            }
            panel_.ui().InputText(panel_.Tr("名字", "Name"), state_.name,
                                  sizeof(state_.name), panel_.Cell(2, 1));
            const char* action_text =
                (state_.last_action == 1) ? panel_.Tr("已记录名字", "name logged")
                : (state_.last_action == 2) ? panel_.Tr("电机超速警告", "motor overspeed")
                                            : panel_.Tr("就绪", "ready");
            const std::string action =
                std::string(panel_.Tr("最近操作：", "Last: ")) + action_text;
            if (panel_.Button(3, 0, "记录名字", "Log name")) {
                state_.last_action = 1;
            }
            panel_.Label(action, panel_.ColX(1), panel_.RowY(3), panel_.ColW());
            DrawMotor(4, &state_.motor_a, "电机 A", "Motor A");
            DrawMotor(5, &state_.motor_b, "电机 B", "Motor B");
        }
        panel_.End(cmds);
    }

    uint32_t wave_tex_ = 0;
    uint32_t button_tex_ = 0;
    uint32_t cube_mesh_ = 0;
    uint32_t platform_mesh_ = 0;
    uint32_t ground_mesh_ = 0;
    jpov::PBRMaterial platform_material_;
    jpov::PBRMaterial ground_material_;
    jpov::PBRMaterial cube_material_;
    demo_shell::Panel panel_;
    demo_shell::OrbitCamera camera_{0.32f, 0.52f, 6.2f, 45.0f,
                                  {0.0f, 0.7f, 0.0f}};
    State state_;
    float angle_ = 0.6f;
};

const char* kUsage =
    "用法:\n"
    "  sp_ui_demo                            交互窗口（右键拖拽 / 滚轮 / M 切布局）\n"
    "  sp_ui_demo --capture out.png          headless 单帧截图（无面板）\n"
    "  sp_ui_demo --ui-capture out.png       headless 单帧，保留面板\n"
    "  sp_ui_demo --size 900x600             窗口/截图尺寸\n"
    "  sp_ui_demo --lang en                  启动语言\n"
    "  sp_ui_demo --selfcheck                确定性自检（stdout JSON）\n";

}  // namespace

int main(int argc, char** argv) {
    demo_shell::Cli cli;
    if (!demo_shell::ParseCli(argc, argv, &cli, kUsage)) {
        const bool help = argc > 1 && (std::string(argv[1]) == "-h" ||
                                       std::string(argv[1]) == "--help");
        return help ? 0 : 2;
    }
    JPOV::Config cfg;
    cfg.title = "JPOV Demo — UI";
    cfg.width = cli.width;
    cfg.height = cli.height;
    cfg.resizable = true;
    cfg.min_width = 900;
    cfg.min_height = 600;
    const bool headless = cli.headless();
    cfg.debug_overlay = (!headless) || cli.ui_capture;
    cfg.headless = headless;
    cfg.target_fps = 60;
    cfg.debug_log = true;
    cfg.debug_log_in_headless = true;
    const bool panel_available = demo_shell::RegisterFonts(&cfg);

    UiDemo app(cfg);
    app.Init();
    app.Setup(panel_available);
    app.SetLanguage(cli.lang);
    if (headless && (!cli.ui_capture || cli.panel_off)) {
        app.SetPanelVisible(false);
    }
    app.SetPanelCollapsed(cli.collapsed);

    if (cli.selfcheck) {
        demo_shell::SelfCheck check("sp_ui");
        check.Check("panel_fonts", panel_available);
        app.SetPanelVisible(false);
        const jpov::WindowInfo winfo{static_cast<float>(cli.width),
                                     static_cast<float>(cli.height)};
        app.RunOnce(JPOV::DefaultZeroFrameTime(), jpov::InputSnapshot{}, winfo,
                    cli.capture_png);
        check.CheckRendered(cli.capture_png);
        return check.Finish();
    }
    const int rc = demo_shell::RunApp(app, cli);
    app.Finalize();
    return rc;
}
