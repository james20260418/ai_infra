# tools/jpov/test/skydome — 云布局的纯 CPU 不变量测试（GL-free）
load("@rules_cc//cc:defs.bzl", "cc_test")

cc_test(
    name = "cloud_layout_test",
    srcs = ["cloud_layout_test.cc"],
    deps = [
        "//tools/jpov/src:cloud_layout",
        "//tools/jpov/interface:render_command",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)
