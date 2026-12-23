load("@rules_cc//cc:defs.bzl", "cc_test")

# 切片上传接口（JPOV::RegisterUnfilledTexture / FillSubTexture / GenerateMipMap）。
cc_test(
    name = "texture_slice_upload_test",
    srcs = ["texture_slice_upload_test.cc"],
    deps = [
        "//tools/jpov/include/jpov:jpov",
        "//third_party/stb:stb_image",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

# 覆盖率保持 alpha mip 链 —— 单元测试（GL-free、纯 CPU）。
cc_test(
    name = "coverage_mipmap_test",
    srcs = ["coverage_mipmap_test.cc"],
    deps = [
        "//tools/jpov/src:coverage_mipmap",
        "@glog_static//:glog",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

# TextureManager 3D 纹理 / RGBA16F·32F 渲染目标原语测试（headless GL / llvmpipe）。
# 跑法：xvfb-run -a bazel test //tools/jpov/test/texture:texture_3d_rt_test \
#         --test_strategy=standalone --test_env=DISPLAY --test_env=XAUTHORITY
cc_test(
    name = "texture_3d_rt_test",
    srcs = ["texture_3d_rt_test.cc"],
    deps = [
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/src:texture_manager",
        "@gtest//:gtest_main",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    linkopts = ["-lGL"],
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)
