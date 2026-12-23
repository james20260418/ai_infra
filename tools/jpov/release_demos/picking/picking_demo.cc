// JPOV Feature Demo — 拾取与高亮（picking / outline）
//
// 这个 demo 回答的问题是：**点一下屏幕，怎么知道点到了谁？怎么把「选中的东西」标出来？**
// 场景里有三种不同的 3D renderer，它们共用同一套拾取语义：
//   ① 普通 object3d（两张凳子，各自一条 draw command）；
//   ② 静态实例（四只木箱，一次 instanced draw）；
//   ③ 蒙皮（两个蓝人 T-pose，一次 skinned instanced draw）。
//
// 三个教学点：
//   ① **picking_id 是「逐物体 / 逐实例」的**：>0 才可拾取；点中后下一帧读到同一个值。
//   ② **描边是屏空间恒定像素宽**：物体远近、大小都不改变边框粗细。
//   ③ **描边不受遮挡裁切**：后排一只木箱被前景凳子挡住一半 —— 选中它，边框仍然完整
//      （高亮 pass 画的是完整外包络，不是「只画可见像素」）。
//
// 交互：左键点击 = 选中 / 取消（可多选），右键拖拽 = 转视角，滚轮 = 缩放，
//       Tab = 面板，F3 = JPOV 调试 HUD（默认开）。
//
// 构建：tools/jpov/release_demos/picking/build_demo.sh

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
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
    const char* highlight_ids = nullptr;  // "--highlight 101,201"：截图时预选（无鼠标也能出验收图）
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
        } else if (std::strcmp(arg, "--highlight") == 0) {
            if (!next(&value)) return false;
            out->highlight_ids = value;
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

    bool Button(int row, int col, const char* zh, const char* en) {
        return ui_.Button(Tr(zh, en), Cell(row, col));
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
    // 天球「地平线以下」的颜色默认是深蓝灰（0.05,0.06,0.08）。地面再大，画面里
    // 仍会在地平线附近留一条 1~2 px 的天球缝；把它调成与地面同量级的灰，
    // 缝就退化成远景雾色，而不是一条深色横线。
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

// ── 拾取 id 分段（>0 才可拾取；三大 renderer 各占一段，便于从 HUD 读出来）──
constexpr uint32_t kIdManBase = 101;     // 蒙皮：101..102
constexpr uint32_t kIdCrateBase = 201;   // 静态实例：201..204
constexpr uint32_t kIdStoolBase = 301;   // object3d：301..302

constexpr float kGroundHalf = 5000.0f;  // 远大于可见范围：地面边缘不能出现在画面里

// 一个摆好的 gltf 道具（object3d 路径：每个是独立 draw command，可单独高亮）。
struct Prop {
    jpov::GltfObject obj;
    jpov::Vec3f center;
    float scale = 1.0f;
    uint32_t id = 0;
};

class PickingDemo : public JPOV {
public:
    using JPOV::JPOV;

    void Setup(bool panel_available, const char* asset_dir) {
        asset_dir_ = asset_dir;
        ground_mesh_ = RegisterMesh(demo_shell::GroundQuad(kGroundHalf));
        ground_mat_ = demo_shell::GrayMaterial(0.30f, 0.0f, 0.95f);

        LoadMan();
        LoadCrates();
        LoadStools();
        panel_.Setup(this, panel_available);
    }

    void SetPanelVisible(bool visible) { panel_.set_visible(visible); }
    void SetPanelCollapsed(bool collapsed) { panel_.set_collapsed(collapsed); }
    void SetLanguage(Lang lang) { panel_.set_lang(lang); }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        camera_.ApplyInput(input, winfo, 4.0f, 40.0f);
        if (input.GetKey(jpov::KeyCode::Tab).IsClick()) {
            panel_.set_visible(!panel_.visible());
        }

        // 拾取结果有一帧延迟：上一帧发起查询，本帧读结果并切换高亮。
        if (awaiting_pick_) {
            const jpov::PickResult& result = last_pick();
            if (result.hit) {
                const auto it = highlighted_.find(result.picking_id);
                if (it == highlighted_.end()) {
                    highlighted_.insert(result.picking_id);
                } else {
                    highlighted_.erase(it);
                }
            }
            awaiting_pick_ = false;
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
                                    /*env_scale=*/0.5f);

        // ★ 本 demo 的核心就这 20 行 ────────────────────────────────────────
        // 三类 renderer 的 picking_id 是同一套语义：逐物体 / 逐实例给一个 >0 的 id，
        // 左键点击那帧把屏幕坐标写进 cmds->pick，下一帧 last_pick() 就回这个 id。
        // 高亮 = 把「被选中的那几个」拆成单独的一条命令 + highlight=true
        //（粒度是 per-command，所以按 id 分组；见下面三个 DrawSplit*）。
        // 滑条是 float：HighlightStyle 要整数像素，这里显式四舍五入（不在面板里做隐式转换）。
        state_.outline_px = static_cast<int>(std::lround(state_.outline_px_f));
        if (!highlighted_.empty()) {
            cmds->highlight_style = jpov::HighlightStyle{
                .color = {1.0f, 0.78f, 0.25f, 1.0f},  // 金黄
                .outline_px = state_.outline_px,        // 屏空间恒定像素宽
            };
        }
        if (probe_pick_) {
            cmds->pick.enabled = true;
            cmds->pick.screen_x = probe_x_;
            cmds->pick.screen_y = probe_y_;
        } else if (input.left.IsClick()) {
            cmds->pick.enabled = true;
            cmds->pick.screen_x = input.mouse_x;
            cmds->pick.screen_y = input.mouse_y;
            awaiting_pick_ = true;
        } else {
            cmds->pick.enabled = false;
        }
        // ★ 核心结束 ────────────────────────────────────────────────────────

        cmds->DrawObject3D(ground_mesh_, ground_mat_, {0.0f, 0.0f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});

        DrawSplitMen(cmds);
        DrawSplitCrates(cmds);
        DrawSplitStools(cmds);
    }

private:
    void LoadMan() {
        man_obj_ = LoadGltf(std::string(asset_dir_) + "characters/mixamo_male.glb");
        if (man_obj_.empty()) {
            return;
        }
        const float h = man_obj_.bounds_max[1] - man_obj_.bounds_min[1];
        man_scale_ = (h > 1.0e-6f) ? (1.8f / h) : 1.0f;
        man_mesh_ = man_obj_.primitives[0].mesh_id;
        man_mat_ = man_obj_.primitives[0].material;

        std::vector<jpov::SkeletonType> types;
        if (jpov::LoadGltfSkeleton(std::string(asset_dir_) + "characters/mixamo_male.glb",
                                   &types) && !types.empty()) {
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
        const float foot_y = -man_scale_ * man_obj_.bounds_min[1];
        const float xs[2] = {-3.6f, 2.2f};
        const float zs[2] = {-1.0f, -3.2f};
        for (int i = 0; i < 2; ++i) {
            jpov::SkinnedInstanceState inst;
            inst.transform.center = {xs[i], foot_y, zs[i]};
            inst.transform.up = {0.0f, 1.0f, 0.0f};
            inst.transform.front = {0.0f, 0.0f, 1.0f};
            inst.transform.scale = man_scale_;
            inst.pose_a = 0;
            inst.pose_b = 0;
            inst.ratio = 0.0f;
            inst.picking_id = kIdManBase + static_cast<uint32_t>(i);
            man_instances_.push_back(inst);
        }
    }

    void LoadCrates() {
        // 静态实例：4 个木箱，一次 instanced draw。
        crate_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.45f, 0.45f, 0.45f));
        crate_mat_ = jpov::PBRMaterial::SolidColorMR({0.16f, 0.46f, 0.55f, 1.0f}, 0.0f, 0.62f);
        // 3 只排一行，第 4 只叠在中箱上方（构图上有高低差，也证明实例变换是逐实例的）。
        const float xs[4] = {-3.4f, 0.0f, 3.4f, 0.0f};
        const float ys[4] = {0.45f, 0.45f, 0.45f, 1.35f};
        for (int i = 0; i < 4; ++i) {
            jpov::InstanceState inst;
            inst.transform.center = {xs[i], ys[i], -6.4f};
            inst.transform.up = {0.0f, 1.0f, 0.0f};
            inst.transform.front = {0.0f, 0.0f, 1.0f};
            inst.transform.scale = 1.0f;
            inst.picking_id = kIdCrateBase + static_cast<uint32_t>(i);
            crate_instances_.push_back(inst);
        }
    }

    void LoadStools() {
        // 两个凳子：A 在前面；B 在后排木箱前面 ⇒ 从 hero 机位挡住一只木箱的一半，
        // 用来演示「描边不受遮挡裁切」（高亮 B 时边框仍然完整）。
        const float xs[2] = {-1.5f, 0.0f};
        const float zs[2] = {1.2f, -4.6f};
        for (int i = 0; i < 2; ++i) {
            Prop prop;
            prop.obj = LoadGltf(std::string(asset_dir_) + "scene/scene_assets/stool.glb");
            if (prop.obj.empty()) {
                continue;
            }
            const float h = prop.obj.bounds_max[1] - prop.obj.bounds_min[1];
            prop.scale = (h > 1.0e-6f) ? (0.85f / h) : 1.0f;
            prop.center = {xs[i], -prop.scale * prop.obj.bounds_min[1], zs[i]};
            prop.id = kIdStoolBase + static_cast<uint32_t>(i);
            stools_.push_back(std::move(prop));
        }
    }

    // 蒙皮：按 id 拆成「高亮 / 其余」两条命令（per-command 高亮）。
    void DrawSplitMen(jpov::RenderCommandList* cmds) {
        if (man_mesh_ == 0 || man_skel_ == 0) {
            return;
        }
        std::vector<jpov::SkinnedInstanceState> hi;
        std::vector<jpov::SkinnedInstanceState> rest;
        for (const auto& inst : man_instances_) {
            (highlighted_.count(inst.picking_id) ? hi : rest).push_back(inst);
        }
        if (!rest.empty()) {
            cmds->DrawMeshWithSkeleton(man_mesh_, man_skel_, man_mat_, rest, false);
        }
        if (!hi.empty()) {
            cmds->DrawMeshWithSkeleton(man_mesh_, man_skel_, man_mat_, hi, true);
        }
    }

    void DrawSplitCrates(jpov::RenderCommandList* cmds) {
        if (crate_mesh_ == 0) {
            return;
        }
        std::vector<jpov::InstanceState> hi;
        std::vector<jpov::InstanceState> rest;
        for (const auto& inst : crate_instances_) {
            (highlighted_.count(inst.picking_id) ? hi : rest).push_back(inst);
        }
        if (!rest.empty()) {
            cmds->DrawInstancedObject(crate_mesh_, crate_mat_, rest, false);
        }
        if (!hi.empty()) {
            cmds->DrawInstancedObject(crate_mesh_, crate_mat_, hi, true);
        }
    }

    // object3d：每个道具本身就是一个 draw command，直接给 picking_id + highlight。
    void DrawSplitStools(jpov::RenderCommandList* cmds) {
        for (const Prop& prop : stools_) {
            const bool hl = highlighted_.count(prop.id) > 0;
            cmds->DrawGltfObject(prop.obj, prop.center, {0.0f, 1.0f, 0.0f},
                                 {0.0f, 0.0f, 1.0f}, prop.scale, hl, prop.id);
        }
    }

    void DrawPanel(const jpov::InputSnapshot& input,
                   const jpov::WindowInfo& winfo,
                   jpov::RenderCommandList* cmds) {
        if (!panel_.Begin(input, winfo, "JPOV 拾取与高亮 Demo",
                          "JPOV Picking & Highlight Demo", /*content_rows=*/3)) {
            panel_.End(cmds);
            return;
        }
        panel_.Slider(0, 0, "描边宽度 px", "Outline px", &state_.outline_px_f,
                      1.0f, 8.0f, 0, "屏空间恒定", "constant on screen");
        char selected[64];
        std::snprintf(selected, sizeof(selected), "%s: %d", panel_.Tr("已选", "selected"),
                      static_cast<int>(highlighted_.size()));
        panel_.Label(selected, panel_.ColX(1), panel_.RowY(0), panel_.ColW());
        if (panel_.Button(1, 0, "清空选择", "Clear")) {
            highlighted_.clear();
        }
        panel_.Label(panel_.Tr("左键点击物体 = 选中 / 取消", "Left click = select / deselect"),
                     panel_.ColX(0), panel_.RowY(2), panel_.ColW() * 2.0f);
        panel_.End(cmds);
    }

public:
    // headless 自检：在屏幕中心强制发起一次拾取。
    void SetProbe(float x, float y) {
        probe_pick_ = true;
        probe_x_ = x;
        probe_y_ = y;
    }
    void ClearProbe() { probe_pick_ = false; }
    void SetHighlighted(const std::vector<uint32_t>& ids) {
        highlighted_.clear();
        highlighted_.insert(ids.begin(), ids.end());
    }

private:
    struct State {
        float outline_px_f = 3.0f;
        int outline_px = 3;  // 每帧从滑条同步（HighlightStyle 要 int）
    };

    std::string asset_dir_;
    uint32_t ground_mesh_ = 0;
    jpov::PBRMaterial ground_mat_;

    jpov::GltfObject man_obj_;
    uint32_t man_mesh_ = 0;
    uint32_t man_skel_ = 0;
    jpov::PBRMaterial man_mat_;
    float man_scale_ = 1.0f;
    std::vector<jpov::SkinnedInstanceState> man_instances_;

    uint32_t crate_mesh_ = 0;
    jpov::PBRMaterial crate_mat_;
    std::vector<jpov::InstanceState> crate_instances_;

    std::vector<Prop> stools_;

    std::set<uint32_t> highlighted_;
    bool awaiting_pick_ = false;
    bool probe_pick_ = false;
    float probe_x_ = 0.0f;
    float probe_y_ = 0.0f;

    demo_shell::Panel panel_;
    demo_shell::OrbitCamera camera_{/*phi=*/0.30f, /*theta=*/0.15f,
                                    /*radius=*/11.5f, /*fov=*/40.0f,
                                    /*target=*/{0.0f, 1.1f, -4.2f}};
    State state_;
};

