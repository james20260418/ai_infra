# SSR hint 橙色像素测试工具（jpov_ssr_orange_viewer）

独立于 skylight viewer 的专用测试工具：只做一件事 —— 在固定场景/机位下统计
SSR hint 四色状态（重点**橙色**）像素数，作为持续压橙色的 issue-driven 基线。

## 为什么单独做

- **与 skylight viewer 解耦**：独立二进制 `//tools/jpov:jpov_ssr_orange_viewer`，
  不依赖 `SkylightApp` / `skylight_viewer_app.h`，没有 UI/交互，也不往
  `jpov_skylight_viewer` 里加 capture 分支。
- **SSR 测试配置统一管理**：整套测试只有一个 `jpov::SsrConfig`
  （`DefaultSsrTestConfig()`），实心镜面（`cmds.ssr`）与水皮（`water.ssr`）
  共用同一份对象；不再经过两套 app 默认值，避免“改了一边没改另一边”。
- **场景配置硬编码**：三套固定场景（镜面地板 / 海面 / SSR Mirror demo 视角）+ 9 个固定机位全部写在
  `tools/jpov/demo/jpov_ssr_orange_viewer.cc` 里。前两套零外部资产；SSR Mirror demo 用例
  复用 demo 的两份 glb 资产（`assets/mixamo_male.glb`、`assets/willow_small.glb`，
  由构建脚本拷贝；从仓库根直接跑也能通过相对路径回退找到）。

## 用法

```bash
# 构建（Linux + Windows 产物落到 output/jpov_ssr_orange_viewer/）
./tools/jpov/build_jpov_ssr_orange_viewer.sh

# 或直接 bazel
bazel build //tools/jpov:jpov_ssr_orange_viewer

# 运行（headless；需要 DISPLAY 或 xvfb-run）
./bazel-bin/tools/jpov/jpov_ssr_orange_viewer --out output/ssr_orange_suite

# 扫参数：--set key=value 可重复，作用在统一 SSR 配置上（实心 + 水皮同时生效）
./bazel-bin/tools/jpov/jpov_ssr_orange_viewer --out output/ssr_orange_sweep \
    --set max_ray_pixels=90 --set resolution_scale=0.25
```

输出（`<out_dir>/`）：

- `<case>.png`：干净状态图（只剩状态色/黑底；水皮已用纯红水面 mask 清掉非水面像素）
- `ssr_orange_report.txt`：每 case 的 green/red/blue/orange 计数、orange/colored、
  orange/frame% 与 TOTAL
- `ssr_orange_config.txt`：本次生效的统一 SSR 配置（复现/对比基线时看它）

## 测试集（9 cases，config 全一致）

| case | 场景 | 机位（phi / theta / R） |
|---|---|---|
| `ground_mirror_graze` | 镜面地板 | 12° / 34° / 45 m |
| `ground_mirror_topdown` | 镜面地板 | 63° / 34° / 40 m |
| `tree_mirror` | 镜面地板 + 树 | 11.5° / 34° / 12 m |
| `water_near_45deg_5m` | 海面 | 45° / 34° / 7.07 m |
| `water_far_25deg_20m` | 海面 | 25° / 34° / 20 m |
| `water_graze_10deg_18m` | 海面 | 10° / 34° / 18 m |
| `water_topdown_60deg_40m` | 海面 | 60° / 34° / 40 m |
| `water_ship_20deg_25m` | 海面 | 20° / 34° / 25 m |
| `ssr_mirror_demo_view` | SSR Mirror 四段地面 + 树/人/道具 | 截图中机位：pos (-26.5629272, 8.9114404, -15.135931) → target (0,1,-1)，fov 45° |

前 8 个 case 的场景/光照/水面参数按原 skylight 场景 1 / 场景 4 的硬编码值复刻；
外部 glb 资产用等价尺寸的方块代理替代（橡树 → 方块树，荷兰帆船 → 方块帆船），
保证工具自包含。第 9 个 `ssr_mirror_demo_view` 直接复刻 release `ssr-mirror` demo
（四段地面 + 道具 + 柳树 + 蓝人），相机取截图中 orbit 机位，资产复用 demo 的两份 glb。
因此基线数字与早期合在 skylight viewer 里的版本不完全相同。

## 统计口径

- 实心镜面：`cmds.ssr = test_ssr_`（copy 里只加 `debug_coverage=3` 直出 SSR
  辐亮度）；`hint_enabled=1, hint_debug=1`（四色状态）；非反射体/无覆盖为黑。
- 水皮：`w.ssr = test_ssr_`；`waves.debug=21` 输出原始 SSR L（状态色/黑）；另跑
  一次 `waves.debug=6`（纯红水面 mask）把非水面像素清黑后再统计/落盘。
- 状态色按 HSV 色相分类（容忍 A / tonemap 亮度变化）：橙 18–55°、红 <15°/≥345°、
  绿 85–160°、蓝 195–265°；灰阶/过暗/低饱和不计入四色。

## 可覆盖的配置 key（`--set`）

float：`resolution_scale`、`thickness_pixels`、`min_thickness_m`、
`max_distance_m`、`roughness_cutoff`、`roughness_to_lod`、
`slab_min_thickness`、`slab_gate_rel`、`slab_gate_cos`、
`grazing_fade_start`、`grazing_fade_end`、
`fade_budget_pixels`、`fade_edge_pixels`、`fade_hit_edge_pixels`、
`filter_clamp_sigma`、`backface_dim`、`upsample_depth_tolerance`、
`upsample_hard_cut`、`upsample_weight_floor`、`ao`

int：`max_ray_pixels`、`tile_size`、`filter_atrous_iterations`

bool：`enabled`、`filter_hole_fill`、`filter_outlier_clamp`、`filter_atrous`、
`backface_use_ssr`、`hint_enabled`

## 当前基线（llvmpipe，1280×720，N=2，wave time=7 s 冻结，默认统一配置）

```
case                           green       red      blue    orange   colored   orange% orange/frame%
ground_mirror_graze            63739      1637      3439       984     69799     1.41%    0.107%
ground_mirror_topdown          30557      2004      4716       660     37937     1.74%    0.072%
tree_mirror                    76908       861      4949      1838     84556     2.17%    0.199%
water_near_45deg_5m             8925      2665       922        46     12558     0.37%    0.005%
water_far_25deg_20m            11308      8867      1849       133     22157     0.60%    0.014%
water_graze_10deg_18m          12907      8049      2140       156     23252     0.67%    0.017%
water_topdown_60deg_40m         1911      3019       395        83      5408     1.53%    0.009%
water_ship_20deg_25m            9927      8311      1777       117     20132     0.58%    0.013%
ssr_mirror_demo_view           11845      1029      3841      1516     18231     8.32%    0.164%
TOTAL                         228027     36442     24028      5533    294030     1.88%    0.067%
```

连续跑两次，全部 PNG 与报告逐字节相同（确定性）。
