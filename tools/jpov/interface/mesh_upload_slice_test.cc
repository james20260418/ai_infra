// MeshData 分片上传布局单元测试 —— 纯 CPU、GL-free。
//
// 守住 MeshDesc / MeshUploadSliceCount / MeshUploadSliceAt 的切片契约：
//   ① 顶点带：每片 ≤ 512 KiB 单元（按每顶点字节数换算顶点数），覆盖所有顶点恰好一次；
//   ② 索引片：跟在顶点片之后，512 KiB / 4 = 131072 index/片，覆盖所有 index 恰好一次；
//   ③ 边界：单顶点 / 0 index / 满片 / 跨片；
//   ④ MeshData::UploadSliceCount() 与 MeshDesc 版同源一致；MakeMeshDesc 字段正确。

#include "tools/jpov/interface/mesh.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <initializer_list>
#include <vector>

namespace {

jpov::MeshVertexFlags Flags(std::initializer_list<jpov::MeshVertexFlags> list) {
    uint8_t bits = 0;
    for (jpov::MeshVertexFlags f : list) {
        bits = static_cast<uint8_t>(bits | static_cast<uint8_t>(f));
    }
    return static_cast<jpov::MeshVertexFlags>(bits);
}

jpov::MeshData MakeData(jpov::MeshVertexFlags flags, int vertex_count, int index_count) {
    jpov::MeshData md;
    md.flags = flags;
    md.positions.resize(static_cast<size_t>(vertex_count));
    if (jpov::MeshHasFlag(flags, jpov::MeshVertexFlags::kNormal)) {
        md.normals.resize(static_cast<size_t>(vertex_count));
    }
    if (jpov::MeshHasFlag(flags, jpov::MeshVertexFlags::kUV)) {
        md.uvs.resize(static_cast<size_t>(vertex_count));
    }
    if (jpov::MeshHasFlag(flags, jpov::MeshVertexFlags::kJoints)) {
        md.joint_indices.resize(static_cast<size_t>(vertex_count));
        md.joint_weights.resize(static_cast<size_t>(vertex_count));
    }
    if (jpov::MeshHasFlag(flags, jpov::MeshVertexFlags::kTangent)) {
        md.tangents.resize(static_cast<size_t>(vertex_count));
    }
    if (jpov::MeshHasFlag(flags, jpov::MeshVertexFlags::kRelax)) {
        md.relaxations.resize(static_cast<size_t>(vertex_count));
    }
    if (jpov::MeshHasFlag(flags, jpov::MeshVertexFlags::kBaseTint)) {
        md.base_tint.resize(static_cast<size_t>(vertex_count));
    }
    if (jpov::MeshHasFlag(flags, jpov::MeshVertexFlags::kWind)) {
        md.wind_link.resize(static_cast<size_t>(vertex_count));
    }
    md.indices.resize(static_cast<size_t>(index_count));
    return md;
}

struct Expect {
    jpov::MeshVertexFlags flags;
    int vertex_count;
    int index_count;
    int expected_vertex_slices;
    int expected_index_slices;
};

void CheckCase(const Expect& e) {
    jpov::MeshData md = MakeData(e.flags, e.vertex_count, e.index_count);
    const jpov::MeshDesc desc = jpov::MakeMeshDesc(md);
    EXPECT_EQ(desc.flags, md.flags);
    EXPECT_EQ(desc.vertex_count, e.vertex_count);
    EXPECT_EQ(desc.index_count, e.index_count);
    EXPECT_EQ(desc.wind_joint_count, 0);

    const int total = jpov::MeshUploadSliceCount(desc);
    EXPECT_EQ(total, e.expected_vertex_slices + e.expected_index_slices);
    EXPECT_EQ(md.UploadSliceCount(), total);

    int covered_vertices = 0;
    int covered_indices = 0;
    for (int i = 0; i < total; ++i) {
        const jpov::MeshUploadSlice s = jpov::MeshUploadSliceAt(desc, i);
        if (!s.is_indices) {
            EXPECT_LT(i, e.expected_vertex_slices);
            EXPECT_EQ(s.first, covered_vertices);
            EXPECT_GT(s.count, 0);
            EXPECT_LE(s.first + s.count, e.vertex_count);
            covered_vertices += s.count;
        } else {
            EXPECT_GE(i, e.expected_vertex_slices);
            EXPECT_EQ(s.first, covered_indices);
            EXPECT_GT(s.count, 0);
            EXPECT_LE(s.first + s.count, e.index_count);
            covered_indices += s.count;
        }
    }
    EXPECT_EQ(covered_vertices, e.vertex_count);
    EXPECT_EQ(covered_indices, e.index_count);
}

TEST(MeshUploadSliceTest, VertexAndIndexSliceLayout) {
    using F = jpov::MeshVertexFlags;
    // pos-only: 12 B/顶点；24 顶点/36 索引 ⇒ 1 顶点片 + 1 索引片。
    CheckCase({Flags({F::kPosition}), 24, 36, 1, 1});
    // 单顶点、无索引 ⇒ 1 顶点片、0 索引片。
    CheckCase({Flags({F::kPosition, F::kNormal}), 1, 0, 1, 0});
    // pos+normal+uv = 32 B/顶点；16384 顶点/片；64000 ⇒ 4 顶点片、0 索引片。
    CheckCase({Flags({F::kPosition, F::kNormal, F::kUV}), 64000, 0, 4, 0});
    // 全属性（pos+normal+uv+joints+weights+tangent+relax/aux）= 92 B/顶点；
    // 524288 / 92 = 5698 顶点/片；100000 ⇒ ceil(100000/5698)=18 片。
    const F full = Flags({F::kPosition, F::kNormal, F::kUV, F::kJoints,
                          F::kTangent, F::kRelax, F::kBaseTint});
    CheckCase({full, 100000, 0, 18, 0});
    // 索引恰好满载 2 片 + 1 个尾：131072*2+1 ⇒ 3 索引片。
    CheckCase({Flags({F::kPosition}), 1, 131072 * 2 + 1, 1, 3});
    // 恰好整除：131072 索引 ⇒ 1 索引片。
    CheckCase({Flags({F::kPosition}), 1, 131072, 1, 1});
}

TEST(MeshUploadSliceTest, SliceBoundaries) {
    using F = jpov::MeshVertexFlags;
    // 32 B/顶点 → 16384 顶点/片；2 片 = 32768 顶点整。
    const jpov::MeshDesc desc =
        jpov::MakeMeshDesc(MakeData(Flags({F::kPosition, F::kNormal, F::kUV}), 16384 * 2 + 1, 0));
    ASSERT_EQ(jpov::MeshUploadSliceCount(desc), 3);
    const jpov::MeshUploadSlice s0 = jpov::MeshUploadSliceAt(desc, 0);
    const jpov::MeshUploadSlice s1 = jpov::MeshUploadSliceAt(desc, 1);
    const jpov::MeshUploadSlice s2 = jpov::MeshUploadSliceAt(desc, 2);
    EXPECT_EQ(s0.first, 0);
    EXPECT_EQ(s0.count, 16384);
    EXPECT_EQ(s1.first, 16384);
    EXPECT_EQ(s1.count, 16384);
    EXPECT_EQ(s2.first, 32768);
    EXPECT_EQ(s2.count, 1);
}

}  // namespace
