# test_images —— 测试用图（非生产资产）

| 文件 | 用途 | 来源 / 许可 |
|---|---|---|
| `outlier_photo.png` | 离群点（坏点）LUT 的验收样板：贴到正对相机的 quad 上，由 `skylight viewer` 场景 6 按密度注入椒盐坏点 | **NASA**（阿波罗宇航员，512×512），**公有领域**；取自 [imageio-binaries](https://github.com/imageio/imageio-binaries) 的 `images/astronaut.png`（scikit-image 等项目的标准测试图） |

约定：这里的图只服务于验收/回归，**不要**被生产场景引用。
坏点不是这张图里自带的 —— 由 `jpov_skylight_viewer.cc::InstallPhotoTest` 用固定种子
按密度（0.3% / 1% / 3%）现场注入，因此同一密度每次得到的坏点位置完全相同（可复现）。
