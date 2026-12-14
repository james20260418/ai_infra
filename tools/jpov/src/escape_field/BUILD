load("@rules_cc//cc:defs.bzl", "cc_library")

# 掩码逃逸场 L1 的 CPU 参考实现（GL-free）：算法只有这一份"文字形式"，
# 也是 GPU 单测（test/escape_field）的 oracle。不进 dist、不暴露给应用层。
cc_library(
    name = "mask_escape_field_l1_cpu",
    srcs = ["mask_escape_field_l1_cpu.cc"],
    hdrs = ["mask_escape_field_l1_cpu.h"],
    visibility = ["//tools/jpov:__subpackages__"],
    deps = [
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# 消费侧换算（GLSL 片段，header-only）：场值（曼哈顿距离）→ 沿方向 u 的安全步长。
# 单独成 target：接了线之后会有多个 FS 拼它，但都不该链接整份 GPU 实现。
cc_library(
    name = "escape_field_glsl",
    hdrs = ["escape_field_glsl.h"],
    visibility = ["//tools/jpov:__subpackages__"],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# 逃逸场的 GPU 实现（12 趟全屏，纹理进纹理出）。本 PR 内只有单测引用，渲染链路尚未接线。
cc_library(
    name = "mask_escape_field_l1",
    srcs = ["mask_escape_field_l1.cc"],
    hdrs = ["mask_escape_field_l1.h"],
    visibility = ["//tools/jpov:__subpackages__"],
    deps = [
        ":escape_field_glsl",
        "//tools/jpov/src:shader_manager",
        "//tools/jpov/src/fog:fog_shader",
        "@glog_static//:glog",
    ] + select({
        "@platforms//os:windows": [
            "//third_party/gl_loader-mingw:gl_loader",
        ],
        "//conditions:default": [],
    }),
    copts = ["-std=c++20"],
    linkstatic = 1,
)
