// JPOV skeleton — 烘焙层实现（GL-free；从旧 skeleton_manager.cc 内联烘焙抽出，数学等价）。

#define _USE_MATH_DEFINES
#include <cmath>

#include "tools/jpov/src/skeleton/skeleton_bake.h"

#include <algorithm>
#include <cstddef>
#include <vector>

#include <glog/logging.h>

#include "geom/math/dual_quat.h"
#include "tools/jpov/src/geom_bridge.h"

namespace jpov {

namespace {

using Mat4 = geom::math::Mat4;
using geom::math::DualQuat;
using geom::math::JointLocal;
using geom::math::Mat4Mul;

// 把一根骨的**对偶四元数**写进行带缓冲：一根骨占 2 个连续 texel（实部 q + 对偶部 t）。
//   bone_flat0 = 该骨在本 pose 内的全局平坦 texel 下标；行带只接收 [row_lo, row_hi) 内的 texel。
//   band 为整条行带（(row_hi-row_lo) 个 texel 的 RGBA32F），x 由 flat-row_lo 得。
void PutDualQuatTexels(const DualQuat& dq, int bone_flat0, int row_lo, int row_hi,
                       std::vector<float>* band) {
    const geom::Quaternion<float> parts[2] = {dq.q, dq.t};
    for (int k = 0; k < 2; ++k) {
        const int flat = bone_flat0 + k;
        if (flat < row_lo || flat >= row_hi) {
            continue;  // 本 texel 不在此行带
        }
        float* out = band->data() + static_cast<size_t>(flat - row_lo) * 4;
        out[0] = parts[k].x;
        out[1] = parts[k].y;
        out[2] = parts[k].z;
        out[3] = parts[k].w;
    }
}

}  // namespace

void BuildSkeletonBakeDerived(const SkeletonType& type, SkeletonBakeDerived* out) {
    CHECK(out != nullptr);
    type.Validate();
    const int bone = type.bone_count();
    CHECK_GT(bone, 0) << "BuildSkeletonBakeDerived: bone_count 必须 >0";

    SkeletonBakeDerived derived;
    derived.bone_count = bone;
    derived.parent.resize(static_cast<size_t>(bone));
    derived.rest_offset.resize(static_cast<size_t>(bone));
    derived.bind_rotation.resize(static_cast<size_t>(bone));
    for (int j = 0; j < bone; ++j) {
        const SkeletonJoint& joint = type.joints[static_cast<size_t>(j)];
        derived.parent[static_cast<size_t>(j)] = joint.parent;
        derived.rest_offset[static_cast<size_t>(j)] =
            jpov::geom_bridge::ToGeom(joint.rest_offset);
        derived.bind_rotation[static_cast<size_t>(j)] =
            type.bind_rotation.empty()
                ? geom::Quaternion<float>::Identity()
                : jpov::geom_bridge::ToGeom(type.bind_rotation[static_cast<size_t>(j)]);
    }

    // 骨架级 inverse_bind：派生量，由 joints + bind_rotation 现算（见 SkeletonType::ComputeInverseBind）。
    {
        const std::vector<std::array<float, 16>> ibm = type.ComputeInverseBind();
        CHECK_EQ(ibm.size(), static_cast<size_t>(bone))
            << "BuildSkeletonBakeDerived: ComputeInverseBind 尺寸异常";
        derived.inverse_bind.resize(static_cast<size_t>(bone));
        for (int j = 0; j < bone; ++j) {
            for (int k = 0; k < 16; ++k) {
                derived.inverse_bind[static_cast<size_t>(j)].m[k] =
                    ibm[static_cast<size_t>(j)][k];
            }
        }
    }
    *out = std::move(derived);
}

void BakePoseSlice(const SkeletonBakeDerived& derived,
                   const std::vector<SkeletonPose>& poses,
                   const SkeletonUploadSlice& slice,
                   std::vector<float>* band) {
    CHECK(band != nullptr);
    const int bone = derived.bone_count;
    CHECK_GT(bone, 0) << "BakePoseSlice: derived.bone_count 必须 >0";
    const int pose_count = static_cast<int>(poses.size());
    CHECK_GE(slice.pose_begin, 0);
    CHECK_LE(slice.pose_begin, slice.pose_end);
    CHECK_LE(slice.pose_end, pose_count) << "BakePoseSlice: pose_end 超出 poses 数量";
    CHECK_GE(slice.row_begin, 0);
    CHECK_GT(slice.row_end, slice.row_begin);
    CHECK_LE(slice.row_end, kSkeletonPoseAtlasDim) << "BakePoseSlice: row_end 超出 atlas 高度";

    const int pose_tex_w = bone * 2;
    const int row_lo = slice.row_begin * kSkeletonPoseAtlasDim;
    const int row_hi = slice.row_end * kSkeletonPoseAtlasDim;
    const size_t band_texels =
        static_cast<size_t>(slice.row_end - slice.row_begin) * kSkeletonPoseAtlasDim;
    band->assign(band_texels * 4, 0.0f);  // 尾部 padding / 带内空洞保持 0

    std::vector<Mat4> jw(static_cast<size_t>(bone));
    for (int p = slice.pose_begin; p < slice.pose_end; ++p) {
        const SkeletonPose& pose = poses[static_cast<size_t>(p)];
        if (pose.bone_count != 0) {
            CHECK_EQ(pose.bone_count, bone)
                << "BakePoseSlice: pose[" << p << "] bone_count " << pose.bone_count
                << " 应 == 骨架 " << bone;
        }
        for (int j = 0; j < bone; ++j) {
            const bool is_root = (derived.parent[static_cast<size_t>(j)] == kSkeletonNoParent);
            geom::Vec3<float> off = derived.rest_offset[static_cast<size_t>(j)];
            if (is_root) {
                // root-motion：仅根骨平移多吃 pose.root_offset（见 docs/jpov_root_offset_design.md）。
                off = geom::Vec3<float>(off.x() + pose.root_offset.x(),
                                        off.y() + pose.root_offset.y(),
                                        off.z() + pose.root_offset.z());
            }
            const geom::Quaternion<float>& bind = derived.bind_rotation[static_cast<size_t>(j)];
            const geom::Quaternion<float> pose_rot =
                pose.joint_rotation.size() > static_cast<size_t>(j)
                    ? jpov::geom_bridge::ToGeom(pose.joint_rotation[static_cast<size_t>(j)])
                    : geom::Quaternion<float>::Identity();
            const Mat4 local = JointLocal(off, bind, pose_rot);
            if (is_root) {
                jw[static_cast<size_t>(j)] = local;
            } else {
                const int pr = derived.parent[static_cast<size_t>(j)];
                CHECK(pr >= 0 && pr < j) << "parent 拓扑序乱(应在 Validate 抓)";
                jw[static_cast<size_t>(j)] = Mat4Mul(jw[static_cast<size_t>(pr)], local);
            }
            // final = jointWorld[j] × inverse_bind[j]（方案甲折入）
            const Mat4 final_m = Mat4Mul(jw[static_cast<size_t>(j)],
                                         derived.inverse_bind[static_cast<size_t>(j)]);
            // 刚体矩阵 → 对偶四元数（含缩放/剪切的非刚体矩阵会 LOG(FATAL)）。
            const DualQuat dq = geom::math::DualQuatFromRigidMatrix(final_m);
            const int bone_flat0 = p * pose_tex_w + j * 2;
            PutDualQuatTexels(dq, bone_flat0, row_lo, row_hi, band);
        }
    }
}

}  // namespace jpov
