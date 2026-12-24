load("@rules_cc//cc:defs.bzl", "cc_library")

# JPOV 主框架库 — GLFW 窗口 + 输入 + Renderer
cc_library(
    name = "jpov",
    srcs = ["jpov.cc"],
    hdrs = ["jpov.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:cpu_texture",
        "//tools/jpov/interface:texture_options",
        "//tools/jpov/src:debug_overlay_headers",
        "//tools/jpov/src:gltf_loader",

        # 公共动画 API（2026-12-08 补齐）：jpov.h 现在 include 这三个纯 CPU 头，
        # 且 LoadFbxAnimation 的实现住在本库（src/fbx_loader.cc）—— 不显式依赖的话
        # 链接参数里没有它，dist 的 libjpov.a 也没有 ufbx 成员，消费者一调就 undefined。
        "//tools/jpov/interface:animation_clip",
        "//tools/jpov/interface:animation_sampler",
        "//tools/jpov/interface:skeleton_retarget",
        "//tools/jpov/src:fbx_loader",

        "//tools/jpov/src:renderer",
        "//tools/jpov/src:gpu_info_query",
        "//tools/jpov/interface:debug_info",
        "//tools/jpov/interface:frame_time",
        "//tools/jpov/interface:input_snapshot",
        "//tools/jpov/interface:gltf_object",
        "//tools/jpov/interface:mesh",
        "//tools/jpov/interface:render_command",
        "//tools/jpov/interface:render_preference",
        "//tools/jpov/interface:windowed_stat",
        "//tools/jpov/interface:window_info",
        # 海面配置（2026-12-09 进 dist）：jpov.h include water_config.h，
        # 不加这条 Bazel 会按「未声明的头」直接报错。
        "//tools/jpov/interface:water_config",
        # CloudServer 用户可见接口（2026-12-23）：jpov.h include cloud_server.h；
        # 同时链接其实现（CloudServer 构造/Init/方法体在 src/skydome/cloud_server.cc）。
        "//tools/jpov/interface:cloud_server",
        "//tools/jpov/src:cloud_server",
        # JPOVAudio（2026-12-24）：jpov.h include audio.h；实现链接 src:audio。
        "//tools/jpov/interface:audio",
        "//tools/jpov/src:audio",
    ] + select({
        "@platforms//os:windows": ["@glfw_mingw//:glfw"],
        "//conditions:default": ["@glfw_static//:glfw"],
    }),
    copts = ["-std=c++20"],
    linkopts = select({
        # winmm：timeBeginPeriod / timeEndPeriod（帧率控制要 1ms 计时器粒度）
        "@platforms//os:windows": ["-lopengl32", "-lwinmm"],
        "//conditions:default": ["-lGL"],
    }),
    linkstatic = 1,
)
