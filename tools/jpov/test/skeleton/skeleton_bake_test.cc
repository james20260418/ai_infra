// JPOV skeleton — 烘焙层纯 CPU 单测（GL-free；不需要 GL context）。
//
// 覆盖：
//   ① 最小骨架的数学确定性：1 骨 + 根平移 → atlas 两个 texel 精确等于对偶四元数
//      (q=identity, t=½·v̂)；
//   ② 分片烘焙 ≡ 整块烘焙：多 slice 逐片烘的行带拼起来（按行写回）与一次烘整张三切片
//      区间逐 float 一致（跨行 pose 在相邻两片各算一次、各自只写自己行内的 texel）；
//   ③ 行带大小 / 尾部长零 / 每 pose 每骨实部为单位四元数（非平凡断言：取错位/写零都会失败）。

#include "tools/jpov/src/skeleton/skeleton_bake.h"

#include <cmath>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tools/jpov/interface/skeleton_types.h"

namespace jpov {
namespace {

Quaternion<float> MakeRot(float angle) {
    return Quaternion<float>::FromAxisAngle(Vec3f(0.0f, 1.0f, 0.0f), angle);
}

// 6 骨链：非零 rest_offset + 非平凡 bind 朝向（覆盖 JointLocal / 沿树复合）。
SkeletonType MakeChainSkeleton(int bone_count) {
    SkeletonType type;
    type.joints.resize(static_cast<size_t>(bone_count));
    type.bind_rotation.resize(static_cast<size_t>(bone_count));
    for (int j = 0; j < bone_count; ++j) {
        SkeletonJoint& joint = type.joints[static_cast<size_t>(j)];
        joint.parent = (j == 0) ? kSkeletonNoParent : j - 1;
        joint.rest_offset = {0.0f, 0.5f, 0.0f};
        joint.name = "b" + std::to_string(j);
        type.bind_rotation[static_cast<size_t>(j)] =
            Quaternion<float>::FromAxisAngle(Vec3f(1.0f, 0.0f, 0.0f), 0.3f);
    }
    type.Validate();
    return type;
}

TEST(SkeletonBakeTest, OneBoneRootOffsetExactDualQuat) {
    SkeletonType type;
    SkeletonJoint root;
    root.parent = kSkeletonNoParent;
    root.rest_offset = {0.0f, 0.0f, 0.0f};
    root.name = "root";
    type.joints.push_back(root);
    type.Validate();

    SkeletonBakeDerived derived;
    BuildSkeletonBakeDerived(type, &derived);

    std::vector<SkeletonPose> poses = {SkeletonPose::Identity(1)};
    poses[0].root_offset = {1.0f, -2.0f, 0.5f};

    SkeletonUploadSlice slice;
    slice.row_begin = 0;
    slice.row_end = 1;
    slice.pose_begin = 0;
    slice.pose_end = 1;
    std::vector<float> band;
    BakePoseSlice(derived, poses, slice, &band);

    ASSERT_EQ(band.size(), static_cast<size_t>(kSkeletonPoseAtlasDim) * 4);
    // texel0 = 实部 q = identity；texel1 = 对偶部 t = ½·v̂ ⊗ q = (0.5·v.xyz, 0)。
    EXPECT_FLOAT_EQ(band[0], 0.0f);
    EXPECT_FLOAT_EQ(band[1], 0.0f);
    EXPECT_FLOAT_EQ(band[2], 0.0f);
    EXPECT_FLOAT_EQ(band[3], 1.0f);
    EXPECT_NEAR(band[4], 0.5f, 1e-6f);
    EXPECT_NEAR(band[5], -1.0f, 1e-6f);
    EXPECT_NEAR(band[6], 0.25f, 1e-6f);
    EXPECT_FLOAT_EQ(band[7], 0.0f);
    // 其余 texel 必须为零（尾部 padding）。
    for (size_t i = 8; i < band.size(); ++i) {
        ASSERT_FLOAT_EQ(band[i], 0.0f) << "band[" << i << "] 应保持 0";
    }
}

TEST(SkeletonBakeTest, SliceBakeMatchesWholeBake) {
    const int bone = 6;
    const int pose_count = 6000;  // 6000*12 texel = 72000 → full_rows=36 → 3 片（16+16+4）
    const SkeletonType type = MakeChainSkeleton(bone);
    SkeletonBakeDerived derived;
    BuildSkeletonBakeDerived(type, &derived);

    std::vector<SkeletonPose> poses;
    poses.reserve(static_cast<size_t>(pose_count));
    for (int p = 0; p < pose_count; ++p) {
        SkeletonPose pose = SkeletonPose::Identity(bone);
        // 让各 pose 明显不同（每骨角度随 pose 变化），并给部分 pose 根平移。
        for (int j = 0; j < bone; ++j) {
            const float angle = 0.01f * static_cast<float>((p + 7 * j) % 97);
            pose.joint_rotation[static_cast<size_t>(j)] = MakeRot(angle);
        }
        pose.root_offset = {0.001f * static_cast<float>(p % 13), 0.0f, 0.0f};
        poses.push_back(std::move(pose));
    }

    const int pose_tex_w = bone * 2;
    const int full_rows =
        (pose_count * pose_tex_w + kSkeletonPoseAtlasDim - 1) / kSkeletonPoseAtlasDim;
    ASSERT_EQ(full_rows, 36);
    const int slice_count = SkeletonUploadSliceCount(bone, pose_count);
    ASSERT_EQ(slice_count, 3);

    // 整块烘焙：范围 = 全部行 + 全部 pose。
    SkeletonUploadSlice whole;
    whole.row_begin = 0;
    whole.row_end = full_rows;
    whole.pose_begin = 0;
    whole.pose_end = pose_count;
    std::vector<float> whole_band;
    BakePoseSlice(derived, poses, whole, &whole_band);
    ASSERT_EQ(whole_band.size(),
              static_cast<size_t>(full_rows) * kSkeletonPoseAtlasDim * 4);

    // 分片烘焙：逐片写回同一张行带缓冲（哨兵 -12345 用于确认每行都被覆盖）。
    std::vector<float> assembled(
        static_cast<size_t>(full_rows) * kSkeletonPoseAtlasDim * 4, -12345.0f);
    for (int i = 0; i < slice_count; ++i) {
        const SkeletonUploadSlice s = SkeletonUploadSliceAt(bone, pose_count, i);
        std::vector<float> band;
        BakePoseSlice(derived, poses, s, &band);
        ASSERT_EQ(band.size(),
                  static_cast<size_t>(s.row_end - s.row_begin) * kSkeletonPoseAtlasDim * 4);
        const size_t off =
            static_cast<size_t>(s.row_begin) * kSkeletonPoseAtlasDim * 4;
        for (size_t k = 0; k < band.size(); ++k) {
            assembled[off + k] = band[k];
        }
        // 片内行带尾部（超过总 texel 的部分）必须为 0（最后一片才有尾部）。
        if (s.row_end == full_rows) {
            const size_t used_end =
                static_cast<size_t>(pose_count) * pose_tex_w * 4 -
                static_cast<size_t>(s.row_begin) * kSkeletonPoseAtlasDim * 4;
            for (size_t k = used_end; k < band.size(); ++k) {
                ASSERT_FLOAT_EQ(band[k], 0.0f) << "末片尾部应清零: k=" << k;
            }
        }
    }
    for (size_t k = 0; k < assembled.size(); ++k) {
        ASSERT_FLOAT_EQ(assembled[k], whole_band[k])
            << "分片拼接与整块烘焙不一致: 下标 " << k;
    }

    // 每个 pose 每骨的实部（texel0）都必须是单位四元数；且非所有 pose 相同。
    std::vector<float> distinct_check;
    for (int p = 0; p < pose_count; ++p) {
        for (int j = 0; j < bone; ++j) {
            const size_t off = static_cast<size_t>(p * pose_tex_w + j * 2) * 4;
            const float norm = std::sqrt(whole_band[off + 0] * whole_band[off + 0] +
                                         whole_band[off + 1] * whole_band[off + 1] +
                                         whole_band[off + 2] * whole_band[off + 2] +
                                         whole_band[off + 3] * whole_band[off + 3]);
            ASSERT_NEAR(norm, 1.0f, 1e-4f) << "pose " << p << " bone " << j;
        }
        if (p == 0 || p == 1) {
            const size_t off = static_cast<size_t>(p * pose_tex_w) * 4;
            distinct_check.push_back(whole_band[off + 3]);
        }
    }
    EXPECT_NE(distinct_check[0], distinct_check[1]) << "不同 pose 的 atlas 内容不应相同";
}

}  // namespace
}  // namespace jpov
