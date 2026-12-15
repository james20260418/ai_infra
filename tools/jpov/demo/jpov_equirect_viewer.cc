// JPOV Equirect Sky Viewer — 上半球 4:1 equirect 天空球壳交互查看器
//
// 用途：检查解析云 equirect 的几何比例/畸变。CPU 按方向球采样 equirect 后
// 用 Image2D 贴到屏幕；右键拖拽/左键拖拽 = 自由视角，滚轮 = FOV，R = 重置。
//
// 约定：row0=天顶、最后一行=地平线，u 方向 360°；强制检查宽高比 4:1。

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#ifdef DrawText
#undef DrawText
#endif
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include "tools/jpov/include/jpov/jpov.h"
#include "third_party/stb/stb_image.h"

#include <GL/gl.h>
#include <GL/glext.h>
#if defined(_WIN32)
#include "third_party/gl_loader-mingw/gl_loader.h"
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#endif

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDeg2Rad = kPi / 180.0f;

bool FileExists(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr) {
        return false;
    }
    std::fclose(f);
    return true;
}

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

class EquirectViewer : public JPOV {
public:
    using JPOV::JPOV;

    void Setup(const std::string& equirect_path, int width, int height) {
        view_w_ = width;
        view_h_ = height;
        LoadEquirect(equirect_path);
        CreateScreenTexture();
        dirty_ = true;
    }

    void SetInitialView(float yaw_deg, float pitch_deg, float hfov_deg) {
        yaw_ = yaw_deg * kDeg2Rad;
        pitch_ = pitch_deg * kDeg2Rad;
        hfov_ = hfov_deg * kDeg2Rad;
        dirty_ = true;
    }

    void SetFontAliases(const std::string& ui, const std::string& latin) {
        font_ui_ = ui;
        font_latin_ = latin;
    }

    void OneIteration(int64_t frame_count,
                      const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds /*output*/) override {
        (void)frame_count;
        ApplyInput(input, winfo);
        if (dirty_) {
            RenderPerspective();
            UploadTexture();
            dirty_ = false;
        }

        const float aspect = static_cast<float>(view_w_) / view_h_;
        const float vfov = 2.0f * std::atan(std::tan(hfov_ * 0.5f) / aspect);
        jpov::Vec3f fwd, right, up;
        CameraBasis(&fwd, &right, &up);
        cmds->camera.position = {0.0f, 0.0f, 0.0f};
        cmds->camera.target = fwd * 100.0f;
        cmds->camera.up = up;
        cmds->camera.fov = vfov / kDeg2Rad;
        cmds->camera.near = 0.05f;
        cmds->camera.far = 5000.0f;

        cmds->DrawImage(tex_id_, {0.0f, 0.0f},
                        {static_cast<float>(view_w_), static_cast<float>(view_h_)},
                        jpov::Color{1.0f, 1.0f, 1.0f, 1.0f});
        DrawOverlay(cmds);
    }

private:
    void LoadEquirect(const std::string& path) {
        int w = 0;
        int h = 0;
        int comp = 0;
        unsigned char* px = stbi_load(path.c_str(), &w, &h, &comp, 3);
        if (px == nullptr) {
            std::fprintf(stderr, "加载 equirect 失败: %s — %s\n", path.c_str(),
                         stbi_failure_reason());
            std::abort();
        }
        eq_w_ = w;
        eq_h_ = h;
        eq_rgb_.assign(px, px + static_cast<size_t>(w) * h * 3);
        stbi_image_free(px);
        aspect_ = static_cast<float>(eq_w_) / static_cast<float>(eq_h_);
        std::printf("equirect: %s  %dx%d  aspect=%.4f (expect 4.0000)\n",
                    path.c_str(), eq_w_, eq_h_, aspect_);
        if (std::fabs(aspect_ - 4.0f) > 0.01f) {
            std::fprintf(stderr,
                         "WARNING: equirect 不是 4:1 上半球（实际 %.4f:1）；"
                         "几何会失真，请检查生成配置\n",
                         aspect_);
        }
    }

