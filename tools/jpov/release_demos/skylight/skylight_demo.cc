// JPOV Feature Demo — 天光（SkyCommand）
//
// 这个 demo 只演示一件事：**标准天光**。场景是固定不变的（三块 PBR 方块 +
// 灰色地面 + 一根柱子 + 一堵墙），材质也不变 —— 画面里所有差异都来自
// SkyCommand 的输入：浊度、太阳方向、季节色温、月色、夜空、整体亮度。
//
// 与 tools/jpov/demo/jpov_skylight_viewer.cc 的关系：
//   · 那个是**开发期** viewer：Bazel 构建、3000 行、带各种 capture 场景；
//   · 这个是**发布包消费者** demo：单文件，只用 dist 里的公共头 + libjpov.a，
//     由 release_demos/skylight/build_demo.sh 编译（不经过 Bazel、不 include src/）。
// 两者场景语义一致（同样三块材质），方便对照画面。
//
// 场景为什么是三个方块（沿用 viewer 的标定思路）：
//   低反（rough=1.0, metal=0）  → 纯漫反射，反映天光的平均色与量；
//   高光（rough=0.05, metal=0） → 只差粗糙度，看太阳/月亮高光的颜色与位置；
//   金属（metal=1.0, rough=0.15）→ 无漫反射，纯环境反射，看天光低频分布。
//   三块 albedo 相同（0.55 中性灰），把「材质」这一个变量压到只剩 metallic/rough。
//
// 交互：
//   右键拖拽 = 旋转视角，滚轮 = 缩放，Tab = 显示/隐藏面板，F3 = JPOV 调试面板（默认开）；
//   1 = 正午晴空，2 = 日落，3 = 月夜，4 = 重霾，A = 自动昼夜循环；
//   标题条右侧 = 中/英切换 + 收起/展开面板。
//
// release demo 质量要求（详见 ../README.md 的「行事标准」）：
//   · 窗口可任意拉伸，面板宽度/行高/列布局自适应，不越界、不重叠；
//   · 面板黑底 + 标题条 + 折叠按钮；每个滑条右侧有一行短注释；
//   · 中英文可切换；F3 调试面板默认开启。
//
// 命令行：
//   skylight_demo                        交互窗口（需要 DISPLAY / WSLg）
//   skylight_demo --capture out.png      headless 单帧（默认状态，无面板）
//   skylight_demo --capture-presets DIR  headless 出 4 张预设图（验收用）
//   skylight_demo --ui-capture out.png   headless 单帧，但保留面板（检查 UI 布局）
//   skylight_demo --ui-capture ui.png --collapsed  面板起始为折叠状态（验收图）
//   skylight_demo --size 900x600         指定窗口/截图尺寸（配合 --ui-capture 验拉伸）
//   skylight_demo --lang en              启动语言（zh 默认 / en），也可在标题条切换
//   skylight_demo --smoke out.png        可见窗口 + 单帧（定位窗口/GL 问题）
//   skylight_demo --diag                 headless 单帧 + 打印 GPU 信息
//   skylight_demo --console              Windows 下附一个控制台看 printf
//
// 构建：tools/jpov/release_demos/skylight/build_demo.sh（默认出包并编 Linux + Windows）

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

#if defined(_WIN32)
#include <windows.h>

#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include "jpov/jpov.h"  // 负责撤掉 windows.h 的 near/far 宏
#include "jpov/interface/ui.h"

