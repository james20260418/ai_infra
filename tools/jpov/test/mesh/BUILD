load("@rules_cc//cc:defs.bzl", "cc_test")

# Mesh 分片上传接口（RegisterUnfilledMesh / FillMeshSlice）的 GPU 行为测试。
cc_test(
    name = "mesh_slice_upload_test",
    srcs = ["mesh_slice_upload_test.cc"],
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
