# cloud_slice_exp —— 4×2D 周期云纹理生产 + 离线渲染验收

> 2026-12-16。目的：验证「天球云海资源类」的 2D 纹理生产逻辑是否能走通。
> 本轮只做**离线高质量渲染**验收纹理质量，实时渲染另行验证。
> 不依赖豆包母图，母图全部现生成。

## 设计（对应讨论结论）

- 资源本体 = 一张**双轴周期**的 2D 顶视云图（世界空间 xz，周期 48 km）。
- 主云层 3–5 km：用 3 张高度切片（底/中/顶）三线性插值成 2.5D slab，不做自遮挡。
- 高层薄云 8.5–10.5 km：1 张稀疏丝缕图（另出一个薄 slab，不同风向）。
- 风 = UV 平移（`uv = fract((xz - wind*t)/L)`），双周期所以永远漂不秃。

## 纹理生产链路

1. `gen_mother.py` — 用阿里 qwen-image-2.0-pro 现生成 4 张 1024 顶视积云图，
   拼 2×2 → 内部接缝交叉淡化 → 外缘周期化 → 2048 双周期母图。
2. `build_cloud_slices.py` — 从母图派生厚度场 H（大尺度模糊 + 距离变换 + 低频噪声），
   按高度阈值/侵蚀/域扭曲切出 3 张切片 + 1 张程序化各向异性高层丝缕。
   输出 `output/cloud_slice_exp/textures/`，并打印接缝指标（应 ≈ 邻域基线，即已周期）。
3. `render_cloud_slices.py` — CPU 离线渲染（numpy 向量化，2× 超采样抗锯齿）：
   视线积分 2.5D slab（24 步）+ 高层（10 步），简单高度受光色，无自遮挡。

## 产物

- 纹理：`output/cloud_slice_exp/textures/{tex_main_0,1,2,tex_high}.png` + `textures_sheet.png`
- 渲染：`output/cloud_slice_exp/renders/render_{hero,low,up,away,hero_single,low_single}.png`

## 复跑命令（cd 到仓库根）

```bash
python3 tools/jpov/cloud_slice_exp/gen_mother.py
python3 tools/jpov/cloud_slice_exp/build_cloud_slices.py
python3 tools/jpov/cloud_slice_exp/render_cloud_slices.py --out output/cloud_slice_exp/renders --ss 2
```

## 已知边界（本轮诚实清单）

- 分辨率：母图 2048 覆盖 48 km ⇒ 约 23 m/texel，测试档；正式 4K 需更高/分层细节。
- 高层丝缕是程序化（AI 直接产卷云容易出致密噪声片），后续可换 AI+稀疏掩膜。
- 无自遮挡：立体感只来自切片几何 + 高度受光色；太阳方向阴影/云影后续阶段再做。
- 低仰角：slab 斜程长，24 步仍可能欠采样 1–2 km 云胞；正式版按距离增采样或淡入地平线霾。
