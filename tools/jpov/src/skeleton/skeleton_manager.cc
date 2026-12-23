// JPOV skeleton — SkeletonManager（GPU 资源对象）实现
//
// 对应 src/skeleton/skeleton_manager.h 契约（架构文档 §3 方案甲 + docs/jpov_skeleton_manager_design.md）：
//   - 流式构造：只申请显存 + 记 pose 总数；之后按 512 KiB 行带逐片 FillPoseSlice。
//     每片：GL-free 烘焙（skeleton_bake.cc）→ 经 TextureManager 一次行带上传。
//     本文件不再直接调 GL（纹理生命周期/上传/删除全部走 TextureManager：格式化空纹理 +
//     UploadTextureSubRect 子矩形/行带上传）。
//   - 烘焙数学见 skeleton_bake.cc 文件头（从旧 ctor 内联实现抽出，数学等价）。
//
// ⚠️ 语义说明（历史，仍成立）：SkeletonJoint.rest 只建模平移；关节的世界位姿驱动 =
//   固定骨长(rest_offset 平移) + pose 给每骨旋转。最后再乘 glTF/资产自带的 inverse_bind
//   补偿 rest。

#define _USE_MATH_DEFINES
#include <cmath>

#include "tools/jpov/src/skeleton/skeleton_manager.h"

#include <array>
#include <string>
#include <utility>
#include <vector>

#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include <glog/logging.h>
#include "geom/math/mat4.h"
#include "tools/jpov/src/geom_bridge.h"
#include "tools/jpov/interface/geom.h"

