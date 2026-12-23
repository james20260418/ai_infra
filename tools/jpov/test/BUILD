load("@rules_cc//cc:defs.bzl", "cc_test")

cc_library(
    name = "test_utils",
    hdrs = ["test_utils.h"],
    visibility = ["//tools/jpov:__subpackages__"],
    deps = [
        "//tools/common:utils",
        "@glog_static//:glog",
    ],
)

# 光照 gold image 比对工具：自动平铺 ROI + 块内平均颜色对比，输出最大 RGB 通道差。
# header-only，无自定义实现，仅依赖 stb_image（调用方需已 link）与 glog。
cc_library(
    name = "compare_light",
    hdrs = ["compare_light.h"],
    visibility = ["//tools/jpov:__subpackages__"],
    deps = [
        "//third_party/stb:stb_image",
        "@glog_static//:glog",
    ],
)

# ============================================================================
# OBJ 加载器单元测试 — 纯 CPU 解析（不渲染）
# ============================================================================
cc_test(
    name = "jpov_obj_loader_test",
    srcs = ["jpov_obj_loader_test.cc"],
    data = [
        "//tools/jpov/assets/models:primitives/beetle.obj",
        "//tools/jpov/assets/models:primitives/cube_hand.obj",
        "//tools/jpov/assets/models:primitives/suzanne.obj",
    ],
    deps = [
        "//tools/jpov/interface:mesh",
        "//tools/jpov/src:obj_loader",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

# 子渲染器隔离性守卫 —— program 名空间去重（纯 CPU / 不碰 GL）。
# 对应 docs/jpov_renderer_isolation.md §2.2：各子渲染器各自的 program 注册名
# 必须全局唯一，否则 ShaderManager 按 name 幂等缓存会静默串用。
cc_test(
    name = "renderer_isolation_test",
    srcs = ["renderer_isolation_test.cc"],
    deps = [
        "//tools/jpov/src:shader_manager",
        "@glog_static//:glog",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# 部位粗细（thickness scale）配置校验单测 —— 纯 CPU / 不依赖资产、不需要 GL 上下文。
# 对应设计 docs/jpov_crowd_body_shape_face_design.md §3：关节 index 分组的合法性 + 实例系数默认值。
# 需要 -lGL：依赖 skeleton 库（其 GL 符号在“非法配置”用例里根本不会被调到 —— 校验排在
# 所有 GL 调用之前）。
cc_test(
    name = "jpov_thickness_config_test",
    srcs = ["jpov_thickness_config_test.cc"],
    deps = [
        "//tools/jpov/interface:geom",

        "//tools/jpov/interface:skeleton_types",
        "//tools/jpov/src/skeleton:skeleton",
        "@glog_static//:glog",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    linkopts = ["-lGL"],
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# 部位额外旋转（partial rotation）配置校验单测 —— 纯 CPU / 不依赖资产、不需要 GL 上下文。
# 对应设计 interface/skeleton_types.h「部位额外旋转」+ docs/jpov_partial_rotation_design.md：
# 两个关节名的合法性（查不到 / 重复 / 两通道同指一骨）+ 实例默认四元数。
# 同 thickness：需 -lGL（依赖 skeleton 库；死亡用例的校验排在所有 GL 调用之前）。
cc_test(
    name = "jpov_partial_rotation_config_test",
    srcs = ["jpov_partial_rotation_config_test.cc"],
    deps = [
        "//tools/jpov/interface:geom",

        "//tools/jpov/interface:skeleton_types",
        "//tools/jpov/src/skeleton:skeleton",
        "@glog_static//:glog",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    linkopts = ["-lGL"],
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# glTF loader smoke test (CPU-only parse check)
cc_test(
    name = "jpov_gltf_loader_test",
    srcs = ["jpov_gltf_loader_test.cc"],
    data = ["//tools/jpov/assets/models:pliers_gltf_data"],
    deps = [
        "//tools/jpov/src:gltf_loader",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# glTF loader — 内嵌 bufferView 贴图 GLB 加载验证（CPU-only）
# 确保单文件 GLB（贴图内嵌、无外部 uri）能正确导出贴图并填入 *_tex。
cc_test(
    name = "jpov_gltf_embedded_loader_test",
    srcs = ["jpov_gltf_embedded_loader_test.cc"],
    data = ["//tools/jpov/assets/models:catapult_glb_data"],
    deps = [
        "//tools/jpov/src:gltf_loader",
        "//third_party/stb:stb_image",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# FBX (Mixamo 动画) 骨骼动画源 → FBXClip 加载验证（CPU-only, 真实 dance.fbx 资材自洽性）
cc_test(
    name = "jpov_fbx_loader_test",
    srcs = ["jpov_fbx_loader_test.cc"],
    data = ["//tools/jpov/assets/models:hip_hop_dance_fbx_data"],
    deps = [
        "//tools/jpov/interface:geom",

        "//tools/jpov/src:fbx_loader",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# JPOV FBX 动画采样（SampleClipPose）真实资产自洽 + 权威交叉验证（纯 CPU，不碰 GL）
#
# 覆盖 FBX 观察器的取帧链路：LoadFbxSkeleton（米制骨架）+ LoadFbxAnimation（帧频/全帧）
# 两入口的一致性、帧精确采样、全时间轴合法性、动作非静止、循环归一，
# 并与 ufbx 自己的求值（ufbx_evaluate_scene）逐骨交叉验证。
cc_test(
    name = "jpov_animation_sampler_test",
    srcs = ["jpov_animation_sampler_test.cc"],
    data = ["//tools/jpov/assets/models:hip_hop_dance_fbx_data"],
    deps = [
        "//tools/jpov/interface:geom",

        "//tools/jpov/interface:animation_sampler",
        "//tools/jpov/interface:skeleton_types",
        "//tools/jpov/src:fbx_loader",
        "//third_party/ufbx-static:ufbx",
        "//geom/common:quaternion",
        "//geom/math:mat4",
        "//tools/jpov/test:test_utils",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# glTF loader — 骨骼（JOINTS_0/WEIGHTS_0 顶点侧 + LoadGltfSkeleton 关节树/逆绑定）验证（CPU-only）
# 真实资材 mixamo_male.glb（Tripo Auto Rig spec=mixamo, 23 关节带蒙皮）。
cc_test(
    name = "jpov_gltf_skeleton_loader_test",
    srcs = ["jpov_gltf_skeleton_loader_test.cc"],
    data = ["//tools/jpov/assets/models:mixamo_male_glb_data"],
    deps = [
        "//tools/jpov/src:gltf_loader",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# glTF saver — 写出的 .glb 能被生产 loader 读回（无骨 / 多 primitive / 带骨）闭环（CPU-only）
cc_test(
    name = "jpov_gltf_saver_test",
    srcs = ["jpov_gltf_saver_test.cc"],
    data = [
        "//tools/jpov/assets/models:mixamo_male_glb_data",
        "//tools/jpov/assets/models:lantern_glb_data",
    ],
    deps = [
        "//tools/jpov/interface:geom",

        "//tools/common:utils",
        "//tools/jpov/interface:mesh",
        "//tools/jpov/interface:mesh_transform",
        "//tools/jpov/interface:skeleton_types",
        "//tools/jpov/src:gltf_loader",
        "//tools/jpov/src:gltf_saver",
        "@glog_static//:glog",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# glTF 长度单位消费（2026-10-22）：源单位 → 米；node.matrix 必须被消费；saver 自述米。
cc_test(
    name = "gltf_unit_test",
    srcs = ["gltf_unit_test.cc"],
    data = [
        "//tools/jpov/assets/models:clothing_data",
    ],
    deps = [
        "//tools/jpov/src:gltf_loader",
        "//tools/jpov/src:gltf_saver",
        "//tools/jpov/interface:mesh",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# CloudServer CPU 调度器单测（M1，无 GL 上下文）：W/U 公式、boot / key 步数契约、
# 带区间无缺口/无重叠、BuildProgress 与 Output 同步、Reset。
# 需要 -lGL：cloud_server 库引用 TextureManager 的符号（测试不调用任何 GL 路径）。
cc_test(
    name = "cloud_scheduler_test",
    srcs = ["cloud_scheduler_test.cc"],
    deps = [
        "//tools/jpov/src:cloud_server",
        "@glog_static//:glog",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    linkopts = ["-lGL"],
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)
