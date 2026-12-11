// JPOV Feature Demo — 真实 glTF 模型（材质通道 / 包围盒 / 单位）
//
// 这个 demo 回答的问题是：**把外部 glTF 资产放进引擎时，会踩哪三件事？**
//   ① 材质通道：同一份资产，关掉某些通道（金属度 / 粗糙度 / 法线）分别看到什么；
//   ② 包围盒：相机怎么按 bounds 自适应（大模型不裁、小模型不糊在屏幕上）；
//   ③ 单位：模型自述可能是米、也可能是厘米 —— 读错就是 100 倍。
//
// 三个教学点：
//   ① `GltfLoadOptions::unit_meters` 没有"猜"的余地，调用方必须显式给；
//   ② `DrawGltfObject` 会把多材质资产展开成多个 primitive（每个 primitive 一份材质）；
//   ③ 1 m 网格是"尺"：不看包围盒数字，直接用格子量模型。
//
// 交互：右键拖拽 = 转视角，滚轮 = 缩放，Tab = 面板，F3 = JPOV 调试 HUD（默认开）。
//
// 构建：tools/jpov/release_demos/model/build_demo.sh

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

// 三个「自带模型」档：路径 + 显示名 + 资产自述单位（GltfLoadOptions::unit_meters）。
// 真实资产可能是 cm 也可能是 m —— 这正是本课要看见的东西：**同一个文件，单位读错就是
// 100 倍的模型**，而 API 里没有"猜"的余地，必须由调用方显式声明。
struct ModelSpec {
    const char* path;
    const char* zh;
    const char* en;
    float authored_unit_m;  // 0 = 按文件自述（glTF 规范默认米）
};

const ModelSpec kModels[2] = {
    {"samples/catapult/catapult.glb", "投石机", "catapult", 0.0f},
    {"samples/wallet/tripo_wallet.glb", "钱包", "wallet", 0.0f},
};

// 材质档：同一份 asset，只换「哪些通道参与着色」。
//   0 原始 —— loader 读出来的完整材质（贴图 + 法线 + ORM）；
//   1 仅底色 —— 只留 baseColor 贴图，金属度 0 / 粗糙度 1 / 无法线（看清"颜色本身"）；
//   2 金属 —— metallic 1 / roughness 0.08（镜面金属，法线保留）；
//   3 粗糙 —— metallic 0 / roughness 0.95（漫反射，看清法线贴图的明暗）。
enum class MaterialMode { kOriginal = 0, kBaseColorOnly = 1, kMetal = 2, kRough = 3 };

inline jpov::PBRMaterial ApplyMode(const jpov::PBRMaterial& src, MaterialMode mode) {
    jpov::PBRMaterial m = src;
    switch (mode) {
        case MaterialMode::kOriginal:
            break;
        case MaterialMode::kBaseColorOnly:
            m.metallic = 0.0f;
            m.roughness = 1.0f;
            m.normal_scale = 0.0f;
            m.normal_tex = 0;
            m.emissive = {0.0f, 0.0f, 0.0f, 1.0f};
            m.emissive_tex = 0;
            m.ao = {1.0f, 1.0f, 1.0f, 1.0f};
            m.ao_tex = 0;
            break;
        case MaterialMode::kMetal:
            m.metallic = 1.0f;
            m.roughness = 0.08f;
            break;
        case MaterialMode::kRough:
            m.metallic = 0.0f;
            m.roughness = 0.95f;
            break;
    }
    return m;
}

class ModelDemo : public JPOV {
public:
    using JPOV::JPOV;

    void Setup(bool panel_available, const std::string& asset_dir) {
        asset_dir_ = asset_dir;
        ground_mesh_ = RegisterMesh(demo_shell::GroundQuad(5000.0f));
        ground_mat_ = demo_shell::GrayMaterial(0.30f, 0.0f, 0.95f);
        // 1 m 网格：一段 1 m 的细方条，横向/纵向各 10 条 ⇒ 10×10 m 的参考格。
        grid_mesh_ = RegisterMesh(MakeGridMesh());
        grid_mat_ = demo_shell::GrayMaterial(0.14f, 0.0f, 1.0f);
        panel_.Setup(this, panel_available);
        LoadModel();
    }

