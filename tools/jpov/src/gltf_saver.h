// JPOV glTF 2.0 保存器 — CPU 资产 → 自洽 .glb
//
// 与 gltf_loader 对称（同路径、同 GL-free 约束）：把「已 apply 好放置变换的 CPU 资产」
// （几何 + 材质贴图 + 可选骨架）写成一个**单文件自洽**的 .glb，可被
// Renderer::LoadGltf / viewer 直接打开。
//
// 用途：模型编辑器「保存按钮」的落盘层。见 docs/jpov_model_editor_save_plan.md。
//
// 产出内容：
//   - JSON chunk：asset / scene / node / mesh / primitive / material / skin /
//     accessor / bufferView / buffer / image / sampler / texture
//   - BIN chunk：所有 accessor 的紧密排布数据
//
// 顶点属性写入约定（与 loader 读回对称）：
//   - POSITION / NORMAL / TEXCOORD_0 → FLOAT（VEC3/VEC3/VEC2）
//   - TEXCOORD_1 → FLOAT VEC2：植被风的逐顶点 `(joint_id, phase)`（loader 读成
//     `MeshData::wind_link`）。joint_id 必须**按拓扑定准**（同枝同环共享一个关节）：
//     渲染侧不再做任何"最近关节/权重"推断，存进去什么就吹什么。
//   - _JPOV_TINT → UNSIGNED_BYTE SCALAR：顶点 base tint 索引（0 = 不换色，
//     1..kNumBaseTintColors = 调色板通道；loader 读成 `MeshData::base_tint`）。
//   - JOINTS_0 → UNSIGNED_SHORT VEC4（glTF 规范 JOINTS_0 允许 ushort；loader 读 int 侧无碍）
//   - WEIGHTS_0 → FLOAT VEC4
//   - indices → UNSIGNED_INT SCALAR（triangle list）
//   - inverseBindMatrices → FLOAT MAT4（列主序，与 ComputeInverseBind 一致）
//
// ⚠️ **node extras 契约：`jpov_wind_joints`**（植被风关节表）
//   布局：`float[7 × N]`，每个关节 7 个 float = `[pivot.x, pivot.y, pivot.z, parent,
//   level, phase, soft]`；`parent = -1` 表示根。
//   写入方：本保存器（`MeshData::wind_joints` → extras）、以及已归档的 v1 实现
//   `tools/jpov/legacy/vegetation/wind_bake.py` + `build_tree.py`（Python 侧自己写 JSON）。
//   读取方：`gltf_loader.cc` → `MeshData::wind_joints`（读不到就告警并清空风数据）。
//   ⇒ 这是**跨语言、跨工具的隐式契约**：改字段顺序/数量会让老资产静默变形成垃圾，
//     必须同时改 loader、并提供旧布局的兼容分支。想加字段就往后追（8 float/关节），
//     别插在中间。
//
// 贴图：**一律内嵌**（读图片文件字节 → bufferView + image + mimeType），产出单文件
//   glb —— 用户体验最好（不会"拷了 glb 丢贴图"）。这与 loader 把内嵌图导出成临时
//   文件是反向操作。
//
// 已知边界（记录，不在本 PR 修）：
//   - ORM 重打包是**近似**：loader 会把 metallicRoughnessTexture 的 G/B 拆成两张灰度
//     图、AO 可能来自独立 occlusionTexture 并按 strength 烘焙过；保存时重新打包回一张
//     ORM 只能做到"数值等价但通道来源被合并"（原图通道语义已丢失，无法逐像素还原）。
//     因此保存**优先写独立贴图槽**（baseColor/normal/metallicRoughness/occlusion/emissive），
//     当仅有一张 ORM 且无独立 AO 时按 ORM 写。
//   - node 变换：本保存器写的 node **不带 TRS**（恒等），所有变换已烘进顶点。这与
//     loader 的行为（丢弃旋转/缩放）一致，保证"存→读"几何不变。
//
// Pre-condition（WriteGlb）：GL context 无需激活（纯 CPU 文件 IO）。

#ifndef JPOV_SRC_GLTF_SAVER_H_
#define JPOV_SRC_GLTF_SAVER_H_

#include <optional>
#include <string>
#include <vector>

#include "tools/jpov/interface/mesh.h"
#include "tools/jpov/interface/skeleton_types.h"
#include "tools/jpov/src/gltf_loader.h"   // 复用 GltfMaterialInfo（贴图来源 + 常值）
#include <glog/logging.h>

namespace jpov {

// 一个待保存的 primitive：一份 CPU 几何 + 一份材质信息。
//
// material 直接复用 loader 的 GltfMaterialInfo（贴图**来源**（外部路径/内嵌字节）+ 常值），使
// "加载 → 编辑 → 保存"用的是同一套材质描述，不引入第二套类型。
struct GltfSaveMesh {
    MeshData mesh;
    GltfMaterialInfo material;
};

// 一个待保存的完整资产。
//
// skin：带骨模型才有。一个 skin 管所有 primitive（与 glTF 的 skin 语义一致）；
//       调用方应保证所有 primitive 的 joint_indices 都以该骨架的关节序索引。
//       写入时 inverseBindMatrices 由 skin->ComputeInverseBind() 现算（骨架是唯一
//       真相，不存第二份 IBM）。
struct GltfSaveAsset {
    std::vector<GltfSaveMesh> meshes;
    std::optional<SkeletonType> skin;

    // 模型名（写入 node/mesh 名；空则用 "model"）。
    std::string name;
};

// 把资产写成一个自洽的 .glb 文件。
//
// 成功返回 true；失败返回 false 并 LOG(ERROR)（不抛异常、不半写：先组完整字节流
// 再一次性落盘）。
//
// Pre-condition: asset.meshes 非空；每个 mesh.mesh.Validate() 通过；path 非空且所在
//   目录可写。
bool WriteGlb(const GltfSaveAsset& asset, const std::string& path);

// 把资产写成一族**外置纹理**文件：<path>(.gltf) + <stem>.bin + 独立贴图文件。
//
// 与 WriteGlb 的关系：JSON 结构同构，唯一差别在「贴图 / 几何是否内嵌」——
//   本函数把几何写进独立 <stem>.bin（buffer.uri），把每张贴图写成独立文件
//   （image.uri），全部与 .gltf 同目录、以相对路径引用（不外嵌）。
//
// 用途：把 .glb 里的贴图「摊开」成可外部编辑的文件（配 model editor 的「导出 gltf」）。
//   编辑完贴图后可用 LoadGltfScene 读回、再用 WriteGlb 重新打包成单文件 glb ——
//   **往返无损**：贴图像素字节原样搬运（saver 只搬运不重编码，见 EmbedImageBytes）。
//
// 产物布局（dir = path 的目录，stem = path 去扩展名的文件名）：
//   <dir>/<stem>.gltf                —— glTF JSON（buffer.uri=<stem>.bin；image.uri=<stem>_texN.<ext>）
//   <dir>/<stem>.bin                 —— 几何缓冲
//   <dir>/<stem>_tex0.png / .jpg ... —— 每张**唯一**贴图一个文件（按内容魔数定扩展名）
//
// Pre-condition: asset.meshes 非空；每个 mesh.mesh.Validate() 通过；
//   path 非空、以 ".gltf" 结尾、所在目录可写。
bool WriteGltf(const GltfSaveAsset& asset, const std::string& path);

}  // namespace jpov

#endif  // JPOV_SRC_GLTF_SAVER_H_
