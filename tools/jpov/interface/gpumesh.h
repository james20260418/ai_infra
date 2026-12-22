// JPOV GPUMesh — CPU MeshData 上传到 GPU 后的句柄
//
// GPUMesh 描述一份已驻留在 GPU 显存中的网格资源：
//   - 一个 VAO + 按属性分离的 VBO（positions/normals/uvs/joints/weights）
//   - 可选 EBO（indexed mesh；无索引时 index_count == 0）
//   - flags 记录该 mesh 声明了哪些顶点属性（与上传时的 MeshData 一致）
//
// 与 MeshData 的关系：
//   - MeshData  是 CPU 侧顶点数组（见 mesh.h），用户直接构造。
//   - GPUMesh   是 MeshData 经 MeshManager（RegisterMesh / 切片上传）后的发布结果，
//     由 MeshManager 分配并持有 GL 资源，用户持 mesh_id 引用。
//
// 设计要点（分离 VBO）：
//   - 每种属性独立 VBO，属性缺失时对应句柄为 0（如无法线则 vbo_normals == 0）。
//   - 后续骨骼蒙皮（kJoints）扩展时，vbo_joints / vbo_weights 存放
//     每顶点 4 个 int32 / 4 个 float（与 mesh.h 的 [4] 数组对应）。
//
// 生命周期：由 MeshManager 创建/释放，用户不直接 new/delete，
// 通过 RegisterMesh / UpdateMesh / ReleaseMesh 操作。

#ifndef JPOV_GPUMESH_H_
#define JPOV_GPUMESH_H_

#include <cstdint>

#include "tools/jpov/interface/mesh.h"

namespace jpov {

// GPU 端网格句柄：VAO + 按属性分离的 VBO + EBO。
// 由 MeshManager 分配并负责生命周期，用户只通过 mesh_id 引用。
struct GPUMesh {
    unsigned int vao = 0;
    unsigned int vbo_positions = 0;
    unsigned int vbo_normals = 0;   // 0 = 无法线属性
    unsigned int vbo_uvs = 0;       // 0 = 无 UV 属性
    unsigned int vbo_joints = 0;    // 0 = 无骨骼关节属性（预留）
    unsigned int vbo_weights = 0;   // 0 = 无骨骼权重属性（预留）
    unsigned int vbo_tangents = 0;  // 0 = 无切线属性（法线映射 TBN）
    // 0 = 无「次级顶点属性」（loc6，vec4）。该槽由三个特性**共享**，格式固定 4 float：
    //   · kRelax   ：(lag_ratio, max_lag, base_tint 索引, 0)     —— 布料 LAG 松弛度
    //   · kWind    ：(joint_id, phase, base_tint 索引, 0)        —— 植被风刚性段 + 湍流相位
    //   · kBaseTint：(0, 0, base_tint 索引, 0)                   —— 仅 tint 分区
    //   ⇒ .z 恒为 base tint 索引（0 = 不换色），.w 预留；kRelax 与 kWind 仍互斥（同占 .xy）。
    //   joint_id = 该顶点所属刚性段在关节表里的下标；phase = 链外湍流的逐顶点相位；
    //   路径长 L（吹倒权重）由 VS 沿关节链现算，不占顶点属性。
    unsigned int vbo_aux = 0;
    // 植被风关节表纹理（RGBA32F，2N×1：texel(2j)=(pivot.xyz,parent)、
    // texel(2j+1)=(level,phase,soft,到根的链长 cum)）。
    // 0 = 无关节表（该 mesh 不走枢轴式风）。VS 用 texelFetch(uWindJointTex, ivec2(...), 0) 取。
    unsigned int wind_joint_tex = 0;
    uint32_t wind_joint_count = 0;  // 关节表条目数（0 = 无）
    unsigned int ebo = 0;           // 0 = 无索引（non-indexed mesh）
    uint32_t vertex_count = 0;      // positions 顶点数
    uint32_t index_count = 0;       // indices 数量（0 = non-indexed）
    MeshVertexFlags flags = MeshVertexFlags::kPosition;  // 与上传时 MeshData.flags 一致

    // CPU 侧模型局部坐标的轴对齐包围盒（RegisterMesh / 分片完成时从 positions 计算缓存）。
    // 供阴影 pass 计算物体的世界包围盒（结合 Draw 的 center/up/front 变换），
    // 从而让级联 shadow 覆盖能包含“往该区域投影的物体”，即使其相机视锥之外。
    // 仅在 flags 含 kPosition（必有）时有效。
    float bounds_min[3] = {0.0f, 0.0f, 0.0f};
    float bounds_max[3] = {0.0f, 0.0f, 0.0f};

    // 上传是否完整：false = 分片上传未完成（合法中间状态，Renderer 跳过引用它的 draw）；
    // true = RegisterMesh / UpdateMesh / 全部分片填完后的可绘制状态。
    bool complete = false;
};

}  // namespace jpov

#endif  // JPOV_GPUMESH_H_
