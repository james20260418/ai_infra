// JPOV MeshManager 实现 — CPU MeshData → GPU (VAO/VBO/EBO) 上传/更新/释放

// MinGW: geom/common/math_util.h 用 M_PI，必须在**本 TU 首次 include <cmath> 之前**
// 定义 _USE_MATH_DEFINES（在头文件里定义太晚）。与 fbx_loader.cc 同款保护。
#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

#include "tools/jpov/src/mesh_manager.h"

// GL 头文件必须最先 include（在 MinGW #define 宏替换之前），否则 GL 常量
// 在 MinGW 路径下不可见。顺序：GL 常量声明 → 再 #define 函数名映射。
//
// Linux/Mesa: 使用标准 GL 符号（libGL 直接导出），VAO 等 GL 3.x 函数声明
//   来自 <GL/glext.h>（配合 GL_GLEXT_PROTOTYPES 导出原型）。
// Windows/MinGW: gl_loader 用 wglGetProcAddress 运行时加载函数指针。
#ifdef _WIN32
#include <GL/gl.h>
#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include "third_party/gl_loader-mingw/gl_loader.h"

// glXxx→gl_Xxx 别名宏已集成在 gl_loader.h 中（#ifdef _WIN32），本文件不再重复定义。

// MinGW 的 GL/gl.h 是 OpenGL 1.1 头，缺少 VAO/缓冲相关常量，手动补齐标准值。
#ifndef GL_ARRAY_BUFFER
#define GL_ARRAY_BUFFER 0x8892
#endif
#ifndef GL_ELEMENT_ARRAY_BUFFER
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#endif
#ifndef GL_STATIC_DRAW
#define GL_STATIC_DRAW 0x88E4
#endif
#ifndef GL_FLOAT
#define GL_FLOAT 0x1406
#endif
#ifndef GL_INT
#define GL_INT 0x1404
#endif
#ifndef GL_UNSIGNED_INT
#define GL_UNSIGNED_INT 0x1405
#endif
#ifndef GL_FALSE
#define GL_FALSE 0
#endif
// 植被风关节表纹理（RGBA32F + 最近邻/边缘夹取）用到的 GL 1.2+ 常量。
// MinGW 的 GL/gl.h 只到 1.1，未声明；本文件不引 <GL/glext.h>（避免与 gl_loader 的
// 函数宏别名冲突），故就地补标准值，语义与 glext.h 一致。
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#ifndef GL_RGBA32F
#define GL_RGBA32F 0x8814
#endif
// OpenGL 1.5+；gl.glBufferData 的 size 参数类型，MinGW 1.1 头未定义。
// 用指针宽度的有符号整数（对应 GLsizeiptr 标准语义）。
#ifndef GLsizeiptr
#ifdef _WIN64
typedef long long GLsizeiptr;
#else
typedef long GLsizeiptr;
#endif
#endif
#else
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>
#endif

#include <glog/logging.h>

