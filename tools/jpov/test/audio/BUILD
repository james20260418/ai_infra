load("@rules_cc//cc:defs.bzl", "cc_binary", "cc_library", "cc_test")

# JPOVAudio M1：GL-free 单测（Mixer 核心 / WAV 读写 / Audio 门面）。
# 场景脚本（cc_binary）产出可听 WAV：bazel run //tools/jpov/test/audio:scene_waves_seagull
# 见 docs/jpov_audio_design.md §12。

cc_test(
    name = "mixer_test",
    srcs = ["mixer_test.cc"],
    deps = [
        "//tools/jpov/src:audio",
        "@glog_static//:glog",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

cc_test(
    name = "wav_io_test",
    srcs = ["wav_io_test.cc"],
    deps = [
        "//tools/jpov/src:audio",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

cc_test(
    name = "audio_test",
    srcs = ["audio_test.cc"],
    deps = [
        "//tools/jpov/interface:audio",
        "//tools/jpov/src:audio",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

cc_library(
    name = "scene_scripts",
    srcs = ["scene_scripts.cc"],
    hdrs = ["scene_scripts.h"],
    deps = [
        "//tools/jpov/interface:audio",
        "//tools/jpov/src:audio",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

cc_binary(
    name = "scene_waves_seagull",
    srcs = [
        "audio_scene_waves_seagull.cc",
        "scene_common.h",
    ],
    data = glob(["assets/*.wav"]),
    deps = [
        "//tools/jpov/src:audio",
        ":scene_scripts",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

cc_binary(
    name = "scene_musket",
    srcs = [
        "audio_scene_musket.cc",
        "scene_common.h",
    ],
    data = glob(["assets/*.wav"]),
    deps = [
        "//tools/jpov/src:audio",
        ":scene_scripts",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

cc_binary(
    name = "scene_gold_gen",
    srcs = ["scene_gold_gen.cc"],
    data = glob(["assets/*.wav"]),
    deps = [
        ":scene_scripts",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

cc_test(
    name = "audio_scene_gold_test",
    srcs = ["audio_scene_gold_test.cc"],
    data = glob(["assets/*.wav"]) + glob(["assets/*.f32"]) + glob(["assets/*.json"]),
    deps = [
        ":scene_scripts",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)
