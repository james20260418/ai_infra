# JPOV CloudServer 输入素材（C1 / C2 预实验原版）

本目录是 `CloudServer`（`interface/cloud_server.h`）的参考输入素材，来自 C1/C2 云方案预实验
（`tools/jpov/cloud_slice_exp/textures_v4/`）。M4 的 4K 效果验收就是对 `tex_cover.png` /
`tex_type.png` / `tex_noise_atlas_256.png` 这组素材做的。

## Server 需要的两层输入

### 1. 2D weather（`CloudServerConfig::weather_tex_id`）
- `tex_cover.png`（L，2048²）：覆盖率 cover。
- `tex_type.png`（L，2048²）：云型 type（0=层云，1=积云）。
- 要求：x/z 周期平铺（世界 48 km 周期）；线性过滤（mipmap 可关）；打包成 **RGBA8 或 RG8**
  2D 纹理（**R=cover，G=type**，shader 只采样 `.rg`），通过 `JPOV::RegisterTexture` 注册时
  必须设 `TextureOptions.repeat = true`。Server 生命周期内不可原地改内容（换天气走
  `Invalidate()` 或重建 Server）。
- 示例打包：
  ```python
  cover = Image.open("tex_cover.png").convert("L")
  typ = Image.open("tex_type.png").convert("L")
  rgba = Image.merge("RGBA", (cover, typ, Image.new("L", cover.size, 0),
                             Image.new("L", cover.size, 255)))
  rgba.save("weather.png")
  ```
  注册：
```cpp
jpov::TextureOptions opts;
opts.repeat = true;
uint32_t weather_id = app.RegisterTexture("weather.png", opts);
```

### 2. 3D 噪声体（`CloudServerConfig::noise_voxels` + `noise_resolution` + `noise_voxels_bytes`）
- `tex_noise_atlas_256.png`：4096×4096 RGBA，16×16 个 256² tile = **256³ × 4 通道体**。
  通道：R = LF Perlin-Worley，G = HF Perlin-Worley，B = LF Worley，A = HF Worley。
- 要求：**周期 3D 噪声**（各轴 256 周期）；Server 按 RGBA8 3D 纹理上传（`TextureWrap::kRepeat`，
  linear）。
- Server 需要的内存布局：`<z, y, x, rgba8>`（z 层切片连续，每片 y 行 × x 列 × RGBA）；
  设置 `config.noise_resolution = 256`、`config.noise_voxels = raw.data()`、
  `config.noise_voxels_bytes = raw.size`。从 atlas 解包：
  ```python
  import numpy as np
  from PIL import Image
  n = 256
  atlas = np.asarray(Image.open("tex_noise_atlas_256.png"), np.uint8)  # 4096²×4
  z = np.arange(n)[:, None, None]
  y = np.arange(n)[None, :, None]
  x = np.arange(n)[None, None, :]
  raw = atlas[(y // 16) * n + z, (y % 16) * n + x, :]  # shape (z,y,x,4) uint8
  raw.tofile("noise_256_rgba8.raw")
  ```
- 注意：这里用 256³（256³×4 字节 = 64 MiB GPU）；设计文档曾记 128³ 省显存档，
  但 C1 4K 参考效果是 256³ 噪声 + 原版密度公式。

## 参考效果图
- `reference_c1_sunset_4k_s96.png`：C1 预实验 4K（el=2.6°, az=20°, yaw20/pitch28/fov100,
  96 步）的参考图，用于和 Server 导出的 equirect 投影视图对比。
