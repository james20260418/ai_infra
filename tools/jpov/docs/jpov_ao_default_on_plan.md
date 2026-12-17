# JPOV GTAO 默认开启：分析 + 改动列表

> 状态：**已落地（2026-12-17，PR #309）**。
> 最终配置：GTAO `kAoRadiusM=1.0 m` + 同面双边模糊 3 遍（`kAoBlurIterations=3`）+ 半分辨率；
> `AoConfig::enabled` 默认 **true**（`RenderCommandList::ao` 不再是 optional）——
> 所有 3D 不透明 draw（object3d/skinned/instanced）且 HDR 的帧**默认带 AO**；
> 纯 2D / 无 3D draw / LDR 路径自动跳过（LDR 路径会给一次 warning）。
> 按 §3.2「保持关」的标定 gold 已显式 `cmds.ao.enabled = false`（object3d 纯色、text3d depth/alpha 等）。
> 背景：GTAO 高精度 + 同面双边降噪 + 半分辨率已合入（PR #308，`AoConfig{enabled, blur, half_res}`）。
> 目标：把它定位成 **CSM 级别的基础特性** —— 3D 场景默认带 AO，新加的功能（viewer / release demo / gold）
> 必须带着 GTAO 看效果。

## 0. 结论摘要

- **开（默认）**：所有默认 HDR 的 3D 不透明场景 —— 12 个开发期 viewer + 11 个 release demo +
  约 **28 组 3D 场景 gold**（含其 gold test 的重出）。
- **不开（或被隔离）**：2D/UI/文字、纯后处理、材质/光照标定单测、纯色几何、LDR 路径（`tone_mapping=false` 跑不了 AO）。
- **改动量**：viewer/demo 侧约 **22 个文件各 1 行**（`cmds->ao = jpov::AoConfig{/*enabled=*/true}`）；
  gold 侧 ~28 个 generator/公共 header + 重出对应 PNG（约 40+ 张）；另有 2 个决策项（见 §5）。
- **成本提醒**：llvmpipe 1280×720 下默认档（半分辨率 + blur）AO pass ≈ **62 ms cpu / 52 ms gpu**
  （dark_side 场景实测），release demo 的「30 fps @ llvmpipe」预算会被它吞掉 —— 见 §5 决策 1。

## 1. 判定口径

| 建议 | 条件 |
|---|---|
| **默认开** | 3D 不透明几何（object3d / gltf / instanced / skeleton / primitives3d）+ 有环境光/天光或一般照明；画面本身就是验收对象 |
| **保持关（功能隔离）** | 测试目标与 AO 无关且 AO 会污染对比：材质/光照标定、阴影 PCF A/B、拾取/高亮 ID、纯后处理、纯色几何 |
| **不能开（前置条件）** | `tone_mapping=false`（LDR 路径）；AO 需要 HDR + MRT#1 场景深度 |
| **非 3D** | 2D / UI / 文本 / plate2d（不开，也不跑 AO pass） |

开启方式（建议先逐文件，不改变渲染器全局默认，便于按批验收）：

```cpp
// OneIteration 里（已有 tone_mapping = true / 默认 true）
cmds->ao = jpov::AoConfig{/*enabled=*/true};   // blur / half_res 用默认 true
```

> 备选机制见 §6（R3：`RenderCommandList` 全局默认开，像 CSM 一样不可忘）。本列表按**逐文件**方式整理，
> 后续可以在机制上再升级。

## 2. 需要开 GTAO 的 viewer / demo

### 2.1 开发期 viewer（tools/jpov/demo + 工具）

