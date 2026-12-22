// MeshManager 分片上传接口测试（GPU，headless JPOV）。
//
// 验证新公开 API（JPOV::RegisterUnfilledMesh / FillMeshSlice）：
//   ① 多切片网格（2 顶点带 + 2 索引带）乱序填充 → 渲染轮廓与原 RegisterMesh 一致；
//   ② 未完整（未填 / 只填部分切片）时引用它的 draw 被跳过：画面与空场景一致、不 crash；
//   ③ 完整后可正常绘制；UpdateMesh（实验期也走切片路径）工作且与 RegisterMesh 一致。

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "third_party/stb/stb_image.h"
#include "tools/jpov/include/jpov/jpov.h"

namespace {

struct Image {
    int width = 0;
    int height = 0;
    std::vector<unsigned char> rgba;
};

Image LoadPng(const std::string& path) {
    Image img;
    int comps = 0;
    unsigned char* px = stbi_load(path.c_str(), &img.width, &img.height, &comps, 4);
    if (px == nullptr) {
        ADD_FAILURE() << "stbi_load failed: " << path;
        return img;
    }
    img.rgba.assign(px, px + static_cast<size_t>(img.width) * img.height * 4);
    stbi_image_free(px);
    return img;
}

// 背景为黑色；像素 RGB 之和 > 12 视为前景几何。
int CountForeground(const Image& img) {
    int n = 0;
    for (size_t i = 0; i < img.rgba.size() / 4; ++i) {
        const int sum = img.rgba[i * 4 + 0] + img.rgba[i * 4 + 1] + img.rgba[i * 4 + 2];
        if (sum > 12) {
            ++n;
        }
    }
    return n;
}

// 200×200 顶点的 XZ 平面网格：40000 顶点 / 237606 索引。
// flags=position+normal → 24 B/顶点 ⇒ 2 顶点带（21845+18155）+ 2 索引带。
jpov::MeshData MakeGrid(int n) {
    jpov::MeshData md;
    md.flags = static_cast<jpov::MeshVertexFlags>(
        static_cast<uint8_t>(jpov::MeshVertexFlags::kPosition) |
        static_cast<uint8_t>(jpov::MeshVertexFlags::kNormal));
    md.positions.reserve(static_cast<size_t>(n) * n);
    md.normals.reserve(static_cast<size_t>(n) * n);
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const float x = -1.0f + 2.0f * static_cast<float>(i) / static_cast<float>(n - 1);
            const float z = -1.0f + 2.0f * static_cast<float>(j) / static_cast<float>(n - 1);
            md.positions.push_back(jpov::Vec3f(x, 0.0f, z));
            md.normals.push_back(jpov::Vec3f(0.0f, 1.0f, 0.0f));
        }
    }
    md.indices.reserve(static_cast<size_t>(n - 1) * (n - 1) * 6);
    for (int j = 0; j < n - 1; ++j) {
        for (int i = 0; i < n - 1; ++i) {
            const uint32_t a = static_cast<uint32_t>(j * n + i);
            const uint32_t b = a + 1;
            const uint32_t c = a + static_cast<uint32_t>(n);
            const uint32_t d = c + 1;
            md.indices.push_back(a);
            md.indices.push_back(c);
            md.indices.push_back(b);
            md.indices.push_back(b);
            md.indices.push_back(c);
            md.indices.push_back(d);
        }
    }
    return md;
}

class MeshSliceTestApp : public JPOV {
public:
    using JPOV::JPOV;
    void SetMesh(uint32_t id) { mesh_id_ = id; }
    void SetDrawEnabled(bool on) { draw_enabled_ = on; }

