load("@rules_cc//cc:defs.bzl", "cc_library", "cc_test")

# 测试共用的掩码夹具（header-only）：结构化开口 + 竖缝 + 缺口 + 孤立空洞。
# CPU 性质测试与 GPU 换算测试用同一份，保证两边的取样地基相同。
cc_library(
    name = "test_masks",
    hdrs = ["escape_field_test_masks.h"],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# 掩码逃逸场 L1 的 CPU 侧单测（GL-free，不需要 GL context）：
# 被测实现 vs 三层独立真值（暴力 O(N²) / 4 邻域多源 BFS / 解析式）逐格 0 容差对账，
# 外加菱形界性质与非法输入必崩。GPU 类与 GPU 侧的逐格对拍是另一个 target。
cc_test(
    name = "mask_escape_field_l1_cpu_test",
    srcs = ["mask_escape_field_l1_cpu_test.cc"],
    deps = [
        ":test_masks",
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

# 720p 单帧耗时基线（只打印，不断言阈值）：100 帧、每帧前后 glFinish。
# llvmpipe 的绝对毫秒随宿主 CPU 变化，任何阈值都会变成 CI 噪音，所以这里只记录。
cc_test(
    name = "mask_escape_field_l1_gpu_bench",
    srcs = ["mask_escape_field_l1_gpu_bench.cc"],
    deps = [
        ":gpu_test_harness",
        ":test_masks",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# 消费侧换算（escape_field_glsl.h）的性质测试：把**真正的 GLSL 片段**拼进探针 FS，
# 由 GPU 算 s_safe，与 CPU 射线出口距离逐组比较（0 次越界），并打印基线分布。
# 跑法与其它 GPU target 相同（xvfb + standalone）。
cc_test(
    name = "escape_field_glsl_test",
    srcs = ["escape_field_glsl_test.cc"],
    deps = [
        ":gpu_test_harness",
        ":test_masks",
        "//tools/jpov/src/escape_field:escape_field_glsl",
        "//tools/jpov/src/escape_field:mask_escape_field_l1_cpu",
        "//tools/jpov/src/fog:fog_shader",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)
