// JPOV — FBX 动画/骨架加载器实现（见 fbx_loader.h）。CPU、GL-free，经 ufbx 读文件。
//
// 本文件提供两个入口（共用同一套 bone 节点收集/骨架构建）：
//   - LoadFbxSkeleton   : 只要骨架（rest_offset 归一为米），供跨源对比/渲染/重定向用。
//   - LoadFbxAnimation  : 「骨架 + 动画全帧 + 帧频」→ FBXClip（长度量同样归一为米）。
// 均不做重定向 / 重采样 / 播放；那属于基于 FBXClip 的二次开发。
//
// 🔑 **单位铁律（2026-09-20 定稿）**：**加载边界是唯一的换算点**。两个入口都把长度量
//   乘上源文件的 unit_meters 输出**米**，故 JPOV 内部（骨架/位姿/重定向/烘焙/渲染）
//   **永远不见厘米制数字**，也没有“某个字段是源单位”这种例外。
//   （旧行为：LoadFbxAnimation “原样透传”源单位 ⇒ clip 是 cm、LoadFbxSkeleton 是 m，
//    两个入口不同尺度，重定向按无量纲比值缩放时静默错 100×，角色“飞走” 63 米。）
//
// 具体步骤（LoadFbxAnimation）:
//   1. 戴 ufbx load opts（跳过几何大件，只留 node/bone/anim），读文件。
//   2. 沿 node 树深度优先收集『带 bone 属性』的节点（Skeleton node）当骨架 → 按遍历序给
//      索引发 SkeletonType: name / parent(沿树向上最近 bone) / rest_offset(local 平移 ×
//      unit_meters → 米)。
//   3. 逐帧（k=0..N-1，t=begin+k/fps）对每骨取 ufbx_evaluate_transform(anim,node,t) 的
//      local 旋转，**减去 bind 后**填 SkeletonPose.joint_rotation（相对 bind 的增量，
//      2026-09-14 修复：此前直接存全量 local 旋转，会与烘焙式的 R(bind) 双倍施加）；
//      根骨平移填 root_offset（= 相对 bind 的平移增量，见下方 `.root_offset` 说明）。
//
// 坐标系/单位（与 JPOV 数据模型对齐, 见 fbx_loader.h「坐标系 / 单位」一段）:
//   SkeletonPose 存的是相对父的**旋转增量** + 相对 bind 的**平移增量** —— 两者都与全局轴
//   无关（角色最终朝哪由放置层 up/front 决定，不锁在 pose）。故本 loader 不需把源轴“硬转”
//   进 pose；
//   源 FBX 轴原样进 clip（对齐 glTF loader 透传原生轴的惯例）。Mixamo 人形源默认
//   y-up + cm：轴传过即已是 y-up；**长度量则在边界一律乘 unit_meters 换成米**（见上
//   “单位铁律”）。成功 LOG 里带出源 scene 的 axes.up 与 unit_meters 供 debug。

// <cmath> 前定义 _USE_MATH_DEFINES，否则 MinGW 下 M_PI 未定义(生效太晚)。
// 与 render_command.h / skeleton_manager.cc 同款保护（本文件被 windows 交叉编译时必需）。
#define _USE_MATH_DEFINES
#include <cmath>

#include "tools/jpov/src/fbx_loader.h"

#include <cstring>
#include <string>
#include <vector>

#include <glog/logging.h>

#include "ufbx.h"
#include "tools/jpov/interface/geom.h"

