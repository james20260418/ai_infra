// JPOV skeleton — 烘焙层（GL-free）：SkeletonType + SkeletonPose → pose atlas 行带
//
// 与「上传层」分开：这里只做 CPU 数学（沿骨架树解算 jointWorld、折入 inverse_bind、
// 转对偶四元数、按 2D 平铺写进一段行带缓冲），不碰 GL、不碰 TextureManager。
// 因此本文件可以：① 无 GL context 的单测直接跑；② 将来整体搬进 worker 线程预烘。
//
// 烘焙数学（与旧 skeleton_manager.cc 内联实现逐字等价，2026-12-23 抽出）：
//   bone j 相对角色原点的世界矩阵沿骨架树自根向下复合：
//     jointLocal(j) = T(rest_offset[j] (+ root_offset if root)) · R(bind_rotation[j]) · R(pose.joint_rotation[j])
//     jointWorld(j) = jointWorld(parent(j)) · jointLocal(j)        （根：= jointLocal）
//   finalMatrix(j, pose) = jointWorld(j, pose) · inverse_bind(j)   （方案甲折入 inverse_bind）
//   → 刚体矩阵无损转成对偶四元数 q̂ = q + ε·t（t = ½·v̂ ⊗ q）落 atlas：
//     atlas 每骨 2 texel：texel0 = 实部 q(xyzw)、texel1 = 对偶部 t(xyzw)。
//
// 切片适配（见 interface/skeleton_types.h 的 SkeletonUploadSlice）：
//   一个切片 (row_begin, row_end, pose_begin, pose_end) 的缓冲 = 整条行带
//   [row_begin, row_end) × kSkeletonPoseAtlasDim × 4 float，先清零；只写「本行带内」的
//   texel（逐 texel 判行），跨行 pose 的其余 texel 由相邻切片负责。

#ifndef JPOV_SRC_SKELETON_SKELETON_BAKE_H_
#define JPOV_SRC_SKELETON_SKELETON_BAKE_H_

#include <vector>

#include "geom/common/quaternion.h"
#include "geom/common/vec.h"
#include "geom/math/mat4.h"
#include "tools/jpov/interface/skeleton_types.h"

namespace jpov {

// 烘焙所需的骨架派生量（从 SkeletonType 导出、跨帧持有；GL-free）。
//   parent/rest_offset/bind_rotation/inverse_bind 全部来自 SkeletonType（派生量，从不是用户输入）
//   —— inverse_bind 由 type.ComputeInverseBind() 现算，bind_rotation 为空时预填 identity。
struct SkeletonBakeDerived {
    int bone_count = 0;
    std::vector<int> parent;                        // 每骨父索引（kSkeletonNoParent = 根）
    std::vector<geom::Vec3<float>> rest_offset;     // bind 局部平移
    std::vector<geom::Quaternion<float>> bind_rotation;  // bind 局部朝向（空 → identity）
    std::vector<geom::math::Mat4> inverse_bind;     // JW_bind[j]⁻¹
};

// BuildSkeletonBakeDerived: 从骨架定义导出烘焙派生量（内部先 type.Validate()）。
// Pre-condition: type.Validate() 通过（非法 → JPOV_LOG_FATAL）。
void BuildSkeletonBakeDerived(const SkeletonType& type,
                              SkeletonBakeDerived* out /*output*/);

// BakePoseSlice: 把切片覆盖的 pose 区间烘成该切片的**行带缓冲**（RGBA32F 布局：每 texel 4 float）。
//   band 输出尺寸 = (row_end - row_begin) * kSkeletonPoseAtlasDim * 4，内部先清零
//   （尾部 padding / 该带内不属于任何 pose 的 texel 保持 0，保证上传内容确定）。
// Pre-condition: derived.bone_count > 0；poses.size() 与注册时的 pose 总数一致；
//   slice 来自 SkeletonUploadSliceAt（0 <= pose_begin <= pose_end <= poses.size()）；
//   slice.row_end > slice.row_begin 且 <= kSkeletonPoseAtlasDim。
//   每个 pose 的 bone_count（非 0 时）必须 == derived.bone_count（否则 JPOV_LOG_FATAL）。
void BakePoseSlice(const SkeletonBakeDerived& derived,
                   const std::vector<SkeletonPose>& poses,
                   const SkeletonUploadSlice& slice,
                   std::vector<float>* band /*output*/);

}  // namespace jpov

#endif  // JPOV_SRC_SKELETON_SKELETON_BAKE_H_