    const jpov::GltfObject& model() const { return model_; }

    void SetPanelVisible(bool visible) { panel_.set_visible(visible); }
    void SetPanelCollapsed(bool collapsed) { panel_.set_collapsed(collapsed); }
    void SetLanguage(Lang lang) { panel_.set_lang(lang); }

    // 换模型 / 换单位 → 重新加载（旧对象先 ReleaseGltf，避免泄漏）。
    void LoadModel() {
        if (!model_.empty()) {
            ReleaseGltf(model_);
            model_ = jpov::GltfObject{};
        }
        const ModelSpec& spec = kModels[state_.model_index];
        // ★ 单位是显式契约：0 = 按文件自述（glTF 规范默认米）；0.01 = 资产其实是厘米。
        // 读错的后果不是报错，而是"模型大 100 倍" —— 面板切一下就看见了。
        jpov::GltfLoadOptions options;
        options.unit_meters = (state_.unit_index == 0)
                                  ? spec.authored_unit_m
                                  : ((state_.unit_index == 1) ? 0.01f : 0.001f);
        model_ = LoadGltf(asset_dir_ + spec.path, options);
        bounds_.valid = model_.bounds_valid;
        if (bounds_.valid) {
            bounds_.min = {model_.bounds_min[0], model_.bounds_min[1], model_.bounds_min[2]};
            bounds_.max = {model_.bounds_max[0], model_.bounds_max[1], model_.bounds_max[2]};
            // 相机自适应：让整块包围盒对角线落在 40° 视场里，再留 25% 余量。
            const float dx = bounds_.max.x() - bounds_.min.x();
            const float dy = bounds_.max.y() - bounds_.min.y();
            const float dz = bounds_.max.z() - bounds_.min.z();
            const float extent = std::sqrt(dx * dx + dy * dy + dz * dz);
            camera_.radius = std::max(0.15f, extent * 1.15f);
            // 目标 = 包围盒中心；同时把模型底面放在 y=0（单位网格是"地面尺"）。
            center_ = {(bounds_.min.x() + bounds_.max.x()) * 0.5f,
                       (bounds_.min.y() + bounds_.max.y()) * 0.5f,
                       (bounds_.min.z() + bounds_.max.z()) * 0.5f};
            camera_.target = {center_.x(), bounds_.max.y() * 0.55f, center_.z()};
        } else {
            camera_.radius = 3.0f;
            center_ = {0.0f, 0.0f, 0.0f};
            camera_.target = {0.0f, 0.5f, 0.0f};
        }
    }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        camera_.ApplyInput(input, winfo, 0.1f, 3000.0f);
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
        cmds->camera.near = std::max(0.01f, camera_.radius * 0.004f);
        cmds->camera.far = std::max(50.0f, camera_.radius * 40.0f);
        demo_shell::ApplyDefaultSky(cmds, state_.sun_elev, /*azim=*/215.0f,
                                    /*turbidity=*/2.2f, /*intensity=*/1.0f,
                                    state_.env_scale);

