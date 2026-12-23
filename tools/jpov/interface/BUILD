load("@rules_cc//cc:defs.bzl", "cc_library", "cc_test")

# ---------------------------------------------------------------------------
# 对外基础设施（所有公开头的最小公共依赖）
#
# log  —— 公共日志/断言宏（JPOV_*）。glog 只出现在 log.cc 里，是 JPOV 的实现细节：
#         用户的 TU 不会展开 glog 宏，链接命令也不会出现 -lglog。
# geom —— 对外几何类型（jpov::Vec / Quaternion / Mat4 / PiecewiseLinearFunction）。
#         脱胎于仓库 geom/，但只保留接口需要的一小块，并去掉了 protobuf 与 glog。
# ---------------------------------------------------------------------------
cc_library(
    name = "log",
    srcs = ["log.cc"],
    hdrs = ["log.h"],
    visibility = ["//visibility:public"],
    deps = [
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

cc_library(
    name = "geom",
    hdrs = ["geom.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":log",
    ],
    copts = ["-std=c++20"],
)

cc_library(
    name = "texture_options",
    hdrs = ["texture_options.h"],
    visibility = ["//visibility:public"],
)

# JPOVAudio —— 播放/混音/通道级控制（M0：接口头，设计见 docs/jpov_audio_design.md）。
# 只用 geom 的 Vec3f；miniaudio 是实现细节，不进这个头。
cc_library(
    name = "audio",
    hdrs = ["audio.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",
    ],
    copts = ["-std=c++20"],
)

# CPUTexture — CPU 侧 RGBA8 纹理（解码/创建/切片/保存 PNG；纯 CPU、GL-free）。
# 切片方式（512 KiB 行带）的唯一真值在这里，TextureManager 的 FillSubTexture 复用。
cc_test(
    name = "cpu_texture_test",
    srcs = ["cpu_texture_test.cc"],
    deps = [
        ":cpu_texture",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

cc_library(
    name = "upload_unit",
    hdrs = ["upload_unit.h"],
    visibility = ["//visibility:public"],
)

cc_library(
    name = "cpu_texture",
    srcs = ["cpu_texture.cc"],
    hdrs = ["cpu_texture.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":log",
        ":upload_unit",
        "//third_party/stb:stb_image",
        "//third_party/stb:stb_image_write",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# IdAllocator — 可复用/避回绕的 uint32 句柄分配器（freelist / LIFO + live 集）。
# 作为【新增】skeleton renderer 侧 id 管理；将来修 MeshManager/TextureManager 的裸递增回绕
# bug 时同款（见 id_allocator.h 文件头）。
# WaterConfig — 海面「人类可读」配置（艺术层：风/涌/介质）+ BuildWater() 展开成谱。
# 纯 CPU、GL-free、只在配置变化时算一次（见 docs/ocean_api_design.md §8）。
cc_library(
    name = "water_config",
    hdrs = ["water_config.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":render_command",
        ":log",
    ],
    copts = ["-std=c++20"],
)

# CloudServer — 用户可见的 C2 云海切片服务（Config / Input / Progress + CloudServer 类声明）。
cc_library(
    name = "cloud_server",
    hdrs = ["cloud_server.h"],
    visibility = ["//visibility:public"],
    deps = [":geom"],
    copts = ["-std=c++20"],
)

cc_library(
    name = "id_allocator",
    srcs = ["id_allocator.cc"],
    hdrs = ["id_allocator.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":log",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

cc_test(
    name = "id_allocator_test",
    srcs = ["id_allocator_test.cc"],
    deps = [
        ":id_allocator",
        ":log",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
)

# InputSnapshot — 帧级输入抽象
cc_library(
    name = "input_snapshot",
    hdrs = ["input_snapshot.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":log",
    ],
)

# FrameTime — 一帧的时间快照（授时）+ FrameClock（单调时钟推进）。
# 纯 CPU、GL-free、可单测；JPOV 是宿主，时间由宿主给。
cc_library(
    name = "frame_time",
    srcs = ["frame_time.cc"],
    hdrs = ["frame_time.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":log",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

cc_test(
    name = "frame_time_test",
    srcs = ["frame_time_test.cc"],
    deps = [
        ":frame_time",
        ":log",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
)

# PBRMaterial — 叶子材质类型（被 render_command / gltf_object 共用）
cc_library(
    name = "pbr_material",
    hdrs = ["pbr_material.h"],
    visibility = ["//visibility:public"],
    deps = [],
)

# ParticleTypes — 广告牌粒子接口层类型（GL-free，render_command 与 src/particles 共用）
cc_library(
    name = "particle_types",
    hdrs = ["particle_types.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",

        ":pbr_material",
    ],
    copts = ["-std=c++20"],
)

# StripTypes — 半透明条带接口层类型（GL-free：Strip16 / TranslucentStripBatch）
cc_library(
    name = "strip_types",
    hdrs = ["strip_types.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",

        ":pbr_material",
    ],
    copts = ["-std=c++20"],
)

# CSM V2 — 配置与消费端快照（header-only、GL-free）。
cc_library(
    name = "csm_v2",
    hdrs = ["csm_v2.h"],
    visibility = ["//visibility:public"],
    copts = ["-std=c++20"],
)

# RenderCommand — 帧级渲染指令输出
cc_library(
    name = "render_command",
    srcs = ["render_command.cc"],
    hdrs = [
        "flipbook.h",
        "render_command.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",

        ":camera",
        ":gltf_object",
        ":pbr_material",
        ":particle_types",
        ":skeleton_types",
        ":strip_types",
        ":csm_v2",
        ":log",
    ],
)

# SkyCommand 平行光推导单测（纯 CPU）：月亮直射光的颜色/强度 + 太阳强度零回归锚点。
cc_test(
    name = "sky_lighting_test",
    srcs = ["sky_lighting_test.cc"],
    deps = [
        ":render_command",
        ":log",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# 三色环境光 → 体积消费者的纯色等效（AmbientLight::IsotropicColor()）单测：
# 权重 1:2:1 的推导（球面平均）+ 独立数值积分对照 + 对称性 + 不乘 intensity。
cc_test(
    name = "ambient_light_test",
    srcs = ["ambient_light_test.cc"],
    deps = [
        ":render_command",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# SkeletonTypes — 骨架蒙皮 CPU 侧数据定义（SkeletonType/SkeletonPose/SkinnedInstanceState）
# 被 render_command（SkinnedMeshCommand / DrawMeshWithSkeleton 引用）与 src/skeleton（GPU 管理器）共用。
# 头里用到 geom::Quaternion（SkeletonPose.joint_rotation）、geom::math::Mat4（ComputeInverseBind）
# 与 Vec，故须公开依赖 quaternion / vec / mat4。
cc_library(
    name = "skeleton_types",
    hdrs = ["skeleton_types.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",

        # BaseTint（逐实例调色板）定义在 pbr_material.h。
        ":pbr_material",
        ":log",
        # pose atlas 切片单元（kGpuUploadSliceBytes）。
        ":upload_unit",
    ],
    copts = ["-std=c++20"],
)

# pose atlas 上传切片公式纯 CPU 单测（GL-free）。
cc_test(
    name = "skeleton_upload_slice_test",
    srcs = ["skeleton_upload_slice_test.cc"],
    deps = [
        ":skeleton_types",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# SkeletonMotionLag — 动作延迟（LAG 副运动）CPU 工具（GL-free, header-only）：
# SkeletonPoseLerp + 一阶 / 二阶延迟追踪 class（root_offset 一并滞后）。暴露给 JPOV 用户；
# 供布料 LAG（pose_lag）的逐帧演进（见 docs/jpov_instance_attr_lag_design.md）。
cc_library(
    name = "skeleton_motion_lag",
    hdrs = ["skeleton_motion_lag.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",

        ":skeleton_types",
        ":log",
    ],
    copts = ["-std=c++20"],
)

# 动作延迟工具纯 CPU 单测（插值 / 一阶 / 二阶；无 GL）。
cc_test(
    name = "skeleton_motion_lag_test",
    srcs = ["skeleton_motion_lag_test.cc"],
    deps = [
        "//tools/jpov/interface:geom",

        ":skeleton_motion_lag",
        ":skeleton_types",
        ":log",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
)

# Mixamo23Skeleton — Mixamo 官方 23 骨骨架工厂（程序化生成，无资产）。
# 数据从官方 FBX 实测反推（见 header 头注）。纯 CPU/GL-free。
cc_library(
    name = "mixamo23_skeleton",
    hdrs = ["mixamo23_skeleton.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",

        ":skeleton_types",
        ":log",
    ],
    copts = ["-std=c++20"],
)

cc_test(
    name = "mixamo23_skeleton_test",
    srcs = ["mixamo23_skeleton_test.cc"],
    deps = [
        "//tools/jpov/interface:geom",

        ":mixamo23_skeleton",
        ":skeleton_types",
        ":log",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
)

# SkeletonRetarget — 骨架动作重定向（Q 桥接量）：源 pose → 目标 pose（CPU、GL-free）
# 从两个 SkeletonType 建 Q（骨名对齐 + Q 表），再逐帧把源 pose 搬到目标骨架。
# 见 docs/jpov_retarget_design.md §1.2 / §6 / §7-M4。
cc_library(
    name = "skeleton_retarget",
    hdrs = ["skeleton_retarget.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",

        ":skeleton_types",
        ":log",
    ],
    copts = ["-std=c++20"],
)

cc_test(
    name = "skeleton_retarget_test",
    srcs = ["skeleton_retarget_test.cc"],
    deps = [
        ":mixamo23_skeleton",
        ":skeleton_retarget",
        ":skeleton_types",
        ":log",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
)

# SkeletonMesh — 骨架可视化（火柴人 mesh）CPU 几何生成（GL-free）
# 由 SkeletonType + Pose 造出可直接 RegisterMesh 的带骨杆 mesh（见 docs/jpov_retarget_design.md §4）。
cc_library(
    name = "skeleton_mesh",
    hdrs = ["skeleton_mesh.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",

        ":mesh",
        ":skeleton_types",
        ":log",
    ],
    copts = ["-std=c++20"],
)

# SkeletonMannequin — 与 Mixamo23 同源的蓝人模特网格（胶囊 + 球，刚性权重）。
# 用途：动捕/重定向验收时替代 bone rods（表达力），纯 CPU / GL-free。
cc_library(
    name = "skeleton_mannequin",
    hdrs = ["skeleton_mannequin.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",

        ":mesh",
        ":skeleton_types",
        ":log",
    ],
    copts = ["-std=c++20"],
)

cc_test(
    name = "skeleton_mannequin_test",
    srcs = ["skeleton_mannequin_test.cc"],
    deps = [
        ":mixamo23_skeleton",
        ":skeleton_mannequin",
        ":log",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# AxisFrame — 坐标架小插件（0.02m 见方 × 1m 的三根实体盒 + X/Y/Z 3D 标签）。
# 纯命令装配（MakeBox 几何 + 三色材质 + DrawText3D），零 GL、无编辑器状态：
# 任何工具都能用一份 mesh 摆出世界坐标架，不绑在某个 demo 上。
cc_library(
    name = "axis_frame",
    hdrs = ["axis_frame.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":mesh",
        ":pbr_material",
        ":render_command",
        ":log",
    ],
    copts = ["-std=c++20"],
)

cc_test(
    name = "axis_frame_test",
    srcs = ["axis_frame_test.cc"],
    deps = [
        ":axis_frame",
        ":mesh",
        ":pbr_material",
        ":render_command",
        ":log",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# AxisGizmo — 世界坐标轴辅助几何（1m X/Y/Z 三色条带，宽 5cm，alpha 0.2）。
# 纯几何构造（3D 条带顶点，零 GL、零编辑器状态），与 skeleton_mesh 同层：
# 任何工具想做"画个坐标架"都能复用，不绑在某个 demo 上。
#
# ⚠️ 用 **3D 条带（DrawStrip3D）** 而非 Object3D 网格：条带的 FS 是
#    `FragColor = uColor`，alpha 天然生效 —— 这是刻意选择，为的是
#    **完全不动 Object3D 的着色通路**（Danis 定调 2026-09-14：减少影响面）。
# 依赖 render_command 是为了用 Strip3DCommand 的顶点类型（Vec3f）。
cc_library(
    name = "axis_gizmo",
    hdrs = ["axis_gizmo.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":pbr_material",
        ":render_command",
        ":log",
    ],
    copts = ["-std=c++20"],
)

cc_test(
    name = "axis_gizmo_test",
    srcs = ["axis_gizmo_test.cc"],
    deps = [
        ":axis_gizmo",
        ":pbr_material",
        ":render_command",
        ":log",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

cc_test(
    name = "skeleton_mesh_test",
    srcs = ["skeleton_mesh_test.cc"],
    # 真实资产回归：mixamo_male.glb（顶层 Root 是 4.5mm 导出残差 → 讨要"根杆收窄"）。
    data = [
        "//tools/jpov/assets/models:hip_hop_dance_fbx_data",
        "//tools/jpov/assets/models:mixamo_male_glb_data",
    ],
    deps = [
        "//tools/jpov/interface:geom",
        "//tools/jpov/interface:mesh",

        ":mixamo23_skeleton",
        ":skeleton_mesh",
        ":skeleton_types",
        "//tools/jpov/src:fbx_loader",
        "//tools/jpov/src:gltf_loader",
        "//tools/jpov/test:test_utils",
        ":log",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
)

# MeshTransform — 把绘制时的放置参数 (center/up/front/scale) 烘进 CPU 资产（MeshData /
# SkeletonType）。GL-free 纯函数层；模型编辑器保存 glb 时用它把"摆好的姿态"固化进几何与骨架
# （含"顶点烘 U ⟺ 骨架共轭 U"的一致性，见 mesh_transform.h 文件头）。
cc_library(
    name = "mesh_transform",
    hdrs = ["mesh_transform.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",

        ":mesh",
        ":skeleton_types",
        ":log",
    ],
    copts = ["-std=c++20"],
)

cc_test(
    name = "mesh_transform_test",
    srcs = ["mesh_transform_test.cc"],
    deps = [
        "//tools/jpov/interface:geom",

        ":mesh",
        ":mesh_transform",
        ":skeleton_types",
        ":log",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
)

# AnimationClip — CPU 侧外部动画素材容器（FBXClip：源骨架 + 帧频 + 原始全帧）
# 承载 src/fbx_loader 的产出；供上层 debug/retarget/resample 二次开发用，不碰 GPU。
# （src/skeleton 的 GPU pose atlas 使用另见 src/skeleton。）
cc_library(
    name = "animation_clip",
    hdrs = ["animation_clip.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":skeleton_types",
    ],
    copts = ["-std=c++20"],
)

# AnimationSampler — 动画素材的【时间采样】（某时刻 → 一个 SkeletonPose）
# FBXClip 的取帧原语：帧网格归属 + 逐骨球面插值 + 循环回绕。供 FBX 观察器逐帧取姿、
# 后续 retarget 按时间取源姿态同款（纯 CPU / GL-free，见 animation_sampler.h 头注）。
cc_library(
    name = "animation_sampler",
    hdrs = ["animation_sampler.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",

        ":animation_clip",
        ":skeleton_types",
        ":log",
    ],
    copts = ["-std=c++20"],
)

cc_test(
    name = "animation_sampler_test",
    srcs = ["animation_sampler_test.cc"],
    deps = [
        "//tools/jpov/interface:geom",

        ":animation_sampler",
        ":log",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
)

# Camera — 透视相机配置
cc_library(
    name = "camera",
    hdrs = ["camera.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",

    ],
)

# FrameTiming — per-pass CPU/GPU 耗时快照（GL-free，纯数据 + 枚举 + 名字表）。
cc_library(
    name = "frame_timing",
    hdrs = ["frame_timing.h"],
    visibility = ["//visibility:public"],
)

# GpuInfo — 当前渲染所用硬件/驱动的只读快照（纯数据，不 include 任何 GL 头）。
# GL 侧的采样在 //tools/jpov/src:gpu_info_query。
cc_library(
    name = "gpu_info",
    srcs = ["gpu_info.cc"],
    hdrs = ["gpu_info.h"],
    visibility = ["//visibility:public"],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# WindowedStat — 「每 N 秒定格一次」的稳定读数（帧率 / 耗时 / 事件率，纯 CPU）。
cc_library(
    name = "windowed_stat",
    srcs = ["windowed_stat.cc"],
    hdrs = ["windowed_stat.h"],
    visibility = ["//visibility:public"],
    deps = [":log"],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

cc_test(
    name = "windowed_stat_test",
    srcs = ["windowed_stat_test.cc"],
    deps = [
        ":windowed_stat",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
)

cc_test(
    name = "gpu_info_test",
    srcs = ["gpu_info_test.cc"],
    deps = [
        ":gpu_info",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
)

# RenderPreference — 「想要硬件 / 软件光栅」的偏好声明 + 判定（纯 CPU，无 GL）。
# 判定表是 JPOV::Init() 告警行为的唯一依据，见 render_preference.h 顶部注释。
cc_library(
    name = "render_preference",
    srcs = ["render_preference.cc"],
    hdrs = ["render_preference.h"],
    visibility = ["//visibility:public"],
    deps = [":gpu_info"],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

cc_test(
    name = "render_preference_test",
    srcs = ["render_preference_test.cc"],
    deps = [
        ":render_preference",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
)

# DebugInfo — 引擎级 debug 状态快照（~ 键 HUD 的内容）+ DebugString()。
cc_library(
    name = "debug_info",
    srcs = ["debug_info.cc"],
    hdrs = ["debug_info.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":camera",
        ":frame_timing",
        ":gpu_info",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# Text3DUtil — 3D 文本的像素/米 换算（纯函数，GL-free，可单测）
# 见 text3d_util.h：PixelsPerMeterAt(anchor, camera, fbo_h)。
cc_library(
    name = "text3d_util",
    hdrs = ["text3d_util.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":camera",
        ":log",
    ],
    copts = ["-std=c++20"],
)

# WindowInfo — 帧级窗口信息
cc_library(
    name = "window_info",
    hdrs = ["window_info.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":log",
    ],
)

# MeshData — CPU 侧网格数据定义（顶点属性位掩码 + 逐属性数组 + 校验）
cc_test(
    name = "mesh_upload_slice_test",
    srcs = ["mesh_upload_slice_test.cc"],
    deps = [
        ":mesh",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

cc_library(
    name = "mesh",
    hdrs = ["mesh.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":upload_unit",
        "//tools/jpov/interface:geom",

        # kNumBaseTintColors（tint 索引空间）单一定义在 pbr_material.h。
        ":pbr_material",
        ":log",
    ],
    copts = ["-std=c++20"],
)

# GPUMesh — CPU MeshData 上传到 GPU 后的句柄（VAO + 分离 VBO + EBO）
cc_library(
    name = "gpumesh",
    hdrs = ["gpumesh.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":mesh",
    ],
    copts = ["-std=c++20"],
)

# jpov_interface — 聚合所有接口（方便用户一次性引用）
cc_library(
    name = "ui",
    srcs = ["ui.cc"],
    hdrs = ["ui.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",

        ":input_snapshot",
        ":pbr_material",
        ":render_command",
        ":log",
    ],
    copts = ["-std=c++20"],
)

# base tint 调色板 UI（两个通道 RGB + 开关）：model viewer 与 clothing tool 共用。
cc_library(
    name = "tint_ui",
    hdrs = ["tint_ui.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":pbr_material",
        ":ui",
        ":log",
    ],
    copts = ["-std=c++20"],
)

cc_library(
    name = "gltf_object",
    hdrs = ["gltf_object.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":pbr_material",
        # LoadGltfSkeleton 的公开声明返回 SkeletonType（2026-12-08 补齐）。
        ":skeleton_types",
    ],
)

cc_library(
    name = "jpov_interface",
    hdrs = [
        "camera.h",
        "input_snapshot.h",
        "render_command.h",
        "mesh.h",
        "gpumesh.h",
        "window_info.h",
        "gltf_object.h",
        "pbr_material.h",
        "ui.h",
        "skeleton_types.h",
        "animation_clip.h",
        "animation_sampler.h",
        "text3d_util.h",
        "cloud_server.h",
        "audio.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",
        "//tools/jpov/interface:log",
        "//tools/jpov/interface:particle_types",
        "//tools/jpov/interface:strip_types",

        ":camera",
        ":gltf_object",
        ":gpumesh",
        ":input_snapshot",
        ":mesh",
        ":pbr_material",
        ":render_command",
        ":window_info",
        ":ui",
        ":skeleton_types",
        ":animation_clip",
        ":animation_sampler",
        ":text3d_util",
        ":cloud_server",
        ":audio",
    ],
)