namespace jpov {

namespace {

// 关节表在资产里用 7 个 float 存（末位 parent 是 float），这里解码回下标。
int ParentOfJoint(const MeshData::WindJoint& j) {
    return static_cast<int>(std::lround(j.parent));
}

// 两枢轴之间的距离（米）。
float PivotDistance(const float a[3], const float b[3]) {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// 父链最多走多少**段**。三份 VS 的 `kMaxWindChain = 16` 是**节点**数（含自己），
// 即最多 15 段；这里按段数对齐 —— 超过上限的段 VS 本来就不参与变换，链长若算进去
// 就会让吹倒位移和实际旋转的链不一致。
constexpr int kMaxChainSegments = 15;

bool HasAuxAttributes(MeshVertexFlags flags) {
    return MeshHasFlag(flags, MeshVertexFlags::kRelax) ||
           MeshHasFlag(flags, MeshVertexFlags::kWind) ||
           MeshHasFlag(flags, MeshVertexFlags::kBaseTint);
}

// 校验 MeshDesc 的布局规则（结构约束与 MeshData::Validate 一致；不含数据内容检查）。
void ValidateMeshDesc(const MeshDesc& desc) {
    CHECK_GT(desc.vertex_count, 0)
        << "MeshDesc: vertex_count 必须 > 0";
    CHECK_GE(desc.index_count, 0) << "MeshDesc: index_count 必须 >= 0";
    CHECK_GE(desc.wind_joint_count, 0) << "MeshDesc: wind_joint_count 必须 >= 0";
    CHECK(MeshHasFlag(desc.flags, MeshVertexFlags::kPosition))
        << "MeshDesc: kPosition 为必有属性，flags 必须包含它";
    if (MeshHasFlag(desc.flags, MeshVertexFlags::kTangent)) {
        CHECK(MeshHasFlag(desc.flags, MeshVertexFlags::kNormal))
            << "MeshDesc: kTangent 需要 kNormal";
        CHECK(MeshHasFlag(desc.flags, MeshVertexFlags::kUV))
            << "MeshDesc: kTangent 需要 kUV";
    }
    CHECK(!(MeshHasFlag(desc.flags, MeshVertexFlags::kRelax) &&
            MeshHasFlag(desc.flags, MeshVertexFlags::kWind)))
        << "MeshDesc: kRelax 与 kWind 互斥";
    CHECK(!(MeshHasFlag(desc.flags, MeshVertexFlags::kWind) &&
            MeshHasFlag(desc.flags, MeshVertexFlags::kJoints)))
        << "MeshDesc: kWind 与 kJoints 互斥";
    if (MeshHasFlag(desc.flags, MeshVertexFlags::kWind)) {
        CHECK_GT(desc.wind_joint_count, 0)
            << "MeshDesc: kWind 需要 wind_joint_count > 0（关节表）";
    }
    CHECK_LE(static_cast<int64_t>(desc.wind_joint_count) * 2, 16384)
        << "MeshDesc: wind_joint 表过大（2N 超纹理宽上限）: N=" << desc.wind_joint_count;
}

// 校验 FillMeshSlice 的源数据与注册布局一致（O(1) 长度检查；不做逐顶点内容校验）。
void CheckSourceLayout(const MeshData& src, const MeshDesc& desc) {
    CHECK_EQ(static_cast<uint32_t>(src.flags), static_cast<uint32_t>(desc.flags))
        << "FillMeshSlice: src.flags 与注册时不一致";
    const size_t vn = static_cast<size_t>(desc.vertex_count);
    CHECK_EQ(static_cast<int>(src.positions.size()), desc.vertex_count)
        << "FillMeshSlice: positions.size() 与 vertex_count 不一致";
    CHECK_EQ(static_cast<int>(src.indices.size()), desc.index_count)
        << "FillMeshSlice: indices.size() 与 index_count 不一致";
    CHECK_EQ(static_cast<int>(src.wind_joints.size()), desc.wind_joint_count)
        << "FillMeshSlice: wind_joints.size() 与 wind_joint_count 不一致";
    if (MeshHasFlag(desc.flags, MeshVertexFlags::kNormal)) {
        CHECK_EQ(src.normals.size(), vn) << "FillMeshSlice: normals 长度不一致";
    }
    if (MeshHasFlag(desc.flags, MeshVertexFlags::kUV)) {
        CHECK_EQ(src.uvs.size(), vn) << "FillMeshSlice: uvs 长度不一致";
    }
    if (MeshHasFlag(desc.flags, MeshVertexFlags::kTangent)) {
        CHECK_EQ(src.tangents.size(), vn) << "FillMeshSlice: tangents 长度不一致";
    }
    if (MeshHasFlag(desc.flags, MeshVertexFlags::kJoints)) {
        CHECK_EQ(src.joint_indices.size(), vn) << "FillMeshSlice: joint_indices 长度不一致";
        CHECK_EQ(src.joint_weights.size(), vn) << "FillMeshSlice: joint_weights 长度不一致";
    }
    if (MeshHasFlag(desc.flags, MeshVertexFlags::kRelax)) {
        CHECK_EQ(src.relaxations.size(), vn) << "FillMeshSlice: relaxations 长度不一致";
    }
    if (MeshHasFlag(desc.flags, MeshVertexFlags::kWind)) {
        CHECK_EQ(src.wind_link.size(), vn) << "FillMeshSlice: wind_link 长度不一致";
    }
    if (MeshHasFlag(desc.flags, MeshVertexFlags::kBaseTint)) {
        CHECK_EQ(src.base_tint.size(), vn) << "FillMeshSlice: base_tint 长度不一致";
    }
}

// 合成 aux 顶点属性（loc6 vec4）：把 relaxations / wind_link / base_tint
// 打包成 [first, first+count) 区间的 float 数组（布局见 mesh_manager.h 文件头）。
void PackAuxRange(const MeshData& data, int first, int count, std::vector<float>* out) {
    CHECK(out != nullptr);
    CHECK_GE(first, 0);
    CHECK_GE(count, 0);
    out->assign(static_cast<size_t>(count) * 4, 0.0f);
    for (int i = 0; i < count; ++i) {
        const size_t vi = static_cast<size_t>(first + i);
        float* dst = out->data() + static_cast<size_t>(i) * 4;
        if (!data.relaxations.empty()) {
            dst[0] = data.relaxations[vi].x();   // lag_ratio
            dst[1] = data.relaxations[vi].y();   // max_lag（米）
        }
        if (!data.wind_link.empty()) {
            dst[0] = data.wind_link[vi].x();     // joint_id
            dst[1] = data.wind_link[vi].y();     // phase
        }
        if (!data.base_tint.empty()) {
            // 索引以 float 上传：VS 统一按 float 读，再取整成 int 经 flat varying 传给 FS。
            dst[2] = static_cast<float>(data.base_tint[vi]);
        }
    }
}

// 以一块零缓冲覆盖当前绑定的 GL 缓冲区（每次不超过全局上传单元）。
void ZeroBoundBufferContents(GLenum target, GLsizeiptr bytes) {
    CHECK_GE(bytes, 0);
    if (bytes == 0) {
        return;
    }
    const GLsizeiptr chunk = std::min<GLsizeiptr>(
        bytes, static_cast<GLsizeiptr>(kGpuUploadSliceBytes));
    const std::vector<unsigned char> zeros(static_cast<size_t>(chunk), 0);
    for (GLsizeiptr offset = 0; offset < bytes; offset += chunk) {
        const GLsizeiptr n = std::min<GLsizeiptr>(chunk, bytes - offset);
        glBufferSubData(target, static_cast<GLsizeiptr>(offset),
                        static_cast<GLsizeiptr>(n), zeros.data());
    }
}

// 把一个 vector 的 [first, first+count) 元素上传到当前设计的 GL_ARRAY_BUFFER（只绑不写）。
template <typename T>
void UploadArrayRange(unsigned int vbo, const std::vector<T>& elems,
                      int first, int count) {
    CHECK_NE(vbo, 0u);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferSubData(GL_ARRAY_BUFFER,
                    static_cast<GLsizeiptr>(static_cast<size_t>(first) * sizeof(T)),
                    static_cast<GLsizeiptr>(static_cast<size_t>(count) * sizeof(T)),
                    elems.data() + first);
}

// 上传一个顶点带切片：写所有已启用属性 VBO 的对应顶点区间（含合成 aux）。
void UploadVertexSlice(const GPUMesh& mesh, const MeshData& src,
                       int first, int count) {
    UploadArrayRange(mesh.vbo_positions, src.positions, first, count);
    if (MeshHasFlag(mesh.flags, MeshVertexFlags::kNormal)) {
        UploadArrayRange(mesh.vbo_normals, src.normals, first, count);
    }
    if (MeshHasFlag(mesh.flags, MeshVertexFlags::kUV)) {
        UploadArrayRange(mesh.vbo_uvs, src.uvs, first, count);
    }
    if (MeshHasFlag(mesh.flags, MeshVertexFlags::kJoints)) {
        UploadArrayRange(mesh.vbo_joints, src.joint_indices, first, count);
        UploadArrayRange(mesh.vbo_weights, src.joint_weights, first, count);
    }
    if (MeshHasFlag(mesh.flags, MeshVertexFlags::kTangent)) {
        UploadArrayRange(mesh.vbo_tangents, src.tangents, first, count);
    }
    if (HasAuxAttributes(mesh.flags)) {
        std::vector<float> packed;
        PackAuxRange(src, first, count, &packed);
        glBindBuffer(GL_ARRAY_BUFFER, mesh.vbo_aux);
        glBufferSubData(GL_ARRAY_BUFFER,
                        static_cast<GLsizeiptr>(static_cast<size_t>(first) * 4 * sizeof(float)),
                        static_cast<GLsizeiptr>(static_cast<size_t>(count) * 4 * sizeof(float)),
                        packed.data());
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

}  // namespace

MeshManager::~MeshManager() {
    for (auto& kv : meshes_) {
        DestroyGLMesh(&kv.second.mesh);
    }
    meshes_.clear();
}

uint32_t MeshManager::RegisterMesh(const MeshData& data) {
    // 校验由 JPOV::RegisterMesh 强制 data.Validate() 保证，这里再防御一次
    data.Validate();

    // 组合路径：按 desc 申请空资源 → 逐片填满 → 自动完成（bounds / wind 表）。
    const MeshDesc desc = MakeMeshDesc(data);
    const uint32_t id = RegisterUnfilledMesh(desc);
    const int slices = data.UploadSliceCount();
    for (int i = 0; i < slices; ++i) {
        FillMeshSlice(id, i, data);
    }

    const Entry& entry = meshes_.at(id);
    LOG(INFO) << "MeshManager: registered mesh id=" << id
              << " vertices=" << entry.mesh.vertex_count
              << " indices=" << entry.mesh.index_count
              << " flags=" << static_cast<uint32_t>(entry.mesh.flags);
    return id;
}

uint32_t MeshManager::RegisterUnfilledMesh(const MeshDesc& desc) {
    ValidateMeshDesc(desc);
    const int slice_count = MeshUploadSliceCount(desc);

    Entry entry;
    entry.mesh = AllocateGLMeshBuffers(desc, nullptr);
    entry.desc = desc;
    entry.slice_filled.assign(static_cast<size_t>(slice_count), 0);
    entry.filled_count = 0;

    const uint32_t id = id_alloc_.Acquire();
    meshes_[id] = std::move(entry);
    return id;
}

void MeshManager::FillEntrySlice(Entry* entry, int slice_index, const MeshData& src) {
    CHECK(entry != nullptr);
    CHECK(!entry->mesh.complete) << "FillEntrySlice: mesh 已完整";
    CheckSourceLayout(src, entry->desc);
    CHECK_GE(slice_index, 0) << "FillSubMesh: slice_index 越界: " << slice_index;
    CHECK_LT(slice_index, static_cast<int>(entry->slice_filled.size()))
        << "FillSubMesh: slice_index 越界: " << slice_index;

    const MeshUploadSlice slice = MeshUploadSliceAt(entry->desc, slice_index);
    if (!slice.is_indices) {
        UploadVertexSlice(entry->mesh, src, slice.first, slice.count);
    } else {
        CHECK_NE(entry->mesh.ebo, 0u);
        // EBO 绑定属于 VAO 状态：写入索引片必须先绑回该 mesh 的 VAO。
        glBindVertexArray(entry->mesh.vao);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, entry->mesh.ebo);
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER,
                        static_cast<GLsizeiptr>(static_cast<size_t>(slice.first) * sizeof(uint32_t)),
                        static_cast<GLsizeiptr>(static_cast<size_t>(slice.count) * sizeof(uint32_t)),
                        src.indices.data() + slice.first);
        glBindVertexArray(0);
    }

    if (entry->slice_filled[slice_index] == 0) {
        entry->slice_filled[slice_index] = 1;
        ++entry->filled_count;
    }
    if (entry->filled_count == static_cast<int>(entry->slice_filled.size())) {
        // 所有切片都已填过：补齐派生状态（bounds / wind 关节表），转可绘制。
        ComputeBounds(&entry->mesh, src.positions);
        if (!src.wind_joints.empty()) {
            UploadWindJointTexture(&entry->mesh, src.wind_joints);
        }
        GLenum err = glGetError();
        CHECK_EQ(err, GL_NO_ERROR)
            << "MeshManager: GL error after mesh slice completion, code=" << err;
        entry->mesh.complete = true;
    }
}

void MeshManager::FillMeshSlice(uint32_t mesh_id, int slice_index, const MeshData& src) {
    auto it = meshes_.find(mesh_id);
    CHECK(it != meshes_.end()) << "FillMeshSlice: mesh_id=" << mesh_id << " 未注册";
    Entry& entry = it->second;
    CHECK(!entry.mesh.complete)
        << "FillMeshSlice: mesh_id=" << mesh_id << " 已完整；更新请用 UpdateMesh";
    FillEntrySlice(&entry, slice_index, src);
}

void MeshManager::UpdateMesh(uint32_t mesh_id, const MeshData& new_data) {
    auto it = meshes_.find(mesh_id);
    CHECK(it != meshes_.end())
        << "MeshManager::UpdateMesh: mesh_id=" << mesh_id << " 未注册";

    new_data.Validate();

    // VBO 布局不能变：flags 必须与注册时一致
    MeshVertexFlags old_flags = it->second.mesh.flags;
    CHECK_EQ(static_cast<uint32_t>(old_flags),
             static_cast<uint32_t>(new_data.flags))
        << "MeshManager::UpdateMesh: 新数据 flags 与注册时不一致"
        << " (registered=" << static_cast<uint32_t>(old_flags)
        << ", new=" << static_cast<uint32_t>(new_data.flags) << ")";

    // 实验期（约一周，2026-12-22 起）：UpdateMesh 也走切片组合路径，让每帧动态
    // 更新场景一起压测切片链路（新建完整 GPUMesh 后替换旧句柄，mesh_id 不变）。
    // 稳定后切回旧的 Delete → CreateGLMesh 直接上传（CreateGLMesh 已保留）。
    const MeshDesc desc = MakeMeshDesc(new_data);
    const int slice_count = MeshUploadSliceCount(desc);
    Entry rebuilt;
    rebuilt.mesh = AllocateGLMeshBuffers(desc, nullptr);
    rebuilt.desc = desc;
    rebuilt.slice_filled.assign(static_cast<size_t>(slice_count), 0);
    rebuilt.filled_count = 0;
    for (int i = 0; i < slice_count; ++i) {
        FillEntrySlice(&rebuilt, i, new_data);
    }
    CHECK(rebuilt.mesh.complete);

    DestroyGLMesh(&it->second.mesh);
    it->second = std::move(rebuilt);
}

void MeshManager::ReleaseMesh(uint32_t mesh_id) {
    auto it = meshes_.find(mesh_id);
    if (it == meshes_.end()) {
        return;
    }
    DestroyGLMesh(&it->second.mesh);
    meshes_.erase(it);
    id_alloc_.Release(mesh_id);  // 空号回池，供后续 RegisterMesh 立即复用。
}

const GPUMesh* MeshManager::GetMesh(uint32_t mesh_id) const {
    auto it = meshes_.find(mesh_id);
    if (it == meshes_.end()) {
        return nullptr;
    }
    return &it->second.mesh;
}

GPUMesh MeshManager::AllocateGLMeshBuffers(const MeshDesc& desc, const MeshData* data) {
    const int vertex_count = desc.vertex_count;
    const size_t vn = static_cast<size_t>(vertex_count);

    GPUMesh mesh;
    mesh.flags = desc.flags;
    mesh.vertex_count = static_cast<uint32_t>(vertex_count);
    mesh.index_count = static_cast<uint32_t>(desc.index_count);
    mesh.complete = false;

    glGenVertexArrays(1, &mesh.vao);
    CHECK_NE(mesh.vao, 0u) << "MeshManager: glGenVertexArrays failed";
    glBindVertexArray(mesh.vao);

    // 创建并绑定一个 ARRAY_BUFFER：data != nullptr 直接作为初始内容；
    // data == nullptr 申请显存后立刻清零（GL 规范里 nullptr 的内容是未定义的）。
    auto make_array_buffer = [](GLsizeiptr bytes, const void* ptr) -> unsigned int {
        unsigned int vbo = 0;
        glGenBuffers(1, &vbo);
        CHECK_NE(vbo, 0u) << "MeshManager: glGenBuffers failed";
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glBufferData(GL_ARRAY_BUFFER, bytes, ptr, GL_STATIC_DRAW);
        if (ptr == nullptr) {
            ZeroBoundBufferContents(GL_ARRAY_BUFFER, bytes);
        }
        return vbo;
    };

    // ---- position（必有，location 0）----
    mesh.vbo_positions = make_array_buffer(
        static_cast<GLsizeiptr>(vn * sizeof(Vec3f)),
        data ? data->positions.data() : nullptr);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE,
                          sizeof(Vec3f), reinterpret_cast<const void*>(0));

