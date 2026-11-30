load("@rules_cc//cc:defs.bzl", "cc_library")

# OutlierLutRenderer — 离群点（坏点）修复后处理 pass（与 SmaaRenderer 平级）。
# 装置自包含：一趟 shader + 一张 512 项 R8 决策表（表由纯 CPU 代码生成，可单测）。
cc_library(
    name = "outlier_lut_renderer",
    srcs = ["outlier_lut_renderer.cc"],
    hdrs = [
        "outlier_lut_renderer.h",
        "outlier_lut_shader.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        ":outlier_lut_table",
        "//tools/jpov/src:shader_manager",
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

# 512 项决策表（策略的唯一出处）。**GL-free**：不依赖 GL/glog，可在普通单测里
# 逐项钉值（见 test/postprocess/outlier_lut_table_test.cc）。
cc_library(
    name = "outlier_lut_table",
    srcs = ["outlier_lut_table.cc"],
    hdrs = ["outlier_lut_table.h"],
    visibility = ["//visibility:public"],
    copts = ["-std=c++20"],
    linkstatic = 1,
)
