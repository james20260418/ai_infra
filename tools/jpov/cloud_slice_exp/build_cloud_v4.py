#!/usr/bin/env python3
"""v4 纹理集：4×2D 周期资源（weather / type / 3D-noise atlas / high cirrus）。

核心变化（相对 v2/v3）：
  - v2 用 2D detail 纹理做三个投影拼 3D 噪声 → 投影相关 → 百叶窗/条纹。
  - v3 直接用 192×64×192 粗 3D 噪声 + 硬阈值（saturate((thr-N)*sharp)）→ 粗格 + 硬切片。
  - v4 按 Nubis/HZD 的标准口径：
        dimensional_profile = coverage * vertical_profile(type, h)
        density = saturate( noise_composite - (1 - dimensional_profile) )
    其中 noise_composite 是 Perlin-Worley（低频）叠加高频 Worley 侵蚀。
    3D 噪声以 **2D atlas** 形式存储（16×16 个 128° tiles = 128³ 切片 × RGBA），
    所以整份资源仍然是 4 张 2D 纹理（无 GL_TEXTURE_3D）。

存储（4 张 2048²）：
  tex_cover.png       2048²  R    weather map（覆盖率，x/z 周期 48 km）
  tex_type.png        2048²  R    云型 / 云顶高度（0=层云, 1=积云）
  tex_noise_atlas.png 2048²  RGBA 3D Perlin-Worley 噪声 atlas（每 tile 128×128 = 一个 y 切片）
  tex_high.png        2048²  R    高层丝缕

用法：
  cd /james_pm/ai_infra_1
  python3 tools/jpov/cloud_slice_exp/build_cloud_v4.py
"""
import os

import numpy as np
from PIL import Image, ImageDraw
from scipy.ndimage import gaussian_filter

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "../../.."))
OUT = os.path.join(ROOT, "output/cloud_slice_exp")
V4 = os.path.join(OUT, "textures_v4")

N2D = 2048
NV = int(os.environ.get("CLOUD_NV", "256"))  # 3D volume voxels per axis（128³ 时体素 47m，256³ 23m）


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


# ---------------------------------------------------------------- 3D 噪声


def _fade(t):
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0)


def periodic_perlin3d(n, cells, seed):
    """周期 Perlin（梯度噪声），输出约 [-1,1]。cells = 周期内向列数。"""
    rng = np.random.default_rng(seed)
    g = rng.normal(size=(cells, cells, cells, 3)).astype(np.float32)
    # 归一化梯度
    g /= np.maximum(np.linalg.norm(g, axis=-1, keepdims=True), 1e-6)

    coords = (np.arange(n, dtype=np.float32) + 0.5) / n * cells
    xs = np.floor(coords).astype(np.int64)
    fs = coords - xs
    u = _fade(fs)

    def corner(ix, iy, iz, lx, ly, lz):
        gx = g[ix % cells, iy % cells, iz % cells]
        return gx[..., 0] * lx + gx[..., 1] * ly + gx[..., 2] * lz

    x0, y0, z0 = np.meshgrid(xs, xs, xs, indexing="ij")
    fx, fy, fz = [a.astype(np.float32) for a in
                  np.meshgrid(fs, fs, fs, indexing="ij")]
    ux, uy, uz = [a.astype(np.float32) for a in
                  np.meshgrid(u, u, u, indexing="ij")]

    out = np.zeros((n, n, n), np.float32)
    for dx in (0, 1):
        ix = x0 + dx
        lx = fx - dx
        wx = ux if dx else (1.0 - ux)
        for dy in (0, 1):
            iy = y0 + dy
            ly = fy - dy
            wy = uy if dy else (1.0 - uy)
            for dz in (0, 1):
                iz = z0 + dz
                lz = fz - dz
                wz = uz if dz else (1.0 - uz)
                out += corner(ix, iy, iz, lx, ly, lz) * wx * wy * wz
    return out


