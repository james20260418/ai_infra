// SkeletonManager 分片上传接口测试（GPU，headless JPOV）。
//
// 验证新公开 API（JPOV::RegisterUnfilledSkeletonManager / FillSkeletonManagerSlice）：
//   ① 1000 pose × 23 骨 = 2 片（512 KiB 行带）：乱序逐片填充 → 渲染结果与原一次性
//      RegisterSkeleton 逐字节一致；
//   ② 未完整（未填 / 只填一片）时引用它的 draw 被跳过：画面与空场景一致、不 crash；
//   ③ 填完后完整；完整之后再填 → FATAL。

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/interface/mixamo23_skeleton.h"
#include "tools/jpov/interface/skeleton_mannequin.h"

namespace {

constexpr int kResW = 640;
constexpr int kResH = 360;

std::vector<uint8_t> ReadBytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
}

// 1000 个明显不同的 pose（每骨绕 X 轴转不同角度；各 pose 不同 → atlas 取错位会改像素）。
std::vector<jpov::SkeletonPose> MakePoses(int bone_count, int pose_count) {
    std::vector<jpov::SkeletonPose> poses;
    poses.reserve(static_cast<size_t>(pose_count));
    for (int p = 0; p < pose_count; ++p) {
        jpov::SkeletonPose pose = jpov::SkeletonPose::Identity(bone_count);
        for (int j = 0; j < bone_count; ++j) {
            const float angle = 0.02f * static_cast<float>((p + 3 * j) % 41);
            pose.joint_rotation[static_cast<size_t>(j)] =
                jpov::Quaternion<float>::FromAxisAngle(jpov::Vec3f(1.0f, 0.0f, 0.0f), angle);
        }
        poses.push_back(std::move(pose));
    }
    return poses;
}

class SkeletonSliceTestApp : public JPOV {
public:
    using JPOV::JPOV;
    void SetMesh(uint32_t id) { mesh_id_ = id; }
    void SetSkeleton(uint32_t id) { skel_id_ = id; }
    void SetDrawEnabled(bool on) { draw_enabled_ = on; }

    void SetPoseIndices(int a, int b, int c) {
        pose_indices_ = {a, b, c};
    }

    void OneIteration(int64_t frame_count,
                      const jpov::InputSnapshot& input,
                      const jpov::WindowInfo& winfo,
                      jpov::RenderCommandList* cmds) override {
        (void)frame_count;
        (void)input;
        (void)winfo;
        cmds->camera.fbo_3d_width_ = static_cast<float>(kResW);
        cmds->camera.fbo_3d_height_ = static_cast<float>(kResH);
        cmds->camera.position = {0.0f, 0.0f, 6.0f};
        cmds->camera.target = {0.0f, 0.0f, 0.0f};
        cmds->camera.up = {0.0f, 1.0f, 0.0f};
        cmds->camera.fov = 60.0f;
        cmds->camera.near = 0.05f;
        cmds->camera.far = 100.0f;
        cmds->ao = jpov::AoConfig{/*enabled=*/false};
        cmds->ambient = jpov::AmbientLight{.color = {1.0f, 1.0f, 1.0f, 1.0f},
                                           .intensity = 1.0f};
        cmds->tone_mapping = false;
        if (!draw_enabled_) {
            return;
        }
        std::vector<jpov::SkinnedInstanceState> insts;
        for (int i = 0; i < 3; ++i) {
            jpov::SkinnedInstanceState inst;
            inst.transform.center = {-2.0f + 2.0f * static_cast<float>(i), 0.0f, 0.0f};
            inst.transform.up = {0.0f, 1.0f, 0.0f};
            inst.transform.front = {0.0f, 0.0f, 1.0f};
            inst.transform.scale = 0.6f;
            inst.pose_a = pose_indices_[static_cast<size_t>(i)];
            inst.pose_b = inst.pose_a;
            inst.ratio = 0.0f;
            insts.push_back(inst);
        }
        cmds->DrawMeshWithSkeleton(mesh_id_, skel_id_,
                                   jpov::PBRMaterial::SolidColor(jpov::kColorWhite),
                                   std::move(insts));
    }

private:
    uint32_t mesh_id_ = 0;
    uint32_t skel_id_ = 0;
    bool draw_enabled_ = true;
    std::array<int, 3> pose_indices_ = {0, 0, 0};
};