| # | 文件（改动点） | 目标 | 说明 |
|---|---|---|---|
| 1 | `demo/viewer_app.h`（`OneIteration`，tone_mapping 附近） | `jpov_model_viewer` | 模型查看器（3D + 天空/太阳） |
| 2 | `demo/skylight_viewer_app.h` | `jpov_skylight_viewer` | 天光标定场 |
| 3 | `demo/fog_viewer_app.h` | `jpov_fog_viewer` | 地面 + 橡树 + 雾 |
| 4 | `demo/particle_viewer_app.h` | `jpov_particle_viewer` | 地面 + 燃料块 + 粒子（不透明部分吃 AO） |
| 5 | `demo/strip_viewer_app.h` | `jpov_strip_viewer` | 三场景（地面/方块/树/玻璃缸），半透明条带之外的不透明物 |
| 6 | `demo/soft_mesh_viewer_app.h` | `jpov_soft_mesh_viewer` | 软体网格 + 地面 |
| 7 | `demo/fbx_viewer/fbx_viewer_app.h` | `jpov_fbx_viewer` | 火柴人 + 标准晴天布景 |
| 8 | `demo/jpov_pick_highlight_viewer.cc` | `jpov_pick_highlight_viewer` | 3D 场景（拾取/高亮本身不受 AO 影响：pick pass 在 AO 之前） |
| 9 | `clothing/clothing_tool_app.h` | `jpov_clothing_tool` | 穿衣工具（人体 + 衣服 + 地面） |
| 10 | `model_editor/model_editor_app.h` | `jpov_model_editor` | 模型编辑器（3D 场景 + 裁剪面） |
| 11 | `tools/vegetation_tool_v2/viewer/vegetation_v2_app.cc` | `jpov_vegetation_v2_viewer` | 植被查看器 |
| 12 | `demo/dark_side_viewer_app.h` | `jpov_dark_side_viewer` | **已开**（PR #308，基准场景） |

> 注意耦合：`FbxViewerApp` / `StripViewerApp` / `ClothingToolApp` 被 gold generator 直接复用 ——
> 改这些 app 会同时改变对应 gold，必须在同一批里重出 gold（见 §3）。
> `demo/jpov_model_viewer_smoke.cc` 只是通路 smoke（无 gold 对比）：建议也开，可选。

### 2.2 Release demos（tools/jpov/release_demos，全部 3D）

| # | demo | 文件 | 说明 |
|---|---|---|---|
| 1 | `skylight` | `skylight/skylight_demo.cc` | 天光标志 demo |
| 2 | `ssr-mirror` | `ssr-mirror/ssr-mirror_demo.cc` | 地面 SSR + 场景 |
| 3 | `water` | `water/water_demo.cc` | 海面 + 船 + 蓝人 + 水下 |
| 4 | `lighting` | `lighting/lighting_demo.cc` | 材质阶梯 + 点光 + 阴影 A/B |
| 5 | `fog` | `fog/fog_demo.cc` | 局部 box 雾 + 实体 |
| 6 | `particles` | `particles/particles_demo.cc` | 火/烟/余烬 + 实体 |
| 7 | `strip` | `strip/strip_demo.cc` | 条带 + 场景 |
| 8 | `model` | `model/model_demo.cc` | glTF 模型（**注意**：文件里有 `m.ao` 材质字段，和 AoConfig 无关） |
| 9 | `picking` | `picking/picking_demo.cc` | 拾取/高亮 |
| 10 | `instancing` | `instancing/instancing_demo.cc` | 实例化场景 |
| 11 | `sp_ui` | `sp_ui/sp_ui_demo.cc` | 3D 场景做背景的 sp_ui demo |

> 这 11 个 release demo 不经过 Bazel（`build_demo.sh` + `export_dist.sh`），改动要逐个用脚本编译验证；
> `--capture` 出图后可肉眼核对 AO。见 §5 决策 1（性能/开关）。

### 2.3 不需要 GTAO 的 demo（保持现状）

`jpov_demo`、`jpov_polyline_demo`、`jpov_polyline_verify`、`jpov_screenshot_demo`、`jpov_text_demo`、
`jpov_ui_demo`、`jpov_sp_ui_demo`、`viewer_output` 等：2D/UI/文本/截图类，无 3D 场景深度（或无 HDR 需求）。
`tools/jpov/test/jpov_integration_test/minimal_skylight_viewer.cc`：CI 截图 smoke（非 gold 对比），
建议开但非必须（会多 ~50 ms/张，CI 截图预算允许就开）。

## 3. 需要开 GTAO 的 gold（生成器 + gold test 重出）

**规则**：generator 与 test 共用 `*_gold_common.h` 的场景 → 只改 common/生成器入口一处；
重出后用对应 gold test 复核（逐字节/逐像素类会直接通过；阈值/光照均值类要重点看，见 §4）。

### 3.1 场景型 gold（建议默认开，重出 gold）

