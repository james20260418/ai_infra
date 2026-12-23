// CloudServer M4 离线 equirect 导出工具（headless GL）。
//
// 用 C1 预实验同款天气图（cover / type）和 sunset 场景跑 CloudServer boot，
// 把 Output() 的 equirect（RGBA32F，RGB=S，A=T）按原始 float32 落盘：
//   out.f32 布局：w*h*4 floats，行主序；行 0 = 纹理行 0 = 天顶（v=0）。
// 之后用 Python 脚本按 equirect→camera 投影与 C1 参考图对比。

#ifndef GL_GLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES
#endif

#include <GL/gl.h>
#include <GL/glext.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <glog/logging.h>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/interface/cpu_texture.h"
#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/skydome/cloud_server.h"
#include "tools/jpov/src/texture_manager.h"

namespace {

class NullApp : public JPOV {
public:
    using JPOV::JPOV;
    void OneIteration(int64_t, const jpov::InputSnapshot&, const jpov::WindowInfo&,
                      jpov::RenderCommandList*) override {}
};

jpov::Vec3f Mix3(const float a[3], const float b[3], float t) {
    return jpov::Vec3f(a[0] * (1 - t) + b[0] * t, a[1] * (1 - t) + b[1] * t,
                       a[2] * (1 - t) + b[2] * t);
}

float Mix1(float a, float b, float t) { return a * (1 - t) + b * t; }

// C1 预实验 el=2.6° 的 sunset→golden 插值场景（见 render_sunrise_anim.py）。
jpov::CloudInput MakeC1SunsetInput() {
    const float el_deg = 2.6f;
    const float e = el_deg * 3.141592653589793f / 180.0f;
    const float az = 20.0f * 3.141592653589793f / 180.0f;
    const float sun_dir[3] = {std::sin(az) * std::cos(e), std::sin(e),
                              std::cos(az) * std::cos(e)};
    const float u = (el_deg - 2.2f) / (10.0f - 2.2f);
    const float t = u * u * (3.0f - 2.0f * u);

    const float sun_a[3] = {1.55f, 0.70f, 0.28f};
    const float sun_b[3] = {1.25f, 0.95f, 0.66f};
    const float amb_top_a[3] = {0.16f, 0.20f, 0.34f};
    const float amb_top_b[3] = {0.30f, 0.38f, 0.56f};
    const float amb_hor_a[3] = {0.50f, 0.30f, 0.18f};
    const float amb_hor_b[3] = {0.62f, 0.52f, 0.42f};
    const float bounce_a[3] = {0.45f, 0.28f, 0.16f};
    const float bounce_b[3] = {0.50f, 0.40f, 0.30f};

    jpov::CloudInput in;
    in.sun_dir = jpov::Vec3f(sun_dir[0], sun_dir[1], sun_dir[2]).Unit();
    in.sun_color = Mix3(sun_a, sun_b, t);
    in.sky_amb_top = Mix3(amb_top_a, amb_top_b, t);
    in.sky_amb_horizon = Mix3(amb_hor_a, amb_hor_b, t);
    in.ground_color = Mix3(bounce_a, bounce_b, t);
    in.observer_pos = jpov::Vec3f(0.0f, 1.7f, 0.0f);
    in.time_s = 0.0;
    in.amb_gain = Mix1(0.66f, 0.56f, t);
    in.bounce_gain = Mix1(0.14f, 0.15f, t);
    in.haze_scale_m = Mix1(80000.0f, 85000.0f, t);
    return in;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 6) {
        std::fprintf(stderr,
                     "usage: %s <cover.png> <type.png> <noise_rgba8.raw> <out.f32> "
                     "<base_name> [equirect_w] [equirect_h] [steps] [sigma]\n",
                     argv[0]);
        return 2;
    }
    const std::string cover_path = argv[1];
    const std::string type_path = argv[2];
    const std::string noise_path = argv[3];
    const std::string out_path = argv[4];
    const std::string base_name = argv[5];
    const int eq_w = argc > 6 ? std::atoi(argv[6]) : 1024;
    const int eq_h = argc > 7 ? std::atoi(argv[7]) : 512;
    const int steps = argc > 8 ? std::atoi(argv[8]) : 48;
    const float sigma = argc > 9 ? static_cast<float>(std::atof(argv[9])) : 0.018f;

    JPOV::Config cfg;
    cfg.title = "CloudServer Equirect Dump";
    cfg.headless = true;
    NullApp app(cfg);
    app.Init();

    jpov::TextureManager tm;
    jpov::ShaderManager sm;

