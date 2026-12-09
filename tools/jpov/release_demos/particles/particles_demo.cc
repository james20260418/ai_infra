// JPOV Feature Demo — 广告牌粒子（DrawParticles）
//
// 这个 demo 回答的问题是：**一批已经解算好的粒子面片，怎么分成「发光」与「吸收」两类画？**
// 场景 = 黄昏篝火（火 + 火星 + 烟 + 炭床）+ 右侧一座水花喷泉。
//
// 火/烟/火星三层**直接照搬 particle viewer 的发射内核与参数**（见 viewer_particles.h：
// 与 src/particles/particle_system 同源），只保留本场景的火塘石圈基座；
// 水花用 S5 FLOW 图集（水柱核心 + 顶点水花两层）。
//
// 三个教学点：
//   ① **发光体求和、吸收体求覆盖**：火/水花走 emissive=true（不遮挡背景，叠加变亮）；
//      烟必须 emissive=false（否则变成「不遮挡背景的发光霾」）。
//   ② **朝向**：火与水花用 kView（面向相机，俯瞰不穿帮），火星用 kVelocity。
//   ③ **软深度**：soft_depth_m 让粒子贴近地面时淡出，而不是一刀切。
//
// 交互：右键拖拽 = 转视角，滚轮 = 缩放，Tab = 面板，F3 = JPOV 调试面板（默认开）；
//       1–4 = 单独看某一层（再按一次恢复全部）。
//
// 构建：tools/jpov/release_demos/particles/build_demo.sh

#include <cmath>
#include <cstdint>
#include <cstdio>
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

