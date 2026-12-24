load("@rules_cc//cc:defs.bzl", "cc_library", "cc_test")

# 后端几何桥接（header-only）：公开类型 jpov::Vec/Quaternion ↔ 仓库 geom 类型的
# 显式转换。只在 src/ 内部使用，不进公开头文件（见文件头说明）。
cc_library(
    name = "geom_bridge",
    hdrs = ["geom_bridge.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",
        "//geom/common:vec",
        "//geom/common:quaternion",
    ],
    copts = ["-std=c++20"],
)


# ShaderManager — GLSL shader program 注册/编译/缓存管理
cc_library(
    name = "shader_manager",
    srcs = ["shader_manager.cc"],
    hdrs = ["shader_manager.h"],
    visibility = ["//visibility:public"],
    deps = [
        "@glog_static//:glog",
    ] + select({
        "@platforms//os:windows": [
            "//third_party/gl_loader-mingw:gl_loader",
        ],
        "//conditions:default": [],
    }),
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# DepthError — 深度误差模型（实心 pass 深度纹理 + CSM 阴影比较容差）的共享 GLSL 片段。
# 三份 PBR 片元 + GTAO 共用同一份常量/函数，避免散落各自 FS（见 depth_error.h 注释）。
cc_library(
    name = "depth_error",
    hdrs = ["depth_error.h"],
    visibility = ["//visibility:public"],
    copts = ["-std=c++20"],
)

# EnvSpecular — 环境镜面（IBL specular）的共享 GLSL 片段 + uniform 上传。
# 三份 PBR 片元（object3d / instanced / skinned）共用同一段 GLSL，避免各自拷贝分叉。
cc_library(
    name = "env_specular",
    srcs = ["env_specular.cc"],
    hdrs = ["env_specular.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":shader_manager",
        ":texture_units",
        "@glog_static//:glog",
    ] + select({
        "@platforms//os:windows": [
            "//third_party/gl_loader-mingw:gl_loader",
        ],
        "//conditions:default": [],
    }),
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# CoverageMipmap — 覆盖率保持的 alpha mip 链生成（GL-free、header-only 纯函数）。
# 供 TextureManager 生成 alpha cutout 贴图的 mip 链（防远景叶卡变稀/消失）。
cc_library(
    name = "coverage_mipmap",
    hdrs = ["coverage_mipmap.h"],
    visibility = ["//visibility:public"],
    deps = [
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# TextureManager — GPU 纹理生命周期管理（内存申请/切片上传/mip/去重/释放）
cc_library(
    name = "texture_manager",
    srcs = ["texture_manager.cc"],
    hdrs = ["texture_manager.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:texture_options",

        ":coverage_mipmap",
        "//tools/jpov/interface:cpu_texture",
        "//tools/jpov/interface:id_allocator",
        "@glog_static//:glog",
    ] + select({
        "@platforms//os:windows": [
            "//third_party/gl_loader-mingw:gl_loader",
        ],
        "//conditions:default": [],
    }),
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# MeshManager — CPU MeshData → GPU（VAO + 分离 VBO + EBO）上传/更新/释放
cc_library(
    name = "mesh_manager",
    srcs = ["mesh_manager.cc"],
    hdrs = ["mesh_manager.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:gpumesh",
        "//tools/jpov/interface:id_allocator",
        "//tools/jpov/interface:mesh",
        "@glog_static//:glog",
    ] + select({
        "@platforms//os:windows": [
            "//third_party/gl_loader-mingw:gl_loader",
        ],
        "//conditions:default": [],
    }),
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# TextureUnits — 全渲染器唯一的纹理单元分配表（header-only）。
# 所有 glActiveTexture 引用此表，禁止裸数字；区间重叠由文件内 static_assert 编译期拦截。
cc_library(
    name = "texture_units",
    hdrs = ["texture_units.h"],
    visibility = ["//visibility:public"],
)

# 点光源数据纹理（RGBA32F，255 列 × 3 行）—— 三份 PBR 片元共享。
# 为什么不用 `uniform Light uLights[255]`：NVIDIA 片元级常量寄存器只有 1024 个 vec4，
# 255 盏灯要 1020 个 → error C6020 链接失败（2026-11-01 Windows 真卡）。详见头文件。
cc_library(
    name = "lights_texture",
    srcs = ["lights_texture.cc"],
    hdrs = ["lights_texture.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":shader_manager",
        ":texture_units",
        "//tools/jpov/interface:render_command",
        "@glog_static//:glog",
    ] + select({
        "@platforms//os:windows": [
            "//third_party/gl_loader-mingw:gl_loader",
        ],
        "//conditions:default": [],
    }),
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# CSM 阴影的 GLSL 共享件（单级联单次采样，无 PCF）：雾与条带同一份实现。
cc_library(
    name = "csm_shadow_glsl",
    hdrs = ["csm_shadow_glsl.h"],
    visibility = ["//visibility:public"],
)

# 矩阵小工具（header-only）：4x4 列主序求逆。雾的 froxel 构建与合成趟共用一份。
cc_library(
    name = "matrix_util",
    hdrs = ["matrix_util.h"],
    visibility = ["//visibility:public"],
)

# 透明层契约（header-only POD）：任何 WBO 解算结果喂给合成器的统一形态。
# 见 transparent_layer.h（合成器只认层，不认层是谁生产的）。
cc_library(
    name = "transparent_layer",
    hdrs = ["transparent_layer.h"],
    visibility = ["//visibility:public"],
    deps = ["@glog_static//:glog"],
)

# InstanceBuffer — 一次 Instanced draw 的 per-instance attribute 数据缓冲。
# 实例数据属于「这次 draw」（每帧由调用方给），不属于不可变几何（GPUMesh），
# 故由渲染器持有、跨 draw 复用，draw 前临时挂到 mesh VAO（RAII 配对，见头文件）。
cc_library(
    name = "instance_buffer",
    srcs = ["instance_buffer.cc"],
    hdrs = ["instance_buffer.h"],
    visibility = ["//visibility:public"],
    deps = [
        "@glog_static//:glog",
    ] + select({
        "@platforms//os:windows": [
            "//third_party/gl_loader-mingw:gl_loader",
        ],
        "//conditions:default": [],
    }),
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# OBJLoader — Wavefront .obj 文本 → CPU MeshData 解析
cc_library(
    name = "obj_loader",
    srcs = ["obj_loader.cc"],
    hdrs = ["obj_loader.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:mesh",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# GltfLoader — glTF 2.0 → MeshData + 材质贴图
cc_library(
    name = "gltf_loader",
    srcs = ["gltf_loader.cc"],
    hdrs = ["gltf_loader.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",
        "//tools/jpov/interface:gltf_object",

        "//tools/jpov/interface:mesh",
        "//tools/jpov/interface:pbr_material",
        "//tools/jpov/interface:skeleton_types",
        "//tools/jpov/src:orm_unpack",
        "//third_party/tinygltf",
        "//third_party/stb:stb_image",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# FbxLoader — FBX 骨骼动画源 → FBXClip（CPU 加载, 不碰 GL）
cc_library(
    name = "fbx_loader",
    srcs = ["fbx_loader.cc"],
    hdrs = ["fbx_loader.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",

        "//tools/jpov/interface:animation_clip",
        "//third_party/ufbx-static:ufbx",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# OrmUnpack — ORM 三通道拆包为独立灰度 PNG
cc_library(
    name = "orm_unpack",
    srcs = ["orm_unpack.cc"],
    hdrs = ["orm_unpack.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//third_party/stb:stb_image_write",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# FontManager — 字体加载 / 光栅化 / 图集管理 / 顶点生成
cc_library(
    name = "font_manager",
    srcs = ["font_manager.cc"],
    hdrs = ["font_manager.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:render_command",
        "@glog_static//:glog",
        "//third_party/stb:stb_truetype",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# SkyRenderer — 程序化天光背景（独立轻量 shader，一帧一次）
cc_library(
    name = "sky_renderer",
    srcs = ["skydome/sky_renderer.cc"],
    hdrs = ["skydome/sky_renderer.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":shader_manager",
        "//tools/jpov/interface:render_command",
        "//tools/jpov/interface:camera",
        # 天球折射消费水面波浪法线（part 1），并与水皮共用同一份 uniform 上传
        "//tools/jpov/src/water:water_wave_math",
        "//tools/jpov/src/water:water_wave_uniforms",
        "@glog_static//:glog",
    ] + select({
        "@platforms//os:windows": [
            "//third_party/gl_loader-mingw:gl_loader",
        ],
        "//conditions:default": [],
    }),
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# CloudServer — C2 体积云切片计算服务（当前仅头文件与框架；实现见
# tools/jpov/docs/jpov_cloud_server_design.md）
cc_library(
    name = "cloud_server",
    srcs = ["skydome/cloud_server.cc"],
    hdrs = [
        "skydome/cloud_server.h",
        "skydome/cloud_density_glsl.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        ":shader_manager",
        ":texture_manager",
        "//tools/jpov/interface:cloud_server",
        "//tools/jpov/interface:geom",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# GltfSaver — CPU 资产（MeshData + 材质 + 可选骨架）→ 自洽 .glb（GL-free）
cc_library(
    name = "gltf_saver",
    srcs = ["gltf_saver.cc"],
    hdrs = ["gltf_saver.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",

        ":gltf_loader",
        "//tools/jpov/interface:mesh",
        "//tools/jpov/interface:skeleton_types",
        "//third_party/nlohmann-json:json",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# Renderer — GL FBO + 动态分辨率渲染核心
# GPU/驱动信息查询（需要 active GL context）—— 数据结构在 interface/gpu_info.h，
# 这里只放 GL 侧采样，保证 interface 层不 include 任何 GL 头。
cc_library(
    name = "gpu_info_query",
    srcs = ["gpu_info_query.cc"],
    hdrs = ["gpu_info_query.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:gpu_info",
        "@glog_static//:glog",
    ] + select({
        "@platforms//os:windows": [
            "//third_party/gl_loader-mingw:gl_loader",
        ],
        "//conditions:default": [],
    }),
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# 只要**头**的一个 target：MeasureOverlayExtent() / 字模表都是 GL-free 的纯数据/纯函数，
# 让纯 CPU 单测（test/debug_overlay:overlay_extent_test）能不链 GL 也不链 glog 地验证它们。
cc_library(
    name = "debug_overlay_headers",
    hdrs = [
        "debug_overlay/debug_overlay_renderer.h",
        "debug_overlay/debug_font8x8.h",
    ],
    visibility = ["//visibility:public"],
    copts = ["-std=c++20"],
)

# debug HUD 的内置 8x8 点阵字体绘制（自带 GL_R8 图集，零外部字体文件依赖）。
cc_library(
    name = "debug_overlay_renderer",
    srcs = ["debug_overlay/debug_overlay_renderer.cc"],
    hdrs = [
        "debug_overlay/debug_overlay_renderer.h",
        "debug_overlay/debug_font8x8.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        ":debug_overlay_headers",
        "@glog_static//:glog",
    ] + select({
        "@platforms//os:windows": [
            "//third_party/gl_loader-mingw:gl_loader",
        ],
        "//conditions:default": [],
    }),
    copts = ["-std=c++20"],
    linkstatic = 1,
)

cc_library(
    name = "renderer",
    srcs = ["renderer.cc"],
    hdrs = ["renderer.h", "blue_noise.h"],
    data = ["//tools/jpov/fonts:all_fonts"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/src/csm_v2:csm_v2",
        "//tools/jpov/interface:geom",

        "//tools/jpov/src/water:water_underwater_shading",
        "//tools/jpov/src:debug_overlay_headers",
        "//tools/jpov/src:instance_buffer",
        "//tools/jpov/src:transparent_layer",

        ":debug_overlay_renderer",
        ":font_renderer",
        ":primitives2d_renderer",
        ":plate2d_renderer",
        ":mesh_manager",
        ":object3d_renderer",
        ":instanced_renderer",
        ":instanced_object_attrs",
        ":lights_texture",
        ":primitives3d_renderer",
        "//tools/jpov/src/skeleton:skeleton_renderer",
        ":shader_manager",
        ":sky_renderer",
        ":env_specular",
        "//tools/jpov/src/ssr:ssr_opaque_reflection",
        "//tools/jpov/src/ssr:ssr_chain",        # 水皮自己的 SSR 装置实例
        "//tools/jpov/src/ssr:ssr_params",       # SsrConfig → SsrParams（唯一一份）
        "//tools/jpov/src/fog:fog_composite_renderer",
        "//tools/jpov/src/fog:fog_renderer",
        "//tools/jpov/src/particles:particle_renderer",
        "//tools/jpov/src/water:water_medium_math",   # 水体介质（场的第二个来源）
        "//tools/jpov/src/water:water_skin_renderer",  # 水皮（界面层）
        "//tools/jpov/src/water:water_skin_v2_renderer",  # 水皮 V2（多法线采样），与 V1 二选一
        "//tools/jpov/src/water:water_refraction_warp",         # 背景 HDR 的折射重采样
        "//tools/jpov/src/water:water_refraction_warp_mask",    # 折射扭曲 mask
        "//tools/jpov/src/strip:strip_renderer",
        "//tools/jpov/src/smaa:smaa_renderer",
        "//tools/jpov/src/ao:ao_renderer",
        "//tools/jpov/src/outlier_lut:outlier_lut_renderer",
        ":texture_manager",
        ":gltf_loader",
        ":orm_unpack",
        "//tools/common:utils",
        "//tools/jpov/src/skeleton:skeleton",
        "//tools/jpov/interface:camera",
        "//tools/jpov/interface:frame_timing",
        "//tools/jpov/interface:render_command",
        "//tools/jpov/interface:window_info",
        "//tools/jpov/interface:gltf_object",
        "//tools/jpov/interface:text3d_util",
        "//geom/common:common",
        "@glog_static//:glog",
        "//third_party/stb:stb_image",
        "//third_party/stb:stb_image_write",
    ] + select({
        "@platforms//os:windows": [
            "@glfw_mingw//:glfw",
            "//third_party/gl_loader-mingw:gl_loader",
        ],
        "//conditions:default": ["@glfw_static//:glfw"],
    }),
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# FontRenderer — 字体 2D 渲染（注册/atlas/DrawText2D）
cc_library(
    name = "font_renderer",
    srcs = ["font2d/font_renderer.cc"],
    hdrs = ["font2d/font_renderer.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":font_manager",
        ":primitives3d_renderer",
        "//tools/jpov/interface:render_command",
        "@glog_static//:glog",
    ] + select({
        "@platforms//os:windows": [
            "//third_party/gl_loader-mingw:gl_loader",
        ],
        "//conditions:default": [],
    }),
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# Object3DRenderer — PBR DrawObject3D + Tile Forward 光照
cc_library(
    name = "object3d_renderer",
    srcs = ["object3d/object3d_renderer.cc"],
    hdrs = ["object3d/object3d_renderer.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/src/csm_v2:csm_v2",
        ":mesh_manager",
        ":shader_manager",
        ":texture_manager",
        ":texture_units",
        ":env_specular",
        ":depth_error",
        "//tools/jpov/interface:render_command",
        "//tools/jpov/interface:camera",
        "//tools/jpov/src/water:water_underwater_shading",
        "@glog_static//:glog",
    ] + select({
        "@platforms//os:windows": [
            "//third_party/gl_loader-mingw:gl_loader",
        ],
        "//conditions:default": [],
    }),
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# InstancedObjectAttrs — 静态实例渲染器的 per-instance 属性布局 spec（header-only）。
# 独立于蒙皮布局（instance_buffer.h 的 kInstance*AttrSpec）：绘制端据此构造 InstanceBuffer，
# 测试据此守住布局自洽。见头文件顶部「为什么单开一套」。
cc_library(
    name = "instanced_object_attrs",
    hdrs = ["instanced/instanced_object_attrs.h"],
    visibility = ["//visibility:public"],
    deps = [":instance_buffer"],
)

# InstancedObjectRenderer — 静态模型批量实例渲染（DrawInstancedObject）+ 实例阴影。
# 独立子渲染器，与 Object3DRenderer / SkeletonRenderer 在 renderer 层面平级、互不依赖。
# 定位：全盘接管并升级 Object3DRenderer 的静态 PBR 能力为「同 mesh 摆 N 份 = 一次
# instanced draw」；过渡期**刻意复制** Object3DRenderer 的 PBR/阴影片元与光照 uniform
# 上传（见头文件的过渡期同步约定）。摆放走 per-instance attribute（InstanceBuffer 基建）。
cc_library(
    name = "instanced_renderer",
    srcs = ["instanced/instanced_object_renderer.cc"],
    hdrs = ["instanced/instanced_object_renderer.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/src/csm_v2:csm_v2",
        ":instance_buffer",
        ":mesh_manager",
        ":shader_manager",
        ":texture_manager",
        ":texture_units",
        ":env_specular",
        ":depth_error",
        "//tools/jpov/interface:render_command",
        "//tools/jpov/interface:camera",
        "//tools/jpov/src/water:water_underwater_shading",
        "@glog_static//:glog",
    ] + select({
        "@platforms//os:windows": [
            "//third_party/gl_loader-mingw:gl_loader",
        ],
        "//conditions:default": [],
    }),
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# Primitives3DRenderer — 3D 图元渲染（三角形/条带/线段/文本）+ MVP 矩阵构建
cc_library(
    name = "primitives3d_renderer",
    srcs = ["primitives3d/primitives3d_renderer.cc"],
    hdrs = ["primitives3d/primitives3d_renderer.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:geom",

        "//tools/jpov/interface:render_command",
        "//tools/jpov/interface:camera",
        "@glog_static//:glog",
    ] + select({
        "@platforms//os:windows": [
            "//third_party/gl_loader-mingw:gl_loader",
        ],
        "//conditions:default": [],
    }),
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# Primitives2DRenderer — 2D 图元绘制（Rect/Circle/Polyline/RoundRect/FillRect/Arc/Strip2D/Image2D）
cc_library(
    name = "primitives2d_renderer",
    srcs = ["primitives2d/primitives2d_renderer.cc"],
    hdrs = ["primitives2d/primitives2d_renderer.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":texture_manager",
        "//tools/jpov/interface:render_command",
        "@glog_static//:glog",
    ] + select({
        "@platforms//os:windows": [
            "//third_party/gl_loader-mingw:gl_loader",
        ],
        "//conditions:default": [],
    }),
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# Plate2DRenderer — SDF 支配的 2D 板材（圆角矩形 + 边框剖面 + 材质平铺/翻书）
# 一份着色器、一块 quad，形状/边框/材质全在片元里算。见 src/plate2d/plate2d_renderer.h。
cc_library(
    name = "plate2d_renderer",
    srcs = ["plate2d/plate2d_renderer.cc"],
    hdrs = ["plate2d/plate2d_renderer.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":texture_manager",
        "//tools/jpov/interface:render_command",
        "@glog_static//:glog",
    ] + select({
        "@platforms//os:windows": [
            "//third_party/gl_loader-mingw:gl_loader",
        ],
        "//conditions:default": [],
    }),
    copts = ["-std=c++20"],
    linkstatic = 1,
)

# JPOVAudio 合成器核心 + 门面（M1：GL-free；空设备后端）
# 设计见 docs/jpov_audio_design.md；接口在 interface/audio.h。
cc_library(
    name = "audio",
    srcs = [
        "audio/audio.cc",
        "audio/mixer.cc",
        "audio/wav_io.cc",
    ],
    hdrs = [
        "audio/audio_clip.h",
        "audio/mixer.h",
        "audio/wav_io.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        "//tools/jpov/interface:audio",
        "@glog_static//:glog",
    ],
    copts = ["-std=c++20"],
    linkstatic = 1,
)