namespace jpov {

namespace {

using Mat4 = geom::math::Mat4;

}  // namespace

// ==================== SkeletonManager ====================

SkeletonManager::SkeletonManager(
    const SkeletonType& type, int pose_count, TextureManager* texture_mgr,
    std::array<std::vector<int>, kNumThicknessGroup> thickness_scaling_config,
    std::array<std::string, kNumPartialRotation> partial_rotation_config) {
    // 校验排在所有（经 TextureManager 的）GL 调用之前：配置写错要最早崩，
    // 且死亡测试无需 GL 上下文（texture_mgr 可为 nullptr, 仅校验路径用）。
    type.Validate();
    const int bone = type.bone_count();
    CHECK_GT(bone, 0) << "SkeletonManager: bone_count 必须 >0";
    CHECK_GT(pose_count, 0) << "SkeletonManager: 至少一个 pose";

    // ---- 部位粗细：立即校验配置（index 合法性）----
    // 配置 = 至多 8 个关节组，每组一串关节 index。统一在此编成「骨 index → 组号」（-1 = 不受控）。
    // 校验（违规一律 LOG(FATAL)）：index 越界；同一个关节出现在两个组。
    // 同组内重复列同一关节 → 允许（幂等，无害）。空组 = 该组不用；全空 = 本骨架不做粗细。
    std::vector<int> bone_channel(static_cast<size_t>(bone), -1);
    int nonempty_group_count = 0;  // 非空组的**个数**（日志用；不是“最大组号+1”）
    for (int g = 0; g < kNumThicknessGroup; ++g) {
        const std::vector<int>& group = thickness_scaling_config[static_cast<size_t>(g)];
        if (!group.empty()) {
            ++nonempty_group_count;
        }
        for (int joint_index : group) {
            CHECK_GE(joint_index, 0)
                << "SkeletonManager: thickness_scaling_config[" << g << "] 里有负数关节 index "
                << joint_index << "（合法范围 [0, bone_count=" << bone << ")）";
            CHECK_LT(joint_index, bone)
                << "SkeletonManager: thickness_scaling_config[" << g << "] 里的关节 index "
                << joint_index << " 越界（bone_count=" << bone << "）";
            const int prev = bone_channel[static_cast<size_t>(joint_index)];
            CHECK(prev == -1 || prev == g)
                << "SkeletonManager: 关节 index " << joint_index << " 同时出现在组 " << prev
                << " 与组 " << g << "；一根骨只能归一个组（否则两个系数打架，语义歧义）";
            bone_channel[static_cast<size_t>(joint_index)] = g;
        }
    }
    // 有没有组（= 该骨架做不做粗细）：只有“有组”时才建绑定表纹理；无组 = 纹理句柄 0，
    // 渲染侧整段跳过 ⇒ 旧资产/旧 gold 逐字节零回归（设计文档 §3.3-4）。
    const bool thickness_enabled = (nonempty_group_count > 0);

    // ---- 部位额外旋转：先把两个**关节名**解成关节 index（-1 = 未配置）----
    // ⚠️ 名字→index 的校验放在**所有 GL 调用之前**（与 thickness 的 index 校验同理）：配置写错
    //   要最早崩，且让「非法配置」用例无需 GL 上下文即可覆盖（见
    //   test/jpov_partial_rotation_config_test.cc）。为何用骨名而非 index：index 是资产内部编号
    //   （重导出/换资产就变），骨名才是语义（同 BodyRetarget 的骨名对位）。
    std::array<int, kNumPartialRotation> partial_joint = {-1, -1};
    for (int c = 0; c < kNumPartialRotation; ++c) {
        const std::string& nm = partial_rotation_config[static_cast<size_t>(c)];
        if (nm.empty()) {
            continue;  // 该通道不用
        }
        int found = -1;
        for (int j = 0; j < bone; ++j) {
            if (type.joints[static_cast<size_t>(j)].name == nm) {
                CHECK_EQ(found, -1)
                    << "SkeletonManager: partial_rotation_config[" << c << "] 的关节名 \""
                    << nm << "\" 在骨架里出现多次（骨名必须唯一，否则无法定位通道）";
                found = j;
            }
        }
        CHECK_NE(found, -1)
            << "SkeletonManager: partial_rotation_config[" << c << "] 的关节名 \"" << nm
            << "\" 不在骨架里（骨名写错 / 资产换了命名）";
        partial_joint[static_cast<size_t>(c)] = found;
    }
    // 两条通道不能指向同一根关节：否则同一根骨被两个旋转同时前乘（打架、语义歧义）。
    // 同 thickness 的「一根骨只能归一个组」。
    for (int a = 0; a < kNumPartialRotation; ++a) {
        for (int b2 = a + 1; b2 < kNumPartialRotation; ++b2) {
            if (partial_joint[static_cast<size_t>(a)] >= 0 &&
                partial_joint[static_cast<size_t>(b2)] >= 0) {
                CHECK_NE(partial_joint[static_cast<size_t>(a)],
                         partial_joint[static_cast<size_t>(b2)])
                    << "SkeletonManager: partial_rotation_config 两条通道指向同一根关节 index "
                    << partial_joint[static_cast<size_t>(a)]
                    << "；一根关节只能驱动一条通道";
            }
        }
    }
    const bool partial_enabled =
        (partial_joint[0] >= 0 || partial_joint[1] >= 0);

    bone_count_ = bone;
    pose_count_ = pose_count;
    // 每 pose 占 bone*2 texel（每骨 2 texel：实部 q + 对偶部 t）。
    // pose_per_row = floor(dim/(bone*2))（粗估字段，兼容旧 getter）；
    // 容量 = atlas 总 texel / 每 pose texel（pose 可跨行，见 BakePoseSlice 注释）。
    const int pose_tex_w = bone * 2;
    pose_per_row_ = kPoseAtlasDim / pose_tex_w;
    CHECK_GT(pose_per_row_, 0)
        << "SkeletonManager: 一行放不下一个 pose(bone 过大?) bone=" << bone;
    capacity_ = (kPoseAtlasDim * kPoseAtlasDim) / pose_tex_w;
    CHECK_LE(pose_count_, capacity_)
        << "SkeletonManager: pose " << pose_count_ << " 超 atlas 容量 " << capacity_
        << "(bone=" << bone << ")。换更小骨架或拆多份 SkeletonManager";

    // ---- 骨架派生量（烘焙用；GL-free，跨片持有）----
    BuildSkeletonBakeDerived(type, &bake_derived_);

    CHECK(texture_mgr != nullptr) << "SkeletonManager: texture_mgr 不能为空";
    texture_mgr_ = texture_mgr;

    // ---- pose atlas：申请空纹理（RGBA32F 2048²，NEAREST + CLAMP）+ 记片数 ----
    // 裁切规则见 interface/skeleton_types.h 的 SkeletonUploadSlice*（唯一真值）。
    pose_atlas_id_ = texture_mgr_->RegisterUnfilledTexture(
        kPoseAtlasDim, kPoseAtlasDim, TextureFormat::kRGBA32F);
    handles_.pose_atlas_tex = texture_mgr_->GetGLTexture(pose_atlas_id_);
    CHECK_NE(handles_.pose_atlas_tex, 0u) << "SkeletonManager: pose atlas 申请失败";
    const int slice_count = SkeletonUploadSliceCount(bone, pose_count_);
    slice_filled_.assign(static_cast<size_t>(slice_count), false);

    handles_.bone_count = bone;
    handles_.pose_per_row = pose_per_row_;

    // ---- 部位粗细：**绑定表纹理**（bone_count × 2，RGBA32F）----
    // 只在配置里真有组时建（不建 = handles_.thickness_bind_tex 为 0 = 渲染侧整段跳过）。
    // 内容（每骨 2 texel）：
    //   (j, 0) = (p_j.x, p_j.y, p_j.z, 组号)     p_j = JW_bind[j] 平移（膨胀中心；-1 = 不受控）
    //   (j, 1) = R_bind_j(x, y, z, w)            JW_bind[j] 朝向（局部 +Y = 骨长轴）
    // 为什么需要：蒙皮 VS 手里只有 (顶点, JOINTS/WEIGHTS, pose atlas)，而 inverse_bind 已折进
    //   atlas（方案甲）⇒ VS 拿不到“骨骼绑定时的位置/朝向”，而要「只缩横截面」就必须知道骨轴。
    // 数据来源：JW_bind[j] = **inverse_bind[j] 的逆**（上面派生量里算好的）—— 不再单跑一次树
    //   遍历，与蒙皮数学同源、天然不会分叉（同 inverse_bind：骨架派生量、不是用户输入）。
    // 为何走纹理而不走 uniform 数组：不受顶点 uniform 分量预算约束（无骨数上限），
    //   且与 pose atlas 同一套“大块常量表进纹理”的做法（见头文件 banner）。
    if (thickness_enabled) {
        std::vector<float> tex;
        BuildThicknessBindTex(bone_channel, &tex);
        thickness_bind_id_ = texture_mgr_->RegisterUnfilledTexture(
            bone, 2, TextureFormat::kRGBA32F);
        texture_mgr_->UploadTextureSubRect(thickness_bind_id_, 0, 0, bone, 2, tex.data());
        handles_.thickness_bind_tex = texture_mgr_->GetGLTexture(thickness_bind_id_);
        CHECK_NE(handles_.thickness_bind_tex, 0u)
            << "SkeletonManager: thickness bind 纹理申请失败";
        LOG(INFO) << "SkeletonManager: 部位粗细启用：非空组 " << nonempty_group_count << " / "
                  << kNumThicknessGroup << "，绑定表纹理 " << bone << "×2（bone=" << bone << "）";
    }

    // ---- 部位额外旋转：烘两张小表（每骨通道槽 + 每通道常量）----
    // 配置（partial_joint / partial_enabled）已在 ctor 开头、**所有 GL 调用之前**解析并校验
    //   （名字→index、两通道不得同指一骨）。这里推导「每根骨受哪些通道影响」（沿树自底向上：
    //   先遇到的（更靠叶/自身）= 内层，后遇到的（更靠根）= 外层）并烘两张纹理。
    if (partial_enabled) {
        std::vector<float> slot_tex;
        std::vector<float> chan_tex;
        BuildPartialRotationTex(partial_joint, &slot_tex, &chan_tex);

        partial_rotation_bind_id_ = texture_mgr_->RegisterUnfilledTexture(
            bone, 1, TextureFormat::kRGBA32F);
        texture_mgr_->UploadTextureSubRect(partial_rotation_bind_id_, 0, 0, bone, 1,
                                           slot_tex.data());
        handles_.partial_rotation_bind_tex =
            texture_mgr_->GetGLTexture(partial_rotation_bind_id_);
        CHECK_NE(handles_.partial_rotation_bind_tex, 0u)
            << "SkeletonManager: partial rotation bind 纹理申请失败";

        partial_rotation_channel_id_ = texture_mgr_->RegisterUnfilledTexture(
            kNumPartialRotation, 1, TextureFormat::kRGBA32F);
        texture_mgr_->UploadTextureSubRect(partial_rotation_channel_id_, 0, 0,
                                           kNumPartialRotation, 1, chan_tex.data());
        handles_.partial_rotation_channel_tex =
            texture_mgr_->GetGLTexture(partial_rotation_channel_id_);
        CHECK_NE(handles_.partial_rotation_channel_tex, 0u)
            << "SkeletonManager: partial rotation channel 纹理申请失败";
        LOG(INFO) << "SkeletonManager: 部位额外旋转启用：通道关节 " << partial_joint[0] << "/"
                  << partial_joint[1] << "（index，-1=未配），通道表 " << bone << "×2";
    }

    LOG(INFO) << "SkeletonManager ctor ok: bone=" << bone << " pose=" << pose_count_
              << " pose_per_row=" << pose_per_row_ << " capacity~" << capacity_
              << " slices=" << slice_count << "（未完整，待逐片 FillPoseSlice）";
}

// 一次性构造（安全检查附件，新代码勿调）：见 skeleton_manager.h 说明。
SkeletonManager::SkeletonManager(
    const SkeletonType& type, std::vector<SkeletonPose> poses, TextureManager* texture_mgr,
    std::array<std::vector<int>, kNumThicknessGroup> thickness_scaling_config,
    std::array<std::string, kNumPartialRotation> partial_rotation_config)
    : SkeletonManager(type, static_cast<int>(poses.size()), texture_mgr,
                      std::move(thickness_scaling_config),
                      std::move(partial_rotation_config)) {
    const int slices = static_cast<int>(slice_filled_.size());
    for (int i = 0; i < slices; ++i) {
        FillPoseSlice(i, poses);
    }
}

void SkeletonManager::FillPoseSlice(int slice_index,
                                    const std::vector<SkeletonPose>& poses) {
    CHECK(texture_mgr_ != nullptr) << "FillPoseSlice: manager 未绑定 TextureManager";
    CHECK(!complete_) << "FillPoseSlice: 骨架已完整（完整之后不能再填）";
    CHECK_EQ(static_cast<int>(poses.size()), pose_count_)
        << "FillPoseSlice: poses 数量 " << poses.size() << " 应 == 构造时的 pose_count "
        << pose_count_;
    const int slice_count = static_cast<int>(slice_filled_.size());
    CHECK_GE(slice_index, 0) << "FillPoseSlice: slice_index 越界: " << slice_index;
    CHECK_LT(slice_index, slice_count)
        << "FillPoseSlice: slice_index 越界: " << slice_index << "（共 " << slice_count << " 片）";

    const SkeletonUploadSlice slice =
        SkeletonUploadSliceAt(bone_count_, pose_count_, slice_index);
    std::vector<float> band;
    BakePoseSlice(bake_derived_, poses, slice, &band);
    texture_mgr_->UploadTextureSubRect(pose_atlas_id_, 0, slice.row_begin,
                                       kPoseAtlasDim, slice.row_end - slice.row_begin,
                                       band.data());

    slice_filled_[static_cast<size_t>(slice_index)] = true;
    bool all_filled = true;
    for (bool filled : slice_filled_) {
        if (!filled) {
            all_filled = false;
            break;
        }
    }
    if (all_filled) {
        complete_ = true;
        LOG(INFO) << "SkeletonManager: 骨架完整 bone=" << bone_count_
                  << " pose=" << pose_count_ << "（" << slice_count << " 片全部填完）";
    }
}

void SkeletonManager::BuildThicknessBindTex(const std::vector<int>& bone_channel,
                                            std::vector<float>* tex) {
    CHECK(tex != nullptr);
    const int bone = bone_count_;
    // ⚠️ 布局按**行主序**写：纹理是 W×H（W=bone, H=2），texel(x,y) 在 (y*W + x)*4 处。
    //   即「(j,0) 那一行整条连续」+「(j,1) 那一行整条连续」，**不是**「同一骨的两个 texel
    //   相邻」（后者是 pose atlas 那种 flat 拼法的直觉，在这里会静默错乱：shader 取到
    //   别人的 p_j/R_bind_j → 顶点被推到离谱的位置，画面像"炸开"）。
    tex->assign(static_cast<size_t>(bone) * 2 * 4, 0.0f);
    for (int j = 0; j < bone; ++j) {
        const Mat4 bind_world =
            geom::math::Mat4InverseAffine(bake_derived_.inverse_bind[static_cast<size_t>(j)]);
        const geom::Vec3<float> p = geom::math::Mat4TranslationOf(bind_world);
        const geom::Quaternion<float> q = geom::math::Mat4ToQuaternion(bind_world);
        const size_t x = static_cast<size_t>(j);
        float* t0 = &(*tex)[x * 4];                             // 行 0：(p_j.xyz, 组号)
        t0[0] = p.x();
        t0[1] = p.y();
        t0[2] = p.z();
        t0[3] = static_cast<float>(bone_channel[x]);            // 组号（整数存 float，精确）
        float* t1 = &(*tex)[(static_cast<size_t>(bone) + x) * 4];  // 行 1：R_bind_j 四元数
        t1[0] = q.x;
        t1[1] = q.y;
        t1[2] = q.z;
        t1[3] = q.w;
    }
}

void SkeletonManager::BuildPartialRotationTex(
    const std::array<int, kNumPartialRotation>& partial_joint,
    std::vector<float>* slot_tex, std::vector<float>* chan_tex) {
    CHECK(slot_tex != nullptr);
    CHECK(chan_tex != nullptr);
    const int bone = bone_count_;

    // 各通道的 pivot = 该关节的 **bind 世界位置**（骨架空间）= inverse_bind[j] 取逆后的平移
    //   （同 thickness 的膨胀中心来源：不再另跑一次树遍历，与蒙皮同源、天然不会分叉）。
    std::array<Vec3f, kNumPartialRotation> partial_pivot = {
        Vec3f{0.0f, 0.0f, 0.0f}, Vec3f{0.0f, 0.0f, 0.0f}};
    for (int c = 0; c < kNumPartialRotation; ++c) {
        const int j = partial_joint[static_cast<size_t>(c)];
        if (j >= 0) {
            const Mat4 bw = geom::math::Mat4InverseAffine(
                bake_derived_.inverse_bind[static_cast<size_t>(j)]);
            partial_pivot[static_cast<size_t>(c)] =
                jpov::geom_bridge::ToJpov(geom::math::Mat4TranslationOf(bw));
        }
    }

    // 逐骨算槽位：{外层通道, 内层通道}（-1 = 无）。
    //   沿树自底向上（本骨 → 根）行走：先遇到的配置关节 = 内层（更靠叶，先作用），
    //   后遇到的 = 外层（更靠根，后作用）。两通道嵌套（如 腰⊃头）时两槽都有值。
    std::vector<std::array<int, 2>> slot_ch(static_cast<size_t>(bone),
                                            std::array<int, 2>{-1, -1});
    for (int b2 = 0; b2 < bone; ++b2) {
        int deep = -1;
        int shallow = -1;
        for (int x = b2; x != kSkeletonNoParent;
             x = bake_derived_.parent[static_cast<size_t>(x)]) {
            for (int c = 0; c < kNumPartialRotation; ++c) {
                if (partial_joint[static_cast<size_t>(c)] != x) {
                    continue;
                }
                if (deep < 0) {
                    deep = c;
                } else if (shallow < 0) {
                    shallow = c;
                }
            }
        }
        if (shallow >= 0) {
            slot_ch[static_cast<size_t>(b2)] = {shallow, deep};  // 槽0 = 外层，槽1 = 内层
        } else {
            slot_ch[static_cast<size_t>(b2)] = {deep, -1};       // 单通道（或 -1）
        }
    }
    // (1) 每骨通道槽纹理（bone_count × 1）：texel(b) = (ch_outer, ch_inner, 0, 0)；-1 = 无。
    slot_tex->assign(static_cast<size_t>(bone) * 4, 0.0f);
    for (int b2 = 0; b2 < bone; ++b2) {
        float* t = &(*slot_tex)[static_cast<size_t>(b2) * 4];
        t[0] = static_cast<float>(slot_ch[static_cast<size_t>(b2)][0]);  // 外层（靠根/后作用）
        t[1] = static_cast<float>(slot_ch[static_cast<size_t>(b2)][1]);  // 内层（靠叶/先作用）
    }

    // (2) 每通道常量纹理（kNumPartialRotation × 1）：texel(c) = (p_c.xyz, 骨号)；未用 = -1。
    chan_tex->assign(static_cast<size_t>(kNumPartialRotation) * 4, 0.0f);
    for (int c = 0; c < kNumPartialRotation; ++c) {
        float* t = &(*chan_tex)[static_cast<size_t>(c) * 4];
        const int j = partial_joint[static_cast<size_t>(c)];
        if (j >= 0) {
            const Vec3f& p = partial_pivot[static_cast<size_t>(c)];
            t[0] = p.x();
            t[1] = p.y();
            t[2] = p.z();
            t[3] = static_cast<float>(j);
        } else {
            t[3] = -1.0f;  // 该通道未配置
        }
    }
}

SkeletonManager::~SkeletonManager() {
    // 纹理经 TextureManager 持有：释放 = Release(id)（TextureManager 负责 glDeleteTextures）。
    if (texture_mgr_ == nullptr) {
        return;
    }
    if (pose_atlas_id_ != 0) {
        texture_mgr_->Release(pose_atlas_id_);
        pose_atlas_id_ = 0;
    }
    if (thickness_bind_id_ != 0) {
        texture_mgr_->Release(thickness_bind_id_);
        thickness_bind_id_ = 0;
    }
    if (partial_rotation_bind_id_ != 0) {
        texture_mgr_->Release(partial_rotation_bind_id_);
        partial_rotation_bind_id_ = 0;
    }
    if (partial_rotation_channel_id_ != 0) {
        texture_mgr_->Release(partial_rotation_channel_id_);
        partial_rotation_channel_id_ = 0;
    }
    handles_ = GpuHandles{};
}

}  // namespace jpov