    // ---- normal（可选，location 1）----
    if (MeshHasFlag(desc.flags, MeshVertexFlags::kNormal)) {
        mesh.vbo_normals = make_array_buffer(
            static_cast<GLsizeiptr>(vn * sizeof(Vec3f)),
            data ? data->normals.data() : nullptr);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE,
                              sizeof(Vec3f), reinterpret_cast<const void*>(0));
    }

    // ---- uv（可选，location 2）----
    if (MeshHasFlag(desc.flags, MeshVertexFlags::kUV)) {
        mesh.vbo_uvs = make_array_buffer(
            static_cast<GLsizeiptr>(vn * sizeof(Vec2f)),
            data ? data->uvs.data() : nullptr);
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE,
                              sizeof(Vec2f), reinterpret_cast<const void*>(0));
    }

    // ---- joints / weights（可选，location 3/4，骨骼蒙皮预留）----
    if (MeshHasFlag(desc.flags, MeshVertexFlags::kJoints)) {
        mesh.vbo_joints = make_array_buffer(
            static_cast<GLsizeiptr>(vn * sizeof(std::array<int32_t, 4>)),
            data ? data->joint_indices.data() : nullptr);
        glEnableVertexAttribArray(3);
        glVertexAttribIPointer(3, 4, GL_INT, sizeof(int32_t) * 4,
                               reinterpret_cast<const void*>(0));

        mesh.vbo_weights = make_array_buffer(
            static_cast<GLsizeiptr>(vn * sizeof(std::array<float, 4>)),
            data ? data->joint_weights.data() : nullptr);
        glEnableVertexAttribArray(4);
        glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE,
                              sizeof(float) * 4, reinterpret_cast<const void*>(0));
    }

    // ---- tangent（可选，location 5，法线映射 TBN）----
    if (MeshHasFlag(desc.flags, MeshVertexFlags::kTangent)) {
        mesh.vbo_tangents = make_array_buffer(
            static_cast<GLsizeiptr>(vn * sizeof(Vec3f)),
            data ? data->tangents.data() : nullptr);
        glEnableVertexAttribArray(5);
        glVertexAttribPointer(5, 3, GL_FLOAT, GL_FALSE,
                              sizeof(Vec3f), reinterpret_cast<const void*>(0));
    }

    // ---- 次级顶点属性槽（可选，location 6，vec4）----
    //   ★ loc6 是从「per-instance 首槽」腾出来给**顶点属性**的槽位（见
    //   instance_buffer.h 的实例布局表：model 已从 6..9 挪到 7..10）。
    //   三个特性共用这一个槽，布局固定 vec4（MeshData::Validate 保证 kRelax/kWind 互斥）：
    //     - kRelax   （布料）：(lag_ratio, max_lag, base_tint 索引, 0)
    //     - kWind    （植被）：(joint_id,  phase,    base_tint 索引, 0)
    //     - kBaseTint（仅 tint）：(0, 0, base_tint 索引, 0)
    //   ⇒ .z 恒为 tint 索引（0 = 不换色）；kRelax/kWind 可与 kBaseTint 共存。
    //   属性缺失时该槽在本 VAO 上保持 disabled，读到的 aFlex 为默认值 (0,0,0,1)。
    //   ⚠️ object3d 的三份 VS（主/完整/阴影）里 `aFlex` 一律声明成 vec4：GL 允许 shader
    //   读少于 buffer 的分量数，但反过来（buffer 只给 2 个、shader 读 .z）会读到常量 0
    //   —— tint 会静默失效。
    if (HasAuxAttributes(desc.flags)) {
        std::vector<float> aux_packed;
        const void* aux_ptr = nullptr;
        if (data != nullptr) {
            PackAuxRange(*data, 0, vertex_count, &aux_packed);
            aux_ptr = aux_packed.data();
        }
        mesh.vbo_aux = make_array_buffer(
            static_cast<GLsizeiptr>(vn * 4 * sizeof(float)), aux_ptr);
        glEnableVertexAttribArray(6);
        glVertexAttribPointer(6, 4, GL_FLOAT, GL_FALSE,
                              sizeof(float) * 4, reinterpret_cast<const void*>(0));
    }

    // ---- indices（可选，EBO）----
    if (desc.index_count > 0) {
        glGenBuffers(1, &mesh.ebo);
        CHECK_NE(mesh.ebo, 0u) << "MeshManager: glGenBuffers failed";
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mesh.ebo);
        const GLsizeiptr bytes =
            static_cast<GLsizeiptr>(static_cast<size_t>(desc.index_count) * sizeof(uint32_t));
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, bytes,
                     data ? data->indices.data() : nullptr, GL_STATIC_DRAW);
        if (data == nullptr) {
            // EBO 绑定是 VAO 状态；此刻 VAO 仍绑着，清零就在当前绑定上做。
            ZeroBoundBufferContents(GL_ELEMENT_ARRAY_BUFFER, bytes);
        }
    }

    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

    GLenum err = glGetError();
    CHECK_EQ(err, GL_NO_ERROR)
        << "MeshManager: GL error after mesh buffer allocation, code=" << err;

    return mesh;
}