namespace {

#if defined(_WIN32)
// Windows 构建用 -mwindows（GUI 子系统），printf 默认无处可去。
// --console 显式挂一个控制台，方便在命令行里看 --diag 输出。
void AttachConsoleForStdio() {
    if (GetConsoleWindow() == nullptr && AllocConsole() == 0) {
        return;
    }
    FILE* file = nullptr;
    freopen_s(&file, "CONOUT$", "w", stdout);
    freopen_s(&file, "CONOUT$", "w", stderr);
    SetConsoleOutputCP(CP_UTF8);
}
#endif

// ── 天光的全部自由度（每个字段对应面板上的一行）──
struct SkyState {
    float turbidity = 2.0f;      // [0, 8]   大气浊度
    float season = 0.0f;         // [-1, 1]  季节色温（-蓝 / +红，只染太阳能通道）
    float sun_elev_deg = 18.0f;  // [-90, 90] 仰角；负 = 太阳在地平线下（月光主光）
    float sun_azim_deg = 214.0f; // [0, 360)  方位角（默认 = viewer 的「朝太阳」机位）
    float moon_red = 0.0f;       // [0, 1]   月色变红（0=常月 / 1=血月）
    float night_blue = 0.0f;     // [0, 1]   夜空偏蓝（0=出厂夜色 / 1=梦幻蓝）
    float intensity = 1.0f;      // [0.2, 3]  天光整体亮度基准
    bool env_specular = false;   // 环境镜面（IBL 探针）开关
    float env_scale = 0.6f;      // [0, 1]   天光消费量
    bool auto_cycle = false;     // 自动昼夜循环（演示时间变化）
};

// 四个预设：覆盖「白天 / 黄昏 / 夜晚 / 坏天气」四种典型天光。
SkyState Preset(int index) {
    SkyState sky;
    switch (index) {
        case 0:  // 正午晴空（仰角压低一点，让日盘落在画面内）
            sky.turbidity = 2.0f;
            sky.sun_elev_deg = 18.0f;
            sky.sun_azim_deg = 214.0f;
            break;
        case 1:  // 日落
            sky.turbidity = 5.0f;
            sky.season = 0.7f;
            sky.sun_elev_deg = 12.0f;
            sky.sun_azim_deg = 250.0f;
            break;
        case 2:  // 月夜（月亮在反日点，仰角为负时月光成为主光）
            sky.turbidity = 2.0f;
            sky.sun_elev_deg = -32.0f;
            sky.sun_azim_deg = 140.0f;
            sky.moon_red = 0.85f;
            sky.night_blue = 0.6f;
            sky.intensity = 1.5f;  // 夜景整体提亮，否则连方块轮廓都看不清
            break;
        case 3:  // 重霾
            sky.turbidity = 8.0f;
            sky.season = 0.15f;
            sky.sun_elev_deg = 40.0f;
            sky.sun_azim_deg = 90.0f;
            break;
        default:
            break;
    }
    return sky;
}

const char* PresetName(int index) {
    switch (index) {
        case 0:
            return "noon";
        case 1:
            return "sunset";
        case 2:
            return "night";
        case 3:
            return "haze";
        default:
            return "unknown";
    }
}

constexpr int kPresetCount = 4;

// ── 相机：绕目标点的 y-up 球面角（与 viewer 同一套手感）──
struct OrbitCamera {
    float phi = 0.14f;     // 仰角（弧度，>0 = 相机高于目标、俯视）
    float theta = 3.211f;  // 方位角（弧度，184°）：太阳在相机背后（顺光），材质可读
    float radius = 9.5f;   // 距离（米）
    float fov = 60.0f;     // 垂直视野（度）：够把日盘/月盘收进画面

    jpov::Vec3f Target() const { return {0.0f, 0.9f, 0.0f}; }

    jpov::Vec3f Position() const {
        const jpov::Vec3f target = Target();
        const float cp = std::cos(phi);
        return {target.x() + radius * cp * std::sin(theta),
                target.y() + radius * std::sin(phi),
                target.z() + radius * cp * std::cos(theta)};
    }
};

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDeg2Rad = kPi / 180.0f;
constexpr float kBoxHalf = 0.5f;
constexpr float kBoxSpacing = 1.6f;
constexpr float kGroundHalf = 200.0f;

jpov::PBRMaterial SolidMaterial(float metallic, float roughness) {
    return jpov::PBRMaterial::SolidColorMR({0.55f, 0.55f, 0.55f, 1.0f},
                                           /*metallic=*/metallic,
                                           /*roughness=*/roughness);
}

jpov::PBRMaterial GrayMaterial(float value, float metallic, float roughness) {
    return jpov::PBRMaterial::SolidColorMR({value, value, value, 1.0f},
                                           /*metallic=*/metallic,
                                           /*roughness=*/roughness);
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

jpov::Vec3f DirFromAngles(float elev_deg, float azim_deg) {
    const float elev = elev_deg * kDeg2Rad;
    const float azim = azim_deg * kDeg2Rad;
    const float ce = std::cos(elev);
    return {ce * std::sin(azim), std::sin(elev), ce * std::cos(azim)};
}

jpov::Color LerpColor(const jpov::Color& a, const jpov::Color& b, float t) {
    const float k = std::clamp(t, 0.0f, 1.0f);
    return {a.r + (b.r - a.r) * k, a.g + (b.g - a.g) * k,
            a.b + (b.b - a.b) * k, a.a + (b.a - a.a) * k};
}

bool FileExists(const std::string& path) {
    std::ifstream file(path);
    return file.good();
}

// 资源查找：只按 exe 同级目录找（双击启动时 CWD 不保证是 exe 目录）。
// 返回空串 = 不存在；字体由 build_demo.sh 拷到 exe 旁边。
std::string FindAsset(const char* relative) {
    std::string exe_dir;
#if defined(_WIN32)
    char exe_path[MAX_PATH] = {0};
    if (GetModuleFileNameA(nullptr, exe_path, MAX_PATH) > 0) {
        const std::string exe(exe_path);
        const size_t slash = exe.find_last_of("\\/");
        if (slash != std::string::npos) {
            exe_dir = exe.substr(0, slash + 1);
        }
    }
#else
    char buffer[4096] = {0};
    const ssize_t n = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (n > 0) {
        const std::string exe(buffer, static_cast<size_t>(n));
        const size_t slash = exe.find_last_of('/');
        if (slash != std::string::npos) {
            exe_dir = exe.substr(0, slash + 1);
        }
    }
#endif
    if (exe_dir.empty()) {
        return std::string();
    }
    const std::string candidate = exe_dir + relative;
    return FileExists(candidate) ? candidate : std::string();
}

// UI 语言：demo 面向人，标题/标签/注释都提供中英两套。
enum class Lang {
    kZh,
    kEn,
};

class SkylightDemo : public JPOV {
public:
    using JPOV::JPOV;

    // JPOV::Init 不是虚函数：场景资源在显式 Setup() 里注册。
    void Setup(bool panel_available) {
        ground_mesh_ = RegisterMesh(MakeGroundQuad());
        box_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(kBoxHalf, kBoxHalf, kBoxHalf));
        pillar_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(0.35f, 1.8f, 0.35f));
        wall_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(2.4f, 0.9f, 0.18f));

