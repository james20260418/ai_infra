# instancing — 一次 draw call 画 N 份

> **一句话**：同一份 mesh 摆很多份时，怎么让 CPU 只提交**一次**绘制。

**前置 / 下一课**：`ui`（面板）→ **instancing** → `lighting`。

---

## ① 这个 demo 回答什么

一个方阵里 64 份完全相同的盒子，`DrawObject3D` 要调用 64 次，`DrawInstancedObject`
只要 1 次。数量拉到 2000 时，差别会直接出现在面板的「本帧 ms」和 F3 的 pass 耗时里。

## ② 画面里有什么（演员表）

| 元素 | 作用 |
|---|---|
| 灰地面（60 m） | 空间参照 + 接住阴影 |
| 方阵（默认 8×8 = 64） | 同一份 0.7 m 盒子 mesh，逐实例摆放 + 逐实例颜色 |
| 天光 + 太阳 | 与 skylight 同一套 `ApplyDefaultSky`，保证归档风格一致 |

为什么是盒子：几何越简单，差异越只来自「draw 次数」而不是「顶点数」。

## ③ 核心 20 行在哪

文件 `instancing_demo.cc`，搜索 `★ 本 demo 的核心就这 20 行`。骨架：

```cpp
std::vector<jpov::InstanceState> instances;   // 每份：摆放 + 拾取 id + tint
for (int i = 0; i < count; ++i) {
    jpov::InstanceState inst;
    inst.transform = {center_i, {0,1,0}, {sin(yaw), 0, cos(yaw)}, scale};  // ★
    inst.base_tint.enabled = true;                 // ★ 逐实例换色
    inst.base_tint.color[0] = palette(i);
    instances.push_back(inst);
}
cmds->DrawInstancedObject(mesh, material, instances);   // ★ 一次命令 = 一次 instanced draw
```

**渲染约定与 `DrawObject3D` 逐字一致**：实例局部 `+Y→up`、`+Z→front`、
`+X = cross(up,front)`，`scale` 先缩顶点 —— 所以两种画法的画面应当完全重合。

面板 / 相机是源码里的「demo 自带外壳」段（只属于本 demo，不共享），**不是本课内容**，照抄即可。

## ④ 动手改一改（改一行 → 看什么）

1. 打开「逐个 draw（对照）」→ 画面不变、面板里的 `draw call` 变成 N、ms 上升。
   这就是 CPU 提交与驱动开销，与着色无关。
2. 把「实例数量」拉到 2000 → 会提示 `>500：llvmpipe 上会很慢`。
   **默认 64 是能跑的档**，重档只能手动上。
3. 把 `MakeTintedBox()` 里的 `base_tint.assign(..., 1)` 改成 `0`
   → 整片方阵变成同一个白色（`0 = 不换色`）。

## ⑤ 参数表

| 面板标签 | 物理含义 | 范围 | 默认 |
|---|---|---|---|
| 实例数量 | 方阵里盒子个数 | 1–2000 | 64 |
| 方阵间距 | 相邻盒子中心距 | 0.8–6 m | 1.6 m |
| 自转速度 | 每个盒子绕自身 Y 轴的角速度 | 0–3 rad/s | 0.6 |
| 逐实例换色 | `InstanceState::base_tint` 开/关 | on/off | on |
| 逐个 draw | 教学对照：退回 N 次 `DrawObject3D` | on/off | off |

快捷键：`1/2/3` = 64 / 512 / 2000，`Tab` = 面板，`F3` = 调试 HUD。

## ⑥ 看到 X 说明 Y

| 看到 | 说明 |
|---|---|
| 所有盒子同色 | `base_tint` 没开，或 mesh 没有 `kBaseTint` 顶点属性 |
| 盒子朝向乱七八糟 | `front` 与 `up` 平行了（`cross` 退化） |
| 对照档画面有细微差异 | 逐对象档用 `material.base_tint`，实例档用 `InstanceState::base_tint`；两者都开才逐像素一致 |
| 数量很大时启动卡住 | 默认档不该 >500；先回到 64 再调 |

## ⑦ 已知边界

- 同一批实例必须共享同一 `mesh_id`（GL 顶点几何绑在 VAO 上，不能在同一次
  instanced draw 里换几何）。换模型 = 再发一条命令。
- 高亮是**整批**的（per-command）；只高亮某几份需要拆成另一条命令。
- `base_tint` 只有两格色（`kNumBaseTintColors = 2`），逐实例可以各给不同颜色，
  但同一实例内部最多两种色区。

## ⑧ 构建 / 运行 / 下一课

```bash
# 出包 + 编 Linux + Windows
tools/jpov/release_demos/instancing/build_demo.sh

# 只编（用现成 dist，秒级）
tools/jpov/release_demos/instancing/build_demo.sh --no-export

# 运行
output/release_demos/instancing/linux/instancing_demo
output/release_demos/instancing/linux/instancing_demo --capture hero.png
output\release_demos\instancing\windows\instancing_demo.exe      # 双击即可
```

**本机（llvmpipe）实测**：默认 64 → **≈37 ms @1280×720**、**≈33 ms @960×540**（波动 ±15%；距 30 ms 预算略高，已记入 P8 review）；
2000 档明显变慢（面板有警告，属教学对照）。

### 下一课

`lighting` —— 同一批 PBR 材质，换成「灯怎么摆、灯多大」的变量。
