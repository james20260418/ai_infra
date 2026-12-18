#!/usr/bin/env python3
"""v3：4×2D (cover/type/detail/high) + 一张小 3D 噪声体积。

核心修正：
  v1/v2 的百叶窗根因是「主轮廓来自同一个 2D 图」——不管怎么侵蚀，各高度还是同一团轮廓。
  v3 让 2D 图只做低频 weather map（哪里有机会成云），高频形状完全由 3D 噪声的
  value erosion 决定：`D = saturate((K - N3) * gain)`，N3 在每个高度都不同。

用法：
  cd /james_pm/ai_infra_1
  python3 tools/jpov/cloud_slice_exp/build_cloud_v3.py
"""
import os

import numpy as np
from PIL import Image, ImageDraw
from scipy.ndimage import gaussian_filter

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "../../.."))
OUT = os.path.join(ROOT, "output/cloud_slice_exp")
V3 = os.path.join(OUT, "textures_v3")

N2D = 2048
NX, NY, NZ = 192, 64, 192


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def periodic_noise2d(n, sigma, seed):
    rng = np.random.default_rng(seed)
    field = rng.normal(size=(n, n)).astype(np.float32)
    field = gaussian_filter(field, sigma=sigma, mode="wrap")
    field -= field.mean()
    std = float(field.std())
    if std > 1e-6:
        field /= std
    return field


def norm01(x, plo=2.0, phi=98.0):
    lo = float(np.percentile(x, plo))
    hi = float(np.percentile(x, phi))
    return np.clip((x - lo) / max(hi - lo, 1e-6), 0.0, 1.0)


def make_3d_noise(nx, ny, nz, seed=20261216):
    """3D 周期 fBm（x/z 周期，y 也周期但 slab 边缘 profile 会归零）。

    体素：x/z 覆盖 48 km（250 m），y 覆盖 2 km（31 m）。
    等高：特征尺度 ~650 / 320 / 160 m，三个轴物理尺度一致。
    """
    rng = np.random.default_rng(seed)
    dx = 48000.0 / nx
    dz = 48000.0 / nz
    dy = 2000.0 / ny
    total = np.zeros((nz, ny, nx), np.float32)
    # 垂直相关长度要压在 ~500-800m，否则不同高度仍会同步（百叶窗）。
    for phys_m, weight in [(650.0, 1.0), (320.0, 0.75), (160.0, 0.50)]:
        white = rng.normal(size=(nz, ny, nx)).astype(np.float32)
        sigma = (phys_m / dz, phys_m / dy, phys_m / dx)
        layer = gaussian_filter(white, sigma=sigma, mode="wrap")
        layer -= layer.mean()
        std = float(layer.std())
        if std > 1e-6:
            layer /= std
        total += weight * layer
    return norm01(total, 2.0, 98.0).astype(np.float32)


def save_gray(path, arr):
    Image.fromarray((np.clip(arr, 0, 1) * 255.0 + 0.5).astype(np.uint8), mode="L").save(path)


def make_sheet(items, path, cell=512):
    sheet = Image.new("RGB", (2 * cell, 2 * (cell + 28)), (18, 18, 18))
    draw = ImageDraw.Draw(sheet)
    for i, (label, arr) in enumerate(items):
        r, c = divmod(i, 2)
        im = Image.fromarray((np.clip(arr, 0, 1) * 255).astype(np.uint8)).resize((cell, cell), Image.LANCZOS)
        sheet.paste(im.convert("RGB"), (c * cell, r * (cell + 28) + 28))
        draw.text((c * cell + 8, r * (cell + 28) + 7), label, fill=(230, 230, 230))
    sheet.save(path)


def main():
    os.makedirs(V3, exist_ok=True)

    # T0 cover：AI 母图（已周期化），运行时再模糊作为 weather map
    mother = os.path.join(OUT, "ai_raw/mother_stitch2048.png")
    cover = np.asarray(Image.open(mother).convert("L"), np.float32) / 255.0
    cover = np.clip((cover - 0.015) / 0.94, 0.0, 1.0)

    # T1 type：低频周期噪声（局部云顶高度）
    typ = norm01(periodic_noise2d(N2D, 95.0, 3101))

    # T2 detail：2D 高频侵蚀噪声（只做边缘细碎感，不做主形状）
    d1 = periodic_noise2d(N2D, 14.0, 4101)
    d2 = periodic_noise2d(N2D, 6.0, 4102)
    detail = norm01(0.55 * d1 + 0.45 * d2)

    save_gray(os.path.join(V3, "tex_cover.png"), cover)
    save_gray(os.path.join(V3, "tex_type.png"), typ)
    save_gray(os.path.join(V3, "tex_detail.png"), detail)
    # T3 high 沿用 v1
    high = np.asarray(Image.open(os.path.join(OUT, "textures/tex_high.png")).convert("L"), np.float32) / 255.0
    save_gray(os.path.join(V3, "tex_high.png"), high)

    noise3d = make_3d_noise(NX, NY, NZ)
    np.save(os.path.join(V3, "noise3d.npy"), noise3d)

    make_sheet(
        [
            ("tex_cover (weather map)", cover),
            ("tex_type (cloud type / top height)", typ),
            ("tex_detail (2D erosion)", detail),
            ("tex_high (cirrus)", high),
        ],
        os.path.join(OUT, "textures_v3_sheet.png"),
    )
    print("saved", V3, "noise3d", noise3d.shape, round(float(noise3d.mean()), 3))


if __name__ == "__main__":
    main()
