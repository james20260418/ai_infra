load("@rules_cc//cc:defs.bzl", "cc_library")

# CSM V2 — 独立阴影实现（新布局/新参数/新采样 chunk，不依赖旧 CSM）。
# 见 csm_v2.h 顶部说明。
cc_library(
    name = "csm_v2",
    srcs = ["csm_v2.cc"],
    hdrs = [
        "csm_v2.h",
        "csm_v2_shadow_glsl.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:camera",
        "//tools/jpov/interface:csm_v2",
        "//tools/jpov/interface:render_command",
        "//tools/jpov/src:shader_manager",
        "//tools/jpov/src:texture_units",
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
