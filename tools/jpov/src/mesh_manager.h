// JPOV MeshManager — GPU 网格资源生命周期管理
//
// 管理 CPU MeshData → GPU（VAO/VBO/EBO）的上传、更新与释放。
// 作为 Renderer 的内部组件，不直接暴露给用户；
// 用户通过 JPOV::RegisterMesh / RegisterUnfilledMesh / FillMeshSlice /
// UpdateMesh / ReleaseMesh 间接使用。
//
// 上传分片（切片上传）:
//   - RegisterUnfilledMesh 按 MeshDesc 申请 VAO + 属性 VBO + EBO 并清零。
//   - FillMeshSlice 按 MeshData 的切片编号（顶点带 / 索引带，见 mesh.h）逐片写入。
//   - 所有切片填完后自动完整（bounds 计算 / wind 关节表上传）；未完整时
//     GPUMesh::complete == false，Renderer 跳过绘制。
//   - RegisterMesh 组合自这几步；UpdateMesh 保留旧的 delete→重建路径（对照用）。
//
// mesh_id:
//   - 外部 mesh_id 为 uint32_t，由 MeshManager 分配（自 1 递增）。
//   - 内部映射到 GPUMesh（持有 VAO + 分离 VBO + EBO）。
//   - 所有 GL 资源在 MeshManager 析构时统一释放。
//
// VBO 布局（按属性分离，属性缺失时对应 VBO = 0）:
//   location 0 = position  (vec3 float)   ← vbo_positions，必有
//   location 1 = normal    (vec3 float)   ← vbo_normals，flags 含 kNormal 才有
//   location 2 = uv        (vec2 float)   ← vbo_uvs，    flags 含 kUV 才有
//   location 3 = joints    (ivec4 int32)  ← vbo_joints， flags 含 kJoints 才有
//   location 4 = weights   (vec4 float)   ← vbo_weights，flags 含 kJoints 才有
//   location 5 = tangent   (vec3 float)   ← vbo_tangents，flags 含 kTangent 才有
//   location 6 = aux       (vec4 float)   ← vbo_aux，     flags 含 kRelax / kWind / kBaseTint 才有
//                                         (lag_ratio 或 joint_id, max_lag 或 phase, tint 索引, 预留)
//
// ⚠️ per-instance attribute（loc6+，Instanced draw 用，divisor=1）**不在本类职责内**：
//   实例数据是「每次 draw 的输入」，不属于不可变几何，由 InstanceBuffer
//   （src/instance_buffer.h）承载并在 draw 前临时挂到 VAO 上。
//   本类只管「RegisterMesh 时定死、之后不变」的顶点属性。
// 固定 attribute location 为后续骨骼 shader（mesh3d_skinned）预留「口子」：
// 新增 shader 只需声明相同的 layout(location=N)，无需改动本类。
#ifndef JPOV_MESH_MANAGER_H_
#define JPOV_MESH_MANAGER_H_

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "tools/jpov/interface/gpumesh.h"
#include "tools/jpov/interface/id_allocator.h"
#include "tools/jpov/interface/mesh.h"

namespace jpov {

class MeshManager {
public:
    MeshManager() = default;
    ~MeshManager();

    MeshManager(const MeshManager&) = delete;
    MeshManager& operator=(const MeshManager&) = delete;

    // RegisterMesh: 将 CPU MeshData 上传为 GPU mesh，返回 mesh_id。
    //
    // 按 data.flags 决定创建哪些属性 VBO 与 VAO attribute 绑定。
    // data.Validate() 由调用方保证（JPOV::RegisterMesh 内强制校验）。
    // 实现：RegisterUnfilledMesh(desc) → 逐片 FillMeshSlice → 自动完成。
    //
    // Pre-condition: GL context 已激活
    // Pre-condition: data.Validate() 已通过（数组对齐、flags 与数据一致）
    uint32_t RegisterMesh(const MeshData& data);

    // RegisterUnfilledMesh: 按布局描述申请 GPU 资源（VAO + 属性 VBO + EBO），内容清零。
    //
    // 不参与去重；返回 mesh_id。此时 GPUMesh::complete == false，Renderer 不会绘制它，
    // 直到所有切片（见 MeshData::UploadSliceCount）至少填过一遍。
    // 顶点属性 VBO / VAO attribute 绑定在此时就按 desc.flags 建好，之后不变。
    //
    // Pre-condition: GL context 已激活；desc 合法（vertex_count > 0、kPosition 必有、
    //   属性组合约束同 MeshData::Validate）。
    uint32_t RegisterUnfilledMesh(const MeshDesc& desc);

