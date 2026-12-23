// JPOV Feature Demo — 全局水（海面 / 帆船 / 蓝人 / 水下）
//
// 这个 demo 回答的问题是：**一片海是怎么被"配置"出来的？**
// 没有水面网格 —— 水是整个世界的一份属性（谱 + 介质 + 界面层），视线与水面解析求交。
//
// 三个教学点：
//   ① 风 8 m/s + 涌 0.4 m/8 s 经 `BuildWater()` 变成 8 主波 + 64 细节波（纯 CPU、可缓存）；
//   ② 水色不是"染蓝色"，是**逐通道吸收**：红光先死，10 m 后只剩蓝；
//   ③ 水下看天是 Snell 窗 + 全反射（界面层 + 介质 + 天球折射三者同源）。
//
// 交互：右键拖拽 = 转视角，滚轮 = 缩放，1/2/3 = 水上/水下/近景，Tab = 面板。
//
// 构建：tools/jpov/release_demos/water/build_demo.sh

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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
    int view = 0;   // --view 0|1|2：水上 / 水下 / 近景（验收图用）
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
        } else if (std::strcmp(arg, "--view") == 0) {
            if (!next(&value)) return false;
            out->view = std::atoi(value);
            if (out->view < 0 || out->view > 2) {
                std::fprintf(stderr, "非法 --view: %s（0 / 1 / 2）\n", value);
                return false;
            }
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
    // 天球「地平线以下」默认是深蓝灰；地面再大，地平线附近仍会留一条 1~2 px 的天球缝。
    // 调成与地面同量级的灰，缝就退化成远景雾色，而不是一条深色横线。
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

// 机位预设（章节隔离：一个画面只讲一件事）。
enum class View { kSurface = 0, kUnder = 1, kNear = 2 };

class WaterDemo : public JPOV {
public:
    using JPOV::JPOV;

    void Setup(bool panel_available, const std::string& asset_dir) {
        asset_dir_ = asset_dir;
        // 海底（浅海 3.5 m）：一块**有边界**的沙地（120 m × 120 m）。
        // 曾经用 10 km 见方的巨板：水下机位看到的是"铺满整个屏幕的均匀色块"，
        // 极容易被误读成水面/水皮渲染 bug。有边界后，水下能看到砂底的范围和
        // 外围更深的暗水，尺度感立刻明确（Danis 2026-12-10 反馈）。
        seabed_mesh_ = RegisterMesh(demo_shell::GroundQuad(60.0f));
        seabed_mat_ = jpov::PBRMaterial::SolidColorMR({0.55f, 0.50f, 0.40f, 1.0f}, 0.0f, 0.95f);
        plank_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.45f, 0.06f, 1.1f));
        pebble_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.35f, 0.22f, 0.30f));
        plank_mat_ = jpov::PBRMaterial::SolidColorMR({0.34f, 0.24f, 0.15f, 1.0f}, 0.0f, 0.80f);
        piling_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.11f, 0.55f, 0.11f));

        LoadShip();
        LoadMan();
        RebuildWater();
        panel_.Setup(this, panel_available);
        ApplyView(View::kSurface);
    }

    void SetPanelVisible(bool visible) { panel_.set_visible(visible); }
    void SetPanelCollapsed(bool collapsed) { panel_.set_collapsed(collapsed); }
    void SetLanguage(Lang lang) { panel_.set_lang(lang); }
    void SetView(int view) { ApplyView(static_cast<View>(view)); }
    bool ship_loaded() const { return !ship_.empty(); }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        camera_.ApplyInput(input, winfo, 1.5f, 400.0f);
        if (input.GetKey(jpov::KeyCode::Tab).IsClick()) {
            panel_.set_visible(!panel_.visible());
        }
        if (input.GetKey(jpov::KeyCode::_1).IsClick()) ApplyView(View::kSurface);
        if (input.GetKey(jpov::KeyCode::_2).IsClick()) ApplyView(View::kUnder);
        if (input.GetKey(jpov::KeyCode::_3).IsClick()) ApplyView(View::kNear);
        if (panel_.visible()) {
            DrawPanel(input, winfo, cmds);
        }

        cmds->camera.position = camera_.Position();
        cmds->camera.target = camera_.target;
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = camera_.fov;
        cmds->camera.near = 0.1f;
        cmds->camera.far = 5000.0f;

        cmds->exposure = std::pow(2.0f, state_.ev);
        demo_shell::ApplyDefaultSky(cmds, /*elev=*/state_.sun_elev, /*azim=*/205.0f,
                                    /*turbidity=*/2.8f, /*intensity=*/1.0f,
                                    /*env_scale=*/1.0f);
        cmds->tone_mapping = true;   // 水皮/介质都要求线性 HDR + MRT#1 场景深度

        // 场景：沙质海底 + 木码头（桩 + 板）+ 帆船 + 蓝人。
        cmds->DrawObject3D(seabed_mesh_, seabed_mat_, {0.0f, -state_.depth_m, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        // 海底碎石：给水下机位一点视差线索（纯沙地在水下是一片没有尺度的色块）。
        for (int i = 0; i < 9; ++i) {
            const float a = static_cast<float>(i) * 0.7f;
            const float r = 2.0f + 0.9f * static_cast<float>(i);
            cmds->DrawObject3D(
                pebble_mesh_, seabed_mat_,
                {r * std::cos(a), -state_.depth_m + 0.10f, -2.0f - r * std::sin(a)},
                {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                0.35f + 0.12f * static_cast<float>(i % 3));
        }
        DrawPier(cmds);
        if (!ship_.empty()) {
            cmds->DrawGltfObject(ship_, ShipCenter(), {0.0f, 1.0f, 0.0f},
                                 {kShipFrontX, 0.0f, kShipFrontZ}, ship_scale_);
        }
        DrawMan(cmds);

        // ★ 本 demo 的核心就这 20 行 ────────────────────────────────────────
        // 水 = 一份**世界配置**（没有"水面网格"）：谱 + 介质 + 界面层。
        //   BuildWater(WaterConfig) 把"风 8 m/s、涌 0.4 m/8 s"翻译成 8+64 条波（纯 CPU）；
        //   WaterCommand 每帧只改 time_s / 相机相关的东西 —— 谱是缓存的。
        {
            jpov::WaterCommand w;
            w.level_y = state_.level_y;
            w.depth_m = state_.depth_m;
            w.ior = 1.333f;
            w.skin = true;                       // 界面层：反射 / 折射 / 高光
            w.time_s = GetJPOVTime().elapsed_seconds;
            w.medium.enabled = true;             // 水体介质：吸收 + 单次散射
            w.medium.sigma_a = jpov::Vec3f{state_.sigma_a[0], state_.sigma_a[1],
                                           state_.sigma_a[2]};
            w.medium.sigma_s = {state_.sigma_s, state_.sigma_s, state_.sigma_s};
            w.medium.phase_g = 0.4f;
            // 水下照明衰减：只对水面以下的片元生效（直射 + 环境两项独立开）。
            w.attenuate_ambient = true;
            w.attenuate_sun = true;
            w.waves = waves_;                    // 由 BuildWater() 缓存好的谱
            w.ssr = jpov::DefaultWaterSsrConfig();
            w.ssr.resolution_scale = 1.0f / static_cast<float>(state_.ssr_downscale);
            cmds->water = w;
        }
        // ★ 核心结束 ────────────────────────────────────────────────────────
    }

private:
    // ── 资产 ─────────────────────────────────────────────────────────────
    void LoadShip() {
        ship_ = LoadGltf(asset_dir_ + "scene/scene_assets/dutch_ship.glb");
        if (ship_.empty() || !ship_.bounds_valid) {
            return;
        }
        // 按桅顶高度归一（资产原始单位未知，同 skylight 的约定）；吃水 1.6 m。
        const float h = ship_.bounds_max[1] - ship_.bounds_min[1];
        ship_scale_ = (h > 1.0e-6f) ? (kShipMastHeightM / h) : 1.0f;
        ship_base_y_ = -kShipDraftM - ship_scale_ * ship_.bounds_min[1];
    }

    void LoadMan() {
        man_obj_ = LoadGltf(asset_dir_ + "characters/mixamo_male.glb");
        if (man_obj_.empty()) {
            return;
        }
        const float h = man_obj_.bounds_max[1] - man_obj_.bounds_min[1];
        man_scale_ = (h > 1.0e-6f) ? (1.75f / h) : 1.0f;
        man_mesh_ = man_obj_.primitives[0].mesh_id;
        man_mat_ = man_obj_.primitives[0].material;
        std::vector<jpov::SkeletonType> types;
        if (jpov::LoadGltfSkeleton(asset_dir_ + "characters/mixamo_male.glb", &types) &&
            !types.empty()) {
            jpov::SkeletonType type = types[0];
            type.Validate();
            const std::vector<jpov::SkeletonPose> poses = {
                jpov::SkeletonPose::Identity(type.bone_count())};
            const int pose_count = static_cast<int>(poses.size());
            man_skel_ = RegisterUnfilledSkeletonManager(type, pose_count);
            for (int i = 0; i < jpov::SkeletonUploadSliceCount(type.bone_count(), pose_count);
                 ++i) {
                FillSkeletonManagerSlice(man_skel_, i, poses);
            }
        }
    }

    jpov::Vec3f ShipCenter() const {
        const float d = state_.ship_distance;
        return {kShipDirX * d, ship_base_y_ + state_.level_y, kShipDirZ * d};
    }

    void DrawPier(jpov::RenderCommandList* cmds) {
        // 木码头在近处 (+x, +z)，甲板高出水面 0.45 m：蓝人站在上面。
        const jpov::Vec3f base{kPierX, kDeckY, kPierZ};
        for (int i = 0; i < 5; ++i) {
            // 木板沿 X 排开（每条 2.2 m 长、0.9 m 宽，接缝 5 cm）。
            cmds->DrawObject3D(plank_mesh_, plank_mat_,
                               {base.x() + static_cast<float>(i - 2) * 0.92f, base.y(),
                                base.z()},
                               {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f});
        }
        // 六根桩：从水下 1.5 m 一直伸到甲板下方（std::array 的桩位固定，读起来像码头）。
        const float pile_x[3] = {-1.9f, 0.0f, 1.9f};
        for (float px : pile_x) {
            for (int sz = -1; sz <= 1; sz += 2) {
                cmds->DrawObject3D(piling_mesh_, plank_mat_,
                                   {base.x() + px, base.y() - 1.05f,
                                    base.z() + static_cast<float>(sz) * 0.95f},
                                   {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                                   /*scale=*/1.9f);
            }
        }
    }

    void DrawMan(jpov::RenderCommandList* cmds) {
        if (man_mesh_ == 0 || man_skel_ == 0) {
            return;
        }
        jpov::SkinnedInstanceState inst;
        inst.transform.center = {kPierX, kDeckY + 0.06f - man_scale_ * man_obj_.bounds_min[1],
                                 kPierZ};
        inst.transform.up = {0.0f, 1.0f, 0.0f};
        inst.transform.front = {-0.6f, 0.0f, -0.8f};   // 面向海面/帆船
        inst.transform.scale = man_scale_;
        inst.pose_a = 0;
        inst.pose_b = 0;
        inst.ratio = 0.0f;
        cmds->DrawMeshWithSkeleton(man_mesh_, man_skel_, man_mat_, {inst});
    }

    // ── 水：配置 → 谱（只在参数变化时重算）────────────────────────────────
    void RebuildWater() {
        water_cfg_.SetWind(state_.wind_speed, state_.wind_dir_deg * demo_shell::kDeg2Rad);
        water_cfg_.fetch_km = 250.0f;
        water_cfg_.swell.height_m = state_.swell_hs;
        water_cfg_.swell.period_s = state_.swell_period;
        water_cfg_.swell.dir_x = std::sin(20.0f * demo_shell::kDeg2Rad);
        water_cfg_.swell.dir_z = std::cos(20.0f * demo_shell::kDeg2Rad);
        water_cfg_.sigma_a = {state_.sigma_a[0], state_.sigma_a[1], state_.sigma_a[2]};
        water_cfg_.sigma_s = state_.sigma_s;
        water_cfg_.phase_g = 0.4f;
        water_cfg_.depth_m = state_.depth_m;
        water_cfg_.level_y = state_.level_y;
        jpov::water::BuildWater(water_cfg_, water_quality_, &waves_, &readout_);
        waves_.v2 = true;                    // 水皮固定走 V2（V1 已移除）
        waves_.v2_sample_count = state_.v2_samples;
    }

    // 质量档：水皮每像素采样数（1/2/4）与 SSR 降采样（1/N）一起动。
    void AddQualityPreset() {
        switch (state_.quality) {
            case 0: state_.v2_samples = 1; state_.ssr_downscale = 3; break;
            case 2: state_.v2_samples = 4; state_.ssr_downscale = 1; break;
            default: state_.v2_samples = 2; state_.ssr_downscale = 2; break;
        }
        RebuildWater();
    }

    void ApplyView(View view) {
        state_.view = static_cast<int>(view);
        switch (view) {
            case View::kSurface:
                camera_ = demo_shell::OrbitCamera{0.14f, 0.62f, 50.0f, 45.0f,
                                                  {0.0f, 1.5f, -22.0f}};
                break;
            case View::kUnder:
                // 相机在水面以下 1.2 m：向上看 Snell 窗 + 全反射。
                camera_ = demo_shell::OrbitCamera{-0.22f, 0.35f, 10.0f, 55.0f,
                                                  {0.0f, -0.8f, -5.0f}};
                camera_.target = {0.0f, -3.0f, -8.0f};
                break;
            case View::kNear:
                camera_ = demo_shell::OrbitCamera{0.22f, 0.55f, 7.0f, 45.0f,
                                                  {kPierX, 0.9f, kPierZ}};
                break;
        }
    }

    void DrawPanel(const jpov::InputSnapshot& input,
                   const jpov::WindowInfo& winfo,
                   jpov::RenderCommandList* cmds) {
        if (!panel_.Begin(input, winfo, "JPOV 全局水 Demo", "JPOV Water Demo",
                          /*content_rows=*/6)) {
            panel_.End(cmds);
            return;
        }
        // Slider 没有返回值 ⇒ 先拍快照，拖完之后比一次；只有真正变了才重建谱
        //（BuildWater 是纯 CPU，但每帧算 72 条波仍是无意义的浪费）。
        const float before[7] = {state_.wind_speed, state_.wind_dir_deg, state_.swell_hs,
                                 state_.swell_period, state_.level_y, state_.sigma_a[0],
                                 state_.sigma_a[1]};
        panel_.Slider(0, 0, "风速 m/s", "Wind m/s", &state_.wind_speed, 0.0f,
                      16.0f, 1, "Hs 随风²", "Hs ∝ U²");
        panel_.Slider(1, 0, "风向 °", "Wind dir", &state_.wind_dir_deg, 0.0f,
                      360.0f, 0, "吹向", "toward");
        panel_.Slider(2, 0, "涌 波高 m", "Swell Hs", &state_.swell_hs, 0.0f,
                      1.5f, 2, "0 = 无涌", "0 = none");
        panel_.Slider(3, 0, "涌 周期 s", "Swell period", &state_.swell_period,
                      4.0f, 16.0f, 1, "长周期 = 长波", "longer = longer");
        panel_.Slider(4, 0, "水位 m", "Water level", &state_.level_y, -2.0f,
                      3.0f, 2, "切换水下水上", "up/down");

        panel_.Slider(0, 1, "吸收 R 1/m", "Absorb R", &state_.sigma_a[0],
                      0.0f, 1.5f, 3, "红衰减最快", "red dies first");
        panel_.Slider(1, 1, "吸收 G 1/m", "Absorb G", &state_.sigma_a[1],
                      0.0f, 0.4f, 3, "绿", "green");
        panel_.Slider(2, 1, "浑浊 σs 1/m", "Scatter", &state_.sigma_s,
                      0.0f, 0.5f, 3, "越大越浑", "turbidity");
        const std::vector<const char*> views = {panel_.Tr("水上", "surface"),
                                                panel_.Tr("水下", "underwater"),
                                                panel_.Tr("近景", "near")};
        if (panel_.Combo(3, 1, "机位（1-3）", "Camera (1-3)", &state_.view, views)) {
            ApplyView(static_cast<View>(state_.view));
        }
        panel_.Slider(4, 1, "曝光 EV", "Exposure EV", &state_.ev, -3.0f, 2.0f, 2,
                      "2^EV", "2^EV");

        const float after[7] = {state_.wind_speed, state_.wind_dir_deg, state_.swell_hs,
                                state_.swell_period, state_.level_y, state_.sigma_a[0],
                                state_.sigma_a[1]};
        bool rebuild = false;
        for (int i = 0; i < 7; ++i) {
            rebuild |= (before[i] != after[i]);
        }
        if (rebuild || before_sigma_s_ != state_.sigma_s) {
            before_sigma_s_ = state_.sigma_s;
            RebuildWater();
        }
        // 只读摘要：把 WaterConfig 的物理量直接摆出来（教学：滑条 → 物理量）。
        char readout[160];
        std::snprintf(readout, sizeof(readout),
                      "Hs %.2f m   Tp %.1f s   λp %.1f m   slope %.3f",
                      readout_.hs_total_m, readout_.period_s, readout_.lambda_peak_m,
                      readout_.rms_slope);
        const std::vector<const char*> quality = {panel_.Tr("低", "low"),
                                                  panel_.Tr("中", "medium"),
                                                  panel_.Tr("高", "high")};
        const int before_quality = state_.quality;
        panel_.Combo(5, 0, "质量档", "Quality", &state_.quality, quality);
        if (before_quality != state_.quality) {
            AddQualityPreset();
        }
        panel_.Label(readout, panel_.ColX(1), panel_.RowY(5), panel_.ColW());
        panel_.End(cmds);
    }

    struct State {
        float wind_speed = 8.0f;
        float wind_dir_deg = 34.0f;
        float swell_hs = 0.4f;
        float swell_period = 8.0f;
        float level_y = 0.0f;
        float depth_m = 3.5f;
        float sigma_a[3] = {0.50f, 0.054f, 0.014f};
        float sigma_s = 0.04f;
        float ev = 0.0f;
        int quality = 1;   // 0 低 / 1 中 / 2 高（同时改水皮采样数 + SSR 降采样）
        int v2_samples = 2;
        int ssr_downscale = 2;
        float ship_distance = kShipDistanceM;
        int view = 0;
        float sun_elev = 9.0f;
    };

    static constexpr float kShipMastHeightM = 24.0f;
    static constexpr float kShipDraftM = 1.6f;
    static constexpr float kShipDirX = -0.5547f;
    static constexpr float kShipDirZ = -0.8321f;
    static constexpr float kShipFrontX = -0.55f;
    static constexpr float kShipFrontZ = 0.835f;
    static constexpr float kShipDistanceM = 72.0f;
    static constexpr float kPierX = 6.0f;
    static constexpr float kPierZ = 3.0f;
    static constexpr float kDeckY = 0.45f;

    std::string asset_dir_;
    uint32_t seabed_mesh_ = 0;
    uint32_t plank_mesh_ = 0;
    uint32_t pebble_mesh_ = 0;
    uint32_t piling_mesh_ = 0;
    jpov::PBRMaterial seabed_mat_;
    jpov::PBRMaterial plank_mat_;

    jpov::GltfObject ship_;
    float ship_scale_ = 1.0f;
    float ship_base_y_ = 0.0f;

    jpov::GltfObject man_obj_;
    uint32_t man_mesh_ = 0;
    uint32_t man_skel_ = 0;
    jpov::PBRMaterial man_mat_;
    float man_scale_ = 1.0f;

    jpov::water::WaterConfig water_cfg_;
    jpov::water::WaterQuality water_quality_;
    jpov::WaterWaves waves_;
    jpov::water::WaterReadout readout_;

    demo_shell::Panel panel_;
    demo_shell::OrbitCamera camera_;
    State state_;
    float before_sigma_s_ = 0.04f;
};

const char* kUsage =
    "用法:\n"
    "  water_demo                      交互窗口（右键拖拽 / 滚轮 / 1-3 切机位）\n"
    "  water_demo --capture out.png    headless 单帧截图（无面板）\n"
    "  water_demo --ui-capture out.png headless 单帧，保留面板\n"
    "  water_demo --size 900x600       窗口/截图尺寸\n"
    "  water_demo --lang en            启动语言\n"
    "  water_demo --view 1             机位：0 水上 / 1 水下 / 2 近景\n"
    "  water_demo --selfcheck          确定性自检（stdout JSON）\n";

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
    cfg.title = "JPOV Demo — Water";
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

    WaterDemo app(cfg);
    app.Init();
    app.Setup(panel_available, exe_dir);
    app.SetLanguage(cli.lang);
    app.SetView(cli.view);
    if (headless && (!cli.ui_capture || cli.panel_off)) {
        app.SetPanelVisible(false);
    }
    app.SetPanelCollapsed(cli.collapsed);

    if (cli.selfcheck) {
        demo_shell::SelfCheck check("water");
        check.Check("panel_fonts", panel_available);
        check.Check("ship_loaded", app.ship_loaded());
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
