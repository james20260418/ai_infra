// JPOV Feature Demo — 体积雾（盒形雾体：god ray / 自发光 / 圆角）
//
// 这个 demo 回答的问题是：**雾不是"叠加一层颜色"，而是"空间里的一团介质"**。
// 场景 = 一条走廊（地面 + 两堵墙 + 尽头一棵树）+ 三个雾体：
//   ① 尽头的大 box：低密度、大体积，逆光看是光柱（god ray）；
//   ② 火盆：小而亮，靠 emission 在黑处自亮；
//   ③ 硬边 vs 圆角：同尺寸的两个盒子，只差外侧圆角壳厚度。
//
// 三个教学点：
//   ① `sigma` 是消光系数（1/m）—— 决定"多厚"，不是"多亮"；
//   ② `radius` 是**外侧圆角壳**：0 = 硬边盒（能看出六个面），> 0 = 越靠边越稀；
//   ③ 雾的光照是物理的：太阳 × CSM + ambient + 点光源；god ray = HG 前向散射。
//
// 交互：右键拖拽 = 转视角，滚轮 = 缩放，Tab = 面板，F3 = JPOV 调试 HUD（默认开）。
//
// 构建：tools/jpov/release_demos/fog/build_demo.sh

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
    // 优先用 1.9 MB 的通用规范汉字表子集；旧包没有它时回退完整 TTC。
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

// ── 相机：绕目标点的 y-up 球面角（本系列 demo 同一套手感）──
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

// ── 面板骨架（只包含本 demo 用到的功能；不共享给其它 demo）──────────────
class Panel {
public:
    void Setup(JPOV* app, bool available) {
        app_ = app;
        available_ = available;
        visible_ = available;
        if (available_) {
            ui_.SetTextMeasure(&Panel::MeasureThunk, this);
        }
    }

    bool visible() const { return available_ && visible_; }
    void set_visible(bool visible) { visible_ = available_ && visible; }
    void set_collapsed(bool collapsed) { collapsed_ = collapsed; }
    void set_lang(Lang lang) { lang_ = lang; }
    const char* Tr(const char* zh, const char* en) const {
        return lang_ == Lang::kZh ? zh : en;
    }
    // 画外壳 + 计算布局。返回 true = 面板展开（调用方可以往行里放控件）。
    bool Begin(const jpov::InputSnapshot& input, const jpov::WindowInfo& winfo,
               const char* title_zh, const char* title_en, int content_rows,
               float max_width = 940.0f) {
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

        chrome_ = {};
        // 三层黑底（外框 / 底板 / 标题条 + 分隔线）。
        PushChrome({x - 1.0f, y - 1.0f}, {panel_w + 2.0f, panel_h + 2.0f},
                   {0.26f, 0.26f, 0.28f, 1.0f});
        PushChrome({x, y}, {panel_w, panel_h}, {0.015f, 0.015f, 0.018f, 0.96f});
        PushChrome({x, y}, {panel_w, kTitleH}, {0.075f, 0.075f, 0.085f, 1.0f});
        PushChrome({x, y + kTitleH - 1.0f}, {panel_w, 1.0f},
                   {0.22f, 0.22f, 0.25f, 1.0f});

        jpov::UiTheme theme = jpov::UiTheme::Default(16.0f);
        theme.font_alias = "ui";
        const float dt_ms =
            static_cast<float>(app_->GetJPOVTime().dt_seconds * 1000.0);
        ui_.Begin(input, theme, winfo.width, winfo.height, dt_ms);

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
        rows_y_ = y + kTitleH + 8.0f;
        return true;
    }

