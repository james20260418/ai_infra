// TextureManager 切片上传接口测试（GPU，headless JPOV）。
//
// 验证新公开 API（JPOV::RegisterUnfilledTexture / FillSubTexture / GenerateMipMap）：
//   ① 按 CPUTexture 切片逐片填充 → 渲染结果与原 RegisterTexture(path) 逐字节一致
//      （640×360 RGBA8 共 2 片；乱序填充也要一致）；
//   ② 未填纹理可以正常绘制（不 crash），结果与填满的纹理不同；
//   ③ mipmap=true + GenerateMipMap 路径可用，且与原 RegisterTexture(path, opts) 一致。

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "third_party/stb/stb_image.h"
#include "tools/jpov/include/jpov/jpov.h"

namespace {

std::vector<uint8_t> ReadBytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
}

// 读 PNG 中心像素的 RGB（校验未填纹理采样为黑）。
std::array<int, 3> CenterRgb(const std::string& path) {
    int w = 0;
    int h = 0;
    int comps = 0;
    unsigned char* pixels = stbi_load(path.c_str(), &w, &h, &comps, 4);
    if (pixels == nullptr) {
        ADD_FAILURE() << "stbi_load failed: " << path;
        return {-1, -1, -1};
    }
    const size_t o = (static_cast<size_t>(h / 2) * w + w / 2) * 4;
    const std::array<int, 3> rgb = {pixels[o], pixels[o + 1], pixels[o + 2]};
    stbi_image_free(pixels);
    return rgb;
}

jpov::CPUTexture MakePattern(int w, int h) {
    jpov::CPUTexture t = jpov::CPUTexture::Create(w, h);
    unsigned char* p = t.data();
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t o = (static_cast<size_t>(y) * w + x) * 4;
            p[o + 0] = static_cast<unsigned char>((x * 255) / (w > 1 ? w - 1 : 1));
            p[o + 1] = static_cast<unsigned char>((y * 255) / (h > 1 ? h - 1 : 1));
            p[o + 2] = static_cast<unsigned char>((x ^ y) & 0xFF);
            p[o + 3] = 255;
        }
    }
    return t;
}

class SliceUploadTestApp : public JPOV {
public:
    using JPOV::JPOV;
    void SetTextureId(uint32_t id) { tex_id_ = id; }

    void OneIteration(int64_t frame_count,
                      const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        (void)input;
        (void)winfo;
        cmds->DrawRect({0, 0}, {640, 360}, {0.0f, 0.0f, 0.0f, 1.0f});
        cmds->DrawImage(tex_id_, {0, 0}, {640, 360}, {1.0f, 1.0f, 1.0f, 1.0f});
    }

private:
    uint32_t tex_id_ = 0;
};

TEST(TextureSliceUploadTest, SlicedFillMatchesRegisterTexture) {
    const int w = 640;
    const int h = 360;
    const jpov::CPUTexture cpu = MakePattern(w, h);
    ASSERT_EQ(cpu.slice_count(), 2);
    const std::string dir = ::testing::TempDir();
    const std::string png_path = dir + "texture_slice_upload_pattern.png";
    cpu.SavePng(png_path);

    JPOV::Config cfg;
    cfg.title = "Texture Slice Upload Test";
    cfg.headless = true;
    SliceUploadTestApp app(cfg);
    app.Init();

    jpov::WindowInfo winfo;
    winfo.width = 640.0f;
    winfo.height = 360.0f;
    jpov::InputSnapshot input{};

    // 基准：原 RegisterTexture(path) 路径。
    app.SetTextureId(app.RegisterTexture(png_path));
    const std::string out_ref = dir + "texture_slice_ref.png";
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, out_ref.c_str());
    const std::vector<uint8_t> ref_bytes = ReadBytes(out_ref);
    ASSERT_GT(ref_bytes.size(), 0u);

    // 新 API：RegisterUnfilledTexture + 乱序 FillSubTexture（2 片，先第 1 片后第 0 片）。
    const uint32_t sliced_id = app.RegisterUnfilledTexture(w, h);
    for (int i = cpu.slice_count() - 1; i >= 0; --i) {
        app.FillSubTexture(sliced_id, i, cpu);
    }
    app.SetTextureId(sliced_id);
    const std::string out_sliced = dir + "texture_slice_sliced.png";
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, out_sliced.c_str());
    const std::vector<uint8_t> sliced_bytes = ReadBytes(out_sliced);
    EXPECT_EQ(sliced_bytes, ref_bytes);

    // 未填纹理：可正常绘制（不 crash），且画面与填满纹理不同。
    const uint32_t unfilled_id = app.RegisterUnfilledTexture(w, h);
    app.SetTextureId(unfilled_id);
    const std::string out_unfilled = dir + "texture_slice_unfilled.png";
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, out_unfilled.c_str());
    const std::vector<uint8_t> unfilled_bytes = ReadBytes(out_unfilled);
    EXPECT_GT(unfilled_bytes.size(), 0u);
    EXPECT_NE(unfilled_bytes, ref_bytes);
    EXPECT_EQ(CenterRgb(out_unfilled), (std::array<int, 3>{0, 0, 0}));

    // mipmap=true + GenerateMipMap：与原 RegisterTexture(path, opts) 一致。
    jpov::TextureOptions mip_opts;
    mip_opts.mipmap = true;
    app.SetTextureId(app.RegisterTexture(png_path, mip_opts));
    const std::string out_mip_ref = dir + "texture_slice_mip_ref.png";
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, out_mip_ref.c_str());
    const std::vector<uint8_t> mip_ref_bytes = ReadBytes(out_mip_ref);

    const uint32_t mip_id = app.RegisterUnfilledTexture(w, h, mip_opts);
    for (int i = 0; i < cpu.slice_count(); ++i) {
        app.FillSubTexture(mip_id, i, cpu);
    }
    app.GenerateMipMap(mip_id);
    app.SetTextureId(mip_id);
    const std::string out_mip = dir + "texture_slice_mip.png";
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, out_mip.c_str());
    const std::vector<uint8_t> mip_bytes = ReadBytes(out_mip);
    EXPECT_EQ(mip_bytes, mip_ref_bytes);

    // mipmap=true 但从未 GenerateMipMap（未填）→ 不 crash，采样黑色。
    const uint32_t unfilled_mip_id = app.RegisterUnfilledTexture(w, h, mip_opts);
    app.SetTextureId(unfilled_mip_id);
    const std::string out_unfilled_mip = dir + "texture_slice_unfilled_mip.png";
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, out_unfilled_mip.c_str());
    EXPECT_EQ(CenterRgb(out_unfilled_mip), (std::array<int, 3>{0, 0, 0}));

    app.Finalize();
}

}  // namespace