    // FillMeshSlice: 按 MeshData 的切片编号写入一片（顶点带或索引带）。
    //
    // 切片几何由 MeshUploadSliceAt(desc, slice_index) 决定（与用户侧 UploadSliceCount
    // 共用同一实现）。允许乱序、重复填同一片（在完整之前）；所有切片都填过后自动转为完整
    // （计算 bounds，生成 wind 关节表纹理）。完整之后调用会 CHECK 失败（更新走 UpdateMesh）。
    //
    // Pre-condition: GL context 已激活；mesh_id 为本管理器分片注册且未完整的 mesh；
    //   src 的 flags/各数量与注册时一致；0 <= slice_index < MeshUploadSliceCount(desc)。
    void FillMeshSlice(uint32_t mesh_id, int slice_index, const MeshData& src);

    // UpdateMesh: 更新已有 mesh 的顶点数据。
    //
    // new_data.flags 必须与注册时的 flags 一致（VBO 布局不能变）。
    // 实验期（约一周）：与 RegisterMesh 一样走切片组合路径（新建完整 GPUMesh 后
    // 替换旧句柄，mesh_id 不变）——让每帧动态更新的调用方也压测切片链路。
    // 稳定后计划切回旧的「删除旧 GL 资源 → 直接上传重建」路径（CreateGLMesh 保留）。
    //
    // Pre-condition: mesh_id 已注册
    // Pre-condition: new_data.Validate() 已通过
    // Pre-condition: new_data.flags == 注册时的 flags
    void UpdateMesh(uint32_t mesh_id, const MeshData& new_data);

    // ReleaseMesh: 释放 mesh 的 GL 资源并移除记录。
    //
    // mesh_id 不存在 → 静默忽略（允许重复释放）。
    // Pre-condition: GL context 已激活（或正在析构）
    void ReleaseMesh(uint32_t mesh_id);

    // GetMesh: 获取 mesh_id 对应的 GPU mesh 句柄。
    //
    // 返回 nullptr 表示 mesh_id 不存在。
    const GPUMesh* GetMesh(uint32_t mesh_id) const;

private:
    // 一个 mesh 的完整状态：GPU 句柄 + 注册时的布局描述 + 分片填充位图。
    struct Entry {
        GPUMesh mesh;
        MeshDesc desc;
        std::vector<unsigned char> slice_filled;  // 每个上传切片是否已填过（1 = 已填）
        int filled_count = 0;
    };

    // 创建 GL 资源（VAO + 按 flags 分离 VBO + EBO + 属性绑定），返回填充好句柄的 GPUMesh。
    // data 非空：直接把 data 的数组作为初始内容上传（旧直接上传路径，UpdateMesh 用）；
    // data 为空：glBufferData(nullptr) 分配并把所有缓冲区清零（分片路径用，complete=false）。
    // Pre-condition: desc 合法；data 非空时 data->Validate() 已通过且 MakeMeshDesc(*data)==desc。
    static GPUMesh AllocateGLMeshBuffers(const MeshDesc& desc, const MeshData* data);

    // 旧直接上传路径：完整 MeshData → GPUMesh（含 bounds / wind 关节表 / complete=true）。
    // 行为与分片化之前一致；当前实验期默认不走，保留用于一周后把一次性 UpdateMesh
    // 切回直传（见 UpdateMesh 注释）。
    // Pre-condition: data.Validate() 已通过
    static GPUMesh CreateGLMesh(const MeshData& data);

    // 填充一个 Entry 的一个切片（FillMeshSlice / 切片版 UpdateMesh 共用）。
    // 所有切片填完后自动补 bounds / wind 关节表并置 complete=true。
    // Pre-condition: entry 非空且未完整；src 与 entry->desc 布局一致；index 合法。
    static void FillEntrySlice(Entry* entry, int slice_index, const MeshData& src);

    // 释放单个 GPUMesh 的全部 GL 资源（VAO + 所有非 0 VBO + EBO + wind 纹理）。
    static void DestroyGLMesh(GPUMesh* mesh /*inout*/);

    // 计算模型局部 AABB 写入 mesh->bounds_min/max（positions 非空）。
    static void ComputeBounds(GPUMesh* mesh /*inout*/,
                              const std::vector<Vec3f>& positions);

    // 生成并上传 wind 关节表纹理（RGBA32F，2N×1），写入 mesh->wind_joint_tex/count。
    // Pre-condition: joints 非空；2N <= 16384（过大 CHECK 失败）。
    static void UploadWindJointTexture(GPUMesh* mesh /*inout*/,
                                       const std::vector<MeshData::WindJoint>& joints);

    // mesh_id 分配：IdAllocator（freelist/LIFO 复用 + live 集防回绕踩踏）。0 = 无效 mesh_id。
    //   原裸 uint32 next_id_++ 不回填空号、回绕会踩 live —— 换复用分配器;已释放 id 立即回到池。
    IdAllocator id_alloc_;

    // mesh_id → Entry
    std::unordered_map<uint32_t, Entry> meshes_;
};

}  // namespace jpov

#endif  // JPOV_MESH_MANAGER_H_
