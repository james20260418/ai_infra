# lighting — 灯的几何、tile 裁剪与阴影采样

> **一句话**：同一批材质，在「灯多大、灯在哪、阴影怎么采」变化下会怎么变。

**前置 / 下一课**：`instancing` → **lighting** → `skylight`。

---

## ① 这个 demo 回答什么

画面里所有材质都是同一组中性灰 PBR，唯一变量是**光**：

- 点光源的 `intensity`（亮度）与 `physical_radius`（几何半径）不是一回事；
- `tile_culling` 是保守近似，边界处会「先到先得」；
- 阴影贴图只有一张，PCF 采样核可以换。

## ② 画面里有什么（演员表）

| 元素 | 作用 |
|---|---|
| 3×3 方块阶梯 | 列 = roughness 0.05/0.30/0.80，行 = metallic 0/0.5/1.0 |
| 3 盏彩色点光 | 暖橙 / 冷青 / 品红，各带可见的地面光斑 |
| 低角太阳 | 唯一的阴影来源（CSM），影子方向可读 |
| 柱 / 墙 | 专门给阴影用：看有没有 acne、peter-panning |
| 灰地面 | 接光斑、接影子 |

## ③ 核心 20 行在哪

`lighting_demo.cc`，搜索 `★ 本 demo 的核心就这 20 行`：

```cpp
cmds->point_lights.clear();
for (int i = 0; i < 3; ++i) {
    cmds->point_lights.push_back(jpov::PointLight{
        /*position=*/kLightPositions[i],
        /*color=*/kLightColors[i],
        /*linear_radius=*/state_.linear_radius[i],   // 有效距离（米）
        /*physical_radius=*/state_.physical_radius[i], // ★ 高光带宽：越大越宽
        /*intensity=*/state_.intensity[i],            // ★ 只改亮度
    });
}
cmds->tile_culling = state_.tile_culling;             // ★ 近似 vs 全量
cmds->shadow_pcf.mode = ...;                          // ★ 3×3 网格 / 黄金角螺旋
cmds->exposure = std::pow(2.0f, state_.ev);            // 摄影曝光（tone map 前）
```

面板/相机是源码里的「demo 自带外壳」段（只属于本 demo，不共享），**不是本课内容**。

## ④ 动手改一改（改一行 → 看什么）

1. 选中一盏灯，把 **物理半径** 从 0.06 → 0.5：光滑方块上的高光**变宽变软**，
   地面光斑边缘也变软；把 **强度** 拉大只是整体更亮，高光形状不变。
2. 关掉 **tile culling**：三盏灯的覆盖区交界处，原本可能出现的分界线消失
   （代价是每个像素遍历全部光源）。
3. 把 **PCF 核** 从黄金角螺旋切到 3×3 网格：同一张 shadow map，影子边缘的
   噪声形态会变（3×3 更「方」）。

## ⑤ 参数表

| 面板标签 | 物理含义 | 范围 | 默认 |
|---|---|---|---|
| 选中灯 | 当前滑条作用于第几盏灯 | 1–3 | 1 |
| 灯光强度 | 亮度标量（≈100 W 的白炽灯 = 1.0） | 0–20 | 6 / 4 / 5 |
| 物理半径 | 光源球半径 = 高光带宽下限 | 0.02–0.6 m | 0.06 / 0.25 / 0.08 |
| 有效距离 | 线性衰减到 0 的距离 | 1–20 m | 7 / 9 / 6 |
| 太阳仰角 | 平行光与地平线夹角 | 2–80° | 22° |
| tile 光源裁剪 | CPU 16×16 tile 光照索引 | on/off | on |
| 阴影采样核 | 黄金角螺旋 N=12/R=2 或 3×3 网格 | 2 档 | 螺旋 |
| 曝光 EV | `exposure = 2^EV`（tone map 之前） | −3–3 | 0 |

## ⑥ 看到 X 说明 Y

| 看到 | 说明 |
|---|---|
| 光滑方块上一片死黑 | `physical_radius` 被填成 0 且没兜底 → JPOV 会钳到最小角半径；若仍全黑，检查 `metallic=1` 且没有 `env_specular` |
| 三色光边界有直线断层 | `tile_culling = true` 的保守近似：某 tile 只选了先到的灯 |
| 影子有横向条纹 | PCF 采样半径过大 / 阴影贴图分辨率不足 |
| 影子与物体分离（peter-panning） | 深度偏置过大（`ShadowConfig`，本 demo 不暴露） |
| 整体过曝发白 | 曝光 EV 太高，或 `point_lights` 强度与实际距离不匹配 |

## ⑦ 已知边界

- 一个 tile 最多结算 16 盏灯（按列表顺序先到先得）；本 demo 只有 3 盏。
- 点光是**球光源近似**（representative point + 角半径），不是面光源积分。
- `exposure` 只作用在 tone map 之前；关掉 `tone_mapping` 是另一条链路（见 `postfx`）。

## ⑧ 构建 / 运行 / 下一课

```bash
tools/jpov/release_demos/lighting/build_demo.sh            # 出包 + 双平台
tools/jpov/release_demos/lighting/build_demo.sh --no-export # 只编

output/release_demos/lighting/linux/lighting_demo
output/release_demos/lighting/linux/lighting_demo --capture hero.png
output\release_demos\lighting\windows\lighting_demo.exe     # 双击
```

**本机（llvmpipe）实测**：**≈41 ms @1280×720**、**≈34 ms @960×540**（波动 ±15%）。

### 下一课

`skylight` —— 把「三盏点光」换成一整套天光模型（浊度 / 日月 / 季节 / 夜空）。
