# JPOV 后处理（postprocess）验证 test。
# sRGB 编码是后处理链路的完整性保护（PR: sRGB 编码默认开启）。

load("@rules_cc//cc:defs.bzl", "cc_binary", "cc_library", "cc_test")

# ============================================================================
# 共用：最终微调（final_contrast/brightness）场景构建（pliers 基底）。
# generator 与 test 共享，防场景参数分叉。
# ============================================================================
cc_library(
    name = "final_adjust_common",
    hdrs = ["final_adjust_common.h"],
    visibility = ["//tools/jpov:__subpackages__"],
    deps = [
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/interface:gltf_object",
        "//tools/common:utils",
        "//third_party/stb:stb_image",
    ],
)

# ============================================================================
# Test 1 — sRGB 编解码数学查表（纯 CPU，零渲染）
# 用 IEC 61966-2-1 标准查表值验证 LinearToSrgb / SrgbToLinear 公式正确性。
# ============================================================================
cc_test(
    name = "srgb_math_test",
    srcs = [
        "srgb.h",
        "srgb_math_test.cc",
    ],
    deps = [
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

# ============================================================================
# Test 2 — sRGB 编码在渲染链路上的行为锚点（需 headless 渲染）
# 用确定性纯色 3D 场景验证 srgb_encode=true 生效、方向正确、clamp 正常。
# ============================================================================
cc_test(
    name = "srgb_encode_anchor_test",
    srcs = [
        "srgb.h",
        "srgb_encode_anchor_test.cc",
    ],
    deps = [
        "//tools/jpov/include/jpov:jpov",
        "//tools/common:utils",
        "//third_party/stb:stb_image",
        "//tools/jpov/test:test_utils",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

# ============================================================================
# Test 3 — 最终亮度/对比度微调 gold test（双图 + 像素范围检查）
# 以 pliers 场景为基底，验证 final_contrast/brightness 的方向与量级。
# ============================================================================
cc_binary(
    name = "final_adjust_gold_generator",
    srcs = [
        "final_adjust_gold_generator.cc",
        "final_adjust_common.h",
    ],
    deps = [
        "//tools/jpov/interface:gltf_object",

        ":final_adjust_common",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/test:test_utils",
        "@glog_static//:glog",
    ],
    data = ["//tools/jpov/assets/models:pliers_gltf_data"],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

cc_test(
    name = "final_adjust_gold_test",
    srcs = [
        "final_adjust_gold_test.cc",
        "final_adjust_common.h",
    ],
    deps = [
        "//tools/jpov/interface:gltf_object",

        ":final_adjust_common",
        "//tools/jpov/include/jpov:jpov",
        "//third_party/stb:stb_image",
        "//tools/jpov/test:test_utils",
    ],
    data = [
        ":final_adjust_highcontrast_lowbright.png",
        ":final_adjust_lowcontrast.png",
        "//tools/jpov/assets/models:pliers_gltf_data",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

# ============================================================================
# Test 4 — 曝光（fixed EV）接口 gold test（以 pliers 基底，三档曝光对比）
# EV=0(-1/+1) 三档 mean 断言：EV=+1 > EV=0 > EV=-1，验证曝光方向与量级。
# ============================================================================
cc_test(
    name = "exposure_gold_test",
    srcs = ["exposure_gold_test.cc"],
    deps = [
        ":final_adjust_common",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/test:test_utils",
    ],
    data = [
        "//tools/jpov/assets/models:pliers_gltf_data",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

# ============================================================================
# 色彩分级（ASC-CDL）gold generator — 3 种影视风格效果图（肉眼验收）
# ============================================================================
cc_binary(
    name = "grade_gold_generator",
    srcs = ["grade_gold_generator.cc"],
    deps = [
        ":final_adjust_common",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/test:test_utils",
    ],
    data = ["//tools/jpov/assets/models:pliers_gltf_data"],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

# ============================================================================
# 色彩分级（ASC-CDL）gold test — 3 种风格的真实像素检查
# 用当前渲染重渲 4 图(neutral+3风格)，mask 排背景，断言色调方向：
#   autumn 更暖、spring 更亮更冷、teal 暗部偏青。负向验证过。
# ============================================================================
cc_test(
    name = "grade_gold_test",
    srcs = ["grade_gold_test.cc"],
    deps = [
        ":final_adjust_common",
        "//tools/jpov/include/jpov:jpov",
        "//third_party/stb:stb_image",
        "//tools/jpov/test:test_utils",
    ],
    data = ["//tools/jpov/assets/models:pliers_gltf_data"],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

# ============================================================================
# SMAA 后处理抗锯齿锚点 test（headless 渲染）。
# 纯色三角斜边造锯齿；断言：SMAA 生效（有变化）、变化局部（<15%）、
# 远离边缘的平坦像素完全不变、输出确定。见 jpov_smaa_test.cc。
# ============================================================================
cc_test(
    name = "jpov_smaa_test",
    srcs = ["jpov_smaa_test.cc"],
    deps = [
        "//tools/jpov/include/jpov:jpov",
        "//tools/common:utils",
        "//third_party/stb:stb_image",
        "//tools/jpov/test:test_utils",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

# ============================================================================
# OutlierLut（离群点/坏点修复）决策表 test（纯 CPU，零渲染）。
# 512 项逐项钉值 + 安全阀（中心正常必须不动）+ α=255 的计数锚点。
# 见 outlier_lut_table_test.cc。
# ============================================================================
cc_test(
    name = "outlier_lut_table_test",
    srcs = ["outlier_lut_table_test.cc"],
    deps = [
        "//tools/jpov/src/outlier_lut:outlier_lut_table",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# ============================================================================
# OutlierLut 行为锚点 test（headless 渲染）。
# 场景 = 深色背景 + 80 个亚像素亮三角（孤立单像素坏点）。
# 断言：GPU 与 CPU 参考判据逐像素一致（不该动的必须逐字节不变）、
#       应修的命中 ≥90%、输出确定。见 jpov_outlier_lut_test.cc。
# ============================================================================
cc_test(
    name = "jpov_outlier_lut_test",
    srcs = ["jpov_outlier_lut_test.cc"],
    deps = [
        "//tools/jpov/include/jpov:jpov",
        "//tools/common:utils",
        "//third_party/stb:stb_image",
        "//tools/jpov/test:test_utils",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)