    // 外壳的 2D 指令要排在控件之前：Begin 里先存着，End 时统一追加。
    void End(jpov::RenderCommandList* cmds) {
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
    jpov::UiRect Cell(int row, int col) const {
        return {{ColX(col), RowY(row)}, {col_w_, row_h_}};
    }

    void Label(const std::string& text, float px, float py, float max_w) {
        const float width = std::min(MeasureTextWidth(text.c_str(), 16.0f), max_w);
        if (width > 0.0f) {
            ui_.Text(text.c_str(), {{px, py}, {width, row_h_}}, false, false);
        }
    }

    // 一行滑条：标签带数值 + 轨道 + 右侧短注释。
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

    bool Combo(int row, int col, const char* zh, const char* en, int* selected,
               const std::vector<const char*>& items) {
        return ui_.Combo(Tr(zh, en), selected, items, Cell(row, col));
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
    bool compact_ = false;
    bool two_columns_ = false;
    bool with_hint_ = false;
    Lang lang_ = Lang::kZh;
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
};

// ── 场景小工具（本系列 demo 共用同一套「中性灰 + 一个强调色」美术约定）──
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
    params.ground_color = {0.30f, 0.29f, 0.28f, 1.0f};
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
        // 每条 check 以逗号结尾；最后一行 JSON 由 Finish() 输出。
        std::printf(",\n");
    }

    int Finish() {
        std::printf("{\"demo\": \"%s\", \"ok\": %s}\n", demo_,
                    ok_ ? "true" : "false");
        std::fflush(stdout);
        return ok_ ? 0 : 1;
    }

