// JPOV glTF 2.0 加载器实现 — .gltf/.glb → MeshData + 材质贴图
//
// 基于 tinygltf（header-only）解析 glTF JSON / GLB binary。
// 实现在本 cc 文件中通过 #define TINYGLTF_IMPLEMENTATION 包含 tiny_gltf.h，
// 其余文件只需 include 本模块的 gltf_loader.h。
//
// 加载流程：
//   1. tinygltf::TinyGLTF::LoadASCIIFromFile / LoadBinaryFromFile 解析
//   2. 定位第一个 mesh → 第一个 primitive
//   3. 提取 POSITION / NORMAL / TEXCOORD_0 accessor → 顶点数组
//   4. 展开索引缓冲（若有 indices accessor）
//   5. 顶点原样透传（不做坐标旋转；轴对齐留给消费侧 up/front 放置层）
//   6. 推导 tangent（复用 OBJ loader 的 ComputeTangents）
//   7. 提取材质贴图路径（相对于 glTF 文件目录）

#define TINYGLTF_NO_STB_IMAGE_WRITE
#define TINYGLTF_IMPLEMENTATION
// tinygltf 自带 JSON 解析器（nlohmann/json.hpp 内置），无需外部依赖
// stb_image 由 JPOV 已有的 //third_party/stb:stb_image 提供
// TINYGLTF_NO_STB_IMAGE_WRITE 禁用写贴图功能（本 loader 只需加载）

#include "tools/jpov/src/gltf_loader.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include <glog/logging.h>

#include "third_party/tinygltf/tiny_gltf.h"
#include "tools/jpov/src/orm_unpack.h"
#include "tools/jpov/interface/geom.h"