| 目录 | generator target（`bazel run //tools/jpov/test/<dir>:<target>`） | gold 产物（重出/提交） |
|---|---|---|
| object3d | `jpov_scene_gold_generator` | `object3d/scene_1280x720.png`（+ `jpov_scene_gold_test`） |
| object3d | `jpov_scene_in_sun_gold_generator` | `object3d/scene_in_sun_1280x720.png` |
| object3d | `jpov_box_gold_generator` | `object3d/box_1280x720.png` |
| object3d | `jpov_instanced_object_gold_generator` | `object3d/instanced_object_1280x720.png` |
| object3d | `jpov_gltf_lantern_gold_generator` | `object3d/lantern_1280x720.png` |
| object3d | `jpov_gltf_pliers_gold_generator` | `object3d/pliers_1280x720.png` |
| object3d/skydome | `jpov_standard_sunny_day_gold_generator` | `object3d/skydome/standard_sunny_day_1280x720.png` |
| object3d/skydome | `jpov_sun_path_gold_generator` | `object3d/skydome/sun_path_*.png` |
| object3d/skydome | `jpov_sun_path_bloom_gold_generator` | `object3d/skydome/sun_path_bloom_1.png`、`sun_path_nobloom_1.png` |
| object3d/skydome | `jpov_pick_highlight_sunny_gold_generator` | `object3d/skydome/pick_highlight_sunny_1280x720.png` |
| object3d | `jpov_sun_shadow_gold_generator` | `object3d/sun_shadow_1280x720.png`（阴影标定，建议**待定**，见 §5 决策 2） |
| object3d | `jpov_pcf_shadow_gold_generator` | `object3d/pcf_golden_spiral_1280x720.png`（阴影 PCF A/B，建议**待定/关**，见 §5 决策 2） |
| object3d | `jpov_pick_highlight_gold_generator` | `object3d/pick_highlight_1280x720.png`（拾取/高亮，建议**待定**，见 §5 决策 2） |
| skeleton | `jpov_skeleton_gold_generator` | skeleton gold（3D 蒙皮 + object3d 对照） |
| skeleton | `jpov_bone_mesh_gold_generator` | skeleton gold（火柴人） |
| skeleton | `jpov_asset_skeleton_gold_generator` | skeleton gold（glb/fbx 资产骨架） |
| fbx_viewer | `jpov_fbx_pose_gold_generator` | fbx_viewer gold（**与 FbxViewerApp 耦合**） |
| clothing | `clothing_lag_gold_generator` | clothing gold（**与 ClothingToolApp 耦合**） |
| fog | `jpov_fog_gold_generator` | `fog/fog_godray_1280x720.png` |
| fog | `jpov_fog_pointlight_gold_generator` | `fog/fog_pointlight_1280x720.png` |
| particles | `particle_gold_generator` | `particles/particle_fire_smoke_ember_1280x720.png`、`..._soft...png` |
| strip | `strip_gold_generator` | `strip/strip_demo_1280x720.png` 等（**与 StripViewerApp 耦合**） |
| strip | `strip_scene_gold_generator` | `strip/strip_scene_*` |
| water | `jpov_water_gold_generator` | `water/water_gold_<case>_1280x720.png`（4 机位） |
| water | `jpov_water_skin_gold_generator` | `water/water_skin_gold_<case>_1280x720.png`（6 机位） |
| ssr | `jpov_ssr_gold_generator` | `ssr/ssr_gold_<case>_1280x720.png`（12 组合） |
| vegetation_v2 | `jpov_vegetation_v2_gold_generator` | `vegetation_v2/vegetation_v2_leaf_1280x720.png` 等（cards debug 视图可显式关） |
| vegetation_wind | `vegetation_wind_gold_generator` | `vegetation_wind/vegetation_wind_*.png`（3 张） |

### 3.2 保持关（隔离/标定/纯色/LDR）

| 目录 | target / 文件 | 原因 |
|---|---|---|
| primitives2d / font2d / plate2d / sp_ui | 全部 gold | 2D / UI / 文本 |
| primitives3d | `jpov_cube3d_gold_generator`、`jpov_strip3d_gold_generator`、`jpov_text3d_gold_generator` | 纯色/无光照几何；`text3d` 还是 `tone_mapping=false` |
| object3d | `jpov_pbr_cube_normal_gold_generator`、`..._mr_...`、`..._mr_ea_...`、`jpov_repeated_mrquad_gold_generator` | 材质/法线/贴图标定，AO 会扰动逐像素阈值 |
| object3d | `jpov_specular_bandwidth_gold_generator`、`jpov_point_specular_gold_generator` | 镜面带宽标定 |
| object3d | `jpov_object3d_gold_generator` | 纯色（`object_use_default_color`）链路 |
| object3d | `text3d_depth_alpha_gold_generator` | 3D 文字 depth/alpha 排序测试 |
| clothing | `clothing_tint_gold_generator` | `tone_mapping=false`（LDR；前置条件不满足） |
| postprocess | `final_adjust_gold_generator`、`grade_gold_generator`、`exposure_gold_test` | 后处理隔离（pliers 场景仅作基底） |
| postprocess | `jpov_smaa_test` / `jpov_outlier_lut_test` / `srgb_encode_anchor_test` | 非场景 gold/锚点测试 |

