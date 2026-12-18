load("@rules_cc//cc:defs.bzl", "cc_library")

# SSR V3（纯 DDA 工程加速，全分辨率）的 GLSL：w-prep（R16F）/ trace / glossy。
cc_library(
    name = "ssr_v3_shader",
    hdrs = ["ssr_v3_shader.h"],
    visibility = ["//visibility:public"],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# SsrV3Renderer — 全分辨率、每像素一条射线的纯 DDA 屏幕空间反射。
# 工程加速 = w 用 R16F 量化（无开关）+ 判据 fetch 重排 / 算术外提。
# 复用 V1 的 SsrSlabBack（同面并集）与 SsrFilter（遮丑 + mip 链）。
cc_library(
    name = "ssr_v3_renderer",
    srcs = ["ssr_v3_renderer.cc"],
    hdrs = ["ssr_v3_renderer.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":ssr_v3_shader",
        "//tools/jpov/src:shader_manager",
        "//tools/jpov/src/ssr:ssr_chain",
        "//tools/jpov/src/ssr:ssr_filter",
        "//tools/jpov/src/ssr:ssr_math",
        "//tools/jpov/src/ssr:ssr_shader",
        "//tools/jpov/src/ssr:ssr_slab_back",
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