namespace jpov {

// ==================== 辅助函数 ====================

// 从 tinygltf accessor 读取 float 类型数据到 vector。
//
// 返回 true 表示成功读取 count 个 float 到 out。
// 返回 false 表示 accessor 类型不是 FLOAT / bufferView 不存在 / 数据不足。
//
// Pre-condition: model 已成功加载
bool ReadFloatAccessor(const tinygltf::Model& model,
                       int accessor_index,
                       std::vector<float>* out) {
    if (accessor_index < 0 ||
        accessor_index >= static_cast<int>(model.accessors.size())) {
        return false;
    }
    const tinygltf::Accessor& acc = model.accessors[accessor_index];
    if (acc.bufferView < 0 ||
        acc.bufferView >= static_cast<int>(model.bufferViews.size())) {
        return false;
    }
    const tinygltf::BufferView& view = model.bufferViews[acc.bufferView];
    if (view.buffer < 0 ||
        view.buffer >= static_cast<int>(model.buffers.size())) {
        return false;
    }
    const tinygltf::Buffer& buf = model.buffers[view.buffer];
    const size_t count = acc.count;
    const size_t byte_stride = view.byteStride > 0
        ? view.byteStride
        : tinygltf::GetComponentSizeInBytes(acc.componentType) *
          tinygltf::GetNumComponentsInType(acc.type);

    out->resize(count * tinygltf::GetNumComponentsInType(acc.type));
    const unsigned char* src = buf.data.data() + view.byteOffset + acc.byteOffset;
    for (size_t i = 0; i < count; ++i) {
        const void* elem = src + i * byte_stride;
        const int num_comp = tinygltf::GetNumComponentsInType(acc.type);
        for (int j = 0; j < num_comp; ++j) {
            float val = 0.0f;
            switch (acc.componentType) {
                case TINYGLTF_COMPONENT_TYPE_FLOAT:
                    val = reinterpret_cast<const float*>(elem)[j];
                    break;
                case TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE:
                    val = static_cast<float>(
                        reinterpret_cast<const unsigned char*>(elem)[j]) /
                        255.0f;
                    break;
                case TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT:
                    val = static_cast<float>(
                        reinterpret_cast<const unsigned short*>(elem)[j]) /
                        65535.0f;
                    break;
                case TINYGLTF_COMPONENT_TYPE_SHORT:
                    val = static_cast<float>(
                        reinterpret_cast<const short*>(elem)[j]);
                    if (val < 0.0f) {
                        val = val / 32768.0f;  // normalize signed short
                    } else {
                        val = val / 32767.0f;
                    }
                    break;
                case TINYGLTF_COMPONENT_TYPE_BYTE:
                    val = std::max(
                        static_cast<float>(
                            reinterpret_cast<const char*>(elem)[j]) / 127.0f,
                        -1.0f);
                    break;
                default:
                    return false;
            }
            (*out)[i * num_comp + j] = val;
        }
    }
    return true;
}

// 从 tinygltf accessor 读取 **UNSIGNED_BYTE SCALAR** 顶点属性（逐顶点一个字节），
// 用于 `_JPOV_TINT`（base tint 索引）。返回 false = 类型不符 / 不可读。
//
// 与 ReadFloatAccessor 分开的原因：后者把 UNSIGNED_BYTE **归一化**成 v/255
//（那是 COLOR_0 的语义），而 tint 索引是**整数 id**，不能除 255。
bool ReadUint8Accessor(const tinygltf::Model& model, int accessor_index,
                       std::vector<uint8_t>* out) {
    if (accessor_index < 0 ||
        accessor_index >= static_cast<int>(model.accessors.size())) {
        return false;
    }
    const tinygltf::Accessor& acc = model.accessors[accessor_index];
    if (acc.componentType != TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE ||
        acc.type != TINYGLTF_TYPE_SCALAR) {
        return false;
    }
    if (acc.bufferView < 0 ||
        acc.bufferView >= static_cast<int>(model.bufferViews.size())) {
        return false;
    }
    const tinygltf::BufferView& view = model.bufferViews[acc.bufferView];
    if (view.buffer < 0 ||
        view.buffer >= static_cast<int>(model.buffers.size())) {
        return false;
    }
    const tinygltf::Buffer& buf = model.buffers[view.buffer];
    const size_t count = acc.count;
    const size_t byte_stride =
        view.byteStride > 0 ? view.byteStride : 1;
    // 边界检查避开 size_t 溢出：先分两步定位起点，再用除法判断最后一个元素是否越界
    //（(count-1)*byte_stride 在大 count/stride 下会溢出成小值，直接相加会放过越界读）。
    if (view.byteOffset > buf.data.size() ||
        acc.byteOffset > buf.data.size() - view.byteOffset) {
        return false;
    }
    const size_t begin = view.byteOffset + acc.byteOffset;
    if (count > 0) {
        const size_t avail = buf.data.size() - begin;
        if (avail == 0 || byte_stride == 0 ||
            count - 1 > (avail - 1) / byte_stride) {
            return false;
        }
    }
    const unsigned char* src = buf.data.data() + begin;
    out->resize(count);
    for (size_t i = 0; i < count; ++i) {
        (*out)[i] = src[i * byte_stride];
    }
    return true;
}

// 从 tinygltf accessor 读取 JOINTS_0 关节索引（每顶点 4 个 int, 4-bone 蒙皮）到
// MeshData.joint_indices。
//
// JOINTS_0 按 glTF 规范只允许 UNSIGNED_BYTE / UNSIGNED_SHORT / UNSIGNED_INT
// （每分量存“该骨在 skin 关节列表中的序号”，范围取决于 componentType 位数）。
// 这里把它剥成每顶点 4 个 int32（与 MeshData.joint_indices[4] / GPUMesh loc3
// 的 glVertexAttribIPointer(GL_INT) 对齐）。支持非联合紧凑布局(byteStride)。
// 返回 false 表示格式不支持/数据不可读；此时调用方应跳过骨骼(不置 kJoints)。
bool ReadJointsAccessor(const tinygltf::Model& model, int accessor_index,
                        std::vector<std::array<int32_t, 4>>* out) {
    if (accessor_index < 0 ||
        accessor_index >= static_cast<int>(model.accessors.size())) {
        return false;
    }
    const tinygltf::Accessor& acc = model.accessors[accessor_index];
    if (acc.bufferView < 0 ||
        acc.bufferView >= static_cast<int>(model.bufferViews.size())) {
        return false;
    }
    if (tinygltf::GetNumComponentsInType(acc.type) != 4) {
        return false;  // 必须是 VEC4
    }
    const tinygltf::BufferView& view = model.bufferViews[acc.bufferView];
    if (view.buffer < 0 ||
        view.buffer >= static_cast<int>(model.buffers.size())) {
        return false;
    }
    const tinygltf::Buffer& buf = model.buffers[view.buffer];
    const size_t count = acc.count;
    out->resize(count);
    const size_t comp_bytes = tinygltf::GetComponentSizeInBytes(acc.componentType);
    const size_t byte_stride = view.byteStride > 0 ? view.byteStride : comp_bytes * 4;
    const unsigned char* src =
        buf.data.data() + view.byteOffset + acc.byteOffset;

    for (size_t i = 0; i < count; ++i) {
        const void* elem = src + i * byte_stride;
        for (int j = 0; j < 4; ++j) {
            int32_t v = 0;
            switch (acc.componentType) {
                case TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE:
                    v = reinterpret_cast<const unsigned char*>(elem)[j];
                    break;
                case TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT:
                    v = reinterpret_cast<const unsigned short*>(elem)[j];
                    break;
                case TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT:
                    v = static_cast<int32_t>(
                        reinterpret_cast<const uint32_t*>(elem)[j]);
                    break;
                default:
                    return false;
            }
            (*out)[i][j] = v;
        }
    }
    return true;
}

// 从 tinygltf accessor 读取 unsigned int 索引数据到 vector。
//
// 支持 UNSIGNED_BYTE / UNSIGNED_SHORT / UNSIGNED_INT 三种索引类型。
// 返回 false 表示索引格式不支持或数据不可读。
bool ReadIndexAccessor(const tinygltf::Model& model,
                       int accessor_index,
                       std::vector<uint32_t>* out) {
    if (accessor_index < 0 ||
        accessor_index >= static_cast<int>(model.accessors.size())) {
        return false;
    }
    const tinygltf::Accessor& acc = model.accessors[accessor_index];
    if (acc.bufferView < 0 ||
        acc.bufferView >= static_cast<int>(model.bufferViews.size())) {
        return false;
    }
    const tinygltf::BufferView& view = model.bufferViews[acc.bufferView];
    if (view.buffer < 0 ||
        view.buffer >= static_cast<int>(model.buffers.size())) {
        return false;
    }
    const tinygltf::Buffer& buf = model.buffers[view.buffer];
    const size_t count = acc.count;
    out->resize(count);
    const size_t byte_stride = view.byteStride > 0
        ? view.byteStride
        : tinygltf::GetComponentSizeInBytes(acc.componentType);
    const unsigned char* src = buf.data.data() + view.byteOffset + acc.byteOffset;

    for (size_t i = 0; i < count; ++i) {
        const void* elem = src + i * byte_stride;
        switch (acc.componentType) {
            case TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE:
                (*out)[i] = static_cast<uint32_t>(
                    *reinterpret_cast<const unsigned char*>(elem));
                break;
            case TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT:
                (*out)[i] = static_cast<uint32_t>(
                    *reinterpret_cast<const unsigned short*>(elem));
                break;
            case TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT:
                (*out)[i] = *reinterpret_cast<const uint32_t*>(elem);
                break;
            default:
                return false;
        }
    }
    return true;
}

// 从三角形几何 + UV 推导逐顶点切线（与 OBJ loader 等价）。
//
// 本函数直接复用 obj_loader.cc 内 ComputeTangents 的算法逻辑。
// 因为 ComputeTangents 在 obj_loader.cc 中是匿名命名空间的函数，
// 不可跨 TU 调用，故在此独立实现。
//
// 算法与 obj_loader.cc 一致，保证切线推导行为完全相同。
bool ComputeTangentsGltf(MeshData* out) {
    const size_t vcount = out->positions.size();
    if (out->indices.empty() || vcount == 0) {
        return false;
    }

    std::vector<Vec3f> accum(vcount, Vec3f(0, 0, 0));
    const uint32_t num_tris = static_cast<uint32_t>(out->indices.size() / 3);
    for (uint32_t t = 0; t < num_tris; ++t) {
        const uint32_t i0 = out->indices[t * 3 + 0];
        const uint32_t i1 = out->indices[t * 3 + 1];
        const uint32_t i2 = out->indices[t * 3 + 2];
        CHECK_LT(i0, vcount);
        CHECK_LT(i1, vcount);
        CHECK_LT(i2, vcount);

        const Vec3f p0 = out->positions[i0];
        const Vec3f p1 = out->positions[i1];
        const Vec3f p2 = out->positions[i2];
        const Vec2f uv0 = out->uvs[i0];
        const Vec2f uv1 = out->uvs[i1];
        const Vec2f uv2 = out->uvs[i2];

        const Vec3f edge1 = {p1.x() - p0.x(), p1.y() - p0.y(), p1.z() - p0.z()};
        const Vec3f edge2 = {p2.x() - p0.x(), p2.y() - p0.y(), p2.z() - p0.z()};
        const float duv1x = uv1.x() - uv0.x();
        const float duv1y = uv1.y() - uv0.y();
        const float duv2x = uv2.x() - uv0.x();
        const float duv2y = uv2.y() - uv0.y();

        const float det = duv1x * duv2y - duv2x * duv1y;
        if (std::fabs(det) < 1e-8f) {
            continue;
        }
        const float r = 1.0f / det;
        Vec3f tang = {r * (duv2y * edge1.x() - duv1y * edge2.x()),
                      r * (duv2y * edge1.y() - duv1y * edge2.y()),
                      r * (duv2y * edge1.z() - duv1y * edge2.z())};
        const float len = std::sqrt(tang.x() * tang.x() +
                                    tang.y() * tang.y() +
                                    tang.z() * tang.z());
        if (len < 1e-8f) {
            continue;
        }
        const Vec3f tn = {tang.x() / len, tang.y() / len, tang.z() / len};
        accum[i0] = {accum[i0].x() + tn.x(), accum[i0].y() + tn.y(), accum[i0].z() + tn.z()};
        accum[i1] = {accum[i1].x() + tn.x(), accum[i1].y() + tn.y(), accum[i1].z() + tn.z()};
        accum[i2] = {accum[i2].x() + tn.x(), accum[i2].y() + tn.y(), accum[i2].z() + tn.z()};
    }

    out->tangents.resize(vcount);
    bool any_valid = false;
    for (size_t i = 0; i < vcount; ++i) {
        const Vec3f& a = accum[i];
        const float len = std::sqrt(a.x() * a.x() + a.y() * a.y() + a.z() * a.z());
        if (len < 1e-8f) {
            out->tangents[i] = Vec3f(0, 0, 0);
        } else {
            out->tangents[i] = {a.x() / len, a.y() / len, a.z() / len};
            any_valid = true;
        }
    }
    return any_valid;
}

// ==================== LoadGltf 实现 ====================

// 字节流的内容哈希（FNV-1a 64 → 16 位十六进制）。用于内嵌贴图的去重身份。
std::string BytesContentHash(const std::vector<unsigned char>& bytes) {
    uint64_t h = 1469598103934665603ULL;  // FNV-1a 64 offset basis
    for (unsigned char b : bytes) {
        h ^= static_cast<uint64_t>(b);
        h *= 1099511628211ULL;
    }
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%016llx",
                  static_cast<unsigned long long>(h));
    return std::string(buf);
}

