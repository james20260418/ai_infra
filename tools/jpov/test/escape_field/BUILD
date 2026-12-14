load("@rules_cc//cc:defs.bzl", "cc_test")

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
