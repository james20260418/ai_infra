#!/usr/bin/env python3
"""v3 离线渲染：weather map + vertical profile + 真 3D 噪声 value erosion。

纹理（4×2D + 小 3D 噪声体）：
  tex_cover (2D) : 低频 weather map（运行时模糊）
  tex_type  (2D) : 局部云顶高度/云型
  tex_detail(2D) : 高频边缘侵蚀
  tex_high  (2D) : 高层丝缕
  noise3d        : 192×64×192 周期 3D fBm（192³ 级 R8 ≈ 2.4 MB 量级）
核心密度：D = saturate((thr - N3) * sharp)，thr = ks*cover*bottom*top(type) + bias。
N3 在垂直方向相关长度 ~650m，不同高度轮廓由 3D 噪声重新决定。

用法：
  cd /james_pm/ai_infra_1
  python3 tools/jpov/cloud_slice_exp/render_cloud_v3.py --out output/cloud_slice_exp/renders_v3
"""
import argparse
import os

import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter

import render_cloud_slices as base

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "../../.."))
DEFAULT_TEX = os.path.join(ROOT, "output/cloud_slice_exp/textures_v3")
DEFAULT_OUT = os.path.join(ROOT, "output/cloud_slice_exp/renders_v3")

N = base.N
PERIOD_M = base.PERIOD_M
MAIN_BASE_M = base.MAIN_BASE_M
MAIN_TOP_M = base.MAIN_TOP_M
MAX_DIST_M = base.MAX_DIST_M
WIND_MAIN = base.WIND_MAIN
SIGMA_MAIN = base.SIGMA_MAIN

KS = 0.80
BIAS = 0.12
SHARP = 2.2


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def load_tex(path):
    arr = np.asarray(Image.open(path).convert("L"), dtype=np.float32) / 255.0
    assert arr.shape == (N, N), (path, arr.shape)
    return arr.astype(np.float32)


def sample3d(vol, u, v, yn):
    nz, ny, nx = vol.shape
    xs = (u % 1.0) * nx - 0.5
    zs = (v % 1.0) * nz - 0.5
    ys = np.clip(yn, 0.0, 1.0) * (ny - 1)
    x0 = np.floor(xs).astype(np.int64)
    fx = (xs - x0).astype(np.float32)
    x1 = (x0 + 1) % nx
    x0 %= nx
    z0 = np.floor(zs).astype(np.int64)
    fz = (zs - z0).astype(np.float32)
    z1 = (z0 + 1) % nz
    z0 %= nz
    y0 = np.floor(ys).astype(np.int64)
    fy = (ys - y0).astype(np.float32)
    y1 = np.minimum(y0 + 1, ny - 1)
    y0 = np.clip(y0, 0, ny - 1)

    c00 = vol[z0, y0, x0] * (1 - fx) + vol[z0, y0, x1] * fx
    c10 = vol[z1, y0, x0] * (1 - fx) + vol[z1, y0, x1] * fx
    c01 = vol[z0, y1, x0] * (1 - fx) + vol[z0, y1, x1] * fx
    c11 = vol[z1, y1, x0] * (1 - fx) + vol[z1, y1, x1] * fx
    return (c00 * (1 - fz) + c10 * fz) * (1 - fy) + (c01 * (1 - fz) + c11 * fz) * fy


def sample_density(cover, typ, det, vol, x, z, yn):
    u = (x / PERIOD_M) % 1.0
    v = (z / PERIOD_M) % 1.0
    c = base.bilinear_wrap(cover, u, v)
    ty = base.bilinear_wrap(typ, u, v)
    dd = base.bilinear_wrap(det, u * 24.0, v * 24.0)  # ~2km 周期的高频边缘细节

    bottom = smoothstep(0.0, 0.09, yn)
    top_start = 0.50 + 0.30 * ty
    top_end = np.minimum(top_start + 0.42, 1.0)
    top = 1.0 - smoothstep(top_start, top_end, yn)

    n3 = sample3d(vol, u, v, yn)
    thr = np.clip(KS * c * bottom * top + BIAS, 0.0, 1.0)
    d = np.clip((thr - n3) * SHARP, 0.0, 1.0)
    d = np.clip(d - (1.0 - d) * dd * 0.25, 0.0, 1.0)
    return d