    // 渲染产物存在且非空 —— 只证明「画出来了」，不判像素对错；
    // 像素级回归测试负责。
    void CheckRendered(const char* png) {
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

namespace {

using demo_shell::Lang;

// 三个雾体（设计 §5.5）：①走廊尽头的大 box（god ray）②火盆自发光小 box
// ③硬边 vs 圆角对照（同尺寸、同位置高度，只差 radius）。
struct FogBody {
    jpov::Vec3f center;
    jpov::Vec3f size;
    float radius = 0.0f;
    float sigma = 0.10f;
    jpov::Color albedo = {0.85f, 0.88f, 0.95f, 1.0f};
    jpov::Color emission = {0.0f, 0.0f, 0.0f, 1.0f};  // 基色（HDR）
    jpov::FogAttenuation attenuation = jpov::FogAttenuation::kQuadratic;
    // 自发光强度 = 基色 × gain。**面板必须缩放整条颜色**，不能只改 R 通道：
    // 只改 R 时把“亮度调小”会把 (2.2, 0.85, 0.25) 拉成 (0, 0.85, 0.25) —— 雾团变绿，
    // 而不是变暗（Danis 2026-12-10 反馈）。
    float emission_gain = 1.0f;
};

const char* const kAttenuationNames[4] = {"均匀 kUniform", "线性 kLinear",
                                          "二次 kQuadratic", "指数 kExponential"};
const char* const kAttenuationNamesEn[4] = {"uniform", "linear", "quadratic",
                                            "exponential"};

// froxel 分辨率档（nz 必须是完全平方；tile_px 是 Nxy 单元边长像素）。
constexpr int kNzChoices[2] = {64, 256};
constexpr int kTileChoices[3] = {8, 16, 32};

class FogDemo : public JPOV {
public:
    using JPOV::JPOV;

    void Setup(bool panel_available, const std::string& asset_dir) {
        ground_mesh_ = RegisterMesh(demo_shell::GroundQuad(5000.0f));
        ground_mat_ = demo_shell::GrayMaterial(0.28f, 0.0f, 0.95f);
        pot_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.35f, 0.35f, 0.35f));
        pot_mat_ = demo_shell::GrayMaterial(0.20f, 0.6f, 0.55f);

        // 橡树（雾里的"实体"）：只用来验证"雾在树前/树后"的深度裁剪。
        const std::string oak = demo_shell::FindAsset("samples/oak_negative/tripo_oak_4k.glb");
        if (!oak.empty()) {
            oak_ = LoadGltf(oak);
            // 资产真实尺寸未知（Tripo 生成）⇒ 按包围盒归一到 5 m 高，
            // 并且把脚点压到地面（否则树会浮在半空/穿到相机外面）。
            if (oak_.bounds_valid) {
                const float h = oak_.bounds_max[1] - oak_.bounds_min[1];
                oak_scale_ = (h > 1.0e-6f) ? (5.0f / h) : 1.0f;
                oak_y_ = -oak_scale_ * oak_.bounds_min[1];
            }
        }
        (void)asset_dir;
        panel_.Setup(this, panel_available);
    }

    bool tree_loaded() const { return !oak_.empty(); }

    void SetPanelVisible(bool visible) { panel_.set_visible(visible); }
    void SetPanelCollapsed(bool collapsed) { panel_.set_collapsed(collapsed); }
    void SetLanguage(Lang lang) { panel_.set_lang(lang); }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        camera_.ApplyInput(input, winfo, 3.0f, 60.0f);
        if (input.GetKey(jpov::KeyCode::Tab).IsClick()) {
            panel_.set_visible(!panel_.visible());
        }
        if (panel_.visible()) {
            DrawPanel(input, winfo, cmds);
        }

        cmds->camera.position = camera_.Position();
        cmds->camera.target = camera_.target;
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = camera_.fov;
        demo_shell::ApplyDefaultSky(cmds, state_.sun_elev, /*azim=*/205.0f,
                                    /*turbidity=*/2.6f, /*intensity=*/0.9f,
                                    /*env_scale=*/0.35f);
        // 雾 pass 必须在**线性 HDR** 域里合成（与 tone map / 水皮同一约定）。
        cmds->tone_mapping = true;

        // 走廊：地面 + 两堵墙 + 尽头一棵树。
        cmds->DrawObject3D(ground_mesh_, ground_mat_, {0.0f, 0.0f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        if (!oak_.empty()) {
            cmds->DrawGltfObject(oak_, {0.0f, oak_y_, -9.0f}, {0.0f, 1.0f, 0.0f},
                                 {0.0f, 0.0f, 1.0f}, oak_scale_);
        }
        // 火盆（自发光雾体的"光源"：一个金属斗 + 一盏点光）。
        cmds->DrawObject3D(pot_mesh_, pot_mat_, {-4.6f, 0.35f, -2.6f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->point_lights.push_back(jpov::PointLight{
            .position = {-4.6f, 1.0f, -2.6f},
            .color = {1.0f, 0.55f, 0.22f, 1.0f},
            .linear_radius = 7.0f,
            .physical_radius = 0.15f,
            .intensity = 6.0f,
        });

        // ★ 本 demo 的核心就这 20 行 ────────────────────────────────────────
        // 雾 = **盒形密度场 + 圆角外壳 + 物理散射**，不是"叠加一层颜色"：
        //   sigma  消光系数（1/m），决定"多厚"；
        //   albedo 单散射反照率（σs/σt），决定"什么颜色";
        //   emission 自发光（HDR），让雾在无光处也亮（火盆/发光体周围的霾）；
        //   radius 外侧圆角壳厚度：0 = 硬边盒，> 0 = 越靠边越稀（体积感）。
        // 光照一律物理：太阳 × CSM + ambient + 点光源，god ray 用 HG 相位给前向散射。
        cmds->point_fogs.clear();
        {
        // bodies_ 可调；extra_bodies_ 是 ③ 的固定对照（半径 1.0 的圆角盒）。
        std::vector<const FogBody*> all;
        for (const FogBody& body : bodies_) all.push_back(&body);
        for (const FogBody& body : extra_bodies_) all.push_back(&body);
        for (const FogBody* body : all) {
            const float g = body->emission_gain;
            cmds->point_fogs.push_back(jpov::PointFog{
                .center = body->center,
                .size = body->size,
                .radius = body->radius,
                .sigma = body->sigma,
                .albedo = body->albedo,
                .emission = {body->emission.r * g, body->emission.g * g,
                             body->emission.b * g, body->emission.a},
                .attenuation = body->attenuation,
            });
        }
        }
        jpov::FogParams params;
        params.sun_phase_g = state_.phase_g;
        params.sun_gain = state_.sun_gain;
        params.nz = kNzChoices[std::clamp(state_.nz_index, 0, 1)];
        params.tile_px = kTileChoices[std::clamp(state_.tile_index, 0, 2)];
        params.z_far = 2000.0f;
        cmds->fog = params;
        // ★ 核心结束 ────────────────────────────────────────────────────────
    }

private:
    void DrawPanel(const jpov::InputSnapshot& input,
                   const jpov::WindowInfo& winfo,
                   jpov::RenderCommandList* cmds) {
        if (!panel_.Begin(input, winfo, "JPOV 体积雾 Demo", "JPOV Volumetric Fog Demo",
                          /*content_rows=*/5)) {
            panel_.End(cmds);
            return;
        }
        const std::vector<const char*> names = {
            panel_.Tr("尽头大雾（光柱）", "far god-ray box"),
            panel_.Tr("火盆（自发光）", "brazier (emissive)"),
            panel_.Tr("硬边 vs 圆角", "hard vs rounded")};
        panel_.Combo(0, 0, "选中雾体", "Fog body", &state_.selected, names);
        FogBody& body = bodies_[static_cast<size_t>(std::clamp(state_.selected, 0, 2))];
        panel_.Slider(1, 0, "消光 σ 1/m", "Extinction", &body.sigma, 0.0f, 0.8f, 3,
                      "越大越厚", "denser");
        // 自发光只对有 emission 基色的雾体有意义（①尽头雾 / ③对照体都是 0）。
        // 有基色时缩放**整条 RGB**（保持色相，只改亮度）；没有时明确标注，
        // 不给一个“拖了没反应”的旋钮。
        const bool has_emission = body.emission.r + body.emission.g + body.emission.b > 0.0f;
        if (has_emission) {
            panel_.Slider(2, 0, "自发光", "Emission", &body.emission_gain, 0.0f, 3.0f, 2,
                          "整色等比缩放", "scales whole color");
        } else {
            panel_.Label(panel_.Tr("该雾体无自发光", "no emission"), panel_.ColX(0),
                         panel_.RowY(2), panel_.ColW());
        }
        panel_.Slider(3, 0, "圆角半径 m", "Corner radius", &body.radius, 0.0f, 2.5f, 2,
                      "0 = 硬边", "0 = hard");
        std::vector<const char*> att;
        for (int i = 0; i < 4; ++i) {
            att.push_back(panel_.Tr(kAttenuationNames[i], kAttenuationNamesEn[i]));
        }
        int attenuation = static_cast<int>(body.attenuation);
        // 注意：按 PointFog 契约，衰减剖面只塑形**外侧圆角壳**（厚 = 圆角半径）；
        // 内盒内部恒为 w=1。所以想看到柔边必须先把圆角半径调大（下一行）。
        if (panel_.Combo(4, 0, "边缘衰减剖面", "Edge falloff", &attenuation, att)) {
            body.attenuation = static_cast<jpov::FogAttenuation>(attenuation);
        }

        panel_.Slider(0, 1, "光柱相位 g", "Phase g", &state_.phase_g, 0.0f, 0.9f, 2,
                      "越大越前向", "forward bias");
        panel_.Slider(1, 1, "光柱增益", "Sun gain", &state_.sun_gain, 0.0f, 4.0f, 2,
                      "只作用于太阳", "sun only");
        const std::vector<const char*> nz = {"Nz=64", "Nz=256"};
        panel_.Combo(2, 1, "z 切片", "Slices", &state_.nz_index, nz);
        const std::vector<const char*> tile = {"tile=8", "tile=16", "tile=32"};
        panel_.Combo(3, 1, "Nxy 单元", "Tile px", &state_.tile_index, tile);
        panel_.Slider(4, 1, "太阳仰角", "Sun elevation", &state_.sun_elev, 2.0f, 60.0f,
                      0, "度（低 = 长光柱）", "low = long rays");
        panel_.End(cmds);
    }

    struct State {
        int selected = 0;
        float phase_g = 0.72f;
        float sun_gain = 3.2f;
        int nz_index = 1;
        int tile_index = 1;
        float sun_elev = 14.0f;
    };

    uint32_t ground_mesh_ = 0;
    uint32_t pot_mesh_ = 0;
    jpov::PBRMaterial ground_mat_;
    jpov::PBRMaterial pot_mat_;
    jpov::GltfObject oak_;
    float oak_scale_ = 1.0f;
    float oak_y_ = 0.0f;

    // 三个雾体：位置/尺寸固定，面板只调"选中那个"的密度、自发光、圆角、剖面。
    std::vector<FogBody> bodies_ = {
        // ① 尽头大 box：低密度、大体积，逆光看才有 god ray。
        // 圆角壳给到 2.2 m（盒半高 2.6 m 以内），边沿才有肉眼可见的过渡；
        // 1.6 m 的壳在 10 m 机位大约只有 6~8 px，看起来仍然“一刀切”。
        {{0.0f, 2.6f, -15.0f}, {11.0f, 5.2f, 9.0f}, 2.2f, 0.055f,
         {0.86f, 0.90f, 0.98f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f},
         jpov::FogAttenuation::kQuadratic},
        // ② 火盆：小而亮，emission 让它“自带光”（黑屋里也看得见）。
        // 壳厚 0.75 m ≈ 半宽 0.6 m，剖面几乎作用到整个体积，柔边才明显。
        {{-4.6f, 1.1f, -2.6f}, {1.2f, 1.6f, 1.2f}, 0.75f, 0.30f,
         {1.0f, 0.62f, 0.30f, 1.0f}, {2.2f, 0.85f, 0.25f, 1.0f},
         jpov::FogAttenuation::kExponential},
        // ③ 硬边 vs 圆角：**两个盒子**，半径 0 / 0.9，其余完全相同。
        {{3.4f, 1.4f, -5.0f}, {2.4f, 2.8f, 2.4f}, 0.0f, 0.16f,
         {0.80f, 0.86f, 0.95f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f},
         jpov::FogAttenuation::kLinear},
    };
    // ③ 的对照体：与 bodies_[2] 同尺寸同高度，只把 radius 设成 1.0 —— 但面板只暴露
    // 一个"圆角半径"滑条，所以它作为**固定参照**放在旁边（改滑条只改左边那个）。
    std::vector<FogBody> extra_bodies_ = {
        {{6.4f, 1.4f, -5.0f}, {2.4f, 2.8f, 2.4f}, 1.0f, 0.16f,
         {0.80f, 0.86f, 0.95f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f},
         jpov::FogAttenuation::kLinear},
    };

    demo_shell::Panel panel_;
    demo_shell::OrbitCamera camera_{/*phi=*/0.06f, /*theta=*/0.0f,
                                    /*radius=*/10.0f, /*fov=*/45.0f,
                                    /*target=*/{0.0f, 1.9f, -5.0f}};
    State state_;
};

const char* kUsage =
    "用法:\n"
    "  fog_demo                      交互窗口（右键拖拽 / 滚轮缩放）\n"
    "  fog_demo --capture out.png    headless 单帧截图（无面板）\n"
    "  fog_demo --ui-capture out.png headless 单帧，保留面板\n"
    "  fog_demo --size 900x600       窗口/截图尺寸\n"
    "  fog_demo --lang en            启动语言\n"
    "  fog_demo --selfcheck          确定性自检（stdout JSON）\n";

}  // namespace

int main(int argc, char** argv) {
    demo_shell::Cli cli;
    if (!demo_shell::ParseCli(argc, argv, &cli, kUsage)) {
        const bool help = argc > 1 && (std::string(argv[1]) == "-h" ||
                                       std::string(argv[1]) == "--help");
        return help ? 0 : 2;
    }
    const std::string exe_dir = demo_shell::ExeDir();

    JPOV::Config cfg;
    cfg.title = "JPOV Demo — Volumetric Fog";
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

    FogDemo app(cfg);
    app.Init();
    app.Setup(panel_available, exe_dir);
    app.SetLanguage(cli.lang);
    if (headless && (!cli.ui_capture || cli.panel_off)) {
        app.SetPanelVisible(false);
    }
    app.SetPanelCollapsed(cli.collapsed);

    if (cli.selfcheck) {
        demo_shell::SelfCheck check("fog");
        check.Check("panel_fonts", panel_available);
        check.Check("tree_loaded", app.tree_loaded());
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
