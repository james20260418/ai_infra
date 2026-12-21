load("@rules_cc//cc:defs.bzl", "cc_library")

# AoRenderer — 屏幕空间环境遮蔽（固定 GTAO 高精度 + 同面双边降噪）后处理 pass。
# GTAO（可半分辨率）+ 同面升采样 + 同面双边模糊 + 合成，自包含在本目录。
cc_library(
    name = "ao_renderer",
    srcs = ["ao_renderer.cc"],
    hdrs = [
        "ao_renderer.h",
        "ao_shader.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/src:depth_error",
        "//tools/jpov/src:shader_manager",
        "//tools/jpov/interface:render_command",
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
