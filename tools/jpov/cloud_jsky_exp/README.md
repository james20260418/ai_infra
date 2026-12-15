# cloud_jsky_exp —— 豆包云场 → 上下镜像 3D 纹理 → 低分辨率 jsky（step 1）

> 2026-12-14。离线脚本，不参与构建。产物写 `output/cloud_jsky_step1/`（已 gitignore）。

## 这一步做了什么

`build_jsky_step1.py` 一条命令完成：

1. 解码 `danis/cloud/生图请求 - 豆包.mp4`（193 帧、8s），逐帧提取云密度：
   - 每帧 5% 低分位当蓝底，按「蓝底 → 中性白」方向做投影解混，得到 0..1 密度；
   - 去掉橙/红小标记，5×5 中值滤波。
2. 按高度把视频时间轴镜像成上下对称 3D 纹理：
   - 体积 `30km × [base_km, top_km] × 30km`，`192×96×192` 体素
     （水平 156.25m；垂直 96 个样本铺满 `[base_km, top_km]`，默认 `3–15km`，
     相机在 0km；`--base-km 0` 可恢复旧的 0–15km 对照）；
   - **`frame 0`（最密）放在中平面 `h=0.5`**，最后一帧（最稀）放在 `h=0` 与 `h=1`，
     ρ(x, y, z) = ρ(x, 1−y, z)。（如果你要的是“底/顶密、中间稀”，把 `abs(...)`
     改成 `1-abs(...)` 即可，一行。）
3. 预计算每个体素 6 个全局轴向（±x/±y/±z）到域外的柱积分，得到 L1 系数场
   `(c0, c1)`，任意方向 `d` 的受光透过率 `s(p,d)=clip(c0+c1·d,0,1)`。
4. 在 30km×30km 内随机取 4 个地面点（seed=20261214），各沿上半球 equirect（4:1，
   512×128）积分：
   - 每个 texel 的本地视坐标系：`forward = 视线方向 d`，
     `right = normalize(cross(d, world_up))`，`up = normalize(cross(right, d))`；
     `left = -right`，`down = -up`，`back = -d`；天顶奇点任取 `right=+X`；
   - 沿视线步进（0.15km/步，水平用镜像三角波拼接避免接缝，最远 45km；
     ray-box 求交在 `[base_km, top_km]` 内，向上视线先空走到云底再积分），
     按 α 权重折叠出该 texel 的 6 个本地方向受光量 `s_i`，并记录视线透过率 `T`；
   - 按格式文档 §6 做 4px 边缘扩张（`T` 保持 1）。
5. 每个天空存一个 `sky_XX.jsky`，并出 6 张有色 equirect。

## jsky 文件（step 1 暂定容器，2×RGBA8，线性 8-bit）

小端二进制，32 字节头：

```
0   char[4]  "JSKY"
4   uint16   version = 1
6   uint16   header_size = 32
8   uint32   width
12  uint32   height
16  uint32   bytes_per_texel = 8
20  uint32   reserved = 0
24  ...      reserved
```

数据从第 32 字节起，行主序 `row 0 = 图片顶行（天顶）`，每 texel 8 字节：

| 字节 | 通道 | 语义 |
|---|---|---|
| 0 | `s_up` | texel 本地“上”方向的太阳透过率（受光量） |
| 1 | `s_down` | 本地“下” |
| 2 | `s_left` | 本地“左” |
| 3 | `s_right` | 本地“右” |
| 4 | `s_front` | 本地“前”（+视线方向） |
| 5 | `s_back` | 本地“后”（−视线方向，朝相机） |
| 6 | `T` | 视线透过率 |
| 7 | spare | 0 |

全部线性 `round(clamp(v,0,1)*255)`，不要当 sRGB。`absorb = 1 - s`。

equirect 约定与格式文档一致：`u=(col+0.5)/W`，
`φ=(u−0.5)·2π`，`θ = v·π/2`（v 从顶行起，row0=天顶、最后一行=地平线），
`dir=(sinθ·cosφ, cosθ, sinθ·sinφ)`，+Y 天顶。

## 有色 equirect 的合成与反解

背景天蓝色 `BG = (80, 150, 225)`；云用中性灰，亮度直接等于 `s_i`：

```
img = T · BG + (1 − T) · (255 · s_i)       # 三个通道同值
```

反解（云为中性色，利用 B−R）：

```
T   = (B − R) / (BG_B − BG_R)              # BG_B−BG_R = 145
s_i = ((R − T·BG_R) / (1 − T)) / 255       # T < 1 时
```

实测（512×128 输出、8-bit PNG）：
- `T` 反解平均误差 0.0022–0.0025，p95 ≈ 0.0058（≈1.5 个灰阶）；
- `s` 反解在云内平均误差 0.002–0.006，p95 0.004–0.023；
  最大值大是因为 `T→1` 的极薄云处除法放大（那里 `s` 对视觉也几乎无贡献）。

## 产物

`output/cloud_jsky_step1/`：

- `sky_00..03.jsky` —— 4 个低分辨率 jsky（512×128）
- `sky_XX_{up,down,left,right,front,back}.png` —— **6×4 = 24 张有色 equirect（验收图）**
- `sky_XX_sheet.png` —— 每个天空 2×3 六方向总览
- `sky_XX_T.png` —— T 灰度调试图
- `volume_density.npz` —— 镜像后的 3D 密度体
- `metadata.json` —— 4 个采样点坐标、kappa、统计量

## 运行

```bash
cd /james_pm/ai_infra_1
python3 tools/jpov/cloud_jsky_exp/build_jsky_step1.py \
  --width 512 --height 128 --skies 4 --kappa 0.04 --base-km 3.0 --top-km 15.0
```

依赖 `numpy/scipy/Pillow` 和系统 `ffmpeg`。1024 像素级（512×128×4 天空）约 1 分钟。

## 当前选定的几个数（都可调）

- `kappa_voxel = 0.04`（体素单位）：垂直云柱 T 中位 ≈0.16–0.52；太大全部死黑，
  太小方向性看不出来。
- 云底 `--base-km 3.0`、云顶 `--top-km 15.0`（相机在 0km）；垂直 12km 铺 96 个体素。
  之前 `base=0` 时相机贴地、低空仍有稀疏云 ⇒ 视觉上"置身云中"。
- 采样点（km）：(17.55, 27.15)、(13.68, 5.77)、(17.00, 13.04)、(21.90, 8.15)。
