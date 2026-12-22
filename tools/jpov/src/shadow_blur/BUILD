load("@rules_cc//cc:defs.bzl", "cc_library")

# ShadowBlurRenderer — CSM 遮蔽标量的屏幕空间同面双边模糊（遮 NEAREST+PCF 脏边）。
cc_library(
    name = "shadow_blur_renderer",
    srcs = ["shadow_blur_renderer.cc"],
    hdrs = [
        "shadow_blur_renderer.h",
        "shadow_blur_shader.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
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
