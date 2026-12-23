// JPOV skeleton — pose atlas 上传切片公式纯 CPU 单测（GL-free）。
//
// 切片规则（interface/skeleton_types.h 的 SkeletonUploadSliceCount / At）是骨架分片上传的
// 唯一真值：这里钉住行带划分、pose 区间、跨行 pose 同时出现在相邻两片、以及边界/溢出校验。
// 断言纪律：每条断言都有能令其失败的合法实现改动（行数算错 / 片数算错 / pose 区间截断错）。

#include "tools/jpov/interface/skeleton_types.h"

#include <gtest/gtest.h>

namespace jpov {
namespace {

// 23 骨 × 1000 pose：pose_tex_w=46 → flat=46000 → full_rows=ceil(46000/2048)=23。
// 每片 16 行（512 KiB / 32 KiB）⇒ 2 片：片0 行[0,16)、片1 行[16,23)。
TEST(SkeletonUploadSliceTest, TwoSlicesForTypicalClip) {
    const int bone = 23;
    const int poses = 1000;
    ASSERT_EQ(SkeletonUploadSliceCount(bone, poses), 2);

    const SkeletonUploadSlice s0 = SkeletonUploadSliceAt(bone, poses, 0);
    EXPECT_EQ(s0.row_begin, 0);
    EXPECT_EQ(s0.row_end, 16);
    EXPECT_EQ(s0.pose_begin, 0);
    // 行带覆盖到平坦 texel 32768；floor(32768/46)=712 的 pose 跨越 32768 边界 →
    // 片0 必须包含它（pose_end 含 712 ⇒ 713）。
    EXPECT_EQ(s0.pose_end, 713);

    const SkeletonUploadSlice s1 = SkeletonUploadSliceAt(bone, poses, 1);
    EXPECT_EQ(s1.row_begin, 16);
    EXPECT_EQ(s1.row_end, 23);
    // 跨行 pose 712 同时落在片1（起点 712*46=32752 < 32768）。
    EXPECT_EQ(s1.pose_begin, 712);
    EXPECT_EQ(s1.pose_end, poses);
}

// 单 pose 极小输入：1 骨 × 1 pose = 2 texel → full_rows=1 → 1 片覆盖 1 行。
TEST(SkeletonUploadSliceTest, TinyInputSingleSlice) {
    ASSERT_EQ(SkeletonUploadSliceCount(1, 1), 1);
    const SkeletonUploadSlice s = SkeletonUploadSliceAt(1, 1, 0);
    EXPECT_EQ(s.row_begin, 0);
    EXPECT_EQ(s.row_end, 1);
    EXPECT_EQ(s.pose_begin, 0);
    EXPECT_EQ(s.pose_end, 1);
}

// 恰好整片边界：64 骨（pose_tex_w=128）→ 每行 16 pose → 16 行 = 256 pose 恰好 1 片；
// 257 pose → 17 行 → 2 片（第 2 片 1 行）。
TEST(SkeletonUploadSliceTest, ExactSliceBoundary) {
    ASSERT_EQ(SkeletonUploadSliceCount(64, 256), 1);
    ASSERT_EQ(SkeletonUploadSliceCount(64, 257), 2);
    const SkeletonUploadSlice last = SkeletonUploadSliceAt(64, 257, 1);
    EXPECT_EQ(last.row_begin, 16);
    EXPECT_EQ(last.row_end, 17);
    EXPECT_EQ(last.pose_begin, 256);
    EXPECT_EQ(last.pose_end, 257);
}

// 满容量（2048² texel）不溢出：1 骨（pose_tex_w=2）→ 容量 2097152 pose。
// 先验证上限可算（full_rows = 2048 → 128 片），再验证超 1 个 pose 触发 fatal。
TEST(SkeletonUploadSliceTest, FullCapacityOk) {
    const int bone = 1;
    const int poses = kSkeletonPoseAtlasDim * kSkeletonPoseAtlasDim / 2;
    const int slices = SkeletonUploadSliceCount(bone, poses);
    EXPECT_EQ(slices, 128);
    const SkeletonUploadSlice last = SkeletonUploadSliceAt(bone, poses, slices - 1);
    EXPECT_EQ(last.row_end, kSkeletonPoseAtlasDim);
    EXPECT_EQ(last.pose_end, poses);
}

TEST(SkeletonUploadSliceTest, CapacityOverflowDies) {
    const int bone = 1;
    const int poses = kSkeletonPoseAtlasDim * kSkeletonPoseAtlasDim / 2 + 1;
    EXPECT_DEATH(SkeletonUploadSliceCount(bone, poses), "超出 atlas 容量");
}

// 一行放不下一个 pose（bone=1025 → pose_tex_w=2050 > 2048）。
TEST(SkeletonUploadSliceTest, OnePoseTooWideDies) {
    EXPECT_DEATH(SkeletonUploadSliceCount(1025, 1), "一行放不下一个 pose");
}

// 片索引越界必须 fatal（不能静默返回空切片）。
TEST(SkeletonUploadSliceTest, IndexOutOfRangeDies) {
    EXPECT_DEATH(SkeletonUploadSliceAt(23, 1000, -1), "index 越界");
    EXPECT_DEATH(SkeletonUploadSliceAt(23, 1000, 2), "index 越界");
}

}  // namespace
}  // namespace jpov
