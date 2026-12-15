# JPOV Pass Timing —— per-pass CPU / GPU 耗时统计（debug string 表格）

## 1. 目的

在 debug HUD（F3）里加一张**每 pass 的耗时表**：每个渲染 pass 的 CPU 侧耗时、GPU（设备）侧
耗时，加上本帧 JPOV 总耗时。用于定位「这一帧卡在哪个 pass、哪一端」。

**不做柱状图**（先用整齐文本表验收）；数据齐了之后柱状图只是渲染问题。

## 2. 测什么：三个量

| 量 | 含义 | 手段 |
|---|---|---|
| CPU time | CPU 从「开始发这 pass 的命令」到「发完」的墙钟 | `std::chrono::steady_clock::now()` |
| GPU time | GPU 真正执行这 pass 命令的时间 | `glBeginQuery/glEndQuery(GL_TIME_ELAPSED)`，延迟 N 帧读回 |
| frame total | 一帧 JPOV 从进到 Render() 返回的墙钟（**不含 HUD**：HUD 依赖本表，只能画在快照之后） | `RunOnceInternal` 头尾 `now()` |

**关键区别**（见 2026-11-30 与 Danis 讨论）：GL 命令默认异步，CPU 计时测的是「提交时间」，
**不含** GPU 执行时间；`总耗时 − ΣCPU` 得不到 GPU 时间。GPU 端只能靠 timer query。

## 3. 统计口径

- **CPU time**：每帧都能拿到，直接入 EMA。
- **GPU time**：timer query 结果**延迟 2 帧读回**（第 0 帧发 query，第 2 帧读，那时 GPU 早执行完，
  `GL_QUERY_RESULT_AVAILABLE` 恒真，不阻塞）。显示的是 2 帧前的值，对性能调试无所谓。
- **多帧统计**：两端都用**指数滑动平均（EMA，α=0.1）**，稳定、可比、抗 GPU 频率抖动。
  pass 本帧没跑（没开 SSR / 没粒子）→ 不更新 EMA（避免衰减到 0），显示 `-`。

## 4. Pass 清单（最新 main，16 个，执行顺序）

| # | pass | 触发条件 | 实心/透明 |
|---|---|---|---|
| 1 | `shadow` | `eff_sun` 有值 | **实心 ①**（深度预 pass） |
| 2 | `sky` | `cmds.sky` | —（天光 + env cubemap） |
| 3 | `instanced` | 有 `instanced_object` | **实心 ②**（静态批量实例） |
| 4 | `object3d` | 有 `object3d` / 调试图元 | **实心 ③**（常规 object3d + primitives3d） |
| 5 | `skeleton` | 有 `skinned_mesh` | **实心 ④**（蒙皮） |
| 6 | `ssr_opaque` | `cmds.ssr.enabled` | **实心 ⑤**（实心 SSR） |
| 7 | `ao` | `cmds.ao.enabled` | 后处理（GTAO 高精度 + 同面降噪，可半分辨率） |
| 8 | `particle` | 有粒子 | 透明（画进 WBO） |
| 9 | `strip` | 有条带批 | 透明（**独立统计**） |
| 10 | `water_skin` | `cmds.water.skin` | 透明（V1/V2；**含水皮 SSR**，见 §5） |
| 11 | `fog_build` | `run_fog` | —（雾场烘焙） |
| 12 | `composite` | `run_medium_composite` | —（统一合成趟） |
| 13 | `highlight` | `cmds.highlight_style` | 后处理 |
| 14 | `bloom` | `cmds.bloom.enabled` | 后处理 |
| 15 | `tone_map` | HDR 路径恒有 | 后处理（含 SMAA） |
| 16 | `2d` | 有 2D 指令 | 2D |

原「object3d」一个 pass 按 renderer 拆成三个：`instanced` / `object3d` / `skeleton`。
「实心」= `shadow` / `instanced` / `object3d` / `skeleton` / `ssr_opaque`，各自独立统计
（实现细节不同：深度-only / 实例 PBR / 常规 PBR / 蒙皮 PBR / 屏幕空间反射）。
primitives3d（triangle3d/strip3d/line3d/text3d）归入 `object3d` 桶：同属「常规不透明 3D」
且是 debug 图元、极少用，不单列。

## 5. 为什么水皮 SSR 并进水皮（`water_skin`），不单列

水皮 V2 的 SSR（query 趟 → `water_ssr_chain_.Render` → 着色趟）在代码里**内嵌在水皮 V2 分支内**，
与 `water_skin_v2_renderer_.Draw` 形成嵌套。`GL_TIME_ELAPSED` 的 query **不能嵌套**（begin/end
重叠是未定义行为）。所以不单列，一并算进 `water_skin`。要单列得把水皮 V2 拆成三段不相交的
GPU 段（或用 `glQueryCounter(GL_TIMESTAMP)` 打点算差），成本不值当，留待需要时再做。

## 6. 实现结构

- `interface/frame_timing.h`（GL-free）：`PassId` 枚举 + `PassTiming`（name/cpu_ms/gpu_ms/active）
  + `FrameTiming`（固定 16 槽 + `total_ms`）。可脱离 GL context 单测。
- `renderer.h/cc`：`Renderer` 持有 `FrameTiming` 累计器（CPU 起点时间戳 + 每 pass 的 GPU query
  池），`Render()` 里每 pass 前后打点；`frame_timing()` 返回快照。
- `jpov.cc`：`RunOnceInternal` 把 `renderer_->frame_timing()` 拷进 `debug_`，并填 `total_ms`。
- `debug_info.cc`：`DebugString()` 末尾追加一张对齐表。

## 7. 表格格式（示例，对齐）

```
PASS        CPU      GPU
shadow      0.12    0.88
sky         0.31    0.42
instanced   0.35    1.10
object3d    1.02    3.41
skeleton    0.44    1.35
ssr_opaque  0.42    2.07
particle    0.08    0.55
strip       0.18    1.15
water_skin  0.22    1.80
fog_build   0.15    0.90
composite   0.30    1.20
highlight   -       -
bloom       -       -
tone_map    0.05    0.60
2d          0.03    0.02
TOTAL 16.71ms
```

没跑的 pass 显示 `-`。数值单位 ms，保留两位小数。GPU 端在读回前（前 2 帧）显示 `-`。

## 8. 为什么这样开销可忽略

- CPU：每 pass 两次 `steady_clock::now()`（~20ns），15 pass ≈ 30 次 < 1μs。
- GPU：query 只是命令流里的标记点，零开销；读回延迟 2 帧 + `AVAILABLE` 轮询，不阻塞、不强制同步。
- 整表只在 `DebugString()` 里拼字符串，几 μs。

## 9. 平台

- Linux（llvmpipe / 真卡）：`<GL/glext.h>` 直接有 query 函数；llvmpipe 支持 GL 4.5 核心
  ⇒ `GL_TIME_ELAPSED` 可用。
- Windows/MinGW：`third_party/gl_loader-mingw` 需补 `glGenQueries` / `glDeleteQueries` /
  `glBeginQuery` / `glEndQuery` / `glGetQueryObjectuiv` 五个函数指针 + 别名宏（gl_loader.c 同款套路）。
