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