namespace jpov {

namespace {

// 把 ufbx 错误描述成可读字符串（LOG 用）。
std::string UfbxErrorMessage(const ufbx_error* e) {
    char buf[512];
    ufbx_format_error(buf, sizeof(buf), e);
    return std::string(buf);
}

// 戴 load opts。只载 node/bone/anim：跳过几何等大件(load 更快、内存更小)。
// ⚠️ 只设存在/需要的字段；不存在的布尔(如 per-category ignore)勿猜，会编译错。
ufbx_load_opts MakeLoadOpts() {
    ufbx_load_opts o;
    std::memset(&o, 0, sizeof(o));
    o.ignore_geometry = true;      // 只要骨骼与动画，不要 mesh/蒙皮顶点数据。
    o.ignore_all_content = false;  // 动画本身要(evaluate) → 保留。
    o.ignore_embedded = true;
    o.load_external_files = false;
    return o;
}

// 轴枚举 → 短名（成功 LOG 打出来便于 debug 源 FBX 的轴/单位）。
const char* AxName(ufbx_coordinate_axis a) {
    switch (a) {
        case UFBX_COORDINATE_AXIS_POSITIVE_X: return "+X";
        case UFBX_COORDINATE_AXIS_NEGATIVE_X: return "-X";
        case UFBX_COORDINATE_AXIS_POSITIVE_Y: return "+Y";
        case UFBX_COORDINATE_AXIS_NEGATIVE_Y: return "-Y";
        case UFBX_COORDINATE_AXIS_POSITIVE_Z: return "+Z";
        case UFBX_COORDINATE_AXIS_NEGATIVE_Z: return "-Z";
        default: return "(unknown)";
    }
}

// 收集 node 子树里『带 ufbx_bone』的节点（Skeleton/FBX Bone），深度优先序遍历 → 天然拓扑序。
void CollectBoneNodes(const ufbx_node* n, std::vector<const ufbx_node*>* out) {
    if (n == nullptr) return;
    if (n->bone != nullptr) out->push_back(n);
    for (size_t i = 0; i < n->children.count; ++i) {
        CollectBoneNodes(n->children.data[i], out);
    }
}

// 由 bone 节点列表构建 SkeletonType（LoadFbxSkeleton / LoadFbxAnimation 共用）。
//
//   unit_scale: rest_offset 的单位换算系数。两个调用点**都传源文件 unit_meters**
//     （即输出恒为米；见文件头“单位铁律”）。1.0 只剩“源本身已是米”的语义。
//
// 语义（两处调用共守，2026-09-14 定；与 glTF 侧 LoadGltfSkeleton 同构）：
//   - joints[i].rest_offset   = 该骨 bind(静止) 的 local 平移 × unit_scale；
//   - joints[i].bind_rotation = 该骨 bind(静止) 的 local 旋转（Mixamo 源即 PreRotation 的合成）；
//   - 该骨架在 identity pose 下的形态 ≡ 源文件在「Lcl Rotation 全 0」时求出的姿态。
void BuildSkeletonFromBoneNodes(const std::vector<const ufbx_node*>& nodes,
                                float unit_scale,
                                SkeletonType* out_skel) {
    CHECK(out_skel != nullptr) << "BuildSkeletonFromBoneNodes: out_skel 不能为空";
    CHECK_GT(unit_scale, 0.0f)
        << "BuildSkeletonFromBoneNodes: unit_scale 必须 >0，收到 " << unit_scale;

    const int bone_count = static_cast<int>(nodes.size());
    out_skel->joints.resize(static_cast<size_t>(bone_count));
    out_skel->bind_rotation.resize(static_cast<size_t>(bone_count));
    // 骨 index → 沿树父链里第一个同为 bone 的节点(SkeletonType.joints 索引)。
    // 遍历序即拓扑序: 父骨必在其子树骨之前已入 nodes(DFS 先父后子)。
    for (int i = 0; i < bone_count; ++i) {
        const ufbx_node* b = nodes[i];
        SkeletonJoint& j = out_skel->joints[i];
        j.parent = kSkeletonNoParent;
        // b->local_transform.translation = 相对父的静止(bind)平移 —— 骨长/朝向骨架。
        const ufbx_vec3& t = b->local_transform.translation;
        j.rest_offset = Vec3f(static_cast<float>(t.x) * unit_scale,
                              static_cast<float>(t.y) * unit_scale,
                              static_cast<float>(t.z) * unit_scale);
        // bind 朝向 = 该骨静止姿态下相对父的旋转(local_transform.rotation)。
        // 这是骨架的"bind 朝向"（Mixamo 官方骨架的骨长轴 +Y/手臂朝 ±X 就在这，
        // 源自 PreRotation 的合成）。它与单位无关（纯旋转），不需换算直接收。
        {
            const ufbx_quat& q = b->local_transform.rotation;
            jpov::Quaternion<float> bind(static_cast<float>(q.x),
                                         static_cast<float>(q.y),
                                         static_cast<float>(q.z),
                                         static_cast<float>(q.w));
            bind.NormalizeInPlace();  // 防御：ufbx 已归一
            out_skel->bind_rotation[i] = bind;
        }
        // 名字原样(debug 比对凭据); 空安全。
        if (b->name.data != nullptr && b->name.length > 0) {
            j.name.assign(b->name.data, b->name.length);
        }
        // 沿父链找最近的 bone 祖先作为骨架里的 parent。
        for (const ufbx_node* p = b->parent; p != nullptr; p = p->parent) {
            if (p->bone == nullptr) continue;  // 跳过非 bone 的空/轴节点
            // p 必已在本 nodes(收集阶段 DFS 先父后子) → 线性扫(骨少) 找其 index。
            for (int k = 0; k < i; ++k) {
                if (nodes[k] == p) {
                    j.parent = k;
                    break;
                }
            }
            break;
        }
    }
}

}  // namespace

bool LoadFbxAnimation(const std::string& path, FBXClip* out) {
    ufbx_load_opts opts = MakeLoadOpts();
    ufbx_error err;
    std::memset(&err, 0, sizeof(err));
    ufbx_scene* scene = ufbx_load_file(path.c_str(), &opts, &err);
    if (scene == nullptr) {
        LOG(ERROR) << "LoadFbxAnimation: 无法加载 " << path << " — "
                   << UfbxErrorMessage(&err);
        return false;
    }

    // ---- 动画描述: 默认 lane(scene->anim); 无则取第一个 stack ----
    ufbx_anim* anim = scene->anim;
    if (anim == nullptr && scene->anim_stacks.count > 0) {
        anim = scene->anim_stacks.data[0]
                   ? scene->anim_stacks.data[0]->anim
                   : nullptr;
    }
    const double fps = scene->settings.frames_per_second;
    if (anim == nullptr || fps <= 0.0) {
        LOG(ERROR) << "LoadFbxAnimation: " << path
                   << " 没有可读动画(fps=" << fps << ")";
        ufbx_free_scene(scene);
        return false;
    }

    // ---- 骨架: 收 bone 子树（长度量在边界归一为米：unit_scale = unit_meters）----
    std::vector<const ufbx_node*> nodes;
    CollectBoneNodes(scene->root_node, &nodes);
    if (nodes.empty()) {
        LOG(ERROR) << "LoadFbxAnimation: " << path << " 无 bone(Skeleton) 节点";
        ufbx_free_scene(scene);
        return false;
    }

    const int bone_count = static_cast<int>(nodes.size());
    FBXClip clip;
    // 🔑 单位换算发生在这里（**唯一换算点**）：源文件单位 → 米（Mixamo cm 源 → ×0.01）。
    //   之后本 clip 的所有长度量（skeleton.rest_offset / frames[].root_offset）都是米，
    //   与 LoadFbxSkeleton / glTF 骨架 / 场景地面同尺度 —— 消费方**不再做任何换算**。
    const double src_unit = scene->settings.unit_meters;
    CHECK_GT(src_unit, 0.0)
        << "LoadFbxAnimation: " << path << " unit_meters 非法: " << src_unit;
    const float unit = static_cast<float>(src_unit);
    BuildSkeletonFromBoneNodes(nodes, unit, &clip.skeleton);

    // ---- 帧序时基: 数 = floor((end-begin)*fps)+1, t_k = begin + k/fps ----
    const double t_begin = anim->time_begin;
    const double t_end = anim->time_end;
    const double dur = (t_end > t_begin) ? (t_end - t_begin) : 0.0;
    const int frame_count = static_cast<int>(std::floor(dur * fps + 0.5)) + 1;
    if (frame_count <= 0) {
        LOG(ERROR) << "LoadFbxAnimation: " << path << " 动画时窗为空("
                   << t_begin << ".." << t_end << ")";
        ufbx_free_scene(scene);
        return false;
    }

    clip.frames_per_second = fps;
    // 源文件单位（**metadata**：仅供日志/测试证明“确实是厘米源且确实被换算过”，
    //   见 animation_clip.h 的 source_unit_meters 段）。长度量已全部是米。
    clip.source_unit_meters = unit;
    clip.frames.reserve(static_cast<size_t>(frame_count));
    // 根骨的**原始（源单位）bind 平移** = root_offset 的基准点。直接取 node 原始值做差
    //   （而非用已换米的 rest_offset 除回源单位），保证单一真相、无浮点往返。
    const ufbx_vec3 bind_src = nodes[0]->local_transform.translation;
    for (int k = 0; k < frame_count; ++k) {
        const double t = t_begin + static_cast<double>(k) / fps;
        SkeletonPose pose;
        pose.bone_count = bone_count;
        pose.joint_rotation.resize(static_cast<size_t>(bone_count));
        for (int i = 0; i < bone_count; ++i) {
            const ufbx_node* b = nodes[i];
            // local 变换(相对父): 每骨该时刻的【全量】local 旋转; 根骨平移 → root_offset。
            const ufbx_transform tf = ufbx_evaluate_transform(anim, b, t);
            jpov::Quaternion<float> full(static_cast<float>(tf.rotation.x),
                                         static_cast<float>(tf.rotation.y),
                                         static_cast<float>(tf.rotation.z),
                                         static_cast<float>(tf.rotation.w));
            full.NormalizeInPlace();  // 保单位(loader 守恒, 防御性)
            // pose 语义 = 相对 bind 的【增量】（2026-09-14 修复）：ufbx 的 evaluate
            // 给的是含静态 bind 朝向的**全量** local 旋转；而 JPOV 烘焙式
            //   jointLocal = T(rest_offset) · R(bind_rotation) · R(pose)
            // 要求 pose 为 bind 之上的增量（identity pose ⇒ 源 Lcl Rotation=0 的形态）。
            // 故取 delta = R(bind)⁻¹ ⊗ R_full —— 结果即"源每帧 Lcl Rotation"的语义。
            // （旧行为直接存 full → 静态朝向被双倍施加，如肩 115° 级 → 姿态明显歪。）
            const jpov::Quaternion<float>& bind = clip.skeleton.bind_rotation[i];
            jpov::Quaternion<float> delta = bind.Conjugate() * full;
            delta.NormalizeInPlace();  // 防御：两单位四元数乘积的浮点微偏
            pose.joint_rotation[i] = delta;
            if (i == 0) {
                // 根骨的动画位移 = root motion。
                //
                // 语义（2026-09-20 定稿，见 docs/jpov_root_offset_design.md §1）：
                //   root_offset = 根骨在【其父坐标系】下、相对【其 bind 位置】的平移量
                //               = tf.translation − bind 位置的 local 平移
                // 即"相对 bind 的【增量】"，与上面 joint_rotation 的"相对 bind 的增量旋转"
                // 同一套语言。identity/静息 ⇒ 0（根停在 bind 位置）。
                //
                // ⚠️ 改前（错）直接存 tf.translation（**全量** local 平移），静息时 ≈ 一个
                //    腰高而非 0 —— 下游若原样当增量用，角色会被整体抬高一个腰高 = 悬空。
                //
                // 单位：两项都在**源单位**下相减（直接取 node 的原始 bind 平移），最后一次
                //   性 ×unit 换成米 —— 既避免"一项已换算一项没换"的混尺，也避免
                //   “米制数 ÷unit 再 ×unit”的来回折腾（唯一真相是 node，不是换算后的值）。
                pose.root_offset = Vec3f(
                    (static_cast<float>(tf.translation.x) - bind_src.x) * unit,
                    (static_cast<float>(tf.translation.y) - bind_src.y) * unit,
                    (static_cast<float>(tf.translation.z) - bind_src.z) * unit);
            }
        }
        clip.frames.push_back(std::move(pose));
    }

    LOG(INFO) << "LoadFbxAnimation ok: " << path << " bones=" << bone_count
              << " fps=" << fps << " frames=" << frame_count << "[" << t_begin
              << ".." << t_end << "]s | src axes: right="
              << AxName(scene->settings.axes.right)
              << " up=" << AxName(scene->settings.axes.up)
              << " front=" << AxName(scene->settings.axes.front)
              << " source_unit_meters=" << src_unit
              << "（长度量已归一为米）";
    if (out != nullptr) *out = std::move(clip);
    ufbx_free_scene(scene);
    return true;
}

bool LoadFbxSkeleton(const std::string& path, SkeletonType* out) {
    CHECK(out != nullptr) << "LoadFbxSkeleton: out 不能为空";

    ufbx_load_opts opts = MakeLoadOpts();
    ufbx_error err;
    std::memset(&err, 0, sizeof(err));
    ufbx_scene* scene = ufbx_load_file(path.c_str(), &opts, &err);
    if (scene == nullptr) {
        LOG(ERROR) << "LoadFbxSkeleton: 无法加载 " << path << " — "
                   << UfbxErrorMessage(&err);
        return false;
    }

    std::vector<const ufbx_node*> nodes;
    CollectBoneNodes(scene->root_node, &nodes);
    if (nodes.empty()) {
        LOG(ERROR) << "LoadFbxSkeleton: " << path << " 无 bone(Skeleton) 节点";
        ufbx_free_scene(scene);
        return false;
    }

    // 单位归一：rest_offset × unit_meters → 米（Mixamo cm 源 → ×0.01）。
    // 本入口与 LoadFbxAnimation **同规则**（都把长度量在边界换成米，见文件头“单位铁律”）：
    // 两个入口产物尺度一致，与 glb 骨架、Mixamo23 模板、场景地面同尺度，可直接混用/对比。
    const double unit = scene->settings.unit_meters;
    CHECK_GT(unit, 0.0)
        << "LoadFbxSkeleton: " << path << " unit_meters 非法: " << unit;

    SkeletonType skel;
    BuildSkeletonFromBoneNodes(nodes, static_cast<float>(unit), &skel);

    LOG(INFO) << "LoadFbxSkeleton ok: " << path << " bones=" << nodes.size()
              << " | src axes: right=" << AxName(scene->settings.axes.right)
              << " up=" << AxName(scene->settings.axes.up)
              << " front=" << AxName(scene->settings.axes.front)
              << " unit_meters=" << unit << "（rest_offset 已归一为米）";
    *out = std::move(skel);
    ufbx_free_scene(scene);
    return true;
}

}  // namespace jpov