    void CreateScreenTexture() {
        frame_rgba_.assign(static_cast<size_t>(view_w_) * view_h_ * 4, 255);
        glGenTextures(1, &gl_tex_);
        glBindTexture(GL_TEXTURE_2D, gl_tex_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, view_w_, view_h_, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        tex_id_ = RegisterTexture(gl_tex_, view_w_, view_h_);
    }

    void CameraBasis(jpov::Vec3f* fwd, jpov::Vec3f* right, jpov::Vec3f* up) const {
        const float cp = std::cos(pitch_);
        const float sp = std::sin(pitch_);
        const float cy = std::cos(yaw_);
        const float sy = std::sin(yaw_);
        *fwd = {cp * cy, sp, cp * sy};
        *right = {-sy, 0.0f, cy};
        jpov::Vec3f u = {right->y() * fwd->z() - right->z() * fwd->y(),
                         right->z() * fwd->x() - right->x() * fwd->z(),
                         right->x() * fwd->y() - right->y() * fwd->x()};
        const float n = std::sqrt(u.x() * u.x() + u.y() * u.y() + u.z() * u.z());
        *up = {u.x() / n, u.y() / n, u.z() / n};
    }

    void RenderPerspective() {
        const int W = view_w_;
        const int H = view_h_;
        const float fx = 0.5f * W / std::tan(hfov_ * 0.5f);
        const float fy = fx;
        jpov::Vec3f fwd, right, up;
        CameraBasis(&fwd, &right, &up);
        for (int y = 0; y < H; ++y) {
            const float sy = (H * 0.5f - (y + 0.5f)) / fy;
            unsigned char* row = &frame_rgba_[static_cast<size_t>(y) * W * 4];
            for (int x = 0; x < W; ++x) {
                const float sx = (x + 0.5f - W * 0.5f) / fx;
                jpov::Vec3f d = {fwd.x() + sx * right.x() + sy * up.x(),
                                 fwd.y() + sx * right.y() + sy * up.y(),
                                 fwd.z() + sx * right.z() + sy * up.z()};
                const float inv = 1.0f / std::sqrt(d.x() * d.x() + d.y() * d.y() + d.z() * d.z());
                d = {d.x() * inv, d.y() * inv, d.z() * inv};
                if (d.y() < -1.0e-4f) {
                    // 地面 quad：y=0，相机高 cam_height_m_，20m 灰阶棋盘 + 距离雾化
                    const float t = cam_height_m_ / (-d.y());
                    const float gx = d.x() * t;
                    const float gz = d.z() * t;
                    float r = 80.0f, g = 150.0f, b = 225.0f;  // 超出 quad 时回落地平线蓝
                    if (std::fabs(gx) <= ground_half_m_ && std::fabs(gz) <= ground_half_m_) {
                        const int ix = static_cast<int>(std::floor(gx / 20.0f));
                        const int iz = static_cast<int>(std::floor(gz / 20.0f));
                        const bool odd = ((ix + iz) & 1) != 0;
                        r = odd ? 132.0f : 118.0f;
                        g = odd ? 134.0f : 120.0f;
                        b = odd ? 138.0f : 124.0f;
                        const float dist = std::sqrt(gx * gx + gz * gz);
                        const float haze = std::clamp((dist - 250.0f) / 1100.0f, 0.0f, 0.78f);
                        r = r * (1 - haze) + 80.0f * haze;
                        g = g * (1 - haze) + 150.0f * haze;
                        b = b * (1 - haze) + 225.0f * haze;
                    }
                    row[x * 4 + 0] = static_cast<unsigned char>(std::clamp(std::lround(r), 0L, 255L));
                    row[x * 4 + 1] = static_cast<unsigned char>(std::clamp(std::lround(g), 0L, 255L));
                    row[x * 4 + 2] = static_cast<unsigned char>(std::clamp(std::lround(b), 0L, 255L));
                    row[x * 4 + 3] = 255;
                    continue;
                }
                const float el = std::asin(std::clamp(d.y(), -1.0f, 1.0f));
                float v = 1.0f - el / (0.5f * kPi);
                v = std::clamp(v, 0.0f, 1.0f);
                const float az = std::atan2(d.z(), d.x());
                float u = az / (2.0f * kPi) + 0.5f;
                u = u - std::floor(u);

                const float tx = u * eq_w_ - 0.5f;
                const float ty = v * (eq_h_ - 1);
                int x0 = static_cast<int>(std::floor(tx));
                int y0i = static_cast<int>(std::floor(ty));
                const float ax = tx - x0;
                const float ay = ty - y0i;
                const int x1 = x0 + 1;
                x0 = ((x0 % eq_w_) + eq_w_) % eq_w_;
                int x1m = ((x1 % eq_w_) + eq_w_) % eq_w_;
                const int y1 = std::clamp(y0i + 1, 0, eq_h_ - 1);
                y0i = std::clamp(y0i, 0, eq_h_ - 1);
                const unsigned char* p00 = &eq_rgb_[(static_cast<size_t>(y0i) * eq_w_ + x0) * 3];
                const unsigned char* p10 = &eq_rgb_[(static_cast<size_t>(y0i) * eq_w_ + x1m) * 3];
                const unsigned char* p01 = &eq_rgb_[(static_cast<size_t>(y1) * eq_w_ + x0) * 3];
                const unsigned char* p11 = &eq_rgb_[(static_cast<size_t>(y1) * eq_w_ + x1m) * 3];
                for (int c = 0; c < 3; ++c) {
                    const float c00 = p00[c] * (1 - ax) + p10[c] * ax;
                    const float c01 = p01[c] * (1 - ax) + p11[c] * ax;
                    const float val = c00 * (1 - ay) + c01 * ay;
                    row[x * 4 + c] = static_cast<unsigned char>(
                        std::clamp(static_cast<int>(std::lround(val)), 0, 255));
                }
                row[x * 4 + 3] = 255;
            }
        }
    }

    void UploadTexture() {
        glBindTexture(GL_TEXTURE_2D, gl_tex_);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, view_w_, view_h_, GL_RGBA,
                        GL_UNSIGNED_BYTE, frame_rgba_.data());
    }