        cmds->DrawObject3D(ground_mesh_, ground_mat_, {0.0f, 0.0f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        if (state_.grid_on) {
            DrawGrid(cmds);
        }
        DrawModel(cmds);

        if (panel_.visible()) {
            DrawBoundsHud(cmds, winfo);
        }
    }

private:
    // 网格合并成**一个** mesh：42 条细条 = 84 个三角形、一次 draw。
    // （逐条 DrawObject3D 也能画，但会把 42 条命令塞进队列，且每条都要一遍材质/状态绑定。）
    static jpov::MeshData MakeGridMesh() {
        jpov::MeshData mesh;
        mesh.flags = static_cast<jpov::MeshVertexFlags>(
            static_cast<uint8_t>(jpov::MeshVertexFlags::kPosition) |
            static_cast<uint8_t>(jpov::MeshVertexFlags::kNormal));
        constexpr int kLines = 21;           // 0.5 m 一格，±5 m
        constexpr float kHalfLen = 5.0f;
        constexpr float kHalfWidth = 0.01f;  // 2 cm 宽：1280 宽下约 4~7 px
        constexpr float kY = 0.02f;          // 抬离地面 2 cm，避免与地面 z-fighting
        for (int i = 0; i < kLines; ++i) {
            const float t = 0.5f * static_cast<float>(i - 10);
            for (int axis = 0; axis < 2; ++axis) {
                const uint32_t base = static_cast<uint32_t>(mesh.positions.size());
                // axis 0：沿 X 的线（固定 z=t）；axis 1：沿 Z 的线（固定 x=t）。
                for (int corner = 0; corner < 4; ++corner) {
                    const float s = (corner == 0 || corner == 3) ? -kHalfLen : kHalfLen;
                    const float w = (corner < 2) ? -kHalfWidth : kHalfWidth;
                    if (axis == 0) {
                        mesh.positions.push_back({s, kY, t + w});
                    } else {
                        mesh.positions.push_back({t + w, kY, s});
                    }
                    mesh.normals.push_back({0.0f, 1.0f, 0.0f});
                }
                mesh.indices.push_back(base + 0);
                mesh.indices.push_back(base + 1);
                mesh.indices.push_back(base + 2);
                mesh.indices.push_back(base + 0);
                mesh.indices.push_back(base + 2);
                mesh.indices.push_back(base + 3);
            }
        }
        mesh.Validate();
        return mesh;
    }

    void DrawGrid(jpov::RenderCommandList* cmds) {
        cmds->DrawObject3D(grid_mesh_, grid_mat_, {0.0f, 0.0f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
    }

    void DrawModel(jpov::RenderCommandList* cmds) {
        if (model_.empty()) {
            return;
        }
        // ★ 本 demo 的核心就这 8 行 ──────────────────────────────────────────
        // 逐个 primitive 画：每个 primitive 自带自己的材质（多材质资产就是多个 primitive）。
        // 「材质档」= 复制一份材质、只改通道，资产本身不动。想看清颜色就关金属/法线，
        // 想检查法线贴图就拉到"粗糙"档 —— 这是排查资产最常用的两个视角。
        for (const jpov::GltfPrimitive& prim : model_.primitives) {
            const jpov::PBRMaterial material =
                ApplyMode(prim.material, static_cast<MaterialMode>(state_.material_mode));
            cmds->DrawObject3D(prim.mesh_id, material, center_, {0.0f, 1.0f, 0.0f},
                               {0.0f, 0.0f, 1.0f}, state_.scale_mul);
        }
        // ★ 核心结束 ────────────────────────────────────────────────────────
    }

    void DrawBoundsHud(jpov::RenderCommandList* cmds, const jpov::WindowInfo& winfo) {
        (void)winfo;
        if (!bounds_.valid) {
            return;
        }
        const float sx = (bounds_.max.x() - bounds_.min.x()) * state_.scale_mul;
        const float sy = (bounds_.max.y() - bounds_.min.y()) * state_.scale_mul;
        const float sz = (bounds_.max.z() - bounds_.min.z()) * state_.scale_mul;
        char text[192];
        std::snprintf(text, sizeof(text), "bounds  %.2f x %.2f x %.2f m", sx, sy, sz);
        cmds->DrawText(text, {16.0f, 16.0f}, 18.0f, jpov::kColorWhite,
                       jpov::TextAlignment::kTopLeft, "ui");
    }

    void DrawPanel(const jpov::InputSnapshot& input,
                   const jpov::WindowInfo& winfo,
                   jpov::RenderCommandList* cmds) {
        if (!panel_.Begin(input, winfo, "JPOV 模型 Demo", "JPOV Model Demo",
                          /*content_rows=*/4)) {
            panel_.End(cmds);
            return;
        }
        std::vector<const char*> names;
        for (const ModelSpec& spec : kModels) {
            names.push_back(panel_.Tr(spec.zh, spec.en));
        }
        if (panel_.Combo(0, 0, "模型", "Model", &state_.model_index, names)) {
            LoadModel();
        }
        // 三档都对应**真实会遇到的**资产单位：自述（glTF 规范默认米）/ 厘米 / 毫米。
        const std::vector<const char*> units = {
            panel_.Tr("按文件自述", "as authored"), "cm → m", "mm → m"};
        if (panel_.Combo(1, 0, "长度单位", "Unit", &state_.unit_index, units)) {
            LoadModel();
        }
        const std::vector<const char*> modes = {
            panel_.Tr("原始材质", "original"), panel_.Tr("仅底色", "base color"),
            panel_.Tr("金属", "metal"), panel_.Tr("粗糙", "rough")};
        panel_.Combo(2, 0, "材质档", "Material", &state_.material_mode, modes);
        panel_.Slider(3, 0, "模型缩放", "Scale", &state_.scale_mul, 0.1f, 10.0f, 2,
                      "相对资产", "relative");

        panel_.Slider(0, 1, "太阳仰角", "Sun elevation", &state_.sun_elev, 2.0f, 80.0f,
                      0, "度", "degrees");
        // [0,1] 是 EnvSpecular 的契约（renderer.cc 里 CHECK_LE(sky_scale, 1)）。
        // 这里曾经开到 2.0：点滑条中部 ≈1.004 ⇒ CHECK 失败、进程 abort。
        panel_.Slider(1, 1, "环境镜面", "Env specular", &state_.env_scale, 0.0f, 1.0f,
                      2, "0=关", "0=off");
        panel_.Check(2, 1, "0.5 m 网格", "0.5 m grid", &state_.grid_on);
        panel_.End(cmds);
    }

    struct Bounds {
        jpov::Vec3f min;
        jpov::Vec3f max;
        bool valid = false;
    };

    struct State {
        int model_index = 0;
        int unit_index = 0;      // 0 = 资产自述（米），1 = cm，2 = mm
        int material_mode = 0;
        float scale_mul = 1.0f;
        float sun_elev = 42.0f;
        float env_scale = 0.6f;
        bool grid_on = true;
    };

    std::string asset_dir_;
    jpov::GltfObject model_;
    Bounds bounds_;
    jpov::Vec3f center_ = {0.0f, 0.0f, 0.0f};

    uint32_t ground_mesh_ = 0;
    uint32_t grid_mesh_ = 0;
    jpov::PBRMaterial ground_mat_;
    jpov::PBRMaterial grid_mat_;

    demo_shell::Panel panel_;
    demo_shell::OrbitCamera camera_{/*phi=*/0.32f, /*theta=*/0.55f,
                                    /*radius=*/3.0f, /*fov=*/40.0f,
                                    /*target=*/{0.0f, 0.5f, 0.0f}};
    State state_;
};

const char* kUsage =
    "用法:\n"
    "  model_demo                      交互窗口（右键拖拽 / 滚轮缩放）\n"
    "  model_demo --capture out.png    headless 单帧截图（无面板）\n"
    "  model_demo --ui-capture out.png headless 单帧，保留面板\n"
    "  model_demo --size 900x600       窗口/截图尺寸\n"
    "  model_demo --lang en            启动语言\n"
    "  model_demo --selfcheck          确定性自检（stdout JSON）\n";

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
    cfg.title = "JPOV Demo — Model";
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

    ModelDemo app(cfg);
    app.Init();
    // 崩溃日志在哪：交互启动时打到 stdout（终端里一眼能看到；stdout 不写进日志文件）。
    // headless 不打印：`--selfcheck` 的 stdout 是给脚本解析的 JSON，不能掺行。
    if (!headless && !app.debug_log_path().empty()) {
        std::printf("debug log: %s\n", app.debug_log_path().c_str());
        std::fflush(stdout);
    }
    app.Setup(panel_available, exe_dir);
    app.SetLanguage(cli.lang);
    if (headless && (!cli.ui_capture || cli.panel_off)) {
        app.SetPanelVisible(false);
    }
    app.SetPanelCollapsed(cli.collapsed);

    if (cli.selfcheck) {
        demo_shell::SelfCheck check("model");
        check.Check("panel_fonts", panel_available);
        check.Check("model_loaded", !app.model().empty());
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