## 4. 改动执行顺序（建议）

1. **机制/API 就绪**（可选）：若确认要「像 CSM 一样不可忘」，先把默认口径定下来（§6 R3）。
2. **dev viewers**：改 §2.1 的 12 个文件（1 行/个），`bazel build //tools/jpov:all`，
   逐个 `--capture` 目检（或 headless 截图）确认 AO 生效、无黑边。
3. **release demos**：改 §2.2 的 11 个文件，逐个 `build_demo.sh` + `--capture` 确认（受 §5 决策 1 影响）。
4. **gold 场景批**：按 §3.1 分组改 common/生成器 → 用 generator 重出 → 跑对应 gold test；
   - 逐字节/逐像素类：重出后必须通过；
   - 阈值类（如 `jpov_scene_gold_test` 的 8×8 光照均值阈值、其他 `threshold` 档）：先跑再按实测重标，**不要为了让 red 变绿去放宽闸门**（见 SSR 文档先例）。
   - **耦合项**：`FbxViewerApp` / `StripViewerApp` / `ClothingToolApp` 的 gold 会随 §2.1 一起变，别漏。
5. **规范落点**：给 `tools/jpov/release_demos/README.md` 的行事标准加一条：
   「3D demo 默认带 GTAO（`AoConfig{enabled=true}`）；新增 3D 功能必须带 AO 出图验收」。
6. **回归**：`bazel test //tools/jpov/test/...`（gold 全量）+ 抽样 viewer `--capture` 对比。

## 5. 需要 Danis 定的两件事

1. **release demo 的 llvmpipe 性能预算怎么处理？**
   - 现状：AO 默认档（半分辨率+blur）在 1280×720 llvmpipe ≈ 62 ms cpu / 52 ms gpu（dark_side 实测，半分辨率已是最省档）。
   - 选项 A：照默认开，接受 llvmpipe 交互帧率下降（真卡开销小）；HUD 能看到 ao 的 ms。
   - 选项 B：release demo 默认开 AO，但面板给「AO 开/关」开关（用户可关）——需要给 demo 面板加一行；
   - 选项 C：release demo 暂缓，先在 dev viewer + gold 开。
2. **§4 里标「待定」的 3 个 gold**（`sun_shadow` / `pcf_shadow` / `pick_highlight`）：开还是保持关？
   （它们是场景图但同时承担阴影/拾取标定，AO 会进入对比。）

## 6. 机制建议（R1~R3）

- **R1（本列表默认采用）**：每个 app/gold 显式写 `cmds->ao = jpov::AoConfig{/*enabled=*/true};`。
  优点：逐文件、可按批验收、不碰无关测试；缺点：新 demo 靠 checklist 记住。
  可顺手加一个可读性 helper：`jpov::AoConfig{/*enabled=*/true}` 已够短；若要更明确可加 `AoConfig::On()`。
- **R2**：在 `RenderCommandList` 加 `bool ao_default_on` 之类全局默认，app 不设时自带 AO。
  改动小但会波及全部测试（2D/后处理/LDR 全要显式关），blast radius 大。
- **R3（最像 CSM）**：`RenderCommandList::ao` 由 `optional` 改成默认构造的 `AoConfig`（enabled 默认 true），
  Renderer 在 HDR 路径自动跑；LDR 路径显式 `CHECK` 提示；无 3D draw 的帧跳过 AO（省 2D 帧成本）。
  **代价**：所有未显式关闭的现存 gold/单测首帧都可能变 → 需要一次性全量重出 + 逐项复核（含大量阈值/ID 测试）。
  建议等 §2/§3 落地稳定后，再评估是否升级到 R3。

## 7. 附：当前状态（合入基线）

- PR #308 已合入 main（`f497abc3`）：`AoConfig{enabled=false, blur=true, half_res=true}`；
  默认 `enabled=false` = 完全零回归；**只有 `jpov_dark_side_viewer` 显式打开了 AO**。
- 本文件是分析与改动列表；改动（§2/§3）随后按批提交。
