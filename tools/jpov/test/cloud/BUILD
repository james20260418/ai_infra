load("@rules_cc//cc:defs.bzl", "cc_test")

# CloudServer M2/M3 GPU 测试（headless GL / llvmpipe）：噪声上传 / LUT 烘焙 / key 积分 /
# 稳态状态机。跑法：xvfb-run -a bazel test //tools/jpov/test/cloud:cloud_server_test \
#         --test_strategy=standalone --test_env=DISPLAY --test_env=XAUTHORITY
cc_test(
    name = "cloud_server_test",
    srcs = ["cloud_server_test.cc"],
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

# M4 离线 equirect 导出工具（headless）：用 C1 同款 weather + sunset 场景跑 CloudServer，
# 把 Output() 的 RGBA32F equirect（RGB=S, A=T）落盘给 Python 对比脚本用。
cc_binary(
    name = "cloud_server_equirect_dump",
    srcs = ["cloud_server_equirect_dump.cc"],
    deps = [
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/interface:cpu_texture",
        "//tools/jpov/src:cloud_server",
        "//tools/jpov/src:shader_manager",
        "//tools/jpov/src:texture_manager",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    linkopts = ["-lGL"],
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)
