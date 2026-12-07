load("@rules_cc//cc:defs.bzl", "cc_test")

# JPOV UI 组件自证测试（无窗口，纯 CPU 指令层比对）。
# 后续 S1~S8 的控件测试与交互 demo main 也将放在本目录。
cc_test(
    name = "jpov_ui_s0_test",
    srcs = ["jpov_ui_s0_test.cc"],
    deps = [
        "//tools/jpov/interface:input_snapshot",
        "//tools/jpov/interface:render_command",

        "//tools/jpov/interface:ui",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# S1 基础控件（Text / ColorSwatch）自证测试。
# 纯 CPU 指令层比对，无窗口，无需 link 渲染器。
cc_test(
    name = "jpov_ui_s1_test",
    srcs = ["jpov_ui_s1_test.cc"],
    deps = [
        "//tools/jpov/interface:input_snapshot",
        "//tools/jpov/interface:render_command",

        "//tools/jpov/interface:ui",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# S2 按钮 Button + 命中 Hit 自证测试。
# 纯 CPU 指令层比对 + 返回值验证，无窗口。
cc_test(
    name = "jpov_ui_s2_test",
    srcs = ["jpov_ui_s2_test.cc"],
    deps = [
        "//tools/jpov/interface:input_snapshot",
        "//tools/jpov/interface:render_command",

        "//tools/jpov/interface:ui",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# S3 复选框 Checkbox（状态外置）自证测试。
# 纯 CPU 指令层比对 + 外置 bool 翻转验证，无窗口。
cc_test(
    name = "jpov_ui_s3_test",
    srcs = ["jpov_ui_s3_test.cc"],
    deps = [
        "//tools/jpov/interface:input_snapshot",
        "//tools/jpov/interface:render_command",

        "//tools/jpov/interface:ui",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# S4 滑条 SliderFloat（核心交互）自证测试。
# 纯 CPU 指令层比对 + 拖动/点击映射写回验证，无窗口。
cc_test(
    name = "jpov_ui_s4_test",
    srcs = ["jpov_ui_s4_test.cc"],
    deps = [
        "//tools/jpov/interface:input_snapshot",
        "//tools/jpov/interface:render_command",

        "//tools/jpov/interface:ui",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# S5 文本输入框 InputText（底框+光标+占位符，焦点+键盘写回/限容量/水平滚动）自证测试。
# 纯 CPU 指令层比对 + buffer 写回验证，无窗口。
cc_test(
    name = "jpov_ui_s5_test",
    srcs = ["jpov_ui_s5_test.cc"],
    deps = [
        "//tools/jpov/interface:input_snapshot",
        "//tools/jpov/interface:render_command",

        "//tools/jpov/interface:ui",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# S6 下拉 Combo（当前项+箭头绘制；点击展开列表选择写回/点外部关闭）自证测试。
# 纯 CPU 指令层比对 + selected 写回验证，无窗口。
cc_test(
    name = "jpov_ui_s6_test",
    srcs = ["jpov_ui_s6_test.cc"],
    deps = [
        "//tools/jpov/interface:input_snapshot",
        "//tools/jpov/interface:render_command",

        "//tools/jpov/interface:ui",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# S7 集成 demo 自证测试：一次 Emit gold 全貌比对（纯 CPU 指令层，无窗口）。
# 复用 demo/ui_demo_panel.h 的 DrawUiDemoPanel（与交互 demo 同一布局源）。
cc_test(
    name = "jpov_ui_s7_test",
    srcs = ["jpov_ui_s7_test.cc"],
    deps = [
        "//tools/jpov/interface:input_snapshot",
        "//tools/jpov/interface:render_command",
        "//tools/jpov/interface:ui",

        "//tools/jpov:ui_demo_panel",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# 弹层独占自证测试：Combo 下拉（弹出层）覆盖区域内发生的全部鼠标事件
# 只归拥有者，不击穿到后方控件（2026-10-10 修复的 bug 回归）。
cc_test(
    name = "jpov_ui_popup_occlusion_test",
    srcs = ["jpov_ui_popup_occlusion_test.cc"],
    deps = [
        "//tools/jpov/interface:input_snapshot",
        "//tools/jpov/interface:render_command",

        "//tools/jpov/interface:ui",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# 折叠面板标题栏 AccordionHeader 自证测试（"点击切换展开态 + 指示三角"绘制/交互）。
cc_test(
    name = "jpov_ui_accordion_test",
    srcs = ["jpov_ui_accordion_test.cc"],
    deps = [
        "//tools/jpov/interface:input_snapshot",
        "//tools/jpov/interface:render_command",

        "//tools/jpov/interface:ui",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# base tint 调色板 UI：两个通道的 RGB 滑条必须各自绑定（防串线）。
cc_test(
    name = "jpov_tint_ui_test",
    srcs = ["jpov_tint_ui_test.cc"],
    deps = [
        "//tools/jpov/interface:tint_ui",
        "//tools/jpov/interface:ui",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