TEST(SkeletonSliceUploadTest, SlicedFillMatchesOneShotAndIncompleteSkipped) {
    const int pose_count = 1000;
    const jpov::SkeletonType type = jpov::Mixamo23Skeleton(1.6f);
    const int bone_count = type.bone_count();
    ASSERT_EQ(bone_count, 23);
    ASSERT_EQ(jpov::SkeletonUploadSliceCount(bone_count, pose_count), 2);
    const std::vector<jpov::SkeletonPose> poses = MakePoses(bone_count, pose_count);
    const jpov::MeshData man_mesh = jpov::BuildMannequinMeshInBoneSpace(type, 0.8f);

    JPOV::Config cfg;
    cfg.title = "Skeleton Slice Upload Test";
    cfg.headless = true;
    SkeletonSliceTestApp app(cfg);
    app.Init();
    app.SetPoseIndices(/*a=*/0, /*b=*/500, /*c=*/999);
    const uint32_t man_mesh_id = app.RegisterMesh(man_mesh);
    app.SetMesh(man_mesh_id);

    jpov::WindowInfo winfo;
    winfo.width = static_cast<float>(kResW);
    winfo.height = static_cast<float>(kResH);
    const jpov::InputSnapshot input{};
    const std::string dir = ::testing::TempDir();
    std::vector<uint8_t> control_bytes;

    // 对照帧：“有 skinned 指令但什么都没画”——骨架完整 + 一块未上传的 mesh（GPUMesh
    // complete=false → 各 draw 入口跳过）。它让 3D 管线路径与背景状态和正式帧一致，
    // 是判定「骨架未完整 → draw 被整批跳过」的逐字节基准。（画上人物时背景才不是
    // 无 3D 时的默认灰色 0.1；所以不能用「什么都不画」当基准。）
    const uint32_t unfilled_mesh_id = app.RegisterUnfilledMesh(jpov::MakeMeshDesc(man_mesh));
    {
        app.SetDrawEnabled(true);
        app.SetMesh(unfilled_mesh_id);
        app.SetSkeleton(app.RegisterSkeleton(type, poses));
        const std::string out_control = dir + "skeleton_slice_control.png";
        app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, out_control.c_str());
        control_bytes = ReadBytes(out_control);
        ASSERT_GT(control_bytes.size(), 0u);
        app.SetMesh(man_mesh_id);
    }

    // 基准：旧的一次性 RegisterSkeleton。
    const std::string out_ref = dir + "skeleton_slice_ref.png";
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, out_ref.c_str());
    const std::vector<uint8_t> ref_bytes = ReadBytes(out_ref);
    EXPECT_NE(ref_bytes, control_bytes) << "基准场景应有骨架像素（否则测试无意义）";

    // 新 API：未填 → 画面 == 对照帧（draw 被跳过，不 crash）。
    const uint32_t sliced_id = app.RegisterUnfilledSkeletonManager(type, pose_count);
    app.SetSkeleton(sliced_id);
    const std::string out_unfilled = dir + "skeleton_slice_unfilled.png";
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, out_unfilled.c_str());
    EXPECT_EQ(ReadBytes(out_unfilled), control_bytes);

    // 只填一片（2 片里的第 0 片）→ 仍未完整 → 画面 == 对照帧。
    app.FillSkeletonManagerSlice(sliced_id, 0, poses);
    const std::string out_partial = dir + "skeleton_slice_partial.png";
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, out_partial.c_str());
    EXPECT_EQ(ReadBytes(out_partial), control_bytes);

    // 填剩下的一片（乱序：先 0 后 1 与逆序都可；这里是 0→1 之后再来一次逆序对照）→ 完整。
    app.FillSkeletonManagerSlice(sliced_id, 1, poses);
    const std::string out_sliced = dir + "skeleton_slice_sliced.png";
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, out_sliced.c_str());
    EXPECT_EQ(ReadBytes(out_sliced), ref_bytes);

    // 乱序 / 重复填：另一份先填 1 再填 0，结果同样一致。
    const uint32_t reversed_id = app.RegisterUnfilledSkeletonManager(type, pose_count);
    app.SetSkeleton(reversed_id);
    app.FillSkeletonManagerSlice(reversed_id, 1, poses);
    app.FillSkeletonManagerSlice(reversed_id, 0, poses);
    const std::string out_reversed = dir + "skeleton_slice_reversed.png";
    app.RunOnce(JPOV::DefaultZeroFrameTime(), input, winfo, out_reversed.c_str());
    EXPECT_EQ(ReadBytes(out_reversed), ref_bytes);

    // 完整之后不能再填（与 mesh 的 FillMeshSlice 同语义）。
    EXPECT_DEATH(app.FillSkeletonManagerSlice(reversed_id, 0, poses), "已完整");

    app.Finalize();
}

}  // namespace