// 把 glTF image 解析成一个 GltfTextureRef（外部=路径 / 内嵌=内存字节）。
//
//   - 外部图片（image.uri 非空）：ref.uri = base_dir + uri；key = uri。
//   - 内嵌图片（image.bufferView >= 0）：ref.bytes = 该 bufferView 的**原始编码字节**
//     （保留原 JPEG/PNG 格式 → 不重编码，因此也没有体积膨胀）；key = 内容哈希。
//     ⚠️ 刻意取**原始字节**（而非 tinygltf 解码后的 image.image）：既省一次
//     解码+重编码，又让存盘（gltf_saver）能原样内嵌。
//   - 回退（取不到 bufferView 字节但有解码像素）：重编 PNG 保底。
// ref.empty() 表示该 image 无法解析（不产出可用贴图）。
GltfTextureRef ResolveImageRef(const tinygltf::Model& model, int image_index,
                               const std::string& base_dir) {
    GltfTextureRef ref;
    if (image_index < 0 ||
        image_index >= static_cast<int>(model.images.size())) {
        return ref;
    }
    const tinygltf::Image& img = model.images[image_index];

    // 外部图片：直接用 uri 相对路径。
    if (!img.uri.empty()) {
        ref.uri = base_dir + img.uri;
        ref.key = ref.uri;
        return ref;
    }

    // 内嵌图片（bufferView）：取**原始编码字节**（不是解码像素）。
    if (img.bufferView >= 0 &&
        img.bufferView < static_cast<int>(model.bufferViews.size())) {
        const tinygltf::BufferView& bv = model.bufferViews[img.bufferView];
        if (bv.buffer >= 0 && bv.buffer < static_cast<int>(model.buffers.size())) {
            const std::vector<unsigned char>& buf = model.buffers[bv.buffer].data;
            const size_t off = bv.byteOffset;
            const size_t len = bv.byteLength;
            if (len > 0 && off <= buf.size() && len <= buf.size() - off) {
                ref.bytes.assign(buf.begin() + off, buf.begin() + off + len);
            }
        }
    }

    // 回退：拿不到原始字节但有解码像素 → 重编 PNG（保底可用）。
    if (ref.bytes.empty() && !img.image.empty() && img.width > 0 && img.height > 0) {
        const int comps = (img.component >= 1 && img.component <= 4)
                              ? img.component
                              : 4;
        ref.bytes =
            jpov::RgbaToPng(img.image.data(), img.width, img.height, comps);
    }

    if (ref.bytes.empty()) {
        LOG(WARNING) << "LoadGltf: 内嵌 image[" << image_index
                     << "] 无可用字节，跳过贴图";
        return ref;
    }
    ref.key = BytesContentHash(ref.bytes);
    return ref;
}

// 按 **texture 下标**解析：先读 sampler 的 wrap（决定 repeat/clamp），再取 image。
// glTF 里 sampler 是 texture 的属性（image 没有），所以必须从 texture 进。
GltfTextureRef ResolveTextureRefOf(const tinygltf::Model& model, int texture_index,
                                   const std::string& base_dir) {
    GltfTextureRef ref;
    if (texture_index < 0 || texture_index >= static_cast<int>(model.textures.size())) {
        return ref;
    }
    const tinygltf::Texture& tex = model.textures[texture_index];
    if (tex.source < 0) {
        return ref;
    }
    ref = ResolveImageRef(model, tex.source, base_dir);
    if (tex.sampler >= 0 && tex.sampler < static_cast<int>(model.samplers.size())) {
        const tinygltf::Sampler& sm = model.samplers[tex.sampler];
        // 33071 = CLAMP_TO_EDGE；其它（REPEAT/MIRRORED_REPEAT）按重复处理。
        ref.wrap_repeat = (sm.wrapS != 33071) && (sm.wrapT != 33071);
    }
    return ref;
}