GPUMesh MeshManager::CreateGLMesh(const MeshData& data) {
    data.Validate();
    const MeshDesc desc = MakeMeshDesc(data);
    GPUMesh mesh = AllocateGLMeshBuffers(desc, &data);
    ComputeBounds(&mesh, data.positions);
    if (!data.wind_joints.empty()) {
        UploadWindJointTexture(&mesh, data.wind_joints);
    }
    mesh.complete = true;
    return mesh;
}

void MeshManager::ComputeBounds(GPUMesh* mesh /*inout*/,
                                const std::vector<Vec3f>& positions) {
    CHECK(mesh != nullptr);
    if (positions.empty()) {
        return;
    }
    mesh->bounds_min[0] = mesh->bounds_max[0] = positions[0].x();
    mesh->bounds_min[1] = mesh->bounds_max[1] = positions[0].y();
    mesh->bounds_min[2] = mesh->bounds_max[2] = positions[0].z();
    for (const Vec3f& p : positions) {
        mesh->bounds_min[0] = std::min(mesh->bounds_min[0], p.x());
        mesh->bounds_min[1] = std::min(mesh->bounds_min[1], p.y());
        mesh->bounds_min[2] = std::min(mesh->bounds_min[2], p.z());
        mesh->bounds_max[0] = std::max(mesh->bounds_max[0], p.x());
        mesh->bounds_max[1] = std::max(mesh->bounds_max[1], p.y());
        mesh->bounds_max[2] = std::max(mesh->bounds_max[2], p.z());
    }
}

