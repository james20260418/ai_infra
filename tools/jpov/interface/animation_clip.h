// JPOV Skeleton — CPU 侧「外部动画源」容器（GL-free）
//
// 用途：承接从外部 DCC 动画文件（当前为 FBX）原样搬进来的**动画素材**，供上层做
//   debug（加载源骨架，肉眼比对命名/层级与 JPOV 自定义骨架是否一致）与后续的
//   重定向（retarget：把某段动作从源骨架映射到目标骨架）二次开发使用。
//
// 本文件只声明动画素材的容器结构，不负责读取（读取在 src/fbx_loader.*）。
// 字段刻意极简，不加无意义的槽位：只保留重建这段素材所必要的信息 ——
//   源骨架（含骨名/层级树，debug/对位凭据）+ 帧频（时序骨架）+ 原始全帧位姿。
//
// ⚠️ 与 interface/skeleton_types.h 的关系：
//   - SkeletonType / SkeletonPose 是 JPOV **自有数据模型**（pose 只驱动每骨旋转，骨架静止
//     形状由 SkeletonType.joints[].rest_offset 给定，见 skeleton_types.h）。
//   - FBXClip 是**横跨两个模型的桥**：它的 skeleton 用 mixamorig: 等外部命名+bind 静止
//     偏移填，frames 用源每帧每骨**相对 bind 的增量**旋转填（= 源 Lcl Rotation 语义，
//     见 src/fbx_loader.h）—— 原样倒进 JPOV 的 CPU 容器，
//     不重采样、不裁剪、不二次解释。后续重采样/重定向在「基于本 clip 二次开发」里做，
//     本基本函数不掺。
//   - 单位：本容器里**一切长度量都是米**（加载边界已换算，见 source_unit_meters 段）。

#ifndef JPOV_INTERFACE_ANIMATION_CLIP_H_
#define JPOV_INTERFACE_ANIMATION_CLIP_H_

#include <string>
#include <vector>

#include "tools/jpov/interface/skeleton_types.h"

namespace jpov {

// 一段外部动画素材（一段「可再用的动作」），从 FBX 之类的 DCC 导出文件整段抓取。
//
// 组成（三件，缺一无法把这段素材当作后续 debug/retarget 的输入）：
//   - skeleton  : 该素材内建的骨架。名称/层级用来做「源骨架 ↔ JPOV 骨架」对位凭据
//                 （第 1 点 debug 目的：加载出来能看见 bone 层级/名字即可，对位是否一致
//                 交给肉眼/上层）。rest_offset 取来源文件的 bind/静止局部偏移（见载入方），
//                 以让骨架能按真实骨长展开。
//   - frames_per_second : 素材定义的帧频。整段动画即在以它为步长的等间隔时间轴上铺帧
//                 （第 i 帧位于 t = i / frames_per_second）。这是二次 resample 的时序依据。
//   - frames    : 原始全帧，一帧一个 SkeletonPose。**不重采样**：直接等间隔把源文件的每个
//                 keyframe 时间点上的每骨**相对 bind 的增量**旋转取出来填满（= 源每帧
//                 Lcl Rotation 语义；identity pose ⇒ Lcl Rotation=0 的静止形态。源文件
//                 key 恰在帧网格上，故无需插值）。后续重采样基于本数组二次开发，本基本
//                 函数不再做二次加工。
//   - source_unit_meters : **仅记录**源文件长度单位的米数（1 源单位 = 多少米；Mixamo 为
//                 0.01 = 厘米）。**纯 metadata，不是消费方要用的换算系数** ——
//                 本 clip 的**长度量（skeleton.rest_offset / frames[].root_offset）已全部是米**
//                 （loader 职责，见 fbx_loader.h），消费方不需要、也不应再做任何换算。
//                 留着只为：成功日志可读、测试能证明"该资产确实是厘米源且确实被换算过"。
//
// 单位铁律（2026-09-20 定稿）：**JPOV 内不流通厘米制的数字**。凡从外部素材进来的长度量，
//   一律在**加载边界**换算成米；越界之后全链路只有米。故 `FBXClip` 出去的东西（含
//   `root_offset`）与 `LoadFbxSkeleton`、glTF 骨架、场景地面**同尺度**，可直接混用。
struct FBXClip {
    SkeletonType skeleton;          // 源骨架（骨名 + parent 树 + bind 静止偏移）—— 米。
    double frames_per_second = 0.0; // 源帧频（fps）；>0 才视为有效 clip。
    float source_unit_meters = 1.0f;  // 源文件单位（metadata，见上；不参与消费方计算）。
    std::vector<SkeletonPose> frames;  // 原始全帧位姿，长度 = 这一段动画的帧数。
};

// 读取 .fbx → FBXClip（CPU，GL-free；不碰 GL，不要求 Init()）。
//
// 与 `LoadGltfSkeleton` 同为“外部资产 → JPOV CPU 容器”的**公共加载入口**：
// 发布包（dist）里的消费者靠这两个函数拿骨架/动画，不需要 src/ 的内部头。
//
// 语义（与 src/fbx_loader.h 同源，不在这里重解释）：
//   - 长度量在加载边界换算成**米**（Mixamo 厘米源 ×0.01）；出去之后全链路只有米。
//   - 帧内每骨旋转 = 相对 bind 的**增量**（FBX Lcl Rotation 语义），不重采样、不插值。
//   - 失败返回 false（可用 LOG 看到原因），*out 不被修改。
//
// Pre-condition: out != nullptr。
// 典型用法：LoadFbxAnimation → SampleClipPose（animation_sampler.h）→
//           BodyRetargetPose（skeleton_retarget.h）→ JPOV::RegisterSkeleton。
bool LoadFbxAnimation(const std::string& path, FBXClip* out);

}  // namespace jpov

#endif  // JPOV_INTERFACE_ANIMATION_CLIP_H_