// 解析单个 primitive → CPU MeshData + 材质贴图来源。
//
// 内部共享逻辑：LoadGltf（取第一个）与 LoadGltfScene（取全部）共用。
// 解析流程（纯 CPU，无 GL）：
//   1. 提取 POSITION / NORMAL / TEXCOORD_0 accessor
//   2. 索引缓冲展开
//   3. 顶点坐标映射（glTF → loader 局部）
//   4. 推导 tangent
//   5. 提取材质贴图来源（外部=路径；内嵌=内存字节，见 GltfTextureRef）
bool ParsePrimitive(const tinygltf::Model& model,
                    const tinygltf::Primitive& prim,
                    const std::string& base_dir,
                    MeshData* out_mesh,
                    GltfMaterialInfo* out_mat) {
    // ---- 3. 提取顶点属性 ----
    // POSITION（必有）
    auto pos_it = prim.attributes.find("POSITION");
    if (pos_it == prim.attributes.end()) {
        LOG(ERROR) << "LoadGltf: primitive 没有 POSITION 属性";
        return false;
    }
    std::vector<float> pos_flat;
    if (!ReadFloatAccessor(model, pos_it->second, &pos_flat)) {
        LOG(ERROR) << "LoadGltf: 无法读取 POSITION accessor";
        return false;
    }
    const size_t vcount = pos_flat.size() / 3;

    // 转为 Vec3f 顶点：**原样透传，不做任何坐标旋转**。
    //
    // 铁律（Danis 2026-09-16）：资产加载器不擅自改方向，loader 甚至不需要知道
    //   “Y-up” 这件事。顶点一律以资产自身坐标系交付；方向不对是资产的问题，
    //   由 editor 手工改，或在消费侧用 DrawObject3D 的 up/front 表达放置朝向。
    //
    // 历史：本行原为 `Vec3f(gx, -gz, gy)`（glTF→“JPOV Z-up” 映射，c15a549 引入），
    //   而骨架侧（LoadGltfSkeleton）自始保持原值 ⇒ 蒙皮顶点与骨架帧不匹配。该映射已移除。
    out_mesh->positions.resize(vcount);
    for (size_t i = 0; i < vcount; ++i) {
        out_mesh->positions[i] = Vec3f(pos_flat[i * 3 + 0],
                                       pos_flat[i * 3 + 1],
                                       pos_flat[i * 3 + 2]);
    }

    out_mesh->flags = MeshVertexFlags::kPosition;

    // NORMAL
    auto nrm_it = prim.attributes.find("NORMAL");
    if (nrm_it != prim.attributes.end()) {
        std::vector<float> nrm_flat;
        if (ReadFloatAccessor(model, nrm_it->second, &nrm_flat) &&
            nrm_flat.size() / 3 == vcount) {
            out_mesh->normals.resize(vcount);
            for (size_t i = 0; i < vcount; ++i) {
                // 同理：法线原样透传（与顶点同坐标系，不得单独旋转）
                out_mesh->normals[i] = Vec3f(nrm_flat[i * 3 + 0],
                                             nrm_flat[i * 3 + 1],
                                             nrm_flat[i * 3 + 2]);
            }
            out_mesh->flags = static_cast<MeshVertexFlags>(
                static_cast<uint8_t>(out_mesh->flags) |
                static_cast<uint8_t>(MeshVertexFlags::kNormal));
        }
    }

    // JOINTS_0 / WEIGHTS_0（骨骼蒙皮, 4-bone：每顶点 4 关节索引 + 4 权重）
    // glTF 规范: JOINTS_0 只允许 UNSIGNED_BYTE/SHORT/INT（每分量 = 关节在 skin
    //   关节列表里的序号）；WEIGHTS_0 为 FLOAT VEC4。二者成对出现才有效。
    // 铁律（Danis 2026-09-09）：本 primitive 但凡声明了骨骼通道（JOINTS_0 / WEIGHTS_0
    //   任一存在），就**必须**成功读出成对的 JOINTS+WEIGHTS；否则是数据异常/corrupt，
    //   **LOG(FATAL) 直接崩，绝不警告后跳过** —— 静默丢骨骼＝渲染时看不出但结果错的
    //   小坑，最难查。只有一块完整声明都没有时，才是真正不打蒙皮的静态 mesh。
    {
        auto joint_it = prim.attributes.find("JOINTS_0");
        auto weight_it = prim.attributes.find("WEIGHTS_0");
        const bool declared_joints = joint_it != prim.attributes.end();
        const bool declared_weights = weight_it != prim.attributes.end();
        if (declared_joints || declared_weights) {
            CHECK(declared_joints && declared_weights)
                << "LoadGltf: primitive 声明了骨骼通道但 JOINTS_0/WEIGHTS_0 只有其一"
                   "(corrupt?): JOINTS_0=" << declared_joints
                << " WEIGHTS_0=" << declared_weights
                << " —— 声明了骨骼就必须成对载入，拒绝静默跳过";
            std::vector<std::array<int32_t, 4>> joints;
            std::vector<float> weights_flat;
            const bool ok_joints = ReadJointsAccessor(model, joint_it->second,
                                                      &joints) &&
                                   joints.size() == vcount;
            const bool ok_weights =
                ReadFloatAccessor(model, weight_it->second, &weights_flat) &&
                weights_flat.size() / 4 == vcount;
            CHECK(ok_joints && ok_weights)
                << "LoadGltf: primitive 骨骼通道校验失败 —— JOINTS 可读/长度="
                << ok_joints << " (=" << joints.size() << " vs vcount "
                << vcount << "), WEIGHTS 可读/长度=" << ok_weights
                << " (=" << weights_flat.size() / 4 << " vs vcount "
                << vcount << ")" << " —— 声明了骨骼就必须成功载入，拒绝藏坑";
            out_mesh->joint_indices = std::move(joints);
            out_mesh->joint_weights.resize(vcount);
            for (size_t i = 0; i < vcount; ++i) {
                for (int j = 0; j < 4; ++j) {
                    out_mesh->joint_weights[i][j] =
                        weights_flat[i * 4 + j];
                }
            }
            out_mesh->flags = static_cast<MeshVertexFlags>(
                static_cast<uint8_t>(out_mesh->flags) |
                static_cast<uint8_t>(MeshVertexFlags::kJoints));
        }
    }

    // TEXCOORD_0
    auto uv_it = prim.attributes.find("TEXCOORD_0");
    if (uv_it != prim.attributes.end()) {
        std::vector<float> uv_flat;
        if (ReadFloatAccessor(model, uv_it->second, &uv_flat) &&
            uv_flat.size() / 2 == vcount) {
            out_mesh->uvs.resize(vcount);
            for (size_t i = 0; i < vcount; ++i) {
                // glTF 规范: TEXCOORD_0 的 UV 原点 (0,0) 对应图片左上角
                // （upper-left, V=0 = top），与 JPOV 的纹理采样约定一致
                // （stbi_load 不翻转上传，V=0 采样图片顶部，V 向下增大）。
                // 因此 glTF UV 直接透传，无需翻转。
                // （对照: OBJ vt 是 V=0=bottom，所以 OBJ 路径实际需要翻转，
                //   但那是既存行为，本 PR 不改。此处仅对齐 glTF 规范。）
                out_mesh->uvs[i] = Vec2f(
                    uv_flat[i * 2 + 0],
                    uv_flat[i * 2 + 1]);
            }
            out_mesh->flags = static_cast<MeshVertexFlags>(
                static_cast<uint8_t>(out_mesh->flags) |
                static_cast<uint8_t>(MeshVertexFlags::kUV));
        }
    }

    // _JPOV_RELAX —— 布料 LAG 松弛度（**自定义语义**，vec2 float = (lag_ratio, max_lag)）。
    //   与 POSITION 同坐标系原样透传；长度 != vcount 视为坏资产，忽略该属性（不致命）。
    auto relax_it = prim.attributes.find("_JPOV_RELAX");
    if (relax_it != prim.attributes.end()) {
        std::vector<float> relax_flat;
        if (ReadFloatAccessor(model, relax_it->second, &relax_flat) &&
            relax_flat.size() / 2 == vcount) {
            out_mesh->relaxations.resize(vcount);
            for (size_t i = 0; i < vcount; ++i) {
                out_mesh->relaxations[i] = Vec2f(relax_flat[i * 2 + 0],
                                                 relax_flat[i * 2 + 1]);
            }
            out_mesh->flags = static_cast<MeshVertexFlags>(
                static_cast<uint8_t>(out_mesh->flags) |
                static_cast<uint8_t>(MeshVertexFlags::kRelax));
        } else {
            LOG(WARNING) << "LoadGltf: _JPOV_RELAX 存在但类型/长度不符（顶点数 "
                         << vcount << "），忽略该属性";
        }
    }

    // _JPOV_TINT —— 顶点 base tint 分区（**自定义语义**，UNSIGNED_BYTE SCALAR = 逐顶点 id）。
    //   0 = 不换色；1..kNumBaseTintColors = 用对应调色板通道乘 baseColor。
    //   长度 != vcount 视为坏资产，忽略该属性（不致命；与 _JPOV_RELAX 同口径）。
    auto tint_it = prim.attributes.find("_JPOV_TINT");
    if (tint_it != prim.attributes.end()) {
        std::vector<uint8_t> tint;
        if (ReadUint8Accessor(model, tint_it->second, &tint) &&
            tint.size() == vcount) {
            out_mesh->base_tint = std::move(tint);
            out_mesh->flags = static_cast<MeshVertexFlags>(
                static_cast<uint8_t>(out_mesh->flags) |
                static_cast<uint8_t>(MeshVertexFlags::kBaseTint));
        } else {
            LOG(WARNING) << "LoadGltf: _JPOV_TINT 存在但类型/长度不符（顶点数 "
                         << vcount << "；需 UNSIGNED_BYTE SCALAR），忽略该属性";
        }
    }

    // ---- 植被风（项目约定语义，单个 UV 层）----
    //   本版把风信息**只压进 loc6 的 vec2**：(joint_id, phase)。烘焙端（tools/vegetation/
    //   legacy/vegetation/wind_bake.py；现役为 vegetation_tool_v2/bake/）写一个额外 UV 层
    //   "Wind"（→ glTF TEXCOORD_1）：
    //     .x = joint_id（该顶点所属关节在关节表中的下标）；
    //     .y = phase   （逐顶点连续相位场 [0,1) 秒，供热流用）。
    //   关节表本身见下（node extras jpov_wind_joints）。
    {
        auto tex1_it = prim.attributes.find("TEXCOORD_1");
        std::vector<float> t1;
        if (tex1_it != prim.attributes.end() &&
            ReadFloatAccessor(model, tex1_it->second, &t1) &&
            t1.size() / 2 == vcount) {
            out_mesh->wind_link.resize(vcount);
            for (size_t i = 0; i < vcount; ++i) {
                out_mesh->wind_link[i] = Vec2f(t1[i * 2 + 0],   // joint_id
                                               t1[i * 2 + 1]);  // phase
            }
            out_mesh->flags = static_cast<MeshVertexFlags>(
                static_cast<uint8_t>(out_mesh->flags) |
                static_cast<uint8_t>(MeshVertexFlags::kWind));
        }
    }

    // 植被风关节表：资产用 node extras["jpov_wind_joints"] = [px,py,pz,parent,level,phase,soft, ...]
    //   携带（每关节 7 float，见 wind_bake.py）。同文件所有 primitive 共享同一张表。
    for (const tinygltf::Node& node : model.nodes) {
        if (!node.extras.IsObject() || !node.extras.Has("jpov_wind_joints")) {
            continue;
        }
        const tinygltf::Value& arr = node.extras.Get("jpov_wind_joints");
        if (!arr.IsArray() || arr.ArrayLen() == 0 || arr.ArrayLen() % 7 != 0) {
            break;
        }
        out_mesh->wind_joints.resize(arr.ArrayLen() / 7);
        for (size_t k = 0; k < out_mesh->wind_joints.size(); ++k) {
            MeshData::WindJoint& wj = out_mesh->wind_joints[k];
            for (size_t e = 0; e < 3; ++e) {
                wj.pivot[e] = static_cast<float>(arr.Get(k * 7 + e).GetNumberAsDouble());
            }
            wj.parent = static_cast<float>(arr.Get(k * 7 + 3).GetNumberAsDouble());
            wj.level  = static_cast<float>(arr.Get(k * 7 + 4).GetNumberAsDouble());
            wj.phase  = static_cast<float>(arr.Get(k * 7 + 5).GetNumberAsDouble());
            wj.soft   = static_cast<float>(arr.Get(k * 7 + 6).GetNumberAsDouble());
        }
        break;
    }
    // 有关节下标却缺表 → 下标无意义，必须**响警报**再丢弃（静默会让整棵树静悄悄不吹风）。
    if (out_mesh->wind_joints.empty() && !out_mesh->wind_link.empty()) {
        LOG(WARNING) << "glTF: 有风链下标（TEXCOORD_1）但缺少/形状非法 jpov_wind_joints "
                     << "（每关节 7 float）⇒ 丢弃，该 mesh 不吹风。";
        out_mesh->wind_link.clear();
    }

    // ---- 4. 展开索引 ----
    if (prim.indices >= 0) {
        if (!ReadIndexAccessor(model, prim.indices, &out_mesh->indices)) {
            LOG(ERROR) << "LoadGltf: 无法读取 indices accessor";
            return false;
        }
    }

    // 验证数据对齐
    out_mesh->Validate();

    // ---- 5. 推导 tangent ----
    if (MeshHasFlag(out_mesh->flags, MeshVertexFlags::kNormal) &&
        MeshHasFlag(out_mesh->flags, MeshVertexFlags::kUV)) {
        const bool derived = ComputeTangentsGltf(out_mesh);
        if (derived) {
            out_mesh->flags = static_cast<MeshVertexFlags>(
                static_cast<uint8_t>(out_mesh->flags) |
                static_cast<uint8_t>(MeshVertexFlags::kTangent));
        }
    }

    // ---- 6. 提取材质贴图路径 ----
    if (prim.material >= 0 &&
        prim.material < static_cast<int>(model.materials.size())) {
        const tinygltf::Material& mat = model.materials[prim.material];

        // alphaMode / alphaCutoff（透明模式）。
        // glTF 取值 "OPAQUE" / "MASK" / "BLEND"。混合暂未实现，BLEND 退化为 MASK。
        if (mat.alphaMode == "MASK" || mat.alphaMode == "BLEND") {
            out_mat->alpha_mode = AlphaMode::kMask;
        } else {
            out_mat->alpha_mode = AlphaMode::kOpaque;
        }
        out_mat->alpha_cutoff = static_cast<float>(mat.alphaCutoff);
        // doubleSided：是否双面渲染（不剔背面）。缺省 false。
        out_mat->double_sided = mat.doubleSided;

        // baseColorTexture
        if (mat.pbrMetallicRoughness.baseColorTexture.index >= 0) {
            out_mat->base_color_tex =
                ResolveTextureRefOf(model, mat.pbrMetallicRoughness.baseColorTexture.index,
                                    base_dir);
        }

        // normalTexture
        if (mat.normalTexture.index >= 0) {
            out_mat->normal_tex =
                ResolveTextureRefOf(model, mat.normalTexture.index, base_dir);
            out_mat->normal_scale = mat.normalTexture.scale;
        }

        // metallicRoughnessTexture (ORM 三合一打包)
        if (mat.pbrMetallicRoughness.metallicRoughnessTexture.index >= 0) {
            out_mat->metallic_roughness_tex = ResolveTextureRefOf(
                model, mat.pbrMetallicRoughness.metallicRoughnessTexture.index, base_dir);
        }

        // occlusionTexture
        if (mat.occlusionTexture.index >= 0) {
            out_mat->occlusion_tex =
                ResolveTextureRefOf(model, mat.occlusionTexture.index, base_dir);
            // glTF 规范: ao = mix(1.0, R, occlusionStrength)。
            // strength 在渲染前烘焙进 AO 像素（renderer.cc LoadGltfOcclusion），
            // 渲染管线/PRBMaterial 保持不动。默认 1.0（全强度）。
            out_mat->occlusion_strength =
                static_cast<float>(mat.occlusionTexture.strength);
        }

        // emissiveTexture
        if (mat.emissiveTexture.index >= 0) {
            out_mat->emissive_tex =
                ResolveTextureRefOf(model, mat.emissiveTexture.index, base_dir);
        }

        // 常值 fallback
        out_mat->metallic_factor = static_cast<float>(
            mat.pbrMetallicRoughness.metallicFactor);
        out_mat->roughness_factor = static_cast<float>(
            mat.pbrMetallicRoughness.roughnessFactor);

        // baseColorFactor: 常值 base 色（纯色材质用）
        if (mat.pbrMetallicRoughness.baseColorFactor.size() >= 4) {
            for (int i = 0; i < 4; ++i) {
                out_mat->base_color[i] = static_cast<float>(
                    mat.pbrMetallicRoughness.baseColorFactor[i]);
            }
        }

        // emissiveFactor: 常值自发光色
        if (mat.emissiveFactor.size() >= 3) {
            for (int i = 0; i < 3; ++i) {
                out_mat->emissive_factor[i] = static_cast<float>(
                    mat.emissiveFactor[i]);
            }
        }
    }

    out_mesh->Validate();
    return true;
}

