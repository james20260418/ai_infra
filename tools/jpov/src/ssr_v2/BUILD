load("@rules_cc//cc:defs.bzl", "cc_library")

# SSR V2（Hi-Z 加速，Phase 1 + Phase 2）的 GLSL：seed / 2×2 聚合 / trace+resolve。
cc_library(
    name = "ssr_v2_shader",
    hdrs = ["ssr_v2_shader.h"],
    visibility = ["//visibility:public"],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# SsrV2Renderer — 全分辨率 N=1 的 Hi-Z 屏幕空间反射（与 V1 的 SsrChain 并列）。
# Phase 1：不做升降采样；Phase 2：A 的预算衰减 = 预算耗尽附近的门控 à-trous 小波（无 s_span）。
cc_library(
    name = "ssr_v2_renderer",
    srcs = ["ssr_v2_renderer.cc"],
    hdrs = ["ssr_v2_renderer.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":ssr_v2_shader",
        "//tools/jpov/src:shader_manager",
        "//tools/jpov/src/ssr:ssr_chain",
        "//tools/jpov/src/ssr:ssr_downsample",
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
