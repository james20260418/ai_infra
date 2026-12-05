load("@rules_cc//cc:defs.bzl", "cc_test")

# sp_ui gold 测试（纯 CPU 指令层，无窗口、无 GL）。
# 钉住 sp_ui 独有且已真出过 bug 的机理：文字落在自己控件上（二次缩放回归）、
# 缩放处处同步、两层材质独立、屏幕锚定 UV、时间即数据、flipbook wrap、退化输入。
cc_test(
    name = "sp_ui_gold_test",
    srcs = ["sp_ui_gold_test.cc"],
    deps = [
        "//tools/jpov/interface:input_snapshot",

        "//tools/jpov:sp_ui_demo_panel",
        "//tools/jpov/interface:render_command",
        "//tools/jpov/sp_ui:sp_ui",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# sp_ui 多帧回放测试（GPU / llvmpipe）：伪造 InputSnapshot 驱动「悬停→按下→松开→拖拽」，
# 逐帧出 PNG 并断言三态亮度关系 + 业务回调/值变化。这是单帧仿真的 CI 样板。
cc_test(
    name = "sp_ui_replay_test",
    srcs = ["sp_ui_replay_test.cc"],
    deps = [
        "//third_party/stb:stb_image",
        "//tools/common:utils",
        "//tools/jpov/include/jpov:jpov",
        "//tools/jpov/sp_ui:sp_ui",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)

# sp_ui 输入框选区 / 剪贴板测试（纯 CPU，无窗口、无 GL）。
# 覆盖拖拽选字、选中后的删除/输入语义、方向键折叠、Ctrl+A/C/X/V、
# 中文粘贴与 UTF-8 码点安全、单行粘贴 sanitize、双输入框隔离。
cc_test(
    name = "sp_ui_text_edit_test",
    srcs = ["sp_ui_text_edit_test.cc"],
    deps = [
        "//tools/jpov/interface:render_command",
        "//tools/jpov/sp_ui:sp_ui",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
    target_compatible_with = ["@platforms//os:linux", "@platforms//cpu:x86_64"],
)