void MeshManager::UploadWindJointTexture(GPUMesh* mesh /*inout*/,
                                         const std::vector<MeshData::WindJoint>& joints) {
    CHECK(mesh != nullptr);
    CHECK(!joints.empty());
    // ---- 植被风关节表纹理（可选，RGBA32F，2N×1：每关节 2 texel）----
    //   同树全部 primitive 共享；VS 用 texelFetch 按 joint_id 取。
    //   texel(2j)   = (pivot.xyz, parent)
    //   texel(2j+1) = (level, phase, soft, 到根的链长)
    const size_t n = joints.size();
    // 纹理宽 = 2n；超过 GL_MAX_TEXTURE_SIZE（常见 16384）会变成不完整纹理，
    // texelFetch 读到垃圾（静默错）——宁可此刻崩，不静默出错。
    CHECK_LE(2 * n, 16384u) << "wind_joint 表过大（2N 超纹理宽上限）: N=" << n;
    std::vector<float> tex(8 * n);
    // 每个关节「到根的链长」（米）：cum[k] = cum[parent] + |pivot_k − pivot_parent|。
    // 吹倒位移需要 L = cum[own] + |p − pivot_own|。cum 是**逐关节**的量，在表里算一次
    // 就够（VS 只多一次 length()）；让每个顶点沿父链重算一遍等于每个 pass 每个顶点
    // 多次 sqrt。texel(2j+1) 的第 4 分量原本空着（写 0），正好放它。
    for (size_t k = 0; k < n; ++k) {
        float acc = 0.0f;
        int cur = static_cast<int>(k);
        for (int step = 0; step < kMaxChainSegments; ++step) {
            const int par = ParentOfJoint(joints[static_cast<size_t>(cur)]);
            if (par < 0 || par >= static_cast<int>(n) || par == cur) {
                break;
            }
            acc += PivotDistance(joints[static_cast<size_t>(cur)].pivot,
                                 joints[static_cast<size_t>(par)].pivot);
            cur = par;
        }
        const MeshData::WindJoint& wj = joints[k];
        tex[8 * k + 0] = wj.pivot[0];
        tex[8 * k + 1] = wj.pivot[1];
        tex[8 * k + 2] = wj.pivot[2];
        tex[8 * k + 3] = wj.parent;
        tex[8 * k + 4] = wj.level;
        tex[8 * k + 5] = wj.phase;
        tex[8 * k + 6] = wj.soft;
        tex[8 * k + 7] = acc;   // 到根的链长（吹倒位移的 L 基数）
    }
    glGenTextures(1, &mesh->wind_joint_tex);
    CHECK_NE(mesh->wind_joint_tex, 0u);
    mesh->wind_joint_count = static_cast<uint32_t>(n);
    glBindTexture(GL_TEXTURE_2D, mesh->wind_joint_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F,
                 static_cast<GLsizei>(2 * n), 1, 0,
                 GL_RGBA, GL_FLOAT, tex.data());
    glBindTexture(GL_TEXTURE_2D, 0);

    GLenum err = glGetError();
    CHECK_EQ(err, GL_NO_ERROR)
        << "MeshManager: GL error after wind joint texture upload, code=" << err;
}

