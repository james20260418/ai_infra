# picking — 点一下，怎么知道点到了谁？

> 前置：[`lighting`](../lighting/README.md)（PBR 与阴影）  
> 下一课：[`canvas2d`](../canvas2d/README.md)（2D 图元 / 文字）· [`ssr-mirror`](../ssr-mirror/README.md)（反射）

## ① 这个 demo 回答什么问题

鼠标点在屏幕上，怎么得到「点到了哪个物体」，以及怎么把选中的东西**标出来**（描边）。
场景里刻意放了三种不同的 3D renderer —— 普通 object3d、静态实例、蒙皮 —— 它们共用同一套拾取语义。

## ② 画面里有什么

| 演员 | 路径 | 为什么这么摆 |
|---|---|---|
| 2 个蓝人（T-pose） | 蒙皮 instanced draw | 演示 **skinned** 路径的 `picking_id` |
| 4 只箱子 | 静态 instanced draw（1 只叠在上面） | 演示 **instanced** 路径：逐实例 id、高低差 |
| 2 张凳子 | glTF object3d（各自一条命令） | 演示 **object3d** 路径；其中一张挡在一只箱子前面 |
| 地面 | 一个 5 km 的灰色 quad | 只为投影与看"站得住"，不参与拾取 |

## ③ 核心 20 行在哪

`picking_demo.cc` 里 `OneIteration` 的两个 `★ 本 demo 的核心就这 20 行` 标记之间：

```cpp
if (!highlighted_.empty()) {
    cmds->highlight_style = jpov::HighlightStyle{
        .color = {1.0f, 0.78f, 0.25f, 1.0f},
        .outline_px = state_.outline_px,   // 屏空间恒定像素
    };
}
if (input.left.IsClick()) {
    cmds->pick.enabled = true;
    cmds->pick.screen_x = input.mouse_x;
    cmds->pick.screen_y = input.mouse_y;
    awaiting_pick_ = true;                 // 结果下一帧才读得到
}
```

配套的 3 条命令（`DrawSplitMen` / `DrawSplitCrates` / `DrawSplitStools`）：把「被选中的那几个」
拆成单独一条命令并设 `highlight=true` —— 高亮粒度是 **per-command**，不是 per-object 自动的。

## ④ 动手改一改

1. **把滑条拖到 1 px，再拖到 8 px** → 描边粗细在屏幕上恒定变化，走远走近都不变
   （不是"模型放大一圈"，所以不会近粗远细）。
2. **选中被凳子挡住的那只箱子**（箱子在凳子正后方）→ 金色边框**穿过遮挡物**画出来：
   高亮掩膜是「含遮挡的总外包络」，不是"只画看得见的像素"。
3. **同时点三个人/箱/凳** → 多选。想清空就点面板上的「清空选择」。
   注意每次点击会产生一次独立的 color-ID pass；日常使用不要每帧都发拾取查询。

## ⑤ 参数表

| 面板名 | 实现字段 | 范围 | 默认 | 物理含义 |
|---|---|---|---|---|
| 描边宽度 px | `HighlightStyle::outline_px` | 1–8 | 3 | 屏幕空间像素宽；与物体距离无关 |
| 已选 | `highlighted_.size()` | 0–8 | 0 | 当前高亮的 picking_id 个数 |
| 清空选择 | — | — | — | 清空集合（下一帧起无高亮 pass，零开销） |

## ⑥ 看到 X 说明 Y

| 现象 | 原因 |
|---|---|
| 点上去没反应 | 该物体的 `picking_id == 0`（地面就是），或点在空白/天空上 |
| 拾取结果永远晚一帧 | 设计如此：color-ID pass 在渲染时跑，`last_pick()` 下一帧才有值 |
| 描边只在物体可见部分出现 | 你的高亮命令用了 `highlight=false`，或者光源/材质导致掩膜被 alpha 裁掉 |
| 高亮一个人却整批人都亮了 | 高亮是 per-command：把要单独高亮的实例拆成独立 `DrawMeshWithSkeleton` |
| 描边颜色发灰/发暗 | 高亮色按 sRGB 屏显语义定义；关掉 `srgb_encode` 时不会再解码，颜色会偏 |

## ⑦ 已知边界（引擎级，不是本 demo 的锅）

- 拾取只认**三大 3D renderer**（object3d / instanced / skinned）。条带、粒子、雾、水皮不参与。
- 一次拾取 = 一张全屏 color-ID FBO + 一次深度 pass；**不要每帧发**，点击时发一次即可。
- 高亮是「整批」粒度：一个 batch 里 1000 个实例，只要有一个要选中，就得拆命令。
- 描边在**屏空间**膨胀，极小物体（< 3 px）会被边框整个包住，看起来像实心点。

## ⑧ 下一课

- 想看「一次 draw 画 N 份」的性能面 → [`instancing`](../instancing/README.md)
- 想把蒙皮角色摆出姿势 → [`skinning`](../skinning/README.md)（批 3）
- 设计文档：`tools/jpov/docs/jpov_pick_highlight_design.md`（拾取分区与 id 映射）

## 构建 / 运行

```bash
tools/jpov/release_demos/picking/build_demo.sh              # 出 dist + Linux/Windows
tools/jpov/release_demos/picking/build_demo.sh --no-export  # 用现成 dist，只编

output/release_demos/picking/linux/picking_demo                       # 交互
output/release_demos/picking/linux/picking_demo --capture hero.png    # 干净图
output/release_demos/picking/linux/picking_demo --highlight 101,201,302 --capture hl.png
output/release_demos/picking/linux/picking_demo --selfcheck           # 确定性自检
```

- 资产：`mixamo_male.glb`（0.9 MB）+ `stool.glb`（30 KB）；箱子是程序化 `MakeBox`。
- 本机（llvmpipe）实测：默认档 **≈56 ms @ 1280×720**（拾取 pass 只在点击那帧发生）。
