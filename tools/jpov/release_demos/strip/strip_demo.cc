// JPOV Feature Demo — 半透明条带（Strip3D：拖尾 / 光带 / 玻璃壳）
//
// 这个 demo 回答的问题是：**半透明的东西（拖尾、光带、薄膜）怎么在 3D 里正确合成？**
// 条带是一条双轨带：给中心线两侧各一串点，引擎按逐点颜色 / 纹理 / 宽度剖面画出来。
//
// 三个教学点：
//   ① **混合集合是物理**：kCoverage（吸收介质，挡后面）vs kEmissive（加法，只发光不挡）；
//   ② **采样数是拓扑**：4/8/16/32 点描述同一条曲线，像素语义完全相同，只是"能弯几次"；
//   ③ **玻璃 = 覆盖集 + fresnel + 天光**：正对看透、掠射有亮边，缸壁会跟着天光变。
//
// 交互：右键拖拽 = 转视角，滚轮 = 缩放，Tab = 面板，F3 = JPOV 调试 HUD（默认开）。
//
// 构建：tools/jpov/release_demos/strip/build_demo.sh

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <array>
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
    int mode = 0;   // --mode 0|1|2：截「三条带 / 采样对比 / 混合集合」三张验收图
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
        } else if (std::strcmp(arg, "--mode") == 0) {
            if (!next(&value)) return false;
            out->mode = std::atoi(value);
            if (out->mode < 0 || out->mode > 2) {
                std::fprintf(stderr, "非法 --mode: %s（0 / 1 / 2）\n", value);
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

// 场景模式（互斥：默认画面不许是"什么都有"的汤 —— 设计文档 §8 第 6 条）。
enum class Mode { kRibbons = 0, kSampling = 1, kBlend = 2 };

// 宽度方向的 alpha 剖面（9 个 knot，片元里逐像素求值）：
//   柔边 = 两侧衰减到 0；硬边 = 全 1。
constexpr std::array<float, jpov::kStripProfileKnots> kSoftProfile = {
    0.0f, 0.35f, 0.80f, 1.0f, 1.0f, 1.0f, 0.80f, 0.35f, 0.0f};
constexpr std::array<float, jpov::kStripProfileKnots> kHardProfile = {
    1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};

// ── 采样一条曲线 → N 点双轨条带 ───────────────────────────────────────────
// 曲线是"中心线" p(u)，u∈[0,1]；左右轨 = p ± side·half_w，
// side = normalize(cross(切向, up))。段间插值方式（折线/平滑）由 batch 决定，
// 这里只给"点"—— kSmooth 的控制点语义与 kPolyline 的顶点语义**同一份数据**。
using CurveFn = jpov::Vec3f (*)(float u);
using PointColorFn = jpov::Color (*)(float u);

inline jpov::Vec3f Normalize(const jpov::Vec3f& v);
inline jpov::Vec3f Cross(const jpov::Vec3f& a, const jpov::Vec3f& b);

template <int N, typename StripT>
StripT SampleStrip(CurveFn curve, float half_w, PointColorFn color,
                   const std::array<float, jpov::kStripProfileKnots>& profile) {
    StripT strip;
    strip.point_count = static_cast<uint32_t>(N);
    for (int i = 0; i < N; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(N - 1);
        const float e = 1.0e-3f;
        const jpov::Vec3f p = curve(u);
        const jpov::Vec3f tangent = Normalize(curve(std::min(u + e, 1.0f)) -
                                              curve(std::max(u - e, 0.0f)));
        const jpov::Vec3f side = Normalize(Cross(tangent, {0.0f, 1.0f, 0.0f}));
        strip.left[static_cast<size_t>(i)] = p + side * half_w;
        strip.right[static_cast<size_t>(i)] = p - side * half_w;
        strip.point_color[static_cast<size_t>(i)] = color(u);
    }
    strip.width_profile = profile;
    return strip;
}

template <typename StripT, typename BatchT>
void AddStrip(BatchT* batch, StripT strip) {
    batch->strips.push_back(strip);
}

inline jpov::Vec3f Normalize(const jpov::Vec3f& v) {
    const float len = std::sqrt(v.x() * v.x() + v.y() * v.y() + v.z() * v.z());
    return (len > 1.0e-8f) ? jpov::Vec3f{v.x() / len, v.y() / len, v.z() / len}
                           : jpov::Vec3f{0.0f, 1.0f, 0.0f};
}

inline jpov::Vec3f Cross(const jpov::Vec3f& a, const jpov::Vec3f& b) {
    return {a.y() * b.z() - a.z() * b.y(),
            a.z() * b.x() - a.x() * b.z(),
            a.x() * b.y() - a.y() * b.x()};
}

// ── 三条演示曲线（世界坐标，相机从 +z 看）─────────────────────────────────
inline jpov::Vec3f WaveCurve(float u) {
    const float x = -6.0f + 6.0f * u;
    return {x, 2.6f + 0.55f * std::sin(u * 6.283185307179586f * 1.5f), 0.0f};
}

inline jpov::Vec3f HelixCurve(float u) {
    const float a = u * 6.283185307179586f * 1.6f;
    return {-4.5f + 3.0f * u, 1.5f + 0.55f * std::sin(a), 0.55f * std::cos(a)};
}

// 采样对比专用：4 m 宽的正弦，4/8/16/32 点都采样这一条。
// 4 个点只能是折线（3 段），32 个点几乎看不出多边形 —— 这就是"采样数是拓扑"。
inline jpov::Vec3f SamplingCurve(float u) {
    const float x = -2.0f + 4.0f * u;
    return {x, 0.45f * std::sin(u * 6.283185307179586f), 0.0f};
}

inline jpov::Vec3f ArcCurve(float u) {
    const float a = (u - 0.5f) * 2.2f;
    return {3.0f * std::sin(a), 0.55f + 0.9f * std::cos(a) - 0.9f * std::cos(1.1f),
            0.0f};
}

// 逐点透明度：波最实、螺旋中、弧最淡（与 batch 级浓度配合，演示"一个 batch 里多条不同浓度"）。
inline jpov::Color WaveColor(float u) { return {1.0f, 1.0f, 1.0f, 1.0f - 0.15f * u}; }
inline jpov::Color HelixColor(float) { return {1.0f, 1.0f, 1.0f, 0.62f}; }
inline jpov::Color ArcColor(float) { return {1.0f, 1.0f, 1.0f, 0.45f}; }

class StripDemo : public JPOV {
public:
    using JPOV::JPOV;

    void Setup(bool panel_available, const std::string& asset_dir) {
        (void)asset_dir;  // 资产按 exe 同级目录解析（FindAsset），这里只是保持与其它 demo 同签名
        ground_mesh_ = RegisterMesh(demo_shell::GroundQuad(5000.0f));
        ground_mat_ = demo_shell::GrayMaterial(0.30f, 0.0f, 0.95f);
        box_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.45f, 0.45f, 0.45f));
        box_mat_ = demo_shell::GrayMaterial(0.45f, 0.0f, 0.75f);
        // 条带纹理：19 KB 的彩色横条；mipmap + repeat（条带 UV 沿长度 0..1 平铺）。
        const std::string tex = demo_shell::FindAsset("strip/ribbon_test.png");
        if (!tex.empty()) {
            jpov::TextureOptions opts;
            opts.mipmap = true;
            opts.repeat = true;
            ribbon_tex_ = RegisterTexture(tex, opts);
        }
        const std::string plant = demo_shell::FindAsset("scene/scene_assets/houseplant.glb");
        if (!plant.empty()) {
            plant_ = LoadGltf(plant);
        }
        panel_.Setup(this, panel_available);
    }

    void SetPanelVisible(bool visible) { panel_.set_visible(visible); }
    void SetPanelCollapsed(bool collapsed) { panel_.set_collapsed(collapsed); }
    void SetLanguage(Lang lang) { panel_.set_lang(lang); }
    void SetMode(int mode) { state_.mode = mode; }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        camera_.ApplyInput(input, winfo, 2.0f, 40.0f);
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
        demo_shell::ApplyDefaultSky(cmds, /*elev=*/40.0f, /*azim=*/215.0f,
                                    /*turbidity=*/2.2f, /*intensity=*/1.0f,
                                    /*env_scale=*/0.4f);
        const jpov::SkyCommand& sky = *cmds->sky;
        cmds->tone_mapping = true;   // 条带在 tone map 之前的线性 HDR 域合成

        cmds->DrawObject3D(ground_mesh_, ground_mat_, {0.0f, 0.0f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, box_mat_, {6.2f, 0.45f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        if (!plant_.empty()) {
            cmds->DrawGltfObject(plant_, {3.6f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f},
                                 {0.0f, 0.0f, 1.0f}, 1.6f);
        }

        // ★ 本 demo 的核心就这 20 行 ────────────────────────────────────────
        // 条带的全部参数只有三层：
        //   per-instance（Strip16）：left/right 几何 + 逐点 RGBA + 9-knot 宽度剖面；
        //   per-batch（批类型）：纹理 / 混合集合 / 软深度 / 插值方式 / fresnel / 天光；
        //   一个 batch = **一次 draw call**（同一批里可以有上千条带）。
        // 混合集合选错是"物理错了"而不是"颜色差一点"：
        //   kCoverage = 吸收介质（挡住后面的东西）；kEmissive = 发光介质（只做加法）。
        const Mode mode = static_cast<Mode>(state_.mode);
        if (mode == Mode::kRibbons) {
            EmitRibbonBatch(cmds, sky);
        } else if (mode == Mode::kSampling) {
            EmitSamplingBatches(cmds);
        } else {
            EmitBlendBatches(cmds);
        }
        // ★ 核心结束 ────────────────────────────────────────────────────────
    }

private:
    void EmitRibbonBatch(jpov::RenderCommandList* cmds, const jpov::SkyCommand& sky) {
        const std::array<float, jpov::kStripProfileKnots> profile =
            state_.soft_edges ? kSoftProfile : kHardProfile;
        jpov::TranslucentStrip16Batch batch;
        batch.texture_id = state_.use_texture ? ribbon_tex_ : 0;
        batch.blend = jpov::StripBlend::kCoverage;
        batch.geometry = state_.smooth ? jpov::StripInterpolation::kSmooth
                                       : jpov::StripInterpolation::kPolyline;
        if (state_.soft_depth) {
            batch.soft_depth_m = 0.35f;
        }
        if (state_.fresnel) {
            jpov::StripFresnel f;
            f.f0 = 0.04f;
            f.power = 5.0f;
            f.strength = 1.0f;
            f.graze_alpha = 0.85f;
            batch.fresnel = f;
        }
        if (state_.sky_light) {
            jpov::StripSkyLight light;
            light.tricolor = sky.AmbientTricolor();
            light.ambient_scale = 1.0f;
            light.sun_direction = sky.sun_dir;
            light.sun_color = {sky.SunDirectionalColor().r, sky.SunDirectionalColor().g,
                               sky.SunDirectionalColor().b};
            light.sun_intensity = sky.SunDirectionalIntensity();
            light.injection = 0.85f;
            batch.sky_light = light;
        }
        AddStrip(&batch, SampleStrip<jpov::kStripSampleCount, jpov::Strip16>(
                             WaveCurve, 0.28f, WaveColor, profile));
        AddStrip(&batch, SampleStrip<jpov::kStripSampleCount, jpov::Strip16>(
                             HelixCurve, 0.20f, HelixColor, profile));
        AddStrip(&batch, SampleStrip<jpov::kStripSampleCount, jpov::Strip16>(
                             ArcCurve, 0.34f, ArcColor, profile));
        cmds->DrawStrip16Batch(std::move(batch));

        // 玻璃缸：一圈 16 点的闭合条带（15 段覆盖 360°，最后一点回到起点）。
        // 注意 kSmooth + fresnel 的配合：平滑 pass 用解析法线，边反才是"真柔和"。
        if (state_.tank) {
            jpov::TranslucentStrip16Batch tank;
            tank.texture_id = 0;   // 纯色：贴图横条会把边反盖成花纹
            tank.blend = jpov::StripBlend::kCoverage;
            tank.geometry = jpov::StripInterpolation::kSmooth;
            tank.soft_depth_m = 0.25f;
            jpov::StripFresnel f;
            f.f0 = 0.04f;
            f.power = 5.0f;
            f.strength = 1.0f;
            f.graze_alpha = 0.22f;
            tank.fresnel = f;
            jpov::StripSkyLight light;
            light.tricolor = sky.AmbientTricolor();
            light.sun_direction = sky.sun_dir;
            light.sun_color = {sky.SunDirectionalColor().r, sky.SunDirectionalColor().g,
                               sky.SunDirectionalColor().b};
            light.sun_intensity = sky.SunDirectionalIntensity();
            light.injection = 0.18f;
            tank.sky_light = light;

            jpov::Strip16 ring;
            ring.point_count = jpov::kStripSampleCount;
            const float r = 1.25f;
            const float h = 2.6f;
            for (int i = 0; i < jpov::kStripSampleCount; ++i) {
                const float a = 6.283185307179586f * static_cast<float>(i) / 15.0f;
                const float x = 3.6f + r * std::cos(a);
                const float z = r * std::sin(a);
                const jpov::Color c{1.0f, 1.0f, 1.0f, state_.tank_opacity};
                ring.left[static_cast<size_t>(i)] = {x, h, z};
                ring.right[static_cast<size_t>(i)] = {x, 0.0f, z};
                ring.point_color[static_cast<size_t>(i)] = c;
            }
            ring.width_profile = kHardProfile;
            tank.strips.push_back(ring);
            cmds->DrawStrip16Batch(std::move(tank));
        }
    }

    // 同一根曲线、同一份材质，只换采样数：4 / 8 / 16 / 32（四批 = 四次 draw）。
    // 4 点档放最前面（最粗的折线最容易看清），往后依次加密。
    void EmitSamplingBatches(jpov::RenderCommandList* cmds) {
        const std::array<float, jpov::kStripProfileKnots> profile =
            state_.soft_edges ? kSoftProfile : kHardProfile;
        // 采样对比**不用纹理**：ribbon 素材只有上下两条彩色边、中间透明，
        // 用它会把「折线/平滑」的几何差异藏起来。这里要的是纯色面。
        const uint32_t tex = 0;
        const jpov::StripInterpolation geometry =
            state_.smooth ? jpov::StripInterpolation::kSmooth
                          : jpov::StripInterpolation::kPolyline;
        const float ys[4] = {0.55f, 1.55f, 2.55f, 3.55f};  // 四行竖排：同一曲线、只换采样数
        jpov::TranslucentStrip4Batch b4;
        jpov::TranslucentStrip8Batch b8;
        jpov::TranslucentStrip16Batch b16;
        jpov::TranslucentStrip32Batch b32;
        b4.texture_id = tex; b8.texture_id = tex; b16.texture_id = tex; b32.texture_id = tex;
        b4.geometry = geometry; b8.geometry = geometry;
        b16.geometry = geometry; b32.geometry = geometry;
        c4_ = SampleStrip<jpov::kStrip4SampleCount, jpov::Strip4>(
            SamplingCurve, 0.22f, WaveColor, profile);
        c8_ = SampleStrip<jpov::kStrip8SampleCount, jpov::Strip8>(
            SamplingCurve, 0.22f, WaveColor, profile);
        c16_ = SampleStrip<jpov::kStripSampleCount, jpov::Strip16>(
            SamplingCurve, 0.22f, WaveColor, profile);
        c32_ = SampleStrip<jpov::kStrip32SampleCount, jpov::Strip32>(
            SamplingCurve, 0.22f, WaveColor, profile);
        ShiftY(&c4_, ys[0]);
        ShiftY(&c8_, ys[1]);
        ShiftY(&c16_, ys[2]);
        ShiftY(&c32_, ys[3]);
        b4.strips.push_back(c4_);
        b8.strips.push_back(c8_);
        b16.strips.push_back(c16_);
        b32.strips.push_back(c32_);
        cmds->DrawStrip4Batch(std::move(b4));
        cmds->DrawStrip8Batch(std::move(b8));
        cmds->DrawStrip16Batch(std::move(b16));
        cmds->DrawStrip32Batch(std::move(b32));
    }

    // 同一块「帘子」：左边覆盖集（把后面的方块按 α 挡掉），右边加法集（自己发光、
    // 不挡后面的方块）。帘子 = 竖直方向的 16 点条带，宽 1.2 m、高 2.0 m。
    void EmitBlendBatches(jpov::RenderCommandList* cmds) {
        // 方块在帘子后面 1.2 m：覆盖集帘子会把它们压暗/挡住，加法集帘子挡不住。
        cmds->DrawObject3D(box_mesh_, box_mat_, {-4.0f, 0.45f, -1.2f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, box_mat_, {4.0f, 0.45f, -1.2f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});

        jpov::TranslucentStrip16Batch coverage;
        coverage.texture_id = 0;
        coverage.blend = jpov::StripBlend::kCoverage;
        coverage.strips.push_back(MakeCurtain(-4.0f, /*alpha=*/0.55f,
                                              /*hdr=*/{0.75f, 0.82f, 0.95f}));
        cmds->DrawStrip16Batch(std::move(coverage));

        jpov::TranslucentStrip16Batch emissive;
        emissive.texture_id = 0;
        emissive.blend = jpov::StripBlend::kEmissive;
        // 加法集没有"增益旋钮"：亮度直接写进逐点颜色（HDR，>1 才吃得到 bloom/tonemap）。
        emissive.strips.push_back(MakeCurtain(4.0f, /*alpha=*/0.55f,
                                              /*hdr=*/{3.2f, 1.4f, 0.5f}));
        cmds->DrawStrip16Batch(std::move(emissive));
    }

    static jpov::Strip16 MakeCurtain(float x, float alpha, const jpov::Vec3f& hdr) {
        jpov::Strip16 strip;
        strip.point_count = jpov::kStripSampleCount;
        constexpr float kHalfW = 0.6f;
        constexpr float kHeight = 2.0f;
        for (int i = 0; i < jpov::kStripSampleCount; ++i) {
            const float t = static_cast<float>(i) / 15.0f;
            const float y = kHeight * t;
            // 上边缘稍微淡出，避免"一刀切"的顶边。
            const float fade = (t > 0.9f) ? (1.0f - (t - 0.9f) * 10.0f) : 1.0f;
            strip.left[static_cast<size_t>(i)] = {x - kHalfW, y, 0.0f};
            strip.right[static_cast<size_t>(i)] = {x + kHalfW, y, 0.0f};
            // 夹到 [0,1]：fade 在 t=1 处理论上是 0，浮点会算出 -1e-7，
            // 而 ValidateStripSamples 对 α 的范围检查是严格的（不会替你容错）。
            strip.point_color[static_cast<size_t>(i)] = {
                hdr.x(), hdr.y(), hdr.z(),
                std::clamp(alpha * fade, 0.0f, 1.0f)};
        }
        strip.width_profile = kSoftProfile;
        return strip;
    }

    // 采样对比用的小工具：整条带沿某个轴平移（点都在世界空间，本层不做变换）。
    template <typename StripT>
    static void ShiftY(StripT* s, float dy) {
        for (auto& p : s->left) p = {p.x(), p.y() + dy, p.z()};
        for (auto& p : s->right) p = {p.x(), p.y() + dy, p.z()};
    }
    template <typename StripT>
    static void ShiftX(StripT* s, float dx) {
        for (auto& p : s->left) p = {p.x() + dx, p.y(), p.z()};
        for (auto& p : s->right) p = {p.x() + dx, p.y(), p.z()};
    }

    void DrawPanel(const jpov::InputSnapshot& input,
                   const jpov::WindowInfo& winfo,
                   jpov::RenderCommandList* cmds) {
        // 面板高度随场景变：每个场景只给**它真正消费**的开关（Danis 2026-12-10）。
        // 三个场景消费的 batch 参数各不相同（见 Emit* 函数）：
        //   0 三条带 + 玻璃缸：纹理/柔边/平滑/软深度 + 边反/天光/缸；
        //   1 采样 A/B：只用 柔边 + 平滑（其余开关对画面零影响）；
        //   2 覆盖集 vs 加法集：帘子参数写死，所有开关都不适用。
        const Mode mode = static_cast<Mode>(state_.mode);
        // 行数 = 场景下拉 + 该场景实际画出来的控件行。少算一行就会溢出底板
        // （采样场景的两个 toggle 曾经画到第 3 行，底板只按 2 行算）。
        int content_rows = 5;
        if (mode == Mode::kSampling) {
            content_rows = 3;   // 下拉 + 柔边 + 平滑
        } else if (mode == Mode::kBlend) {
            content_rows = 2;   // 下拉 + 说明文字
        }
        if (!panel_.Begin(input, winfo, "JPOV 半透明条带 Demo",
                          "JPOV Translucent Strip Demo", content_rows)) {
            panel_.End(cmds);
            return;
        }
        const std::vector<const char*> modes = {
            panel_.Tr("三条带 + 玻璃缸", "ribbons + glass"),
            panel_.Tr("采样 A/B 4/8/16/32", "sampling 4/8/16/32"),
            panel_.Tr("覆盖集 vs 加法集", "coverage vs emissive")};
        panel_.Combo(0, 0, "场景", "Scene", &state_.mode, modes);

        // 注意：Combo 在本帧内可能刚改了 state_.mode；布局高度用的是本帧开头的
        // 旧值（下一帧就对齐），这里仍按旧 mode 画，避免控件溢出已算好的底板。
        if (mode == Mode::kRibbons) {
            panel_.Check(1, 0, "使用纹理", "Texture", &state_.use_texture);
            panel_.Check(2, 0, "柔边剖面", "Soft edges", &state_.soft_edges);
            panel_.Check(3, 0, "平滑插值", "Smooth", &state_.smooth);
            panel_.Check(4, 0, "软深度", "Soft depth", &state_.soft_depth);

            panel_.Check(0, 1, "玻璃边反", "Fresnel", &state_.fresnel);
            panel_.Check(1, 1, "条带吃天光", "Sky light", &state_.sky_light);
            panel_.Check(2, 1, "玻璃缸", "Glass tank", &state_.tank);
            // 缸壁透明度只在玻璃缸打开时才有意义。
            if (state_.tank) {
                panel_.Slider(3, 1, "缸壁 α", "Wall alpha", &state_.tank_opacity,
                              0.0f, 1.0f, 2, "0=全透", "0 clear");
            }
        } else if (mode == Mode::kSampling) {
            // 采样对比**不使用**纹理/软深度/边反/天光/缸：它们在这个场景里
            // 不起作用，显示了只会让人以为“拖了没反应”。
            panel_.Check(1, 0, "柔边剖面", "Soft edges", &state_.soft_edges);
            panel_.Check(2, 0, "平滑插值", "Smooth", &state_.smooth);
        } else {
            panel_.Label(panel_.Tr("该场景为固定对照，无可调参数",
                                   "fixed A/B scene, no controls"),
                         panel_.ColX(0), panel_.RowY(1), panel_.ColW());
        }
        panel_.End(cmds);
    }

    struct State {
        int mode = 0;
        bool use_texture = false;  // 默认纯色（ribbon 素材只有上下两条彩边，开它看不出面）
        bool soft_edges = true;
        bool smooth = true;
        bool soft_depth = true;
        bool fresnel = true;
        bool sky_light = true;
        bool tank = true;
        float tank_opacity = 0.08f;
    };

    uint32_t ground_mesh_ = 0;
    uint32_t box_mesh_ = 0;
    uint32_t ribbon_tex_ = 0;
    jpov::PBRMaterial ground_mat_;
    jpov::PBRMaterial box_mat_;
    jpov::GltfObject plant_;

    // 采样对比的四个临时条带（避免每帧重新分配；内容每帧重算）。
    jpov::Strip4 c4_;
    jpov::Strip8 c8_;
    jpov::Strip16 c16_;
    jpov::Strip32 c32_;

    demo_shell::Panel panel_;
    demo_shell::OrbitCamera camera_{/*phi=*/0.22f, /*theta=*/0.18f,
                                    /*radius=*/11.0f, /*fov=*/42.0f,
                                    /*target=*/{1.0f, 1.6f, 0.0f}};
    State state_;
};

const char* kUsage =
    "用法:\n"
    "  strip_demo                      交互窗口（右键拖拽 / 滚轮缩放）\n"
    "  strip_demo --capture out.png    headless 单帧截图（无面板）\n"
    "  strip_demo --ui-capture out.png headless 单帧，保留面板\n"
    "  strip_demo --size 900x600       窗口/截图尺寸\n"
    "  strip_demo --lang en            启动语言\n"
    "  strip_demo --mode 1             场景：0 三条带 / 1 采样 A/B / 2 混合集合\n"
    "  strip_demo --selfcheck          确定性自检（stdout JSON）\n";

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
    cfg.title = "JPOV Demo — Strip";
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

    StripDemo app(cfg);
    app.Init();
    app.Setup(panel_available, exe_dir);
    app.SetLanguage(cli.lang);
    app.SetMode(cli.mode);
    if (headless && (!cli.ui_capture || cli.panel_off)) {
        app.SetPanelVisible(false);
    }
    app.SetPanelCollapsed(cli.collapsed);

    if (cli.selfcheck) {
        demo_shell::SelfCheck check("strip");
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