    // 天气图：cover/type 灰度 PNG → RGBA8 纹理（R=cover, G=type；shader 只读 .rg）。
    const jpov::CPUTexture cover = jpov::CPUTexture::DecodeFile(cover_path);
    const jpov::CPUTexture type = jpov::CPUTexture::DecodeFile(type_path);
    CHECK_EQ(cover.width(), type.width());
    CHECK_EQ(cover.height(), type.height());
    const int ww = cover.width();
    const int wh = cover.height();
    jpov::CPUTexture weather = jpov::CPUTexture::Create(ww, wh);
    unsigned char* wp = weather.data();
    const unsigned char* cp = cover.data();
    const unsigned char* tp = type.data();
    for (size_t i = 0; i < static_cast<size_t>(ww) * wh; ++i) {
        wp[i * 4 + 0] = cp[i * 4];
        wp[i * 4 + 1] = tp[i * 4];
        wp[i * 4 + 2] = 0;
        wp[i * 4 + 3] = 255;
    }
    jpov::TextureOptions weather_opts;
    weather_opts.repeat = true;
    const uint32_t weather_id = tm.RegisterUnfilledTexture(ww, wh, weather_opts);
    for (int i = 0; i < weather.slice_count(); ++i) {
        tm.FillSubTexture(weather_id, i, weather);
    }

    // C2 预实验 3D 噪声体（RGBA8, 256³；<z,y,x,rgba8> 行主序）。
    const int kNoiseRes = 256;
    std::vector<unsigned char> noise_raw(
        static_cast<size_t>(kNoiseRes) * kNoiseRes * kNoiseRes * 4);
    {
        std::ifstream in(noise_path, std::ios::binary);
        CHECK(in.good()) << "无法打开 noise raw: " << noise_path;
        in.read(reinterpret_cast<char*>(noise_raw.data()),
                static_cast<std::streamsize>(noise_raw.size()));
        CHECK_EQ(static_cast<size_t>(in.gcount()), noise_raw.size())
            << "noise raw 大小不足（需要 256³×4 字节）";
    }

    jpov::CloudServerConfig c;
    c.equirect_width = eq_w;
    c.equirect_height = eq_h;
    c.steps_per_key = 10;
    c.boot_up_steps = 10;
    c.weather_tex_id = weather_id;
    c.noise_resolution = kNoiseRes;
    c.noise_voxels = noise_raw.data();
    c.period_m = 48000.0f;
    c.cloud_base_m = 3000.0f;
    c.cloud_top_m = 5000.0f;
    c.sigma_ext_per_m = sigma;
    c.max_dist_m = 60000.0f;
    c.max_march_steps = steps;
    c.lut_width = 256;
    c.lut_height = 256;
    c.lut_depth = 32;
    c.sun_taps = 16;
    c.sun_tap_step_m = 400.0f;

    jpov::CloudServerImpl server(c);
    server.Init(tm, sm);
    const jpov::CloudInput input = MakeC1SunsetInput();
    for (int i = 0; i < c.boot_up_steps; ++i) {
        server.Step(input);
    }
    const jpov::CloudBuildProgress p = server.BuildProgress();
    LOG(INFO) << "boot progress " << p.completed_units << "/" << p.total_units;
    CHECK(server.Output().has_value()) << "boot 完成但没有 Output";
    const uint32_t out_id = *server.Output();
    CHECK_EQ(out_id, server.output_texture_id());
    int dbg_w = 0;
    int dbg_h = 0;
    CHECK(tm.GetSize(out_id, &dbg_w, &dbg_h));
    LOG(INFO) << "output tex size " << dbg_w << "x" << dbg_h << " eq " << eq_w << "x" << eq_h;

    glBindTexture(GL_TEXTURE_2D, tm.GetGLTexture(out_id));
    std::vector<float> pixels(static_cast<size_t>(eq_w) * eq_h * 4, 0.0f);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, pixels.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));

    std::ofstream out(out_path, std::ios::binary);
    CHECK(out.good());
    out.write(reinterpret_cast<const char*>(pixels.data()),
              static_cast<std::streamsize>(pixels.size() * sizeof(float)));
    out.close();

    // 顺手生成一个 meta.txt，记录导出参数与格式约定。
    const std::string meta_path = out_path + ".meta.txt";
    std::ofstream meta(meta_path);
    meta << "name=" << base_name << "\n";
    meta << "w=" << eq_w << "\n";
    meta << "h=" << eq_h << "\n";
    meta << "channels=4 (RGB=S, A=T)\n";
    meta << "row0=zenith (v=0)\n";
    meta << "u=0.5 -> +X; phi=(u-0.5)*2pi; elev=(0.5-v)*pi\n";
    meta << "steps=" << steps << "\n";
    meta.close();

    LOG(INFO) << "wrote " << out_path << " (" << eq_w << "x" << eq_h << ")";
    server.Finalize();
    return 0;
}
