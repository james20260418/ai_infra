#!/usr/bin/env python3
"""v2 纹理集：2D 覆盖率(weather map) + type + detail + high。

按 Nubis/HZD 的 Vertical Profile 2.5D 口径：
  - T0 cover   ：AI 顶视云量图（只决定哪里有多少云）
  - T1 type    ：低频周期噪声（决定局部云型/云顶高度）
  - T2 detail  ：周期 billow 噪声（供 3D detail 投影采样）
  - T3 high    ：高层稀疏丝缕（沿用 v1）
输出 output/cloud_slice_exp/textures_v2/ 与 textures_v2_sheet.png。

用法：
  cd /james_pm/ai_infra_1
  python3 tools/jpov/cloud_slice_exp/build_cloud_v2.py
"""
import os
import shutil

import numpy as np
from PIL import Image, ImageDraw
from scipy.ndimage import gaussian_filter

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "../../.."))
OUT = os.path.join(ROOT, "output/cloud_slice_exp")
N = 2048


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def periodic_noise(n, sigma, seed):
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


def save_gray(path, arr):
    Image.fromarray((np.clip(arr, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8), mode="L").save(path)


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
    src_dir = os.path.join(OUT, "textures")
    v2_dir = os.path.join(OUT, "textures_v2")
    os.makedirs(v2_dir, exist_ok=True)

    # T0 cover：AI 母图（已周期化的 2048 图）
    mother = os.path.join(OUT, "ai_raw/mother_stitch2048.png")
    cover = np.asarray(Image.open(mother).convert("L"), np.float32) / 255.0
    cover = np.clip((cover - 0.015) / 0.94, 0.0, 1.0)

    # T1 type：低频周期噪声，控制云型/云顶高度变化
    typ = norm01(periodic_noise(N, 95.0, 3101))
    save_gray(os.path.join(v2_dir, "tex_type.png"), typ)

    # T2 detail：周期多尺度 billow 噪声（给 3D detail 投影用）
    d1 = periodic_noise(N, 22.0, 4101)
    d2 = periodic_noise(N, 9.0, 4102)
    d3 = periodic_noise(N, 3.5, 4103)
    detail = norm01(0.45 * d1 + 0.35 * d2 + 0.20 * d3)
    save_gray(os.path.join(v2_dir, "tex_detail.png"), detail)

    save_gray(os.path.join(v2_dir, "tex_cover.png"), cover)

    # T3 high：沿用 v1 程序化高层丝缕
    high_src = os.path.join(src_dir, "tex_high.png")
    if not os.path.exists(high_src):
        raise SystemExit(f"missing {high_src}; run build_cloud_slices.py first")
    shutil.copyfile(high_src, os.path.join(v2_dir, "tex_high.png"))
    high = np.asarray(Image.open(high_src).convert("L"), np.float32) / 255.0

    make_sheet(
        [
            ("tex_cover (weather map)", cover),
            ("tex_type (cloud type / top height)", typ),
            ("tex_detail (billow noise)", detail),
            ("tex_high (8.5-10.5km cirrus)", high),
        ],
        os.path.join(OUT, "textures_v2_sheet.png"),
    )
    print("saved", v2_dir)


if __name__ == "__main__":
    main()
