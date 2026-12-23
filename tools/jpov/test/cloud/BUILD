load("@rules_cc//cc:defs.bzl", "cc_test")

# CloudServer M2 构造期 GPU 测试（headless GL / llvmpipe）：噪声上传 + LUT 烘焙。
# 跑法：xvfb-run -a bazel test //tools/jpov/test/cloud:cloud_server_m2_test \
#         --test_strategy=standalone --test_env=DISPLAY --test_env=XAUTHORITY
cc_test(
    name = "cloud_server_m2_test",
    srcs = ["cloud_server_m2_test.cc"],
    deps = [
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/src:cloud_server",
        "//tools/jpov/src:shader_manager",
        "//tools/jpov/src:texture_manager",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    linkopts = ["-lGL"],
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)