// ==================== 节点变换（场景图 TRS）====================

// 从场景图构建 mesh_index → 世界变换矩阵（三维线性部分，无平移；
// 平移会破坏"模型局部空间"语义，DrawObject3D 用 center 定位）。
//
// glTF 场景图: Node 可含 mesh + TRS (translation/rotation/scale)，
// 也可嵌套子节点。模型顶点在 mesh 局部空间，需经引用它的 node 的
// 累积变换(含父节点)才到场景空间。很多第三方模型靠 node scale 放大
// 微小顶点(如 poly.pizza scale=100)。
//
// 本 loader 只应用"旋转 + 缩放"（线性部分），不做平移：
// 平移让调用方 DrawGltfObject(center) 重新定位更自然。
struct Mat3 {
    float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // 行主序
};

void Mat3MulVec(const Mat3& mat, const std::vector<float>& in,
                std::vector<float>* out) {
    out->resize(in.size());
    for (size_t i = 0; i + 2 < in.size(); i += 3) {
        const float* m = mat.m;
        const float x = in[i], y = in[i + 1], z = in[i + 2];
        (*out)[i]     = m[0] * x + m[1] * y + m[2] * z;
        (*out)[i + 1] = m[3] * x + m[4] * y + m[5] * z;
        (*out)[i + 2] = m[6] * x + m[7] * y + m[8] * z;
    }
}