const char* kUsage =
    "用法:\n"
    "  picking_demo                      交互窗口（左键点选 / 右键拖拽 / 滚轮缩放）\n"
    "  picking_demo --capture out.png    headless 单帧截图（无面板）\n"
    "  picking_demo --ui-capture out.png headless 单帧，保留面板\n"
    "  picking_demo --size 900x600       窗口/截图尺寸\n"
    "  picking_demo --lang en            启动语言\n"
    "  picking_demo --highlight 101,201  截图时预选这些 picking_id（验收图用）\n"
    "  picking_demo --selfcheck          确定性自检（stdout JSON）\n";

}  // namespace

int main(int argc, char** argv) {
    demo_shell::Cli cli;
    if (!demo_shell::ParseCli(argc, argv, &cli, kUsage)) {
        const bool help = argc > 1 && (std::string(argv[1]) == "-h" ||
                                       std::string(argv[1]) == "--help");
        return help ? 0 : 2;
    }
    const std::string exe_dir = demo_shell::ExeDir();
    const std::string asset_dir = exe_dir.empty() ? std::string() : exe_dir;

    JPOV::Config cfg;
    cfg.title = "JPOV Demo — Picking";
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

    PickingDemo app(cfg);
    app.Init();
    app.Setup(panel_available, asset_dir.c_str());
    app.SetLanguage(cli.lang);
    if (headless && (!cli.ui_capture || cli.panel_off)) {
        app.SetPanelVisible(false);
    }
    app.SetPanelCollapsed(cli.collapsed);

    if (cli.highlight_ids != nullptr) {
        std::vector<uint32_t> ids;
        const char* cursor = cli.highlight_ids;
        while (*cursor != '\0') {
            char* end = nullptr;
            const unsigned long id = std::strtoul(cursor, &end, 10);
            if (end == cursor) {
                break;
            }
            if (id > 0) {
                ids.push_back(static_cast<uint32_t>(id));
            }
            cursor = (*end == ',') ? end + 1 : end;
        }
        app.SetHighlighted(ids);
    }

    if (cli.selfcheck) {
        demo_shell::SelfCheck check("picking");
        check.Check("panel_fonts", panel_available);
        app.SetPanelVisible(false);
        const jpov::WindowInfo winfo{static_cast<float>(cli.width),
                                     static_cast<float>(cli.height)};
        // 先渲染一帧建立深度/颜色缓冲，再在屏幕中心发起拾取（结果在渲染后回填）。
        app.RunOnce(JPOV::DefaultZeroFrameTime(), jpov::InputSnapshot{}, winfo,
                    cli.capture_png);
        app.SetProbe(static_cast<float>(cli.width) * 0.5f,
                     static_cast<float>(cli.height) * 0.5f);
        app.RunOnce(JPOV::DefaultZeroFrameTime(), jpov::InputSnapshot{}, winfo,
                    cli.capture_png);
        const jpov::PickResult result = app.last_pick();
        check.Check("probe_hit", result.hit,
                    "id=" + std::to_string(result.picking_id));
        app.ClearProbe();
        check.CheckRendered(cli.capture_png);
        return check.Finish();
    }
    const int rc = demo_shell::RunApp(app, cli);
    app.Finalize();
    return rc;
}