        mat_low_ = SolidMaterial(/*metallic=*/0.0f, /*roughness=*/1.0f);
        mat_high_ = SolidMaterial(/*metallic=*/0.0f, /*roughness=*/0.05f);
        mat_metal_ = SolidMaterial(/*metallic=*/1.0f, /*roughness=*/0.15f);
        mat_ground_ = GrayMaterial(/*value=*/0.35f, /*metallic=*/0.0f,
                                   /*roughness=*/1.0f);
        mat_stone_ = GrayMaterial(/*value=*/0.45f, /*metallic=*/0.0f,
                                  /*roughness=*/0.85f);

        panel_available_ = panel_available;
        panel_visible_ = panel_available;
        if (panel_available_) {
            ui_.SetTextMeasure(&SkylightDemo::MeasureThunk, this);
        }
    }

    // 切预设只改天光、不动机位：画面里只有天空/光照在变，便于逐张对照。
    // 想直视日盘/月盘时右键把相机转到太阳那一侧即可。
    // 切预设会整体替换 SkyState（含 auto_cycle=false）—— 预设是固定状态，
    // 按 1-4 等同于「停掉自动循环并回到该预设」，交互上有意为之。
    void SetSkyState(const SkyState& sky) { sky_ = sky; }

    void SetPanelVisible(bool visible) { panel_visible_ = panel_available_ && visible; }

    // 折叠状态由命令行设置（--collapsed），用于可复现地截「折叠/展开」验收图。
    void SetPanelCollapsed(bool collapsed) { panel_collapsed_ = collapsed; }

    void SetLanguage(Lang lang) { lang_ = lang; }

    void OneIteration(int64_t frame_count,
                      const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds /*output*/) override {
        (void)frame_count;
        ApplyCameraInput(input, winfo);
        HandleShortcuts(input);
        AdvanceAutoCycle();

        cmds->camera.position = camera_.Position();
        cmds->camera.target = camera_.Target();
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = camera_.fov;

        if (panel_visible_) {
            DrawPanel(input, winfo, cmds);
        }

        ApplySky(cmds);
    }

