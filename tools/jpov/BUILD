load("@rules_cc//cc:defs.bzl", "cc_binary", "cc_test")

# ============================================================================
# 根 BUILD — 仅定义 cc_binary / cc_test target
# cc_library 均下沉到各自源路径下的独立 BUILD 文件
# 字体文件: 见 //tools/jpov/fonts:all_fonts
# ============================================================================

# UI 集成 demo 共享布局（header-only）：ui_demo_panel.h 定义调试台唯一布局
# DrawUiDemoPanel，供交互 demo（jpov_ui_demo）与自证测试（jpov_ui_s7_test）
# 共用，保证两种视角不产生 golden 分叉。
cc_library(
    name = "ui_demo_panel",
    hdrs = ["demo/ui_demo_panel.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:render_command",
        "//tools/jpov/interface:ui",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
)

# ============================================================================
# JPOV 模型查看器（小工具）— 架构文档 docs/jpov_model_viewer_arch.md
# 交互视角与 --four_views 拍照共用 ViewConfig / MakeNoonLighting（zero 分叉）。
# ============================================================================

# 视角/光照/地面共享（header-only）：ViewConfig + ApplyInput + MakeNoonLighting +
# MakeGroundQuad + GroundMaterial。交互 demo、单测、冒烟自检三处共用，防分叉。
cc_library(
    name = "view_config",
    hdrs = ["demo/view_config.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/include/jpov:jpov",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
)

# 模型查看器 —— 章节化（重构，docs/jpov_model_viewer_arch.md）：把历史"god demo"
# demo/jpov_model_viewer.cc 拆成三类库，各自可单独构建/被引用：
#   viewer_output  : 出图/合成产出工具（路径推导 + mkdir + 临时目录 + ffmpeg），纯文件逻辑、可单测
#   viewer_app     : 渲染核心 App（场景 + 交互面板宿主）
#   viewer_capture : headless 拍摄 driver（four_views / round_video 统一编排）
# 主程序 demo/jpov_model_viewer.cc 只做装配 + 模式分发，不再自己内联渲染/编排。
cc_library(
    name = "viewer_output",
    srcs = ["demo/viewer_output.cc"],
    hdrs = ["demo/viewer_output.h"],
    visibility = ["//visibility:public"],
    deps = ["@glog_static//:glog"],
    copts = ["-std=c++20"],
)

cc_library(
    name = "viewer_app",
    hdrs = ["demo/viewer_app.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov:view_config",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/interface:tint_ui",
        "//tools/jpov/interface:ui",
    ],
    copts = ["-std=c++20"],
)

# 交互式 viewer 的渲染设备偏好（header-only）：只表达「我是交互式工具」这一事实，
# 三件事实（驱动提示 / glGetString 核对 / 落空告警）在 interface/render_preference.h。
# headless 拍摄不调用，保持默认 kAny（CI 跑 llvmpipe，刷告警是噪音）。
cc_library(
    name = "viewer_render_preference",
    hdrs = ["demo/viewer_render_preference.h"],
    visibility = ["//visibility:public"],
    deps = ["//tools/jpov/include/jpov:jpov"],
    copts = ["-std=c++20"],
)

cc_library(
    name = "viewer_capture",
    hdrs = ["demo/viewer_capture.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov:viewer_app",
        "//tools/jpov:viewer_output",
        "//tools/jpov:view_config",
        "//tools/jpov/include/jpov:jpov",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
)

cc_binary(
    name = "jpov_model_viewer",
    srcs = ["demo/jpov_model_viewer.cc"],
    deps = [
        "//tools/jpov:viewer_render_preference",
        "//tools/jpov:view_config",
        "//tools/jpov:viewer_app",
        "//tools/jpov:viewer_capture",
        "//tools/jpov:viewer_output",
        "//tools/jpov/assets/models:models_path",
        "//tools/jpov/include/jpov:jpov",
    ],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

cc_binary(
    name = "jpov_model_viewer.exe",
    srcs = ["demo/jpov_model_viewer.cc"],
    deps = [
        "//tools/jpov:viewer_render_preference",
        "//tools/jpov:view_config",
        "//tools/jpov:viewer_app",
        "//tools/jpov:viewer_capture",
        "//tools/jpov:viewer_output",
        "//tools/jpov/assets/models:models_path",
        "//tools/jpov/include/jpov:jpov",
    ],
    # Windows 版（MinGW 交叉编译）：不弹控制台黑框（GUI 子系统）；日志仍落盘到
    # exe 旁，见 Config::log_file 与 jpov.cc 的 stderr 重定向。
    linkopts = ["-mwindows"],
    target_compatible_with = [
        "@platforms//os:windows",
        "@platforms//cpu:x86_64",
    ],
)

cc_test(
    name = "viewer_output_test",
    srcs = ["demo/viewer_output_test.cc"],
    deps = [
        "//tools/jpov:viewer_output",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

cc_test(
    name = "view_config_test",
    srcs = ["demo/view_config_test.cc"],
    deps = [
        "//tools/jpov:view_config",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

# Headless 冒烟渲染（开发自检）：无窗口 RunOnce 渲染默认视角场景，
# 用于验证 task#3 验收（地平面+glTF+正午光照）而无需交互窗口。
cc_binary(
    name = "jpov_model_viewer_smoke",
    srcs = ["demo/jpov_model_viewer_smoke.cc"],
    deps = [
        "//tools/jpov:view_config",
        "//tools/jpov/include/jpov:jpov",
    ],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

# ============================================================================
# 天光查看器（skylight viewer）— 专门肉眼验收 SkyCommand（含夜色双色）
# 场景 = 三方块（低反/高光/金属）+ 灰地面，视角变换沿用 model viewer 的
# ViewConfig / ApplyInput（zero 分叉）；滑条含仰角/浊度/季节/太阳强度/
# 环境光强度/夜色强度。太阳压到 0° 即纯夜色，用于验收 night_zenith_color /
# night_horizon_color。
# ============================================================================
cc_library(
    name = "skylight_scene",
    hdrs = ["demo/skylight_scene.h"],
    visibility = ["//visibility:public"],
    deps = ["//tools/jpov/include/jpov:jpov"],
    copts = ["-std=c++20"],
)

cc_library(
    name = "skylight_viewer_app",
    hdrs = ["demo/skylight_viewer_app.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov:skylight_scene",
        "//tools/jpov:view_config",
        "//tools/jpov:viewer_app",
        "//tools/jpov/interface:water_config",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/interface:skeleton_types",
        "//tools/jpov/interface:ui",
        "//tools/jpov/src/water:water_underwater_shading",
    ],
    copts = ["-std=c++20"],
)

cc_binary(
    name = "jpov_skylight_viewer",
    srcs = ["demo/jpov_skylight_viewer.cc"],
    deps = [
        "//tools/jpov:viewer_render_preference",
        "//tools/jpov:skylight_scene",
        "//tools/jpov:skylight_viewer_app",
        "//tools/jpov:view_config",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/interface:skeleton_types",
        "//tools/jpov/src:gltf_loader",
        "//tools/common:utils",
        # 贴图坏点验收（场景 6）：读照片像素 + 内存编码 PNG（注入坏点后上传）
        "//third_party/stb:stb_image",
        "//third_party/stb:stb_image_write",
    ],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

# Windows 版（供真卡上肉眼验收；字体/模型资源由
# build_jpov_skylight_viewer.sh 同构拷到 exe 旁边的 fonts//models/）。
cc_binary(
    name = "jpov_skylight_viewer.exe",
    srcs = ["demo/jpov_skylight_viewer.cc"],
    deps = [
        "//tools/jpov:viewer_render_preference",
        "//tools/jpov:skylight_scene",
        "//tools/jpov:skylight_viewer_app",
        "//tools/jpov:view_config",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/interface:skeleton_types",
        "//tools/jpov/src:gltf_loader",
        "//tools/common:utils",
        "//third_party/stb:stb_image",
        "//third_party/stb:stb_image_write",
    ],
    # Windows 上不要弹控制台黑框（GUI 子系统）。日志仍然落盘到 exe 旁，
    # 见 Config::log_file 与 jpov.cc 的 stderr 重定向。
    linkopts = ["-mwindows"],
    target_compatible_with = [
        "@platforms//os:windows",
        "@platforms//cpu:x86_64",
    ],
)

# dark_side viewer（2026-12-15）：一般光源照不到的场景下检验 GTAO 高精度 + 同面降噪。
# 场景 = skylight 标定场布局 + 巨大倒 L 遮挡体（顶盖 + 后墙）挡住太阳；ambient 单色。
cc_library(
    name = "dark_side_scene",
    hdrs = ["demo/dark_side_scene.h"],
    visibility = ["//visibility:public"],
    deps = ["//tools/jpov/include/jpov:jpov"],
    copts = ["-std=c++20"],
)

cc_library(
    name = "dark_side_viewer_app",
    hdrs = ["demo/dark_side_viewer_app.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov:dark_side_scene",
        "//tools/jpov:skylight_scene",
        "//tools/jpov:view_config",
        "//tools/jpov:viewer_app",
        "//tools/jpov/interface:skeleton_types",
        "//tools/jpov/interface:ui",
        "//tools/jpov/include/jpov:jpov",
    ],
    copts = ["-std=c++20"],
)

cc_binary(
    name = "jpov_dark_side_viewer",
    srcs = ["demo/jpov_dark_side_viewer.cc"],
    deps = [
        "//tools/jpov:dark_side_scene",
        "//tools/jpov:dark_side_viewer_app",
        "//tools/jpov:skylight_scene",
        "//tools/jpov:view_config",
        "//tools/jpov:viewer_render_preference",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/interface:skeleton_types",
        "//tools/jpov/src:gltf_loader",
        "//tools/common:utils",
    ],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

cc_binary(
    name = "jpov_dark_side_viewer.exe",
    srcs = ["demo/jpov_dark_side_viewer.cc"],
    deps = [
        "//tools/jpov:dark_side_scene",
        "//tools/jpov:dark_side_viewer_app",
        "//tools/jpov:skylight_scene",
        "//tools/jpov:view_config",
        "//tools/jpov:viewer_render_preference",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/interface:skeleton_types",
        "//tools/jpov/src:gltf_loader",
        "//tools/common:utils",
    ],
    linkopts = ["-mwindows"],
    target_compatible_with = [
        "@platforms//os:windows",
        "@platforms//cpu:x86_64",
    ],
)

# pick/highlight 查看器：三大 renderer（蒙皮蓝人 ×5 / 连衣裙实例 ×3 / 凳子 object3d ×2）
# + 统一拾取/高亮交互（左键点选切换高亮，右键轨道 / 滚轮缩放）。
cc_binary(
    name = "jpov_pick_highlight_viewer",
    srcs = ["demo/jpov_pick_highlight_viewer.cc"],
    deps = [
        "//tools/jpov:viewer_render_preference",
        "//tools/jpov:view_config",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/interface:skeleton_types",
        "//tools/jpov/src:gltf_loader",
        "//tools/common:utils",
    ],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

cc_binary(
    name = "jpov_pick_highlight_viewer.exe",
    srcs = ["demo/jpov_pick_highlight_viewer.cc"],
    deps = [
        "//tools/jpov:viewer_render_preference",
        "//tools/jpov:view_config",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/interface:skeleton_types",
        "//tools/jpov/src:gltf_loader",
        "//tools/common:utils",
    ],
    # Windows 版（MinGW 交叉编译）：不弹控制台黑框（GUI 子系统）；日志仍落盘到
    # exe 旁，见 Config::log_file 与 jpov.cc 的 stderr 重定向。
    linkopts = ["-mwindows"],
    target_compatible_with = [
        "@platforms//os:windows",
        "@platforms//cpu:x86_64",
    ],
)

# ============================================================================
# 雾火查看器（fog viewer）— 专门肉眼验收 froxel 体积雾
# （设计见 docs/jpov_froxel_design.md）。场景 = 灰地面 + 高模橡树；点状雾走
# fog 体积管线。面板：雾中心/半径/强度/剖面/颜色 + 光照开关（step1 base 发射
# / step2 ambient+太阳×CSM god ray）。视角沿用 model viewer 的 ViewConfig。
# ============================================================================
cc_library(
    name = "fog_viewer_app",
    hdrs = ["demo/fog_viewer_app.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov:skylight_scene",
        "//tools/jpov:view_config",
        "//tools/jpov:viewer_app",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/interface:ui",
    ],
    copts = ["-std=c++20"],
)

cc_binary(
    name = "jpov_fog_viewer",
    srcs = ["demo/jpov_fog_viewer.cc"],
    deps = [
        "//tools/jpov:viewer_render_preference",
        "//tools/jpov:fog_viewer_app",
        "//tools/jpov:skylight_scene",
        "//tools/jpov:view_config",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/src:gltf_loader",
        "//tools/common:utils",
    ],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

cc_binary(
    name = "jpov_fog_viewer.exe",
    srcs = ["demo/jpov_fog_viewer.cc"],
    deps = [
        "//tools/jpov:viewer_render_preference",
        "//tools/jpov:fog_viewer_app",
        "//tools/jpov:skylight_scene",
        "//tools/jpov:view_config",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/src:gltf_loader",
        "//tools/common:utils",
    ],
    # Windows 版（MinGW 交叉编译）：不弹控制台黑框（GUI 子系统）；日志仍落盘到
    # exe 旁，见 Config::log_file 与 jpov.cc 的 stderr 重定向。
    linkopts = ["-mwindows"],
    target_compatible_with = [
        "@platforms//os:windows",
        "@platforms//cpu:x86_64",
    ],
)

# ============================================================================
# 示例：Rect Demo — 演示窗口坐标与渲染分辨率裁剪
# ============================================================================
cc_binary(
    name = "jpov_demo",
    srcs = ["demo/jpov_demo.cc"],
    deps = [
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov:viewer_render_preference",
    ],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

cc_binary(
    name = "jpov_demo.exe",
    srcs = ["demo/jpov_demo.cc"],
    deps = [
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov:viewer_render_preference",
    ],
    # Windows 上不要弹控制台黑框（GUI 子系统）。日志仍然落盘到 exe 旁，
    # 见 Config::log_file 与 jpov.cc 的 stderr 重定向。
    linkopts = ["-mwindows"],
    target_compatible_with = [
        "@platforms//os:windows",
        "@platforms//cpu:x86_64",
    ],
)

# ============================================================================
# 集成 demo：JPOV 即时模式 UI 调试台（S7）
# 1280x720 窗口含全部控件 + 实时 Log 框 + 函数包装复用（3 电机）。
# 布局定义在 demo/ui_demo_panel.h（与自证测试共用，防分叉）。
# ============================================================================
cc_binary(
    name = "jpov_ui_demo",
    srcs = ["demo/jpov_ui_demo.cc"],
    deps = [
        "//tools/jpov/interface:render_command",
        "//tools/jpov/interface:ui",

        "//tools/jpov:viewer_render_preference",
        "//tools/jpov:ui_demo_panel",
        "//tools/jpov/include/jpov:jpov",
    ],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

cc_binary(
    name = "jpov_ui_demo.exe",
    srcs = ["demo/jpov_ui_demo.cc"],
    deps = [
        "//tools/jpov/interface:render_command",
        "//tools/jpov/interface:ui",

        "//tools/jpov:viewer_render_preference",
        "//tools/jpov:ui_demo_panel",
        "//tools/jpov/include/jpov:jpov",
    ],
    # Windows 上不要弹控制台黑框（GUI 子系统）。日志仍然落盘到 exe 旁，
    # 见 Config::log_file 与 jpov.cc 的 stderr 重定向。
    linkopts = ["-mwindows"],
    target_compatible_with = [
        "@platforms//os:windows",
        "@platforms//cpu:x86_64",
    ],
)

# ============================================================================
# sp_ui — SDF 板材版 UI（与大理石材质的演示台）
# 面板从 ui_demo_panel.h 复制而来，控件动线相同，只把底板换成 Plate。
# ============================================================================

cc_library(
    name = "sp_ui_demo_panel",
    hdrs = ["demo/sp_ui_demo_panel.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:render_command",
        "//tools/jpov/sp_ui:sp_ui",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
)

cc_binary(
    name = "jpov_sp_ui_demo",
    srcs = ["demo/sp_ui_demo.cc"],
    deps = [
        "//tools/jpov/interface:render_command",
        "//tools/jpov/sp_ui:sp_ui",

        "//tools/jpov:viewer_render_preference",
        "//tools/jpov:sp_ui_demo_panel",
        "//tools/jpov/include/jpov:jpov",
    ],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

cc_binary(
    name = "jpov_sp_ui_demo.exe",
    srcs = ["demo/sp_ui_demo.cc"],
    deps = [
        "//tools/jpov/interface:render_command",
        "//tools/jpov/sp_ui:sp_ui",

        "//tools/jpov:viewer_render_preference",
        "//tools/jpov:sp_ui_demo_panel",
        "//tools/jpov/include/jpov:jpov",
    ],
    # Windows 上不要弹控制台黑框（GUI 子系统）。日志仍然落盘到 exe 旁，
    # 见 Config::log_file 与 jpov.cc 的 stderr 重定向。
    linkopts = ["-mwindows"],
    target_compatible_with = [
        "@platforms//os:windows",
        "@platforms//cpu:x86_64",
    ],
)

# ============================================================================
# 示例：Screenshot Demo — 绘制后保存 PNG 截图
# ============================================================================
cc_binary(
    name = "jpov_screenshot_demo",
    srcs = ["demo/jpov_screenshot_demo.cc"],
    deps = [
        "//tools/jpov/include/jpov:jpov",
        "//tools/common:utils",
    ],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

# ============================================================================
# 示例：Polyline Demo — 绘制后保存 PNG 截图
# ============================================================================
cc_binary(
    name = "jpov_polyline_demo",
    srcs = ["demo/jpov_polyline_demo.cc"],
    deps = [
        "//tools/jpov:viewer_render_preference",
        "//tools/jpov/include/jpov:jpov",
        "//tools/common:utils",
    ],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

cc_binary(
    name = "jpov_polyline_verify",
    srcs = ["demo/jpov_polyline_verify.cc"],
    deps = [
        "//tools/jpov/include/jpov:jpov",
        "//tools/common:utils",
    ],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

# ============================================================================
# 示例：Text Demo — 验证 Text2D 渲染
# ============================================================================
cc_binary(
    name = "jpov_text_demo",
    srcs = ["demo/jpov_text_demo.cc"],
    deps = [
        "//tools/jpov/include/jpov:jpov",
        "//tools/common:utils",
    ],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

# ============================================================================
# 软体仿真查看器 — 与 jpov_model_viewer 并列的交互式查看器
#
# 需求（2026-09-24）：仿 model_viewer，但滑条只保留「地面高度」（视角靠鼠标），
# 光照固定正午；先把「软体仿真器产出的 mesh」静态显示出来。
#
# 仿真器本体在**独立包** //tools/jpov/soft_mesh_simulator（纯 CPU/GL-free/可单测），
# 本处只放查看器：
#   soft_mesh_viewer_app : 渲染核心 App（场景 + 面板宿主 + 唯一 OneIteration）
#   jpov_soft_mesh_viewer: 主程序（CLI 装配 + 交互/headless 分发）
# ============================================================================

cc_library(
    name = "soft_mesh_viewer_app",
    hdrs = ["demo/soft_mesh_viewer_app.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/src:geom_bridge",

        "//tools/jpov:view_config",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/interface:ui",
        "//tools/jpov/soft_mesh_simulator",
    ],
    copts = ["-std=c++20"],
)

cc_binary(
    name = "jpov_soft_mesh_viewer",
    srcs = ["demo/jpov_soft_mesh_viewer.cc"],
    deps = [
        "//tools/jpov:viewer_render_preference",
        "//tools/jpov:soft_mesh_viewer_app",
        "//tools/jpov:view_config",
        "//tools/jpov/assets/models:models_path",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/soft_mesh_simulator",
        "//tools/jpov/src:gltf_loader",
    ],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

cc_binary(
    name = "jpov_soft_mesh_viewer.exe",
    srcs = ["demo/jpov_soft_mesh_viewer.cc"],
    deps = [
        "//tools/jpov:viewer_render_preference",
        "//tools/jpov:soft_mesh_viewer_app",
        "//tools/jpov:view_config",
        "//tools/jpov/assets/models:models_path",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/soft_mesh_simulator",
        "//tools/jpov/src:gltf_loader",
    ],
    # Windows 版（MinGW 交叉编译）：不弹控制台黑框（GUI 子系统）；日志仍落盘到
    # exe 旁，见 Config::log_file 与 jpov.cc 的 stderr 重定向。
    linkopts = ["-mwindows"],
    target_compatible_with = [
        "@platforms//os:windows",
        "@platforms//cpu:x86_64",
    ],
)

# 见 //tools/jpov/test:BUILD — gold generator + gold test 均移至 test/BUILD 管理

# 粒子查看器（广告牌粒子 → WBO 分级纹理验证场）。
cc_library(
    name = "particle_viewer_app",
    hdrs = [
        "demo/particle_viewer_app.h",
        "demo/fire_palette.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov:skylight_scene",
        "//tools/jpov:view_config",
        "//tools/jpov:viewer_app",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/interface:particle_types",
        "//tools/jpov/interface:ui",
        "//tools/jpov/src/particles:particle_system",
    ],
    copts = ["-std=c++20"],
)

cc_binary(
    name = "jpov_particle_viewer",
    srcs = ["demo/jpov_particle_viewer.cc"],
    deps = [
        "//tools/jpov:viewer_render_preference",
        "//tools/jpov:particle_viewer_app",
        "//tools/jpov:skylight_scene",
        "//tools/jpov:view_config",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/src:gltf_loader",
        "//tools/common:utils",
    ],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

cc_binary(
    name = "jpov_particle_viewer.exe",
    srcs = ["demo/jpov_particle_viewer.cc"],
    deps = [
        "//tools/jpov:viewer_render_preference",
        "//tools/jpov:particle_viewer_app",
        "//tools/jpov:skylight_scene",
        "//tools/jpov:view_config",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/src:gltf_loader",
        "//tools/common:utils",
    ],
    # Windows 版（MinGW 交叉编译）：不弹控制台黑框（GUI 子系统）；日志仍落盘到
    # exe 旁，见 Config::log_file 与 jpov.cc 的 stderr 重定向。
    linkopts = ["-mwindows"],
    target_compatible_with = [
        "@platforms//os:windows",
        "@platforms//cpu:x86_64",
    ],
)

# 半透明条带查看器（Strip3D）：一批三条带 = 一次 draw call，验收 WBO 覆盖集混合。
cc_library(
    name = "strip_viewer_app",
    hdrs = ["demo/strip_viewer_app.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/src/strip:strip_geometry",

        ":skylight_scene",
        ":view_config",
        ":viewer_app",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/interface:strip_types",
        "//tools/jpov/interface:ui",
    ],
    copts = ["-std=c++20"],
)

cc_binary(
    name = "jpov_strip_viewer",
    srcs = ["demo/jpov_strip_viewer.cc"],
    # 玻璃缸场景（sky_light 验收）用的橡树：让 `bazel run` 也能找到资源。
    # 不在 strip_viewer_app 库里，避免给 gold test 拖进一个 4k 模型。
    data = ["//tools/jpov/assets/models:oak_tripo_negative_data"],
    deps = [
        "//tools/jpov:viewer_render_preference",
        ":strip_viewer_app",
        ":skylight_scene",
        ":view_config",
        "//tools/jpov/include/jpov:jpov",
        "@glog_static//:glog",
    ],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

cc_binary(
    name = "jpov_strip_viewer.exe",
    srcs = ["demo/jpov_strip_viewer.cc"],
    # 玻璃缸场景（sky_light 验收）用的橡树：让 `bazel run` 也能找到资源。
    # 不在 strip_viewer_app 库里，避免给 gold test 拖进一个 4k 模型。
    data = ["//tools/jpov/assets/models:oak_tripo_negative_data"],
    deps = [
        "//tools/jpov:viewer_render_preference",
        ":strip_viewer_app",
        ":skylight_scene",
        ":view_config",
        "//tools/jpov/include/jpov:jpov",
        "@glog_static//:glog",
    ],
    # Windows 版（MinGW 交叉编译）：不弹控制台黑框（GUI 子系统）；日志仍落盘到
    # exe 旁，见 Config::log_file 与 jpov.cc 的 stderr 重定向。
    linkopts = ["-mwindows"],
    target_compatible_with = [
        "@platforms//os:windows",
        "@platforms//cpu:x86_64",
    ],
)

# ============================================================================
# 粒子 gold test 资源（火 / 烟图集）
# ============================================================================
filegroup(
    name = "particle_gold_assets",
    srcs = [
        "assets/fire/mp/flames_pairs_v71_12x6.png",
        "assets/smoke/danis_repaint_12x6.png",
        "assets/particles/ember_soft_dot.png",
    ],
    visibility = ["//tools/jpov:__subpackages__"],
)

# 半透明条带的测试纹理（Danis 手绘；近黑像素已转 alpha=0），gold 与 viewer 共用。
filegroup(
    name = "strip_gold_assets",
    srcs = ["assets/strip/ribbon_test.png"],
    visibility = ["//tools/jpov:__subpackages__"],
)

# 温度→颜色映射（header-only；gold test 与 viewer 共用同一套实现）
cc_library(
    name = "fire_palette",
    hdrs = ["demo/fire_palette.h"],
    visibility = ["//tools/jpov:__subpackages__"],
    deps = ["//tools/jpov/include/jpov:jpov"],
)

# ============================================================================
# CSM viewer（2026-12-18）：CSM 阴影专用场景集合查看器
# 联合场景 = 标定场三方块/蓝人 + 立柱方阵(10..2800 m) + 叶卡柳树 + 纯水皮开关。
# 面板：预设 / 太阳仰角 / 方位角 / 浊度 / 立柱薄厚 / 纯水皮。
# 详见 demo/csm_viewer_app.h 顶部注释。
# ============================================================================
cc_library(
    name = "csm_viewer_app",
    hdrs = ["demo/csm_viewer_app.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov:skylight_scene",
        "//tools/jpov:view_config",
        "//tools/jpov:viewer_app",
        "//tools/jpov/interface:ui",
        "//tools/jpov/interface:water_config",
        "//tools/jpov/include/jpov:jpov",
    ],
    copts = ["-std=c++20"],
)

cc_binary(
    name = "jpov_csm_viewer",
    srcs = ["demo/jpov_csm_viewer.cc"],
    deps = [
        "//tools/jpov:viewer_render_preference",
        "//tools/jpov:csm_viewer_app",
        "//tools/jpov:skylight_scene",
        "//tools/jpov:view_config",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/interface:skeleton_types",
        "//tools/jpov/src:gltf_loader",
        "//tools/common:utils",
    ],
    target_compatible_with = [
        "@platforms//os:linux",
        "@platforms//cpu:x86_64",
    ],
)

cc_binary(
    name = "jpov_csm_viewer.exe",
    srcs = ["demo/jpov_csm_viewer.cc"],
    deps = [
        "//tools/jpov:viewer_render_preference",
        "//tools/jpov:csm_viewer_app",
        "//tools/jpov:skylight_scene",
        "//tools/jpov:view_config",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/interface:skeleton_types",
        "//tools/jpov/src:gltf_loader",
        "//tools/common:utils",
    ],
    linkopts = ["-mwindows"],
    target_compatible_with = [
        "@platforms//os:windows",
        "@platforms//cpu:x86_64",
    ],
)