class Panel {
public:
    void SetPlateTheme(const PanelPlateTheme& theme) { plate_theme_ = theme; }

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
        const float dt_ms =
            static_cast<float>(app_->GetJPOVTime().dt_seconds * 1000.0);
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
        if (ui_.Button((lang_ == Lang::kZh) ? "[中文]" : "中文",
                       {{zh_x, btn_y}, {lang_w, btn_h}})) {
            lang_ = Lang::kZh;
        }
        if (ui_.Button((lang_ == Lang::kEn) ? "[EN]" : "EN",
                       {{en_x, btn_y}, {lang_w, btn_h}})) {
            lang_ = Lang::kEn;
        }
        if (ui_.Button(collapsed_ ? Tr("展开", "Show") : Tr("收起", "Hide"),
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
        return ui_.Button(Tr(zh, en), Cell(row, col));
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
#include "viewer_particles.h"

namespace {

using demo_shell::Lang;

struct State {
    bool fire = true;
    bool embers = true;
    bool smoke = true;
    bool splash = true;
    // 以下四个 = particle viewer 面板上的同名滑条，默认值也照抄 viewer。
    float fire_count = 80.0f;   // [1, 100] 火焰目标存活粒子数
    float fire_size = 0.18f;    // [0.05, 0.5] 火焰单粒子世界尺寸（米）
    float time_scale = 1.0f;    // [0.2, 2] 时间快慢（发射/上浮整体缩放）
    float soft_depth = 0.08f;   // [0.02, 1] 软深度过渡距离（米，viewer 默认 0.08）
};

constexpr float kPi = 3.14159265358979323846f;
constexpr float kGroundHalf = 60.0f;
// 火塘基座（石圈 + 柴）保留；火焰发射原点 = 基座顶面 + 0.01，与 viewer 的
// 「fuel 顶面 + 0.01」同一约定（gold 里就是 0.26）。
const jpov::Vec3f kFire = {0.0f, 0.26f, 0.0f};
const jpov::Vec3f kFountain = {2.9f, 0.10f, 0.2f};

// 确定性伪随机：同一份输入每帧/每次运行都一样（截图可复现）。
float Hash01(uint32_t seed) {
    seed ^= seed >> 16;
    seed *= 0x7feb352du;
    seed ^= seed >> 15;
    seed *= 0x846ca68bu;
    seed ^= seed >> 16;
    return static_cast<float>(seed & 0xFFFFFFu) / static_cast<float>(0x1000000);
}

struct Stop {
    float t, r, g, b, a;
};
jpov::Color Ramp(const Stop* stops, int n, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    if (t <= stops[0].t) return {stops[0].r, stops[0].g, stops[0].b, stops[0].a};
    for (int i = 1; i < n; ++i) {
        if (t <= stops[i].t) {
            const float span = std::max(stops[i].t - stops[i - 1].t, 1e-6f);
            const float f = (t - stops[i - 1].t) / span;
            return {stops[i - 1].r + (stops[i].r - stops[i - 1].r) * f,
                    stops[i - 1].g + (stops[i].g - stops[i - 1].g) * f,
                    stops[i - 1].b + (stops[i].b - stops[i - 1].b) * f,
                    stops[i - 1].a + (stops[i].a - stops[i - 1].a) * f};
        }
    }
    return {stops[n - 1].r, stops[n - 1].g, stops[n - 1].b, stops[n - 1].a};
}

enum class Kind { kFire, kEmber, kSmoke, kWaterCore, kWaterSplash };

// 一层粒子的全部差异都在这张表里 —— 下面 Emit() 是同一段代码。
struct LayerSpec {
    Kind kind;
    float count;           // 基础数量（× density）
    float life_min, life_max;
    float cycle;           // 每秒推进多少个「寿命」
    jpov::Vec3f origin;
    float radius;          // 出生点半径
    float rise_min, rise_max;
    float outward;         // 横向初速（水花外抛）
    float gravity;         // 正 = 浮力上冲，负 = 下落
    float size0, size1;    // 出生 / 死亡尺寸（米）
    float size_curve;      // 尺寸随寿命的额外增长系数（1 = 线性）
    float frame_speed;     // flipbook 每秒推进的帧数（行内）
    float wind;            // 风系数（0 = 不受风）
    bool align_view;       // true = kView，false = kVelocity
    bool stretched;
    float stretch_scale;
    bool emissive;
    bool chain;            // true = 12 帧/行的成对形变图集
    uint32_t texture;
    int tiles_x, tiles_y;
};

jpov::Color ColorFor(Kind kind, float age01) {
    switch (kind) {
        case Kind::kFire: {
            // Cinematic 温度映射（与 particle viewer 的默认调色一致）。
            // tau = 1 最热；年龄越大越冷。
            static const Stop kStops[] = {
                {0.00f, 0.10f, 0.010f, 0.000f, 1.0f},
                {0.25f, 0.70f, 0.090f, 0.010f, 1.0f},
                {0.50f, 1.20f, 0.380f, 0.040f, 1.0f},
                {0.75f, 1.55f, 0.820f, 0.180f, 1.0f},
                {1.00f, 1.80f, 1.550f, 1.150f, 1.0f},
            };
            jpov::Color c = Ramp(kStops, 5, 1.0f - age01);
            const float fade_in = std::min(1.0f, age01 / 0.05f);
            const float fade_out = 1.0f - std::max(0.0f, (age01 - 0.72f) / 0.28f);
            c.a = std::clamp(fade_in * fade_out * 0.55f, 0.0f, 1.0f);
            return c;
        }
        case Kind::kEmber: {
            static const Stop kStops[] = {
                {0.00f, 1.80f, 1.40f, 0.60f, 0.00f},
                {0.10f, 2.00f, 1.50f, 0.55f, 1.00f},
                {0.45f, 1.40f, 0.55f, 0.08f, 0.90f},
                {0.75f, 0.80f, 0.12f, 0.02f, 0.55f},
                {1.00f, 0.25f, 0.02f, 0.00f, 0.00f},
            };
            return Ramp(kStops, 5, age01);
        }
        case Kind::kSmoke: {
            // danis S5 柔边：色带照抄 particle viewer 的 MakeSmokeConfig，
            // alpha 再乘该烟类型的归一化系数 0.56（见 kSmokeTexes）。
            static const Stop kStops[] = {
                {0.00f, 0.10f, 0.10f, 0.12f, 0.10f},
                {0.15f, 0.12f, 0.12f, 0.14f, 0.38f},
                {0.60f, 0.16f, 0.16f, 0.18f, 0.26f},
                {1.00f, 0.20f, 0.20f, 0.22f, 0.00f},
            };
            jpov::Color c = Ramp(kStops, 4, age01);
            c.a *= 0.56f;
            return c;
        }
        case Kind::kWaterCore: {
            static const Stop kStops[] = {
                {0.00f, 0.50f, 0.62f, 0.80f, 0.00f},
                {0.10f, 0.72f, 0.84f, 1.02f, 0.80f},
                {0.60f, 0.65f, 0.78f, 0.98f, 0.68f},
                {1.00f, 0.50f, 0.60f, 0.80f, 0.00f},
            };
            return Ramp(kStops, 4, age01);
        }
        case Kind::kWaterSplash: {
            static const Stop kStops[] = {
                {0.00f, 0.45f, 0.70f, 0.95f, 0.00f},
                {0.12f, 0.55f, 0.78f, 1.00f, 0.55f},
                {0.55f, 0.68f, 0.86f, 1.00f, 0.62f},
                {0.86f, 0.82f, 0.93f, 1.00f, 0.32f},
                {1.00f, 1.00f, 1.00f, 1.00f, 0.00f},
            };
            return Ramp(kStops, 5, age01);
        }
    }
    return {1.0f, 1.0f, 1.0f, 1.0f};
}

class ParticlesDemo : public JPOV {
public:
    using JPOV::JPOV;

    void Setup(bool panel_available) {
        ground_mesh_ = RegisterMesh(demo_shell::GroundQuad(kGroundHalf));
        stone_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.22f, 0.16f, 0.22f));
        log_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.09f, 0.09f, 0.7f));
        basin_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.62f, 0.06f, 0.62f));
        water_surface_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.56f, 0.010f, 0.56f));
        coal_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.10f, 0.06f, 0.10f));
        ground_material_ = demo_shell::GrayMaterial(0.22f, 0.0f, 0.75f);
        stone_material_ = demo_shell::GrayMaterial(0.48f, 0.0f, 0.90f);
        log_material_ = demo_shell::GrayMaterial(0.28f, 0.0f, 0.9f);
        bowl_material_ = demo_shell::GrayMaterial(0.45f, 0.0f, 0.55f);
        coal_material_ = jpov::PBRMaterial::SolidColorMR({0.05f, 0.02f, 0.01f, 1.0f},
                                                         0.0f, 0.95f);
        water_surface_material_ =
            jpov::PBRMaterial::SolidColorMR({0.05f, 0.13f, 0.17f, 1.0f}, 0.6f, 0.05f);
        coal_material_.emissive = {3.2f, 0.85f, 0.16f, 1.0f};

        const std::string fire = demo_shell::FindAsset("assets/flames_v71_12x6.png");
        const std::string smoke = demo_shell::FindAsset("assets/smoke_12x6.png");
        const std::string water = demo_shell::FindAsset("assets/water_12x6.png");
        const std::string ember = demo_shell::FindAsset("assets/ember.png");
        fire_tex_ = fire.empty() ? 0 : RegisterTexture(fire);
        smoke_tex_ = smoke.empty() ? 0 : RegisterTexture(smoke);
        water_tex_ = water.empty() ? 0 : RegisterTexture(water);
        if (!ember.empty()) {
            jpov::TextureOptions opts;
            opts.mipmap = true;
            ember_tex_ = RegisterTexture(ember, opts);
        }
        assets_ok_ = fire_tex_ != 0 && smoke_tex_ != 0 && water_tex_ != 0 &&
                     ember_tex_ != 0;
        panel_.Setup(this, panel_available);

        // 与 particle viewer / particle_gold 同源：三层发射器 + 同款种子 + 240 帧预演。
        // 预演让 headless 单帧截图和交互窗口第 0 帧都处在稳定状态。
        fire_emitter_ = demo_particles::ParticleEmitter(ViewerFireConfig());
        smoke_emitter_ = demo_particles::ParticleEmitter(ViewerSmokeConfig());
        ember_emitter_ = demo_particles::ParticleEmitter(ViewerEmberConfig());
        fire_emitter_.Reset(20261019u);
        smoke_emitter_.Reset(20261015u);
        ember_emitter_.Reset(20261019u);
        for (int i = 0; i < 240; ++i) {
            StepEmitters(1.0f / 60.0f);
        }
    }

    void SetPanelVisible(bool visible) { panel_.set_visible(visible); }
    void SetPanelCollapsed(bool collapsed) { panel_.set_collapsed(collapsed); }
    void SetLanguage(Lang lang) { panel_.set_lang(lang); }
    void SetState(const State& state) { state_ = state; }
    bool AssetsOk() const { return assets_ok_; }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        camera_.ApplyInput(input, winfo, 2.5f, 40.0f);
        if (input.GetKey(jpov::KeyCode::Tab).IsClick()) {
            panel_.set_visible(!panel_.visible());
        }
        if (input.GetKey(jpov::KeyCode::_1).IsClick()) SoloLayer(0);
        if (input.GetKey(jpov::KeyCode::_2).IsClick()) SoloLayer(1);
        if (input.GetKey(jpov::KeyCode::_3).IsClick()) SoloLayer(2);
        if (input.GetKey(jpov::KeyCode::_4).IsClick()) SoloLayer(3);
        if (panel_.visible()) {
            DrawPanel(input, winfo, cmds);
        }

        cmds->camera.position = camera_.Position();
        cmds->camera.target = camera_.target;
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = camera_.fov;
        demo_shell::ApplyDefaultSky(cmds, /*elev=*/7.0f, /*azim=*/248.0f,
                                  /*turbidity=*/4.0f, /*intensity=*/1.0f,
                                  /*env_scale=*/0.35f);
        cmds->point_lights.push_back(jpov::PointLight{
            /*position=*/{kFire.x(), 0.75f, kFire.z()},
            /*color=*/{1.0f, 0.55f, 0.22f, 1.0f},
            /*linear_radius=*/6.0f, /*physical_radius=*/0.12f,
            /*intensity=*/5.0f});

        // 固定道具：火塘石圈 + 交叉木柴 + 炭床 + 喷泉水盆。
        cmds->DrawObject3D(ground_mesh_, ground_material_, {0.0f, 0.0f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        for (int i = 0; i < 9; ++i) {
            const float angle = static_cast<float>(i) * (2.0f * kPi / 9.0f);
            cmds->DrawObject3D(
                stone_mesh_, stone_material_,
                {kFire.x() + 0.62f * std::cos(angle), 0.16f,
                 kFire.z() + 0.62f * std::sin(angle)},
                {0.0f, 1.0f, 0.0f}, {std::cos(angle), 0.0f, std::sin(angle)});
        }
        cmds->DrawObject3D(log_mesh_, log_material_, {0.0f, 0.10f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.55f, 0.0f, 0.83f});
        cmds->DrawObject3D(log_mesh_, log_material_, {0.0f, 0.18f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {-0.83f, 0.0f, 0.55f});
        cmds->DrawObject3D(basin_mesh_, bowl_material_,
                           {kFountain.x(), 0.06f, kFountain.z()},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(water_surface_mesh_, water_surface_material_,
                           {kFountain.x(), 0.125f, kFountain.z()},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        for (int i = 0; i < 9; ++i) {
            const float angle = static_cast<float>(i) * 2.4f;
            const float r = 0.06f + 0.26f * Hash01(static_cast<uint32_t>(i) * 97u + 3u);
            cmds->DrawObject3D(
                coal_mesh_, coal_material_,
                {kFire.x() + r * std::cos(angle), 0.09f,
                 kFire.z() + r * std::sin(angle)},
                {0.0f, 1.0f, 0.0f}, {std::cos(angle), 0.0f, std::sin(angle)},
                0.7f + 0.9f * Hash01(static_cast<uint32_t>(i) * 31u + 7u));
        }

        const float dt = std::min(
            static_cast<float>(GetJPOVTime().dt_seconds), 0.05f) *
            state_.time_scale;
        StepEmitters(dt);

        if (state_.fire) DrawFire(cmds);
        if (state_.embers) DrawEmbers(cmds);
        if (state_.smoke) DrawSmoke(cmds);
        if (state_.splash) {
            const float t = static_cast<float>(GetJPOVTime().elapsed_seconds);
            Emit(WaterCoreSpec(), t, cmds);
            Emit(WaterSplashSpec(), t, cmds);
        }
    }

private:
    // ── 发射器配置：逐项照搬 particle viewer / particle_gold 的 MakeFireConfig ———
    // 唯一的场景适配是 origin：把发射点放在火塘基座顶面，其余参数一个不改。
    demo_particles::EmitterConfig ViewerFireConfig() const {
        demo_particles::EmitterConfig c;
        c.origin = kFire;
        const float life_avg = 0.5f * (0.75f + 1.10f);
        c.rate = state_.fire_count / std::max(life_avg, 1e-3f);
        c.shape = demo_particles::ShapeKind::kCone;
        c.radius = 0.10f;
        c.cone_half_angle_deg = 32.0f;
        c.lifetime = {0.75f, 1.10f};
        c.speed = {0.20f, 0.45f};
        c.size_start = {state_.fire_size * 0.6f, state_.fire_size};
        c.rotation = {0.0f, 6.2831853f};
        c.rotation_speed = {-1.4f, 1.4f};
        c.rotation_speed_decay = 0.85f;
        c.gravity = {0.0f, 0.55f, 0.0f};
        c.drag = 1.0f;
        c.noise_enabled = true;
        c.noise_amp = 0.9f;
        c.noise_freq = 1.8f;
        c.use_color_over_life = false;
        c.use_size_over_life = false;
        c.flipbook = true;
        c.tiles_x = 12;
        c.tiles_y = 6;
        c.sheet_time_mode = demo_particles::SheetTimeMode::kPairMorph;
        c.pair_len = 12;
        c.start_frame_random = true;
        c.align = jpov::AlignMode::kView;
        return c;
    }
    demo_particles::EmitterConfig ViewerSmokeConfig() const {
        demo_particles::EmitterConfig c;
        c.origin = {kFire.x(), kFire.y() + 0.25f, kFire.z()};
        c.rate = 0.0f;  // 只在火焰粒子死亡处 spawn
        c.shape = demo_particles::ShapeKind::kCone;
        c.radius = 0.10f;
        c.cone_half_angle_deg = 26.0f;
        c.lifetime = {2.4f, 3.4f};
        c.speed = {0.14f, 0.30f};
        c.size_start = {0.08f, 0.14f};
        c.rotation = {0.0f, 6.2831853f};
        c.gravity = {0.0f, 0.30f, 0.0f};
        c.drag = 0.55f;
        c.noise_enabled = true;
        c.noise_amp = 0.5f;
        c.noise_freq = 1.1f;
        c.use_color_over_life = true;
        c.color_over_life.keys = {
            {0.00f, {0.10f, 0.10f, 0.12f, 0.10f}},
            {0.15f, {0.12f, 0.12f, 0.14f, 0.38f}},
            {0.60f, {0.16f, 0.16f, 0.18f, 0.26f}},
            {1.00f, {0.20f, 0.20f, 0.22f, 0.00f}},
        };
        c.use_size_over_life = true;
        c.size_curve.keys = {{0.0f, 0.90f}, {0.5f, 2.00f}, {1.0f, 3.40f}};
        c.flipbook = true;
        c.tiles_x = 12;
        c.tiles_y = 6;
        c.sheet_time_mode = demo_particles::SheetTimeMode::kPairMorph;
        c.pair_len = 12;
        c.start_frame_random = true;
        c.align = jpov::AlignMode::kView;
        c.emissive = false;
        return c;
    }
    demo_particles::EmitterConfig ViewerEmberConfig() const {
        demo_particles::EmitterConfig c;
        c.origin = {kFire.x(), kFire.y() + 0.17f, kFire.z()};
        const float life_avg = 0.5f * (0.6f + 1.4f);
        c.rate = 60.0f / std::max(life_avg, 1e-3f);  // viewer 默认火星数 60
        c.shape = demo_particles::ShapeKind::kCone;
        c.radius = 0.10f;
        c.cone_half_angle_deg = 35.0f;
        c.lifetime = {0.6f, 1.4f};
        c.speed = {0.25f, 0.70f};
        c.size_start = {0.020f * 0.6f, 0.020f};  // viewer 默认火星大小 0.020
        c.rotation = {0.0f, 6.2831853f};
        c.gravity = {0.0f, 0.25f, 0.0f};
        c.drag = 0.70f;
        c.noise_enabled = true;
        c.noise_amp = 1.2f;
        c.noise_freq = 2.2f;
        c.use_color_over_life = true;
        c.color_over_life.keys = {
            {0.00f, {1.80f, 1.40f, 0.60f, 0.00f}},
            {0.10f, {2.00f, 1.50f, 0.55f, 1.00f}},
            {0.45f, {1.40f, 0.55f, 0.08f, 0.90f}},
            {0.75f, {0.80f, 0.12f, 0.02f, 0.55f}},
            {1.00f, {0.25f, 0.02f, 0.00f, 0.00f}},
        };
        c.use_size_over_life = true;
        c.size_curve.keys = {{0.0f, 0.60f}, {0.30f, 1.00f}, {1.0f, 0.30f}};
        c.flipbook = false;
        c.texture_id = 0;
        c.align = jpov::AlignMode::kVelocity;
        return c;
    }

    void StepEmitters(float dt) {
        fire_emitter_.SetConfig(ViewerFireConfig());
        std::vector<jpov::Vec3f> deaths;
        std::vector<jpov::ParticleInstance> fire;
        fire_emitter_.Update(dt, &fire, &deaths);

        smoke_emitter_.SetConfig(ViewerSmokeConfig());
        for (const jpov::Vec3f& d : deaths) {
            if (sub_rng_.Next01() < 0.55f) {
                smoke_emitter_.SpawnAt(d);
            }
        }
        std::vector<jpov::ParticleInstance> smoke;
        smoke_emitter_.Update(dt, &smoke);

        ember_emitter_.SetConfig(ViewerEmberConfig());
        std::vector<jpov::ParticleInstance> ember;
        ember_emitter_.Update(dt, &ember);

        fire_inst_ = std::move(fire);
        smoke_inst_ = std::move(smoke);
        ember_inst_ = std::move(ember);
    }

    // ★ 本 demo 的核心就这三条命令 ────────────────────────────────────────
    // 同一批已解算的广告牌，区别只有四个字段：
    //   emissive      发光求和（火/火星） vs 吸收覆盖（烟）
    //   align         面片朝向（kView / kVelocity）
    //   stretched     沿速度拉伸
    //   soft_depth_m  靠近地面时淡出
    // 三个 Draw* 函数各给其中一种组合；水花走下面的解析式 Emit（不是本课重点）。
    void DrawFire(jpov::RenderCommandList* cmds) {
        if (fire_inst_.empty() || fire_tex_ == 0) return;
        std::vector<jpov::ParticleInstance> fire = fire_inst_;
        for (jpov::ParticleInstance& p : fire) {
            // 温度 → 颜色：与 viewer 的 Cinematic 调色完全一致。
            const float age = std::clamp(p.age01, 0.0f, 1.0f);
            const float tau = std::clamp(1.0f - age, 0.0f, 1.0f);
            jpov::Color c = FireColor(tau);
            const float fade_in = std::min(1.0f, age / 0.05f);
            const float fade_out = 1.0f - std::max(0.0f, (age - 0.72f) / 0.28f);
            c.a = std::clamp(fade_in * fade_out, 0.0f, 1.0f);
            p.color = c;
        }
        jpov::ParticleRenderCommand pc;
        pc.particles = std::move(fire);
        pc.texture_id = fire_tex_;
        pc.tiles_x = 12;
        pc.tiles_y = 6;
        pc.flipbook = true;
        pc.align = jpov::AlignMode::kView;
        pc.emissive = true;  // ★ 发光体：加法集（不遮挡背景）
        pc.soft_depth_m = state_.soft_depth;
        cmds->DrawParticles(std::move(pc));
    }

    void DrawSmoke(jpov::RenderCommandList* cmds) {
        if (smoke_inst_.empty() || smoke_tex_ == 0) return;
        std::vector<jpov::ParticleInstance> smoke = smoke_inst_;
        for (jpov::ParticleInstance& p : smoke) {
            // danis S5 柔边的归一化系数（particle viewer 的 alpha_scale = 0.56）。
            p.color.a = std::clamp(p.color.a * 0.56f, 0.0f, 1.0f);
        }
        jpov::ParticleRenderCommand sc;
        sc.particles = std::move(smoke);
        sc.texture_id = smoke_tex_;
        sc.tiles_x = 12;
        sc.tiles_y = 6;
        sc.flipbook = true;
        sc.align = jpov::AlignMode::kView;
        sc.emissive = false;  // 烟 = 吸收介质：覆盖，不遮挡背景
        sc.soft_depth_m = state_.soft_depth;
        cmds->DrawParticles(std::move(sc));
    }

    void DrawEmbers(jpov::RenderCommandList* cmds) {
        if (ember_inst_.empty() || ember_tex_ == 0) return;
        jpov::ParticleRenderCommand ec;
        ec.particles = ember_inst_;
        ec.texture_id = ember_tex_;
        ec.flipbook = false;
        ec.align = jpov::AlignMode::kVelocity;
        ec.stretched = true;
        ec.stretch_scale = 3.0f;
        ec.soft_depth_m = state_.soft_depth;
        cmds->DrawParticles(std::move(ec));
    }
    // ★ 核心结束 ────────────────────────────────────────────────────────────

    // Cinematic 温度调色（与 particle viewer 的 FirePaletteColor(1, tau) 同表）。
    static jpov::Color FireColor(float tau) {
        static const Stop kStops[] = {
            {0.00f, 0.10f, 0.010f, 0.000f, 1.0f},
            {0.25f, 0.70f, 0.090f, 0.010f, 1.0f},
            {0.50f, 1.20f, 0.380f, 0.040f, 1.0f},
            {0.75f, 1.55f, 0.820f, 0.180f, 1.0f},
            {1.00f, 1.80f, 1.550f, 1.150f, 1.0f},
        };
        return Ramp(kStops, 5, tau);
    }

    LayerSpec WaterCoreSpec() const {
        return {Kind::kWaterCore, 70.0f, 0.25f, 0.30f, 1.0f, kFountain, 0.02f,
                2.60f, 2.85f, 0.0f, -6.0f, 0.018f, 0.030f, 5.0f, 26.0f, 0.0f,
                /*align_view=*/true, false, 1.0f, true, /*chain=*/true,
                water_tex_, 12, 6};
    }
    LayerSpec WaterSplashSpec() const {
        return {Kind::kWaterSplash, 220.0f, 0.45f, 0.65f, 1.6f,
                {kFountain.x(), 1.10f, kFountain.z()}, 0.04f,
                0.20f, 0.75f, 0.55f, -8.0f, 0.085f, 0.130f, 1.0f, 22.0f, 0.0f,
                /*align_view=*/true, false, 1.0f, true, /*chain=*/true,
                water_tex_, 12, 6};
    }

    // 水花喷泉：解析式按时间算位置（教学重点是渲染命令，不是发射器）。
    void Emit(const LayerSpec& spec, float t, jpov::RenderCommandList* cmds,
              float variant = 0.0f) {
        const int count = std::max(1, static_cast<int>(spec.count));
        std::vector<jpov::ParticleInstance> particles;
        particles.reserve(static_cast<size_t>(count));
        for (int i = 0; i < count; ++i) {
            const uint32_t seed = static_cast<uint32_t>(i) * 7919u + 11u +
                                  static_cast<uint32_t>(variant * 9973.0f);
            const float r0 = Hash01(seed);
            const float r1 = Hash01(seed + 101u);
            const float life = spec.life_min + (spec.life_max - spec.life_min) * r1;
            const float age = std::fmod(t * spec.cycle + r0 * life, life);
            const float age01 = age / life;
            const float angle = 6.2831853f * Hash01(seed + 17u);
            const float radius = spec.radius * std::sqrt(Hash01(seed + 31u));
            float rise = spec.rise_min + (spec.rise_max - spec.rise_min) * r1;
            const float wind = 0.0f;  // 风不是 particle viewer 的参数，已移除
            const float horizontal = spec.outward * age;
            // 湍流：没有它，所有粒子沿直线上升 ⇒ 叠成一团光滑的「火柱」。
            // 幅度随年龄增长（底部聚拢、顶部散开），三轴各给一个不同频率的正弦。
            const float turb_amp = (spec.kind == Kind::kFire)    ? 0.26f
                                   : (spec.kind == Kind::kEmber) ? 0.20f
                                   : (spec.kind == Kind::kSmoke) ? 0.16f
                                                                 : 0.03f;
            const float turb = turb_amp * age;
            const float phase = static_cast<float>(i) * 0.73f + variant * 5.0f;
            jpov::ParticleInstance p;
            p.position = {spec.origin.x() + radius * std::cos(angle) +
                              horizontal * std::cos(angle) + wind * age +
                              turb * std::sin(3.1f * angle + 2.7f * t + phase),
                          spec.origin.y() + rise * age +
                              0.5f * spec.gravity * age * age +
                              0.35f * turb * std::sin(2.3f * t + phase),
                          spec.origin.z() + radius * std::sin(angle) +
                              horizontal * std::sin(angle) +
                              turb * std::cos(2.3f * angle + 2.1f * t + phase)};
            p.velocity = {horizontal * std::cos(angle) + wind,
                          rise + spec.gravity * age,
                          horizontal * std::sin(angle)};
            const float grow = (spec.size_curve == 1.0f)
                                   ? 1.0f
                                   : (1.0f + (spec.size_curve - 1.0f) * age01);
            const float size =
                (spec.size0 + (spec.size1 - spec.size0) * age01) * grow;
            const float jitter = 0.78f + 0.44f * Hash01(seed + 71u);
            p.width = size * jitter;
            p.height = size * jitter * (spec.kind == Kind::kFire ? 1.15f : 1.0f);
            p.rotation = angle;
            p.color = ColorFor(spec.kind, age01);
            if (spec.chain) {
                const int row = static_cast<int>(Hash01(seed + 53u) * 5.999f);
                const float col = std::fmod(t * spec.frame_speed + r0 * 12.0f, 12.0f);
                p.frame = static_cast<float>(row * 12) + col;
            } else {
                p.frame = 0.0f;
            }
            p.age01 = age01;
            particles.push_back(p);
        }
        jpov::ParticleRenderCommand cmd;
        cmd.particles = std::move(particles);
        cmd.texture_id = spec.texture;
        cmd.tiles_x = spec.tiles_x;
        cmd.tiles_y = spec.tiles_y;
        cmd.flipbook = spec.chain;
        cmd.align = spec.align_view ? jpov::AlignMode::kView
                                    : jpov::AlignMode::kVelocity;
        cmd.stretched = spec.stretched;
        cmd.stretch_scale = spec.stretch_scale;
        cmd.emissive = spec.emissive;   // ★ 发光体求和 / 吸收体求覆盖
        cmd.soft_depth_m = state_.soft_depth;
        cmds->DrawParticles(std::move(cmd));
    }

    void SoloLayer(int layer) {
        bool* flags[4] = {&state_.fire, &state_.embers, &state_.smoke, &state_.splash};
        const bool all_on = state_.fire && state_.embers && state_.smoke && state_.splash;
        const bool only_this = *flags[layer] && !state_.fire && !state_.embers &&
                               !state_.smoke && !state_.splash;
        for (int i = 0; i < 4; ++i) {
            *flags[i] = all_on ? (i == layer) : (only_this ? true : (i == layer));
        }
    }

    void DrawPanel(const jpov::InputSnapshot& input, const jpov::WindowInfo& winfo,
                   jpov::RenderCommandList* cmds) {
        if (!panel_.Begin(input, winfo, "JPOV 粒子 Demo", "JPOV Particles Demo",
                          /*content_rows=*/4)) {
            panel_.End(cmds);
            return;
        }
        panel_.Check(0, 0, "火焰（1）", "Fire (1)", &state_.fire);
        panel_.Check(1, 0, "火星（2）", "Embers (2)", &state_.embers);
        panel_.Check(2, 0, "烟（3）", "Smoke (3)", &state_.smoke);
        panel_.Check(3, 0, "水花（4）", "Splash (4)", &state_.splash);
        panel_.Slider(0, 1, "粒子数", "Count", &state_.fire_count, 1.0f, 100.0f, 0,
                      "火焰存活粒子", "live fire particles");
        panel_.Slider(1, 1, "火焰尺寸", "Fire size", &state_.fire_size, 0.05f, 0.5f,
                      2, "米", "m");
        panel_.Slider(2, 1, "时间快慢", "Time scale", &state_.time_scale, 0.2f, 2.0f,
                      2, "倍速", "x");
        panel_.Slider(3, 1, "软深度", "Soft depth", &state_.soft_depth, 0.02f, 1.0f,
                      2, "米：贴地淡出", "m: fade near ground");
        panel_.End(cmds);
    }

    uint32_t ground_mesh_ = 0, stone_mesh_ = 0, log_mesh_ = 0, bowl_mesh_ = 0,
             basin_mesh_ = 0, water_surface_mesh_ = 0, coal_mesh_ = 0;
    jpov::PBRMaterial ground_material_, stone_material_, log_material_, bowl_material_,
                     coal_material_, water_surface_material_;
    uint32_t fire_tex_ = 0, smoke_tex_ = 0, water_tex_ = 0, ember_tex_ = 0;
    bool assets_ok_ = false;
    demo_particles::ParticleEmitter fire_emitter_;
    demo_particles::ParticleEmitter smoke_emitter_;
    demo_particles::ParticleEmitter ember_emitter_;
    demo_particles::Rng sub_rng_{20261015u};
    std::vector<jpov::ParticleInstance> fire_inst_;
    std::vector<jpov::ParticleInstance> smoke_inst_;
    std::vector<jpov::ParticleInstance> ember_inst_;
    demo_shell::Panel panel_;
    demo_shell::OrbitCamera camera_{0.20f, 0.55f, 5.8f, 45.0f, {0.6f, 0.9f, 0.0f}};
    State state_;
};

const char* kUsage =
    "用法:\n"
    "  particles_demo                     交互窗口（右键拖拽 / 滚轮 / 1-4 单层）\n"
    "  particles_demo --capture out.png   headless 单帧截图（无面板）\n"
    "  particles_demo --ui-capture out.png headless 单帧，保留面板\n"
    "  particles_demo --size 900x600      窗口/截图尺寸\n"
    "  particles_demo --lang en           启动语言\n"
    "  particles_demo --selfcheck         确定性自检（stdout JSON）\n";

}  // namespace

int main(int argc, char** argv) {
    demo_shell::Cli cli;
    if (!demo_shell::ParseCli(argc, argv, &cli, kUsage)) {
        const bool help = argc > 1 && (std::string(argv[1]) == "-h" ||
                                       std::string(argv[1]) == "--help");
        return help ? 0 : 2;
    }
    JPOV::Config cfg;
    cfg.title = "JPOV Demo — Particles";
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

    ParticlesDemo app(cfg);
    app.Init();
    app.Setup(panel_available);
    app.SetLanguage(cli.lang);
    if (headless && (!cli.ui_capture || cli.panel_off)) {
        app.SetPanelVisible(false);
    }
    app.SetPanelCollapsed(cli.collapsed);

    if (cli.selfcheck) {
        demo_shell::SelfCheck check("particles");
        check.Check("panel_fonts", panel_available);
        check.Check("textures", app.AssetsOk(), "flames + smoke + water + ember");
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