private:
    // 当前语言的文案（所有 UI 字符串都走这里，避免两套分支散落各处）。
    const char* Tr(const char* zh, const char* en) const {
        return (lang_ == Lang::kZh) ? zh : en;
    }

    void ApplySky(jpov::RenderCommandList* cmds) {
        // 天光由 SkyParams 构造：demo 把「比默认值多出来的那几个自由度」写进
        // 完整版接口（月色 / 夜空 / 亮度），其余字段保持 SkyParams 默认。
        const jpov::Vec3f sun = DirFromAngles(sky_.sun_elev_deg, sky_.sun_azim_deg);
        const jpov::Vec3f moon = {-sun.x(), -sun.y(), -sun.z()};
        constexpr float kSeasonTintSpan = 0.25f;
        const float season = std::clamp(sky_.season, -1.0f, 1.0f);
        const jpov::Color daylight_tint = {1.0f + kSeasonTintSpan * season, 1.0f,
                                           1.0f - kSeasonTintSpan * season, 1.0f};

        jpov::SkyParams params;
        params.turbidity = sky_.turbidity;
        params.daylight_season = daylight_tint;
        params.sun_dir = sun;
        params.moon_dir = moon;
        params.intensity = sky_.intensity;
        // 月色变红：只染月盘 + 月光（moon_season 不做亮度归一化 ⇒ 血月又红又暗）。
        const float red = std::clamp(sky_.moon_red, 0.0f, 1.0f);
        params.moon_season = {1.0f, 1.0f - 0.65f * red, 1.0f - 0.93f * red, 1.0f};
        // 夜空偏蓝：在出厂夜色与「梦幻蓝」之间插值（两色都略提亮）。
        const float blue = std::clamp(sky_.night_blue, 0.0f, 1.0f);
        params.night_zenith_color =
            LerpColor({0.010f, 0.013f, 0.024f, 1.0f}, {0.020f, 0.045f, 0.110f, 1.0f},
                      blue);
        params.night_horizon_color =
            LerpColor({0.055f, 0.048f, 0.045f, 1.0f}, {0.070f, 0.095f, 0.170f, 1.0f},
                      blue);
        const jpov::SkyCommand sky = jpov::CreateSkyCommand(params);
        cmds->sky = sky;

        // 主平行光：白天用太阳、夜里用月亮（两者在地平线 0° 处交接）。
        if (sun.y() >= 0.0f) {
            cmds->sun = jpov::DirectionalLight{
                /*direction=*/{-sun.x(), -sun.y(), -sun.z()},
                /*color=*/sky.SunDirectionalColor(),
                /*intensity=*/sky.SunDirectionalIntensity(),
            };
        } else {
            cmds->sun = jpov::DirectionalLight{
                /*direction=*/sun,
                /*color=*/sky.MoonDirectionalColor(),
                /*intensity=*/sky.MoonDirectionalIntensity(),
            };
        }
        cmds->ambient = jpov::AmbientLight{
            .color = sky.AmbientColor(),
            .intensity = sky.AmbientIntensity(),
        };
        if (sky_.env_specular && sky_.env_scale > 0.0f) {
            cmds->env_specular = jpov::EnvSpecular{sky_.env_scale};
        }

        // ── 固定场景：地面 + 三方块 + 柱 + 墙 ──
        cmds->DrawObject3D(ground_mesh_, mat_ground_, {0.0f, 0.0f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_low_, BoxCenter(0),
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_high_, BoxCenter(1),
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_metal_, BoxCenter(2),
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(pillar_mesh_, mat_stone_, {-3.4f, 1.8f, -2.2f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(wall_mesh_, mat_stone_, {3.6f, 0.9f, -2.4f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
    }

    // 自动昼夜：24 秒一轮，仰角按正弦在 [-65, 25] 之间往返。
    // 方位保持不动 —— 昼夜反复但灯光方向稳定，便于观察材质随光强的变化。
    void AdvanceAutoCycle() {
        if (!sky_.auto_cycle) {
            return;
        }
        constexpr float kCycleSeconds = 24.0f;
        cycle_phase_ += GetJPOVTime().dt_seconds / kCycleSeconds;
        cycle_phase_ -= std::floor(cycle_phase_);
        sky_.sun_elev_deg = -20.0f + 45.0f * std::sin(cycle_phase_ * 2.0f * kPi);
    }

    void HandleShortcuts(const jpov::InputSnapshot& input) {
        if (input.GetKey(jpov::KeyCode::Tab).IsClick() && panel_available_) {
            panel_visible_ = !panel_visible_;
        }
        if (input.GetKey(jpov::KeyCode::_1).IsClick()) {
            SetSkyState(Preset(0));
        }
        if (input.GetKey(jpov::KeyCode::_2).IsClick()) {
            SetSkyState(Preset(1));
        }
        if (input.GetKey(jpov::KeyCode::_3).IsClick()) {
            SetSkyState(Preset(2));
        }
        if (input.GetKey(jpov::KeyCode::_4).IsClick()) {
            SetSkyState(Preset(3));
        }
        if (input.GetKey(jpov::KeyCode::A).IsClick()) {
            sky_.auto_cycle = !sky_.auto_cycle;
        }
    }

    void ApplyCameraInput(const jpov::InputSnapshot& input,
                          const jpov::WindowInfo& winfo) {
        if (winfo.width <= 0.0f || winfo.height <= 0.0f) {
            return;
        }
        if (input.right.IsDrag()) {
            camera_.theta += input.mouse_dx * (2.0f * kPi / winfo.width);
            camera_.phi -= input.mouse_dy * (kPi / winfo.height);
            camera_.phi = std::clamp(camera_.phi, -1.45f, 1.45f);
        }
        if (input.scroll_delta != 0.0f) {
            camera_.radius *= std::pow(std::sqrt(2.0f), -input.scroll_delta);
            camera_.radius = std::clamp(camera_.radius, 3.0f, 60.0f);
        }
    }

    static float MeasureThunk(const char* text, float font_size,
                              const char* font_alias, void* userdata) {
        SkylightDemo* self = static_cast<SkylightDemo*>(userdata);
        return self->MeasureTextWidth(font_alias ? font_alias : "",
                                      text ? text : "", font_size);
    }

    // 面板布局（release demo 标准）：
    //   · 黑底三层：外边框 / 面板 / 标题条 + 分隔线；
    //   · 标题条：标题 + [中文]/[EN] 语言按钮 + 收起/展开；
    //   · 每行：标签（左） + 滑条（中） + 一行短注释（右，窄窗口自动隐藏）；
    //   · 宽高全部跟着 winfo 走：窗口拉伸时重新排版，不写死坐标。
    void DrawPanel(const jpov::InputSnapshot& input,
                   const jpov::WindowInfo& winfo,
                   jpov::RenderCommandList* cmds /*output*/) {
        constexpr float kMargin = 16.0f;
        constexpr float kMaxPanelW = 940.0f;
        constexpr float kTitleH = 30.0f;
        constexpr float kInnerGap = 8.0f;
        constexpr int kSliderRows = 4;   // 每列 4 个滑条（两列）
        constexpr int kLayoutRows = kSliderRows + 1;  // 末行放两个 checkbox

        // 窗口太小：整块不画（挤成一团比不画更难堪）。
        if (winfo.width < 320.0f || winfo.height < 220.0f) {
            return;
        }
        const float panel_w = std::min(kMaxPanelW, winfo.width - 2.0f * kMargin);

        // 矮窗口切紧凑行高，保证标题 + 9 行都放得下。
        const bool compact = (winfo.height < 460.0f);
        const float row_h = compact ? 23.0f : 27.0f;
        const float row_gap = compact ? 4.0f : 6.0f;
        const float pad = compact ? 10.0f : 14.0f;

        const float expanded_h = pad * 2.0f + kTitleH + 8.0f +
                                 static_cast<float>(kLayoutRows) * row_h +
                                 static_cast<float>(kLayoutRows - 1) * row_gap;
        // 折叠时高度就是标题条本身（不要再留一块空白底板）。
        const float panel_h = panel_collapsed_ ? kTitleH : expanded_h;
        const float x = (winfo.width - panel_w) * 0.5f;
        float y = winfo.height - panel_h - kMargin;
        if (y < kMargin) {
            y = kMargin;  // 窗口比面板还矮：优先保证标题条可见。
        }

        // ── 黑色底板（三层 + 标题条分隔线）──
        cmds->DrawRect({x - 1.0f, y - 1.0f}, {panel_w + 2.0f, panel_h + 2.0f},
                       {0.26f, 0.26f, 0.28f, 1.0f});
        cmds->DrawRect({x, y}, {panel_w, panel_h},
                       {0.015f, 0.015f, 0.018f, 0.96f});
        cmds->DrawRect({x, y}, {panel_w, kTitleH}, {0.075f, 0.075f, 0.085f, 1.0f});
        cmds->DrawRect({x, y + kTitleH - 1.0f}, {panel_w, 1.0f},
                       {0.22f, 0.22f, 0.25f, 1.0f});

        jpov::UiTheme theme = jpov::UiTheme::Default(16.0f);
        theme.font_alias = "ui";
        const float dt_ms = static_cast<float>(GetJPOVTime().dt_seconds * 1000.0);
        ui_.Begin(input, theme, winfo.width, winfo.height, dt_ms);

        // ── 标题条：标题 + 语言按钮 + 折叠按钮 ──
        const float btn_h = kTitleH - 8.0f;
        const float btn_y = y + 4.0f;
        const float collapse_w = 74.0f;
        const float lang_w = 58.0f;
        const float collapse_x = x + panel_w - pad - collapse_w;
        const float en_x = collapse_x - kInnerGap - lang_w;
        const float zh_x = en_x - 4.0f - lang_w;
        const float title_max_w = std::max(60.0f, zh_x - (x + pad) - 8.0f);

        const char* title = Tr("JPOV 天光 Demo", "JPOV Skylight Demo");
        const float title_w =
            std::min(MeasureTextWidth("ui", title, 16.0f), title_max_w);
        ui_.Text(title, {{x + pad, btn_y}, {title_w, btn_h}},
                 /*stretch_w=*/false, /*stretch_h=*/false);

        const char* zh_label = (lang_ == Lang::kZh) ? "[中文]" : "中文";
        const char* en_label = (lang_ == Lang::kEn) ? "[EN]" : "EN";
        if (ui_.Button(zh_label, {{zh_x, btn_y}, {lang_w, btn_h}})) {
            lang_ = Lang::kZh;
        }
        if (ui_.Button(en_label, {{en_x, btn_y}, {lang_w, btn_h}})) {
            lang_ = Lang::kEn;
        }
        const char* collapse_label =
            panel_collapsed_ ? Tr("展开", "Show") : Tr("收起", "Hide");
        if (ui_.Button(collapse_label,
                       {{collapse_x, btn_y}, {collapse_w, btn_h}})) {
            panel_collapsed_ = !panel_collapsed_;
        }

        if (!panel_collapsed_) {
            const float inner_w = panel_w - pad * 2.0f;
            // 两列布局（每列 4 个滑条），末行两个 checkbox 跨满宽：
            //   宽窗口：标签 / 滑条 / 右侧短注释 三段；
            //   窄窗口：丢掉注释并把标签列加宽；更窄退化成单列。
            const bool two_columns = (panel_w >= 620.0f);
            const bool with_hint = (panel_w >= 860.0f);
            const float col_gap = 18.0f;
            const float col_w = two_columns ? (inner_w - col_gap) * 0.5f : inner_w;
            float label_w = 0.0f;
            float hint_w = 0.0f;
            float slider_w = 0.0f;
            if (with_hint) {
                label_w = col_w * 0.32f;
                hint_w = col_w * 0.27f;
                slider_w = col_w - label_w - hint_w - 2.0f * kInnerGap;
            } else {
                label_w = col_w * 0.40f;
                hint_w = 0.0f;
                slider_w = col_w - label_w - kInnerGap;
            }
            const float rows_y = y + kTitleH + 8.0f;

            auto row_y = [&](int index) {
                return rows_y + static_cast<float>(index) * (row_h + row_gap);
            };
            // 左对齐文本：先量宽，再给一个「刚好等于文本宽」的 box
            //（Ui::Text 在 box 内居中 ⇒ 起点落在列首）。
            auto label = [&](const char* text, float px, float py, float max_w) {
                const float tw =
                    std::min(MeasureTextWidth("ui", text, 16.0f), max_w);
                if (tw > 0.0f) {
                    ui_.Text(text, {{px, py}, {tw, row_h}},
                             /*stretch_w=*/false, /*stretch_h=*/false);
                }
            };
            // 标签画在滑条左侧、数值并进标签；滑条 label 传空 ——
            // SliderFloat 默认把 "label: value" 画在轨道正中，会被句柄压住。
            auto slider_row = [&](int index, int column, const char* zh,
                                  const char* en, float* value, float min,
                                  float max, int decimals, const char* zh_hint,
                                  const char* en_hint) {
                const float col_x =
                    x + pad + (column == 0 ? 0.0f : col_w + col_gap);
                const float py = row_y(index);
                char text[96];
                std::snprintf(text, sizeof(text), "%s: %.*f", Tr(zh, en),
                              decimals, *value);
                label(text, col_x, py, label_w);
                const float sx = col_x + label_w + kInnerGap;
                ui_.SliderFloat("", value, {{sx, py}, {slider_w, row_h}}, min,
                                max, decimals);
                if (with_hint) {
                    label(Tr(zh_hint, en_hint), sx + slider_w + kInnerGap, py,
                          hint_w);
                }
            };

            slider_row(0, 0, "浊度", "Turbidity", &sky_.turbidity, 0.0f, 8.0f, 1,
                       "越大越雾", "more = hazier");
            slider_row(1, 0, "太阳仰角", "Sun elevation", &sky_.sun_elev_deg,
                       -90.0f, 90.0f, 0, "负值 = 月光", "negative = moon");
            slider_row(2, 0, "太阳方位", "Sun azimuth", &sky_.sun_azim_deg, 0.0f,
                       360.0f, 0, "0 - 360°", "0 - 360°");
            slider_row(3, 0, "季节色温", "Season tint", &sky_.season, -1.0f, 1.0f,
                       1, "偏蓝 / 偏红", "cool / warm");
            slider_row(0, 1, "月色变红", "Moon redness", &sky_.moon_red, 0.0f,
                       1.0f, 2, "1 = 血月", "1 = blood moon");
            slider_row(1, 1, "夜空偏蓝", "Night sky blue", &sky_.night_blue, 0.0f,
                       1.0f, 2, "1 = 梦幻蓝", "1 = dreamy blue");
            slider_row(2, 1, "天光亮度", "Sky brightness", &sky_.intensity, 0.2f,
                       3.0f, 1, "整体曝光", "exposure");
            slider_row(3, 1, "天光消费量", "IBL amount", &sky_.env_scale, 0.0f,
                       1.0f, 2, "环境反射强度", "IBL strength");

            const float cb_y = row_y(4);
            const float half_w = (inner_w - col_gap) * 0.5f;
            ui_.Checkbox(Tr("环境镜面（IBL）", "Env specular (IBL)"),
                         &sky_.env_specular,
                         {{x + pad, cb_y}, {half_w, row_h}});
            ui_.Checkbox(Tr("自动昼夜（A）", "Auto day-night (A)"),
                         &sky_.auto_cycle,
                         {{x + pad + half_w + col_gap, cb_y},
                          {half_w, row_h}});
        }

        ui_.Emit(cmds);
    }

    uint32_t ground_mesh_ = 0;
    uint32_t box_mesh_ = 0;
    uint32_t pillar_mesh_ = 0;
    uint32_t wall_mesh_ = 0;
    jpov::PBRMaterial mat_low_;
    jpov::PBRMaterial mat_high_;
    jpov::PBRMaterial mat_metal_;
    jpov::PBRMaterial mat_ground_;
    jpov::PBRMaterial mat_stone_;
    jpov::Ui ui_;
    SkyState sky_;
    OrbitCamera camera_;
    bool panel_available_ = false;
    bool panel_visible_ = false;
    bool panel_collapsed_ = false;
    Lang lang_ = Lang::kZh;
    float cycle_phase_ = 0.0f;
};

void PrintUsage(const char* argv0) {
    std::printf(
        "用法:\n"
        "  %s                          交互窗口（右键拖拽 / 滚轮 / 1-4 预设）\n"
        "  %s --capture <out.png>      headless 单帧截图（不带面板）\n"
        "  %s --capture-presets <dir>  headless 出 4 张预设图\n"
        "  %s --ui-capture <out.png>   headless 单帧，保留面板（检查 UI 布局）\n"
        "  %s --collapsed             配合 --ui-capture：面板起始为折叠状态\n"
        "  %s --size <W>x<H>           窗口/截图尺寸（如 900x600，验拉伸）\n"
        "  %s --lang <zh|en>           启动语言（也可在标题条切换）\n"
        "  %s --smoke   <out.png>      可见窗口 + 单帧\n"
        "  %s --diag                   headless 单帧 + 打印 GPU 信息（写出 jpov_diag.png）\n"
        "  %s --console                Windows 专用：挂一个控制台看 printf\n",
        argv0, argv0, argv0, argv0, argv0, argv0, argv0, argv0, argv0,
        argv0);
}

void PrintGpu(const JPOV& app) {
    const jpov::GpuInfo& gpu = app.debug().gpu;
    std::printf("GPU   renderer=%s\n", gpu.renderer.c_str());
    std::printf("      vendor=%s\n", gpu.vendor.c_str());
    std::printf("      version=%s\n", gpu.version.c_str());
    std::printf("      glsl=%s\n", gpu.glsl_version.c_str());
    std::printf("      max_fs_tex_units=%d max_texture_size=%d\n",
                gpu.max_texture_image_units, gpu.max_texture_size);
    std::printf("LOG   %s\n",
                app.debug_log_path().empty() ? "(未落盘)"
                                             : app.debug_log_path().c_str());
    std::fflush(stdout);
}

// Config::FontEntry 只存 const char*：路径必须活到 Init 之后，放静态存储。
std::string g_font_ui_path;
std::string g_font_latin_path;

// 返回是否找到 CJK 字体（只有 DejaVu 时中文标签画不出来 ⇒ 关面板）。
bool RegisterFonts(JPOV::Config* cfg /*output*/) {
    std::string cjk = FindAsset("fonts/NotoSansCJK-Regular.otf");
    if (cjk.empty()) {
        cjk = FindAsset("fonts/NotoSansCJK-Regular.ttc");
    }
    g_font_ui_path = cjk.empty() ? FindAsset("fonts/DejaVuSans.ttf") : cjk;
    g_font_latin_path = FindAsset("fonts/DejaVuSans.ttf");
    if (!g_font_ui_path.empty()) {
        cfg->fonts.push_back({g_font_ui_path.c_str(), 0, "ui"});
    }
    if (!g_font_latin_path.empty()) {
        cfg->fonts.push_back({g_font_latin_path.c_str(), 0, "latin"});
    }
    return !cjk.empty();
}

}  // namespace

int main(int argc, char** argv) {
    const char* out_png = nullptr;
    const char* out_presets_dir = nullptr;
    bool smoke_visible = false;
    bool diag = false;
    bool ui_capture = false;
    bool start_collapsed = false;
    int width = 1280;
    int height = 720;
    Lang start_lang = Lang::kZh;
    for (int i = 1; i < argc; ++i) {
#if defined(_WIN32)
        if (std::strcmp(argv[i], "--console") == 0) {
            AttachConsoleForStdio();
        } else
#endif
        if (std::strcmp(argv[i], "--capture") == 0 && i + 1 < argc) {
            out_png = argv[++i];
        } else if (std::strcmp(argv[i], "--capture-presets") == 0 && i + 1 < argc) {
            out_presets_dir = argv[++i];
        } else if (std::strcmp(argv[i], "--ui-capture") == 0 && i + 1 < argc) {
            out_png = argv[++i];
            ui_capture = true;
        } else if (std::strcmp(argv[i], "--collapsed") == 0) {
            start_collapsed = true;
        } else if (std::strcmp(argv[i], "--lang") == 0 && i + 1 < argc) {
            const char* text = argv[++i];
            if (std::strcmp(text, "zh") == 0) {
                start_lang = Lang::kZh;
            } else if (std::strcmp(text, "en") == 0) {
                start_lang = Lang::kEn;
            } else {
                std::fprintf(stderr, "非法 --lang: %s（zh / en）\n", text);
                return 2;
            }
        } else if (std::strcmp(argv[i], "--size") == 0 && i + 1 < argc) {
            const char* text = argv[++i];
            if (std::sscanf(text, "%dx%d", &width, &height) != 2 || width <= 0 ||
                height <= 0) {
                std::fprintf(stderr, "非法 --size: %s（示例 900x600）\n", text);
                return 2;
            }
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

    const bool headless = ((out_png != nullptr) || (out_presets_dir != nullptr)) &&
                          !smoke_visible;

    JPOV::Config cfg;
    cfg.title = "JPOV Demo — Skylight (SkyCommand)";
    cfg.width = width;
    cfg.height = height;
    // release demo：窗口必须可拉伸（面板按 winfo 重新排版），F3 调试面板默认开。
    cfg.resizable = true;
    // 面板有最小可读尺寸：再小就会被 F3 HUD 压住（HUD 永远在最上层）。
    // 900x600 是「HUD 底部 320px + 面板 225px + 边距」都放得下的下限。
    cfg.min_width = 900;
    cfg.min_height = 600;
    // 可见窗口默认开 F3 HUD（release demo 标准）；干净截图（--capture）不叠 HUD，
    // --ui-capture 保留（要顺带检查 HUD 与面板会不会打架）。
    cfg.debug_overlay = (!headless) || ui_capture;
    cfg.headless = headless;
    cfg.target_fps = 60;
    cfg.debug_log = true;
    cfg.debug_log_in_headless = true;
    const bool panel_available = RegisterFonts(&cfg);

    SkylightDemo app(cfg);
    app.Init();
    app.Setup(panel_available);
    app.SetLanguage(start_lang);
    // headless 截图默认不带面板（画面干净，便于逐张对照）；
    // --ui-capture 例外：保留面板，专门检查 UI 布局。
    if (headless && !ui_capture) {
        app.SetPanelVisible(false);
    }
    if (start_collapsed) {
        app.SetPanelCollapsed(true);
    }

    if (diag) {
        PrintGpu(app);
    }

    const jpov::WindowInfo winfo{static_cast<float>(cfg.width),
                                 static_cast<float>(cfg.height)};

    if (out_presets_dir != nullptr) {
        std::error_code error;
        std::filesystem::create_directories(out_presets_dir, error);
        if (error) {
            std::fprintf(stderr, "无法创建目录 %s: %s\n", out_presets_dir,
                         error.message().c_str());
            app.Finalize();
            return 1;
        }
        for (int index = 0; index < kPresetCount; ++index) {
            app.SetSkyState(Preset(index));
            const std::string path =
                std::string(out_presets_dir) + "/" + PresetName(index) + ".png";
            jpov::FrameTime time = JPOV::DefaultZeroFrameTime();
            time.frame_index = index;
            app.RunOnce(time, jpov::InputSnapshot{}, winfo, path.c_str());
            std::printf("已写出: %s\n", path.c_str());
        }
    } else if (out_png != nullptr) {
        jpov::FrameTime time = JPOV::DefaultZeroFrameTime();
        app.RunOnce(time, jpov::InputSnapshot{}, winfo, out_png);
        std::printf("截图已写出: %s\n", out_png);
    } else {
        app.Run();
    }

    app.Finalize();
    return 0;
}
