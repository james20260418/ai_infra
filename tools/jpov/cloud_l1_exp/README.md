# cloud_l1_exp —— 云图 6 方向受光量（L1 画家算法）预实验

> 离线原型脚本，**不参与构建**（没有 BUILD target、不被任何 C++ 代码引用）。
> 结论与格式契约见 `../docs/jpov_cloud_equirect_format.md`。
> 产物写到仓库 `output/cloud_l1_exp/`（已 gitignore），跑完不留脏文件。

## 这些脚本要回答的问题

一张 equirect 云图，能不能只靠每个像素极少几个数，在运行时用 O(1) 算出
"云被任意方向平行光照亮之后 add 多少"？如果行，那几个数该怎么定义、误差多大？

路线：把每个 texel 的受光量当成定义在球面上的函数，只烘 6 个轴向（±x/±y/±z）的
太阳透过率，运行时用一阶球谐（L1）重建任意太阳方向。这就是"画家 6 方向"。

## 四轮实验

| 轮次 | 脚本 | 做了什么 | 得到的结论 |
|---|---|---|---|
| 1 | `l1_shadow_exp.py` | 3D 密度体 → 6 张可见性场 → L1 重建，黑底平铺渲染 | 方向性成立；背光厚云内部会被填灰；遮挡场 MAE 0.099 |
| 2 | `l1_cloud_render.py` | 同一渲染器（HG + 多次散射 + powder + ACES）只替换太阳透过率求值方式 | 图像差 0.43% 灰阶；误差集中在轮廓和底部 |
| 3 | `l1_cloud_sweep.py` | 360° 太阳环绕 × 三档密度（κ×1.00/0.45/0.20），背景按透射叠加 | 0.43% / 0.44% / 0.35%；太阳在相机背后时云不发黑 |
| 4 | `channel_analysis.py` `physics_check.py` | 按产品形态（equirect 每像素一根云柱）做列级烘焙，比较 4/5/7 个数的通道布局；验证公式与误差分解 | 7 个数（6 tap + T）折叠只多 1.6%；4 个数方案 4.5%；线性项折叠精确 |

## 文件

| 文件 | 作用 |
|---|---|
| `l1_shadow_exp.py` | 云密度体生成、6 轴向柱积分、L1 拟合、平铺渲染 |
| `l1_cloud_render.py` | 接近成品质量的渲染链路（HG 相函数 + 多次散射 + 天空 + tonemap） |
| `l1_cloud_sweep.py` | 360° 环绕 + 三档密度，输出 3×3 九宫格视频 |
| `channel_analysis.py` | 通道布局对比（含"每柱折叠"与"c0 由 T 恢复"的误差） |
| `physics_check.py` | 公式自检：望远镜恒等式、L1 精确性、折叠误差分解 |

## 运行

需要 `numpy` / `scipy` / `Pillow`；视频输出另需 `imageio` + `ffmpeg`。

```bash
cd tools/jpov/cloud_l1_exp

python3 l1_shadow_exp.py  --quick          # 第 1 轮，约 2 分钟
python3 l1_cloud_render.py --quick         # 第 2 轮，约 3 分钟
python3 l1_cloud_sweep.py  --frames 180    # 第 3 轮，约 20 分钟（纯 CPU numpy）
python3 channel_analysis.py                # 第 4 轮，约 2 分钟
python3 physics_check.py                   # 第 4 轮，约 4 分钟（含 8 方向真 march）
```

`--out` 默认指向 `output/cloud_l1_exp/`；所有中间帧也都落在那里。

## 注意

- 这些脚本里的坐标约定（`θ` 从地平线起算、`v=0` 在底部）只用于内部采样，
  **不代表** equirect 文件的存储约定。文件行序以
  `docs/jpov_cloud_equirect_format.md` §1 为准。
- 渲染使用相机投影而不是 equirect 投影：目的是让肉眼看差图，不是验证采样器。