void MeshManager::DestroyGLMesh(GPUMesh* mesh /*inout*/) {
    if (mesh->vao) {
        glDeleteVertexArrays(1, &mesh->vao);
    }
    // 收集所有非 0 VBO + EBO 一次性 delete。
    // 属性 VBO 最多 7 个（pos/normal/uv/joint/weight/tangent/aux） + 1 个 EBO = 8。
    // （aux 一个槽同时服务 relax/wind/tint，见文件头布局表。）
    static constexpr int kMaxBuffers = 8;
    unsigned int buffers[kMaxBuffers];
    int n = 0;
    if (mesh->vbo_positions) {
        buffers[n++] = mesh->vbo_positions;
    }
    if (mesh->vbo_normals) {
        buffers[n++] = mesh->vbo_normals;
    }
    if (mesh->vbo_uvs) {
        buffers[n++] = mesh->vbo_uvs;
    }
    if (mesh->vbo_joints) {
        buffers[n++] = mesh->vbo_joints;
    }
    if (mesh->vbo_weights) {
        buffers[n++] = mesh->vbo_weights;
    }
    if (mesh->vbo_tangents) {
        buffers[n++] = mesh->vbo_tangents;
    }
    if (mesh->vbo_aux) {
        buffers[n++] = mesh->vbo_aux;
    }
    if (mesh->ebo) {
        buffers[n++] = mesh->ebo;
    }
    if (n > 0) {
        glDeleteBuffers(n, buffers);
    }
    if (mesh->wind_joint_tex) {
        glDeleteTextures(1, &mesh->wind_joint_tex);
    }

    *mesh = GPUMesh{};
}

}  // namespace jpov
