// JPOV 静态集成验收 — 简版天光查看器
//
// 目的：**只用发布包（dist）里的公共头 + 静态库**构建一个真实可用的程序，
// 证明「拿走 dist 目录就能写 JPOV 应用」，不依赖 Bazel、不 include src/、
// 不下载第三方库。
//
// 场景与 demo/jpov_skylight_viewer 的默认场景同源，但刻意砍到最小：
//   · 一个灰色地面 + 三块 1×1×1 方块（低反 / 高光 / 金属）
//   · 天光由 CreateDefaultSkyCommand 构造，主平行光 + ambient 由它推导
//   · 无模型加载、无交互面板、无字体 —— 只保留「天空 + PBR 受光」这条主链
//
// 两种模式：
//   ./minimal_skylight_viewer                     交互窗口（需 DISPLAY）
//   ./minimal_skylight_viewer --capture out.png   headless 单帧截图（CI 用）
//
// 构建：见同目录 build_and_run.sh（纯 g++ / MinGW，不经过 Bazel）。

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "jpov/jpov.h"

namespace {

constexpr float kBoxHalf = 0.5f;
constexpr float kBoxSpacing = 1.6f;
constexpr float kGroundHalf = 20.0f;

jpov::PBRMaterial SolidMaterial(float metallic, float roughness) {
    return jpov::PBRMaterial::SolidColorMR({0.55f, 0.55f, 0.55f, 1.0f}, metallic,
                                           roughness);
}

jpov::PBRMaterial GroundMaterial() {
    return jpov::PBRMaterial::SolidColorMR({0.35f, 0.35f, 0.35f, 1.0f}, 0.0f, 1.0f);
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

// 简版天光 App：一次装配、两种运行模式共用同一份 OneIteration。
class MinimalSkyViewer : public JPOV {
public:
    using JPOV::JPOV;

    // JPOV::Init 不是虚函数：资源注册放在显式 Setup() 里，由 main 在 Init() 之后调用。
    void Setup() {
        ground_mesh_ = RegisterMesh(MakeGroundQuad());
        box_mesh_ = RegisterMesh(jpov::MeshData::MakeBox(kBoxHalf, kBoxHalf, kBoxHalf));
        mat_low_ = SolidMaterial(/*metallic=*/0.0f, /*roughness=*/1.0f);
        mat_high_ = SolidMaterial(/*metallic=*/0.0f, /*roughness=*/0.05f);
        mat_metal_ = SolidMaterial(/*metallic=*/1.0f, /*roughness=*/0.15f);
        mat_ground_ = GroundMaterial();
    }

    void OneIteration(int64_t frame_count, const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        (void)input;
        (void)winfo;

        // 固定机位：三块方块斜前方，地面占画面下半。
        cmds->camera.position = {4.2f, 2.6f, 7.5f};
        cmds->camera.target = {0.0f, 0.6f, 0.0f};
        cmds->camera.fov = 45.0f;

        // 标准天光的四大自由度：浊度 2（默认晴天）、季节中性、太阳 45° 仰角 /
        // 45° 方位，月亮固定在反日点。其余字段全走 SkyCommand 默认值。
        const jpov::Vec3f sun_dir = {0.35f, 0.65f, 0.35f};
        const float inv = 1.0f / std::sqrt(sun_dir.x() * sun_dir.x() +
                                           sun_dir.y() * sun_dir.y() +
                                           sun_dir.z() * sun_dir.z());
        const jpov::Vec3f sun = {sun_dir.x() * inv, sun_dir.y() * inv,
                                 sun_dir.z() * inv};
        const jpov::Vec3f moon = {-sun.x(), -sun.y(), -sun.z()};
        const jpov::SkyCommand sky =
            jpov::CreateDefaultSkyCommand(/*turbidity=*/2.0f,
                                          /*daylight_season_tint=*/{1.0f, 1.0f, 1.0f, 1.0f},
                                          sun, moon);

        cmds->sky = sky;
        // 主平行光 = 太阳（仰角为正）；ambient 与天色同源，避免两套参数漂移。
        cmds->sun = jpov::DirectionalLight{
            /*direction=*/{-sun.x(), -sun.y(), -sun.z()},
            /*color=*/sky.SunDirectionalColor(),
            /*intensity=*/sky.SunDirectionalIntensity(),
        };
        cmds->ambient = jpov::AmbientLight{
            .color = sky.AmbientColor(),
            .intensity = sky.AmbientIntensity(),
        };

        cmds->DrawObject3D(ground_mesh_, mat_ground_, {0.0f, 0.0f, 0.0f},
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_low_, BoxCenter(0),
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_high_, BoxCenter(1),
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        cmds->DrawObject3D(box_mesh_, mat_metal_, BoxCenter(2),
                           {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
    }

private:
    uint32_t ground_mesh_ = 0;
    uint32_t box_mesh_ = 0;
    jpov::PBRMaterial mat_low_;
    jpov::PBRMaterial mat_high_;
    jpov::PBRMaterial mat_metal_;
    jpov::PBRMaterial mat_ground_;
};

void PrintUsage(const char* argv0) {
    std::printf(
        "用法:\n"
        "  %s                         交互窗口（需 DISPLAY）\n"
        "  %s --capture <out.png>     headless 单帧截图\n",
        argv0, argv0);
}

}  // namespace

int main(int argc, char** argv) {
    const char* out_png = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--capture") == 0 && i + 1 < argc) {
            out_png = argv[++i];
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

    JPOV::Config cfg;
    cfg.title = "JPOV — Minimal Skylight Viewer (static integration test)";
    cfg.width = 1280;
    cfg.height = 720;
    cfg.resizable = false;
    cfg.headless = (out_png != nullptr);
    cfg.target_fps = 60;

    MinimalSkyViewer app(cfg);
    app.Init();
    app.Setup();
    if (out_png != nullptr) {
        const jpov::WindowInfo winfo{static_cast<float>(cfg.width),
                                     static_cast<float>(cfg.height)};
        app.RunOnce(JPOV::DefaultZeroFrameTime(), jpov::InputSnapshot{}, winfo,
                    out_png);
        std::printf("截图已写出: %s\n", out_png);
    } else {
        app.Run();
    }
    app.Finalize();
    return 0;
}