    void ApplyInput(const jpov::InputSnapshot& input, const jpov::WindowInfo& winfo) {
        (void)winfo;
        const bool dragging = input.right.IsDrag() || input.left.IsDrag();
        if (dragging && (std::fabs(input.mouse_dx) > 0.0f || std::fabs(input.mouse_dy) > 0.0f)) {
            yaw_ -= input.mouse_dx * 0.0026f;
            pitch_ += input.mouse_dy * 0.0026f;
            pitch_ = std::clamp(pitch_, -89.0f * kDeg2Rad, 89.0f * kDeg2Rad);
            dirty_ = true;
        }
        if (input.scroll_delta != 0.0f) {
            hfov_ -= input.scroll_delta * 4.0f * kDeg2Rad;
            hfov_ = std::clamp(hfov_, 25.0f * kDeg2Rad, 140.0f * kDeg2Rad);
            dirty_ = true;
        }
        if (input.GetKey(jpov::KeyCode::R).IsClick()) {
            yaw_ = 20.0f * kDeg2Rad;
            pitch_ = 12.0f * kDeg2Rad;
            hfov_ = 100.0f * kDeg2Rad;
            dirty_ = true;
        }
        const float step = 2.0f * kDeg2Rad;
        if (input.GetKey(jpov::KeyCode::Left).IsHold() || input.GetKey(jpov::KeyCode::Left).IsClick()) { yaw_ -= step; dirty_ = true; }
        if (input.GetKey(jpov::KeyCode::Right).IsHold() || input.GetKey(jpov::KeyCode::Right).IsClick()) { yaw_ += step; dirty_ = true; }
        if (input.GetKey(jpov::KeyCode::Up).IsHold() || input.GetKey(jpov::KeyCode::Up).IsClick()) { pitch_ += step; dirty_ = true; }
        if (input.GetKey(jpov::KeyCode::Down).IsHold() || input.GetKey(jpov::KeyCode::Down).IsClick()) { pitch_ -= step; dirty_ = true; }
        pitch_ = std::clamp(pitch_, -89.0f * kDeg2Rad, 89.0f * kDeg2Rad);
    }

    void DrawOverlay(jpov::RenderCommandList* cmds) {
        if (font_ui_.empty()) {
            return;
        }
        char line[512];
        const int yaw_deg = static_cast<int>(std::lround(yaw_ / kDeg2Rad));
        const int pitch_deg = static_cast<int>(std::lround(pitch_ / kDeg2Rad));
        const int fov_deg = static_cast<int>(std::lround(hfov_ / kDeg2Rad));
        std::snprintf(line, sizeof(line),
                      "equirect %dx%d  aspect %.3f:1 (upper hemisphere 4:1, row0=zenith)",
                      eq_w_, eq_h_, aspect_);
        cmds->DrawText(line, {16.0f, 14.0f}, 18.0f,
                       jpov::Color{1.0f, 1.0f, 0.95f, 1.0f},
                       jpov::TextAlignment::kTopLeft, font_latin_.empty() ? font_ui_ : font_latin_);
        std::snprintf(line, sizeof(line),
                      "yaw %d  pitch %d  hfov %d  |  ground quad 4km checker 20m, cam 1.7m  |  drag=look wheel=zoom R=reset",
                      yaw_deg, pitch_deg, fov_deg);
        cmds->DrawText(line, {16.0f, 40.0f}, 16.0f,
                       jpov::Color{0.9f, 0.95f, 1.0f, 1.0f},
                       jpov::TextAlignment::kTopLeft, font_latin_.empty() ? font_ui_ : font_latin_);
    }

