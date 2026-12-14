load("@rules_cc//cc:defs.bzl", "cc_library", "cc_test")

# 掩码逃逸场 L1 的 CPU 侧单测（GL-free，不需要 GL context）：
# 被测实现 vs 三层独立真值（暴力 O(N²) / 4 邻域多源 BFS / 解析式）逐格 0 容差对账，
# 外加菱形界性质与非法输入必崩。GPU 类与 GPU 侧的逐格对拍是另一个 target。
cc_test(
    name = "mask_escape_field_l1_cpu_test",
    srcs = ["mask_escape_field_l1_cpu_test.cc"],
    deps = [
        "//tools/jpov/src/escape_field:mask_escape_field_l1_cpu",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# GPU 测试夹具（header-only）：headless context、mask 上传、场读回。
# 两个 GPU target 共用，保证上传/读回口径一致。
cc_library(
    name = "gpu_test_harness",
    hdrs = ["mask_escape_field_l1_gpu_harness.h"],
    deps = [
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/src:shader_manager",
        "//tools/jpov/src/escape_field:mask_escape_field_l1",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# 掩码逃逸场 L1 的 GPU 工程测试（headless GL / llvmpipe）：建 context、驱动 MaskEscapeFieldL1、
# 读回 R16F 场。锁资源/趟数（恰好 12）/状态恢复/两条边界语义；逐格数值对拍是另一个 target。
# 跑法：xvfb-run -a bazel test //tools/jpov/test/escape_field:all \
#         --test_strategy=standalone --test_env=DISPLAY --test_env=XAUTHORITY
cc_test(
    name = "mask_escape_field_l1_gpu_test",
    srcs = ["mask_escape_field_l1_gpu_test.cc"],
    deps = [
        ":gpu_test_harness",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# CPU 参考 vs GPU 实现的逐格 0 容差对拍（边界/尺寸/cap/随机密度矩阵）。
# 跑法与 GPU 工程测试相同（同一个 xvfb + standalone 要求）。
cc_test(
    name = "mask_escape_field_l1_cpu_gpu_test",
    srcs = ["mask_escape_field_l1_cpu_gpu_test.cc"],
    deps = [
        ":gpu_test_harness",
        "//tools/jpov/src/escape_field:mask_escape_field_l1_cpu",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)