void Mat3MulMat3(const Mat3& a, const Mat3& b, Mat3& c) {
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            c.m[i * 3 + j] = 0;
            for (int k = 0; k < 3; ++k)
                c.m[i * 3 + j] += a.m[i * 3 + k] * b.m[k * 3 + j];
        }
}

// 把 node 的 TRS / matrix 转成 3x3 矩阵（旋转 × 缩放；平移不在此处理）。
void NodeTRS2Mat3(const tinygltf::Node& node, Mat3& m) {
    for (int i = 0; i < 9; ++i) m.m[i] = 0;
    m.m[0] = m.m[4] = m.m[8] = 1.0f;

    // glTF 允许 node 用 `matrix`（4x4，**列主序**）代替 TRS，二者互斥。
    // 2026-10-22 补：此前完全忽略 matrix ⇒ 用 matrix 导出的资产（如 catapult.glb，
    // 缩放 1.3623）会既丢单位又丢朝向。这里只取线性部分（平移仍由调用方定位）。
    if (node.matrix.size() == 16) {
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                m.m[r * 3 + c] = static_cast<float>(node.matrix[c * 4 + r]);
            }
        }
        return;
    }

    float sx = 1.0f, sy = 1.0f, sz = 1.0f;
    if (node.scale.size() >= 3) { sx = node.scale[0]; sy = node.scale[1]; sz = node.scale[2]; }

    // 旋转 (quaternion) → 3x3
    Mat3 rot; for (int i = 0; i < 9; ++i) rot.m[i] = 0;
    rot.m[0] = rot.m[4] = rot.m[8] = 1.0f;
    if (node.rotation.size() >= 4) {
        const float qx = node.rotation[0], qy = node.rotation[1],
                    qz = node.rotation[2], qw = node.rotation[3];
        rot.m[0] = 1 - 2 * (qy * qy + qz * qz);
        rot.m[1] = 2 * (qx * qy - qz * qw);
        rot.m[2] = 2 * (qx * qz + qy * qw);
        rot.m[3] = 2 * (qx * qy + qz * qw);
        rot.m[4] = 1 - 2 * (qx * qx + qz * qz);
        rot.m[5] = 2 * (qy * qz - qx * qw);
        rot.m[6] = 2 * (qx * qz - qy * qw);
        rot.m[7] = 2 * (qy * qz + qx * qw);
        rot.m[8] = 1 - 2 * (qx * qx + qy * qy);
    }

    // M = S · R  (先旋转再缩放: 顶点 v → S * R * v)
    // 缩放是对角的: diag(sx, sy, sz) · R
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            const float s = (i == 0) ? sx : ((i == 1) ? sy : sz);
            m.m[i * 3 + j] = rot.m[i * 3 + j] * s;
        }
}

// 构建 mesh_index → 线性变换矩阵。parent_map 记录 node→parent node。
void BuildMeshTransforms(const tinygltf::Model& model,
                         std::vector<Mat3>* out_trans) {
    out_trans->assign(model.meshes.size(), Mat3{});

    // node_index → parent node index
    std::vector<int> parent(model.nodes.size(), -1);
    for (size_t n = 0; n < model.nodes.size(); ++n)
        for (int ch : model.nodes[n].children)
            if (ch >= 0 && ch < static_cast<int>(model.nodes.size()))
                parent[ch] = static_cast<int>(n);

    for (size_t n = 0; n < model.nodes.size(); ++n) {
        Mat3 acc{};
        int cur = static_cast<int>(n);
        std::vector<Mat3> chain;
        while (cur >= 0) { Mat3 m; NodeTRS2Mat3(model.nodes[cur], m); chain.push_back(m); cur = parent[cur]; }
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            Mat3 t; Mat3MulMat3(acc, *it, t); acc = t;
        }
        const int mesh_id = model.nodes[n].mesh;
        if (mesh_id >= 0 && mesh_id < static_cast<int>(model.meshes.size())) {
            (*out_trans)[mesh_id] = acc;
        }
    }
}

