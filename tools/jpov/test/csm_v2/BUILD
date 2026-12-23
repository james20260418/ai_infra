load("@rules_cc//cc:defs.bzl", "cc_binary", "cc_test")

# CSM V2（Part 2 逐级联剔除）gold：多尺度 shot 表，剔除前后必须逐像素一致。
cc_binary(
    name = "jpov_csm_v2_gold_generator",
    srcs = [
        "jpov_csm_v2_gold_generator.cc",
        "jpov_csm_v2_gold_common.h",
    ],
    deps = [
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov:skylight_scene",
        "//tools/jpov:view_config",
        "//tools/common:utils",
        "//tools/jpov/test:test_utils",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

cc_test(
    name = "jpov_csm_v2_gold_test",
    srcs = [
        "jpov_csm_v2_gold_test.cc",
        "jpov_csm_v2_gold_common.h",
    ],
    data = [
        "gold_near.png",
        "gold_far.png",
        "gold_coarse.png",
        "gold_smallres.png",
        "gold_topdown.png",
    ],
    deps = [
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov:skylight_scene",
        "//tools/jpov:view_config",
        "//tools/common:utils",
        "//third_party/stb:stb_image",
        "//tools/jpov/test:test_utils",
        "//tools/jpov/test:compare_light",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)