def periodic_worley3d(n, cells, seed, jitter=1.0):
    """周期 Worley（F1 距离，归一化到约 [0,1]）。"""
    rng = np.random.default_rng(seed)
    pts = (rng.random(size=(cells, cells, cells, 3)).astype(np.float32) - 0.5) * jitter
    pts += 0.5

    coords = (np.arange(n, dtype=np.float32) + 0.5) / n * cells
    xs = np.floor(coords).astype(np.int64)
    fs = coords - xs

    x0, y0, z0 = np.meshgrid(xs, xs, xs, indexing="ij")
    fx, fy, fz = [a.astype(np.float32) for a in
                  np.meshgrid(fs, fs, fs, indexing="ij")]

    best = np.full((n, n, n), 1e9, np.float32)
    for dx in (-1, 0, 1):
        for dy in (-1, 0, 1):
            for dz in (-1, 0, 1):
                cx = (x0 + dx) % cells
                cy = (y0 + dy) % cells
                cz = (z0 + dz) % cells
                px = pts[cx, cy, cz, 0]
                py = pts[cx, cy, cz, 1]
                pz = pts[cx, cy, cz, 2]
                ddx = fx - (px + dx)
                ddy = fy - (py + dy)
                ddz = fz - (pz + dz)
                d2 = ddx * ddx + ddy * ddy + ddz * ddz
                np.minimum(best, d2, out=best)
    d = np.sqrt(best)
    return np.clip(d, 0.0, 1.0)


def fbm3d(n, cells_list, weights, seed, worley=False):
    acc = np.zeros((n, n, n), np.float32)
    for i, (c, w) in enumerate(zip(cells_list, weights)):
        if worley:
            v = periodic_worley3d(n, c, seed + i * 17)
        else:
            v = periodic_perlin3d(n, c, seed + i * 17)
        acc += w * v
    return acc


def perlin_worley(low_cells, high_cells, seed):
    """HZD Perlin-Worley：(perlin remap 到 worley 的下界)。"""
    per = fbm3d(NV, low_cells, [0.5, 0.25, 0.125, 0.0625], seed, worley=False)
    per = norm01(per, 1.0, 99.0)
    w1 = periodic_worley3d(NV, low_cells[-1] * 2, seed + 101)
    w2 = periodic_worley3d(NV, low_cells[-1] * 4, seed + 202)
    w = 1.0 - (0.625 * w1 + 0.375 * w2)
    w = np.clip(w, 0.0, 1.0)
    # remap(per, 1 - w, 1, 0, 1)
    return np.clip((per - (1.0 - w)) / np.maximum(w, 1e-3), 0.0, 1.0)


def build_volume():
    """返回 (n,n,n,4) float32: R=LF Perlin-Worley, G=HF Perlin-Worley, B=LF Worley, A=HF Worley"""
    lf_pw = norm01(perlin_worley([4, 8, 16, 32], None, 1101), 4.0, 96.0)
    hf_pw = norm01(perlin_worley([8, 16, 32, 64], None, 2201), 4.0, 96.0)

    wl1 = periodic_worley3d(NV, 6, 3301)
    wl2 = periodic_worley3d(NV, 12, 3302)
    wl3 = periodic_worley3d(NV, 24, 3303)
    lf_w = np.clip(1.0 - (0.55 * wl1 + 0.30 * wl2 + 0.15 * wl3), 0.0, 1.0)

    wh1 = periodic_worley3d(NV, 32, 4401)
    wh2 = periodic_worley3d(NV, 64, 4402)
    hf_w = np.clip(1.0 - (0.65 * wh1 + 0.35 * wh2), 0.0, 1.0)

    vol = np.stack([
        norm01(lf_pw, 1.0, 99.0),
        norm01(hf_pw, 1.0, 99.0),
        norm01(1.0 - lf_w, 1.0, 99.0),
        norm01(1.0 - hf_w, 1.0, 99.0),
    ], axis=-1).astype(np.float32)
    return vol


def pack_atlas(vol):
    """128³×4 → 2048×1024 RGBA atlas（16×8 个 128² tile，y 切片）。"""
    n = vol.shape[0]
    cols = 16
    rows = (n + cols - 1) // cols
    atlas = np.zeros((rows * n, cols * n, 4), np.float32)
    for k in range(n):
        r, c = divmod(k, cols)
        atlas[r * n:(r + 1) * n, c * n:(c + 1) * n, :] = vol[:, k, :, :].transpose(1, 0, 2)
    return atlas