    void OneIteration(int64_t frame_count,
                      const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        (void)input;
        (void)winfo;
        cmds->camera.fbo_3d_width_ = 640.0f;
        cmds->camera.fbo_3d_height_ = 360.0f;
        cmds->ao = jpov::AoConfig{/*enabled=*/false};
        cmds->camera.position = {0.0f, 4.0f, 0.0f};
        cmds->camera.target = {0.0f, 0.0f, 0.0f};
        cmds->camera.up = {0.0f, 0.0f, 1.0f};
        cmds->camera.near = 0.05f;
        cmds->point_lights.push_back(jpov::PointLight{
            .position = {-2.0f, 4.0f, 1.0f},
            .color = {1.0f, 1.0f, 1.0f, 1.0f},
            .linear_radius = 10.0f,
            .physical_radius = 0.0f,
            .intensity = 1.0f});
        cmds->ambient = jpov::AmbientLight{.color = {1, 1, 1, 1}, .intensity = 0.3f};
        if (draw_enabled_) {
            cmds->DrawObject3D(mesh_id_, jpov::PBRMaterial::SolidColor(jpov::kColorWhite),
                               {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f});
        }
    }

private:
    uint32_t mesh_id_ = 0;
    bool draw_enabled_ = true;
};

void RunOnceTo(JPOV& app, const jpov::WindowInfo& winfo, const jpov::InputSnapshot& input,
               const std::string& path) {
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, path.c_str());
}

TEST(MeshSliceUploadTest, SlicedFillIncompleteSkipAndUpdateMesh) {
    const jpov::MeshData md = MakeGrid(200);
    ASSERT_EQ(md.UploadSliceCount(), 4);  // 2 顶点带 + 2 索引带

    const std::string dir = ::testing::TempDir();
    JPOV::Config cfg;
    cfg.title = "Mesh Slice Upload Test";
    cfg.headless = true;
    MeshSliceTestApp app(cfg);
    app.Init();

    jpov::WindowInfo winfo;
    winfo.width = 640.0f;
    winfo.height = 360.0f;
    jpov::InputSnapshot input{};

    // 基准：RegisterMesh（内部分片组合路径）。
    app.SetMesh(app.RegisterMesh(md));
    app.SetDrawEnabled(true);
    const std::string base_path = dir + "mesh_slice_baseline.png";
    RunOnceTo(app, winfo, input, base_path);
    const Image baseline = LoadPng(base_path);
    ASSERT_GT(CountForeground(baseline), 5000);

    // 新 API：RegisterUnfilledMesh + 乱序 FillMeshSlice（先索引带，再从后往前顶点带）。
    const uint32_t sliced_id = app.RegisterUnfilledMesh(jpov::MakeMeshDesc(md));
    for (int i = md.UploadSliceCount() - 1; i >= 0; --i) {
        app.FillMeshSlice(sliced_id, i, md);
    }
    app.SetMesh(sliced_id);
    const std::string sliced_path = dir + "mesh_slice_sliced.png";
    RunOnceTo(app, winfo, input, sliced_path);
    const Image sliced = LoadPng(sliced_path);
    ASSERT_EQ(sliced.rgba.size(), baseline.rgba.size());
    EXPECT_EQ(sliced.rgba, baseline.rgba) << "切片填充后的渲染与 RegisterMesh 不一致";

    // 未填 mesh：draw 被跳过 → 画面全黑、不 crash。
    const uint32_t unfilled_id = app.RegisterUnfilledMesh(jpov::MakeMeshDesc(md));
    app.SetMesh(unfilled_id);
    const std::string unfilled_path = dir + "mesh_slice_unfilled.png";
    RunOnceTo(app, winfo, input, unfilled_path);
    EXPECT_EQ(CountForeground(LoadPng(unfilled_path)), 0);

    // 只填了一半切片：仍被跳过。
    app.FillMeshSlice(unfilled_id, 0, md);
    const std::string partial_path = dir + "mesh_slice_partial.png";
    RunOnceTo(app, winfo, input, partial_path);
    EXPECT_EQ(CountForeground(LoadPng(partial_path)), 0);

    // UpdateMesh（实验期：走切片组合路径，新建完整 GPUMesh 后替换）可用：
    // 更新后渲染与基准逐像素一致。
    const uint32_t upd_id = app.RegisterMesh(md);
    app.UpdateMesh(upd_id, md);
    app.SetMesh(upd_id);
    const std::string updated_path = dir + "mesh_slice_updated.png";
    RunOnceTo(app, winfo, input, updated_path);
    const Image updated = LoadPng(updated_path);
    ASSERT_EQ(updated.rgba.size(), baseline.rgba.size());
    EXPECT_EQ(updated.rgba, baseline.rgba) << "UpdateMesh 后的渲染与基准不一致";

    app.Finalize();
}

}  // namespace