def integrate_main_v3(dx, dy, dz, cam, textures, samples, time_s):
    h, w = dx.shape
    color = np.zeros((h, w, 3), np.float32)
    trans = np.ones((h, w), np.float32)
    hit = dy > 1e-4
    t0 = np.where(hit, (MAIN_BASE_M - cam[1]) / np.maximum(dy, 1e-6), 0.0)
    t1 = np.where(hit, (MAIN_TOP_M - cam[1]) / np.maximum(dy, 1e-6), 0.0)
    ok = hit & (t1 > 0.0) & (t0 < MAX_DIST_M)
    if not np.any(ok):
        return color, trans
    t1 = np.minimum(t1, MAX_DIST_M)
    ds = (t1 - t0) / samples
    acc = np.zeros((h, w, 3), np.float32)
    T = np.ones((h, w), np.float32)
    cover = textures["cover"]
    typ = textures["type"]
    det = textures["detail"]
    vol = textures["noise3d"]
    for i in range(samples):
        t = t0 + (i + 0.5) * ds
        x = cam[0] + t * dx - WIND_MAIN[0] * time_s
        z = cam[2] + t * dz - WIND_MAIN[1] * time_s
        yn = (cam[1] + t * dy - MAIN_BASE_M) / (MAIN_TOP_M - MAIN_BASE_M)
        rho = sample_density(cover, typ, det, vol, x, z, yn) * base.slab_profile(yn)
        rho = np.where(ok, rho, 0.0)
        a = 1.0 - np.exp(-SIGMA_MAIN * rho * ds)
        fade = np.clip((MAX_DIST_M - t) / 14000.0, 0.0, 1.0)
        a = a * fade
        emit = base.cloud_emission(yn)
        haze = 1.0 - np.exp(-t / 220000.0)
        emit = emit * (1.0 - haze[..., None]) + base.SKY_HORIZON * haze[..., None]
        acc += (T * a)[..., None] * emit
        T *= (1.0 - a)
    return acc, T


def render_view(width, height, yaw, pitch, hfov, textures, time_s, main_samples,
                high_samples, ss=1):
    width = width * ss
    height = height * ss
    dx, dy, dz = base.camera_dirs(width, height, yaw, pitch, hfov)
    cam = np.array([0.0, 1.7, 0.0], np.float32)
    out = base.sky_color(dy).copy()
    gcol, ground_mask = base.ground_color(dx, dy, dz, cam)
    out[ground_mask] = gcol[ground_mask]

    above = dy > 0.0
    if np.any(above):
        hc, hT = base.integrate_high(dx, dy, dz, cam, textures["high"],
                                     base.SIGMA_HIGH, high_samples,
                                     base.WIND_HIGH, time_s)
        layer = hc + hT[..., None] * out
        mc, mT = integrate_main_v3(dx, dy, dz, cam, textures, main_samples, time_s)
        layer = mc + mT[..., None] * layer
        out = np.where(above[..., None], layer, out)
    return np.clip(out, 0.0, 1.0)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tex", default=DEFAULT_TEX)
    ap.add_argument("--out", default=DEFAULT_OUT)
    ap.add_argument("--time", type=float, default=300.0)
    ap.add_argument("--main-samples", type=int, default=24)
    ap.add_argument("--high-samples", type=int, default=10)
    ap.add_argument("--ss", type=int, default=2)
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)

    cover = load_tex(os.path.join(args.tex, "tex_cover.png"))
    cover = np.clip(gaussian_filter(cover, 25.0, mode="wrap") * 1.15, 0.0, 1.0)
    textures = {
        "cover": cover,
        "type": load_tex(os.path.join(args.tex, "tex_type.png")),
        "detail": load_tex(os.path.join(args.tex, "tex_detail.png")),
        "high": load_tex(os.path.join(args.tex, "tex_high.png")),
        "noise3d": np.load(os.path.join(args.tex, "noise3d.npy")),
    }

    views = [
        ("hero", 1280, 720, 20.0, 10.0, 100.0),
        ("low", 1280, 720, 20.0, 3.0, 100.0),
        ("up", 1280, 720, 20.0, 35.0, 85.0),
    ]
    for name, w, h, yaw, pitch, fov in views:
        arr = render_view(w, h, yaw, pitch, fov, textures, args.time,
                          args.main_samples, args.high_samples, ss=args.ss)
        if args.ss > 1:
            img = Image.fromarray((np.clip(arr, 0, 1) * 255.0 + 0.5).astype(np.uint8), mode="RGB")
            img = img.resize((w, h), Image.LANCZOS)
            arr = np.asarray(img, np.float32) / 255.0
        path = os.path.join(args.out, f"render_{name}.png")
        base.save_rgb(path, arr)
        print("saved", path)


if __name__ == "__main__":
    main()