    std::vector<unsigned char> eq_rgb_;
    int eq_w_ = 0;
    int eq_h_ = 0;
    float aspect_ = 0.0f;
    std::vector<unsigned char> frame_rgba_;
    int view_w_ = 1280;
    int view_h_ = 720;
    uint32_t gl_tex_ = 0;
    uint32_t tex_id_ = 0;
    float yaw_ = 20.0f * kDeg2Rad;
    float pitch_ = 12.0f * kDeg2Rad;
    float hfov_ = 100.0f * kDeg2Rad;
    float cam_height_m_ = 1.7f;
    float ground_half_m_ = 2000.0f;
    bool dirty_ = true;
    std::string font_ui_;
    std::string font_latin_;
};

std::string g_font_ui_path;
std::string g_font_latin_path;

bool RegisterFonts(JPOV::Config* cfg) {
    const std::string cjk = FindAsset("fonts/NotoSansCJK-Regular.ttc");
    g_font_ui_path = cjk.empty() ? FindAsset("fonts/DejaVuSans.ttf") : cjk;
    g_font_latin_path = FindAsset("fonts/DejaVuSans.ttf");
    if (!g_font_ui_path.empty()) {
        cfg->fonts.push_back({g_font_ui_path.c_str(), 0, "ui"});
    }
    if (!g_font_latin_path.empty()) {
        cfg->fonts.push_back({g_font_latin_path.c_str(), 0, "latin"});
    }
    return !g_font_ui_path.empty();
}

}  // namespace

int main(int argc, char** argv) {
    std::string equirect = FindAsset("analytic_cloud_equirect_ai.png");
    std::string capture_path;
    int width = 1280;
    int height = 720;
    float yaw = 20.0f;
    float pitch = 12.0f;
    float fov = 100.0f;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--equirect") == 0 && i + 1 < argc) {
            equirect = argv[++i];
        } else if (std::strcmp(argv[i], "--capture") == 0 && i + 1 < argc) {
            capture_path = argv[++i];
        } else if (std::strcmp(argv[i], "--size") == 0 && i + 1 < argc) {
            if (std::sscanf(argv[++i], "%dx%d", &width, &height) != 2) {
                std::fprintf(stderr, "bad --size\n");
                return 2;
            }
        } else if (std::strcmp(argv[i], "--yaw") == 0 && i + 1 < argc) {
            yaw = static_cast<float>(std::atof(argv[++i]));
        } else if (std::strcmp(argv[i], "--pitch") == 0 && i + 1 < argc) {
            pitch = static_cast<float>(std::atof(argv[++i]));
        } else if (std::strcmp(argv[i], "--fov") == 0 && i + 1 < argc) {
            fov = static_cast<float>(std::atof(argv[++i]));
        } else if (std::strcmp(argv[i], "-h") == 0 || std::strcmp(argv[i], "--help") == 0) {
            std::printf("用法: %s [--equirect path] [--capture out.png] [--size WxH] [--yaw deg] [--pitch deg] [--fov deg]\n", argv[0]);
            return 0;
        }
    }
    if (equirect.empty()) {
        std::fprintf(stderr, "找不到 equirect；请用 --equirect 指定，或把 analytic_cloud_equirect_ai.png 放到 exe 旁\n");
        return 2;
    }
    JPOV::Config cfg;
    cfg.title = "JPOV — Equirect Sky Viewer";
    cfg.width = width;
    cfg.height = height;
    cfg.resizable = false;
    cfg.headless = !capture_path.empty();
    cfg.debug_overlay = false;
    cfg.target_fps = 60;
    cfg.debug_log = true;
    const bool have_fonts = RegisterFonts(&cfg);
    EquirectViewer app(cfg);
    app.Init();
    app.Setup(equirect, width, height);
    if (have_fonts) {
        app.SetFontAliases("ui", "latin");
    }
    app.SetInitialView(yaw, pitch, fov);
    if (!capture_path.empty()) {
        jpov::WindowInfo winfo{static_cast<float>(width), static_cast<float>(height)};
        jpov::FrameTime time = JPOV::DefaultZeroFrameTime();
        app.RunOnce(time, jpov::InputSnapshot{}, winfo, capture_path.c_str());
        std::printf("capture: %s\n", capture_path.c_str());
    } else {
        app.Run();
    }
    app.Finalize();
    return 0;
}