float ParseGltfUnitMeters(const std::string& unit) {
    std::string s;
    s.reserve(unit.size());
    for (const char c : unit) {
        s.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    if (s == "m" || s == "meter" || s == "meters") return 1.0f;
    if (s == "mm" || s == "millimeter" || s == "millimeters") return 0.001f;
    if (s == "cm" || s == "centimeter" || s == "centimeters") return 0.01f;
    if (s == "km") return 1000.0f;
    if (s == "in" || s == "inch" || s == "inches") return 0.0254f;
    if (s == "ft" || s == "foot" || s == "feet") return 0.3048f;
    // 纯数字 = 直接当系数。
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (end != s.c_str() && *end == '\0' && v > 0.0) {
        return static_cast<float>(v);
    }
    return 0.0f;
}

// 决定本次加载的「源单位 → 米」系数。显式 options 优先，其次看 asset.extras 自述。
float ResolveUnitMeters(const tinygltf::Model& model,
                        const GltfLoadOptions& options) {
    if (options.unit_meters > 0.0f) {
        return options.unit_meters;
    }
    if (model.asset.extras.IsObject()) {
        for (const char* key : {"jpov_unit", "unit", "units"}) {
            if (!model.asset.extras.Has(key)) {
                continue;
            }
            const tinygltf::Value& v = model.asset.extras.Get(key);
            if (v.IsString()) {
                const float m = ParseGltfUnitMeters(v.Get<std::string>());
                if (m > 0.0f) {
                    return m;
                }
            } else if (v.IsNumber()) {
                const double d = v.Get<double>();
                if (d > 0.0) {
                    return static_cast<float>(d);
                }
            }
        }
    }
    return 1.0f;  // 规范默认：米
}

// 解析 glTF 文件 → 场景中所有 primitive，通过 cb 逐条交付。
// 返回 false 表示文件无法加载或解析失败。
bool LoadGltfImpl(const std::string& path,
                  GltfMeshEntryCallback cb,
                  void* user_data,
                  const GltfLoadOptions& options) {
    CHECK(!path.empty());

    // ---- 1. 解析 glTF 文件 ----
    tinygltf::TinyGLTF loader;
    tinygltf::Model model;
    std::string err, warn;

    bool ok = false;
    // 根据扩展名选择 ASCII (.gltf) 还是 Binary (.glb)
    if (path.size() >= 4 &&
        path.compare(path.size() - 4, 4, ".glb") == 0) {
        ok = loader.LoadBinaryFromFile(&model, &err, &warn, path);
    } else {
        ok = loader.LoadASCIIFromFile(&model, &err, &warn, path);
    }

    if (!warn.empty()) {
        LOG(WARNING) << "LoadGltf: " << path << " — " << warn;
    }
    if (!ok) {
        LOG(ERROR) << "LoadGltf: 无法加载 " << path << " — " << err;
        return false;
    }

    // 解析 glTF 文件所在目录（用于构造相对路径）
    std::string base_dir;
    {
        const size_t last_slash = path.find_last_of("/\\");
        if (last_slash != std::string::npos) {
            base_dir = path.substr(0, last_slash + 1);
        }
    }

    // ---- 2. 构建场景图节点变换（mesh → 线性变换）----
    // 先于 primitive 遍历构建，供下面应用到顶点。
    std::vector<Mat3> mesh_trans;
    BuildMeshTransforms(model, &mesh_trans);

    // ---- 单位：源单位 → 米 ----
    const float unit_meters = ResolveUnitMeters(model, options);
    if (unit_meters != 1.0f) {
        LOG(INFO) << "LoadGltf: " << path << " 源单位换算 ×" << unit_meters
                  << "（进 JPOV 后为米）";
    }

    // ---- 3. 遍历所有 mesh → 所有 primitive ----
    bool delivered_any = false;
    for (size_t mi = 0; mi < model.meshes.size(); ++mi) {
        const tinygltf::Mesh& mesh = model.meshes[mi];
        for (const tinygltf::Primitive& prim : mesh.primitives) {
            GltfMeshEntry entry;
            if (!ParsePrimitive(model, prim, base_dir,
                                &entry.mesh, &entry.material)) {
                LOG(ERROR) << "LoadGltf: 解析 primitive 失败 (mesh='"
                           << mesh.name << "')";
                return false;
            }
            // 应用 mesh 的节点变换（旋转+缩放，无平移）到 position/normal。
            // 顺序已正确：ParsePrimitive 原样透传资产坐标（不做坐标旋转），本步才叠加
            //   glTF 规范定义的节点变换 —— 两者同在资产坐标系内，不再有坐标系错位。
            // ⚠️ 跳过带骨骼(kJoints)的 mesh：蒙皮网格的顶点应留在 mesh 局部空间,
            //    由 skin 的关节矩阵×逆绑定驱动(见 gltf_loader.h 骨骼注释),  此处若再
            //    套 mesh 所在 node 父链的旋缩会对 bind-pose 双重变换、破坏蒙皮对位。
            //    非蒙皮静态 mesh 维持既有行为(mesh_trans 已含父链累积旋缩)。
            if (!MeshHasFlag(entry.mesh.flags, MeshVertexFlags::kJoints) &&
                mi < mesh_trans.size()) {
                const Mat3& t = mesh_trans[mi];
                std::vector<float> pos_flat, nrm_flat;
                // positions: Vec3f → 数组 → 变换 → 写回
                pos_flat.resize(entry.mesh.positions.size() * 3);
                for (size_t i = 0; i < entry.mesh.positions.size(); ++i) {
                    pos_flat[i*3+0] = entry.mesh.positions[i].x();
                    pos_flat[i*3+1] = entry.mesh.positions[i].y();
                    pos_flat[i*3+2] = entry.mesh.positions[i].z();
                }
                std::vector<float> pos_out;
                Mat3MulVec(t, pos_flat, &pos_out);
                for (size_t i = 0; i < entry.mesh.positions.size(); ++i) {
                    entry.mesh.positions[i] = Vec3f(pos_out[i*3+0], pos_out[i*3+1], pos_out[i*3+2]);
                }
                // normals: 应用线性变换后归一化（忽略非均匀缩放的正确逆转置，够用）
                if (!entry.mesh.normals.empty()) {
                    nrm_flat.resize(entry.mesh.normals.size() * 3);
                    for (size_t i = 0; i < entry.mesh.normals.size(); ++i) {
                        nrm_flat[i*3+0] = entry.mesh.normals[i].x();
                        nrm_flat[i*3+1] = entry.mesh.normals[i].y();
                        nrm_flat[i*3+2] = entry.mesh.normals[i].z();
                    }
                    std::vector<float> nrm_out;
                    Mat3MulVec(t, nrm_flat, &nrm_out);
                    for (size_t i = 0; i < entry.mesh.normals.size(); ++i) {
                        Vec3f n(nrm_out[i*3+0], nrm_out[i*3+1], nrm_out[i*3+2]);
                        const float len = std::sqrt(n.x()*n.x()+n.y()*n.y()+n.z()*n.z());
                        if (len > 1e-8f) n = Vec3f(n.x()/len, n.y()/len, n.z()/len);
                        entry.mesh.normals[i] = n;
                    }
                }
            }
            // ---- 单位换算：源单位 → 米（2026-10-22 Danis 定：进 JPOV 一律米）----
            // 放在节点变换之后：节点变换承载的是「合规导出的单位」（如 cm 场景的 0.01），
            // 这里再乘调用方给的「不合规资产」单位系数；两者相乘 = 最终米制。
            if (unit_meters != 1.0f) {
                for (jpov::Vec3f& p : entry.mesh.positions) {
                    p = p * unit_meters;
                }
            }
            if (cb) {
                cb(&entry, user_data);
            }
            delivered_any = true;
        }
    }

    if (!delivered_any) {
        LOG(ERROR) << "LoadGltf: 场景没有任何可解析的 primitive: " << path;
        return false;
    }
    return true;
}

bool LoadGltfScene(const std::string& path,
                   GltfMeshEntryCallback cb,
                   void* user_data,
                   const GltfLoadOptions& options) {
    CHECK(cb != nullptr);
    return LoadGltfImpl(path, cb, user_data, options);
}

bool LoadGltf(const std::string& path,
              MeshData* out_mesh,
              GltfMaterialInfo* out_mat,
              const GltfLoadOptions& options) {
    CHECK(out_mesh != nullptr);
    CHECK(out_mat != nullptr);

    // 兼容行为：LoadGltf 只取第一个 primitive。用 user_data 记录是否已取。
    struct Captured {
        MeshData* mesh;
        GltfMaterialInfo* mat;
        bool got = false;
    } cap{out_mesh, out_mat};

    auto first_cb = [](const GltfMeshEntry* entry, void* data) {
        Captured* c = static_cast<Captured*>(data);
        if (!c->got) {
            c->got = true;
            *c->mesh = std::move(entry->mesh);
            *c->mat = entry->material;
        }
    };
    if (!LoadGltfImpl(path, first_cb, &cap, options) || !cap.got) {
        return false;
    }
    return true;
}

// ==================== 骨骼（skin）→ SkeletonType ====================

// 读取 glTF 场景的所有 skin 转成 SkeletonType。实现见 gltf_loader.h 顶部注释。
//
// 内部：加载模型（同 LoadGltfImpl 的 glb/ascii 分支）→ 遍历 skins，每个 skin：
//   joints 顺序 = skin.joints(node 数组)；建 node→{编号，其直接父 node}；对每个关节
//   沿 node 链向上找第一个也在此 skin 的关节 = 它的骨架父；IBM accessor 逐关节拖 16
//   float（MAT4）→ inverse_bind；node translation → rest_offset；node name → name。
//
// 骨架的“joints 顺序”与 JOINTS_0 的分量序一致(skin.joints 即关节表)。多 skin 全读出。
bool LoadGltfSkeleton(const std::string& path,
                      std::vector<SkeletonType>* out_skins,
                      const GltfLoadOptions& options) {
    CHECK(path.empty() == false);
    CHECK(out_skins != nullptr);

    tinygltf::TinyGLTF loader;
    tinygltf::Model model;
    std::string err, warn;
    bool ok = false;
    if (path.size() >= 4 &&
        path.compare(path.size() - 4, 4, ".glb") == 0) {
        ok = loader.LoadBinaryFromFile(&model, &err, &warn, path);
    } else {
        ok = loader.LoadASCIIFromFile(&model, &err, &warn, path);
    }
    if (!warn.empty()) {
        LOG(WARNING) << "LoadGltfSkeleton: " << path << " — " << warn;
    }
    if (!ok) {
        LOG(ERROR) << "LoadGltfSkeleton: 无法加载 " << path << " — " << err;
        return false;
    }

    // 单位：源单位 → 米。骨架骨长必须和顶点同尺度，否则蒙皮错位。
    const float unit_meters = ResolveUnitMeters(model, options);

    const int n_nodes = static_cast<int>(model.nodes.size());

    // -- 1. node → 其在某 skin joint 列表里的下标(每 skin 各建) + node 的父链 --
    // node 的直接父(node idx): 先建 child→parent 表
    std::vector<int> node_parent(n_nodes, -1);
    for (int ni = 0; ni < n_nodes; ++ni) {
        for (int ch : model.nodes[ni].children) {
            if (ch >= 0 && ch < n_nodes) node_parent[ch] = ni;
        }
    }

    for (size_t sk = 0; sk < model.skins.size(); ++sk) {
        const tinygltf::Skin& skin = model.skins[sk];
        SkeletonType skel;

        // node idx → 在本 skin 的 joint 表下标；不是本 skin 关节 = -1
        std::vector<int> node_to_skin_joint(n_nodes, -1);
        for (int sj = 0; sj < static_cast<int>(skin.joints.size()); ++sj) {
            const int nd = skin.joints[sj];
            if (nd >= 0 && nd < n_nodes) node_to_skin_joint[nd] = sj;
        }

        const int n_joints = static_cast<int>(skin.joints.size());
        skel.joints.resize(n_joints);
        skel.bind_rotation.resize(n_joints);

        for (int sj = 0; sj < n_joints; ++sj) {
            const int nd = skin.joints[sj];
            if (nd < 0 || nd >= n_nodes) {
                LOG(ERROR) << "LoadGltfSkeleton: skin " << sk
                           << " joints[" << sj << "]=" << nd
                           << " 越界 node 表";
                return false;
            }
            const tinygltf::Node& node = model.nodes[nd];

            SkeletonJoint& jt = skel.joints[sj];
            jt.name = node.name;

            // rest_offset：node.translation（相对父平移）。缺省 0。
            jt.rest_offset = Vec3f(0.0f, 0.0f, 0.0f);
            if (node.translation.size() >= 3) {
                // 骨长同样换算成米（2026-10-22 单位铁律）。
                jt.rest_offset = Vec3f(
                    static_cast<float>(node.translation[0]) * unit_meters,
                    static_cast<float>(node.translation[1]) * unit_meters,
                    static_cast<float>(node.translation[2]) * unit_meters);
            }

            // parent：沿 node 链向上找第一个同为“本 skin 关节”者（在 skin 表的下标）
            jt.parent = kSkeletonNoParent;
            int cur = node_parent[nd];
            while (cur >= 0) {
                if (node_to_skin_joint[cur] >= 0) {
                    jt.parent = node_to_skin_joint[cur];
                    break;
                }
                cur = node_parent[cur];
            }

            // bind_rotation：node.rotation（相对父的 rest 朝向，四元数 xyzw）。
            // 这是骨架的"bind 朝向"——glTF 的动画 channel 都是相对 bind 的增量，所以
            // node.rotation 就是骨骼静止姿态下每骨相对父的朝向。缺省 = 恒等。
            // 注：2026-09-11 起不再读 skin.inverseBindMatrices —— inverse_bind 已是派生量
            //   （SkeletonType::ComputeInverseBind）；保留"读资产自带 IBM"的能力留给将来
            //   "外部资产规范化时共轭"那一步（见 docs/jpov_retarget_design.md §5.5）。
            jpov::Quaternion<float> bind(0.0f, 0.0f, 0.0f, 1.0f);
            if (node.rotation.size() >= 4) {
                bind = jpov::Quaternion<float>(
                    static_cast<float>(node.rotation[0]),
                    static_cast<float>(node.rotation[1]),
                    static_cast<float>(node.rotation[2]),
                    static_cast<float>(node.rotation[3]));
                bind.NormalizeInPlace();  // 防御：资产旋转理论上已归一
            }
            skel.bind_rotation[sj] = bind;
        }

        // 不再消费 skin.inverseBindMatrices（见上）。若资产自带了，日志里提一句，便于排查。
        if (skin.inverseBindMatrices >= 0) {
            VLOG(1) << "LoadGltfSkeleton: skin " << sk
                    << " 自带 inverseBindMatrices，已忽略（inverse_bind 现为派生量，"
                       "由 joints+bind_rotation 自算）";
        }

        out_skins->push_back(std::move(skel));
    }
    return true;
}

}  // namespace jpov