def save_sheet(items, path, cell=512):
    sheet = Image.new("RGB", (2 * cell, 2 * (cell + 28)), (18, 18, 18))
    draw = ImageDraw.Draw(sheet)
    for i, (label, arr) in enumerate(items):
        r, c = divmod(i, 2)
        if arr.ndim == 2:
            im = Image.fromarray((np.clip(arr, 0, 1) * 255).astype(np.uint8)).resize(
                (cell, cell), Image.LANCZOS).convert("RGB")
        else:
            im = Image.fromarray((np.clip(arr[..., :3], 0, 1) * 255).astype(np.uint8)).resize(
                (cell, cell), Image.LANCZOS)
        sheet.paste(im, (c * cell, r * (cell + 28) + 28))
        draw.text((c * cell + 8, r * (cell + 28) + 7), label, fill=(230, 230, 230))
    sheet.save(path)


def main():
    os.makedirs(V4, exist_ok=True)

    # ---- T0 cover：AI 母图平滑后做天气图（大尺度云量 + 低云量区）
    mother = os.path.join(OUT, "ai_raw/mother_stitch2048.png")
    m = np.asarray(Image.open(mother).convert("L"), np.float32) / 255.0
    # 粗化：保留云团位置，去掉纹理级细节（细节交给 3D 噪声）
    m_blur = gaussian_filter(m, 30.0, mode="wrap")
    # 大尺度天气调制（周期 48km，打破母图 24km 的重复感）
    wx = periodic_noise2d(N2D, 320.0, 5101)
    wx2 = periodic_noise2d(N2D, 170.0, 5102)
    wx = norm01(0.7 * wx + 0.3 * wx2)
    # 天气：0.35~1.0 的覆盖率权重
    weather = 0.60 + 0.40 * np.clip((wx - 0.15) / 0.7, 0.0, 1.0)
    cover = smoothstep(0.26, 0.76, norm01(m_blur, 10.0, 95.0)) * weather
    cover = np.clip(cover, 0.0, 1.0)

    # ---- T1 type：低频云型（0=层云 … 1=积云）
    t1 = periodic_noise2d(N2D, 260.0, 6101)
    t2 = periodic_noise2d(N2D, 80.0, 6102)
    typ = norm01(0.75 * t1 + 0.25 * t2, 2.0, 98.0)

    # ---- T2 noise atlas (3D Perlin-Worley packed in 2D)
    vol = build_volume()
    atlas = pack_atlas(vol)
    # 存 float 数组供快速采样 & 校验（渲染器用 atlas 解包）
    np.save(os.path.join(V4, "noise_vol.npy"), vol)

    # ---- T3 high cirrus（沿用 v1）
    high_src = os.path.join(OUT, "textures/tex_high.png")
    if not os.path.exists(high_src):
        raise SystemExit("missing tex_high; run build_cloud_slices.py first")
    high = np.asarray(Image.open(high_src).convert("L"), np.float32) / 255.0

    def save_gray(path, arr):
        Image.fromarray((np.clip(arr, 0, 1) * 255.0 + 0.5).astype(np.uint8), mode="L").save(path)

    save_gray(os.path.join(V4, "tex_cover.png"), cover)
    save_gray(os.path.join(V4, "tex_type.png"), typ)
    save_gray(os.path.join(V4, "tex_high.png"), high)
    Image.fromarray((np.clip(atlas, 0, 1) * 255.0 + 0.5).astype(np.uint8), mode="RGBA").save(
        os.path.join(V4, "tex_noise_atlas.png"))

    save_sheet(
        [
            ("tex_cover (weather / coverage)", cover),
            ("tex_type (0=stratus .. 1=cumulus)", typ),
            ("tex_noise_atlas (3D PW atlas, R=LF PW)", atlas[..., 0]),
            ("tex_high (8.5-10.5km cirrus)", high),
        ],
        os.path.join(OUT, "textures_v4_sheet.png"),
    )

    # 切片预览：把 3D 噪声沿竖轴切一张 xz 切片看结构
    print("saved", V4)
    print("vol stats", vol.min(), vol.max(), vol.mean(axis=(0, 1, 2)))


if __name__ == "__main__":
    main()
