#!/usr/bin/env python3
"""v2 离线渲染：2D weather map + 竖直 profile + 3D 细节侵蚀（非切片堆叠）。

核心区别（相对 v1 的 3 张高度切片）：
  - v1：ρ 来自 3 张同源切片的阈值，轮廓随高度嵌套 → 仰视时像一摞相同薄片
  - v2：ρ = saturate(P - (1-P) * N3)，P = cover * bottomProfile * topProfile(type)，
        N3 是从 2D detail 纹理做三个投影拼出的 3D 感侵蚀噪声 →
        每个高度的轮廓都被不同的 3D 噪声刻出来，不再是同形切片

用法：
  cd /james_pm/ai_infra_1
  python3 tools/jpov/cloud_slice_exp/render_cloud_v2.py --out output/cloud_slice_exp/renders_v2
"""
import argparse
import os

import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter

import render_cloud_slices as base

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "../../.."))
DEFAULT_TEX = os.path.join(ROOT, "output/cloud_slice_exp/textures_v2")
DEFAULT_OUT = os.path.join(ROOT, "output/cloud_slice_exp/renders_v2")

N = base.N
PERIOD_M = base.PERIOD_M
MAIN_BASE_M = base.MAIN_BASE_M
MAIN_TOP_M = base.MAIN_TOP_M
MAX_DIST_M = base.MAX_DIST_M
WIND_MAIN = base.WIND_MAIN
SIGMA_MAIN = base.SIGMA_MAIN


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def load_tex(path):
    arr = np.asarray(Image.open(path).convert("L"), dtype=np.float32) / 255.0
    assert arr.shape == (N, N), (path, arr.shape)
    return arr.astype(np.float32)


def sample_density(cov, typ, det, x, z, yn):
    u = (x / PERIOD_M) % 1.0
    v = (z / PERIOD_M) % 1.0
    c = base.bilinear_wrap(cov, u, v)
    ty = base.bilinear_wrap(typ, u, v)

    bottom = smoothstep(0.0, 0.10, yn)
    top_start = 0.45 + 0.30 * ty
    top_end = np.minimum(top_start + 0.50, 1.0)
    top = 1.0 - smoothstep(top_start, top_end, yn)
    p = np.clip(1.10 * c * bottom * top, 0.0, 1.0)

    # 用 2D detail 的三个投影（xz / x-y / z-y）拼 3D 感噪声；
    # s=40: detail 纹理的细节周期约 48km/40 = 1.2km。
    s = 40.0
    ys = yn * (s / 24.0)
    n1 = base.bilinear_wrap(det, u * s, ys)
    n2 = base.bilinear_wrap(det, v * s + 0.37, ys + 0.21)
    n3 = base.bilinear_wrap(det, u * s + 0.61, v * s + 0.13)
    n = 0.45 * n1 + 0.35 * n2 + 0.20 * n3
    n = np.clip((n - 0.5) * 1.7 + 0.5, 0.0, 1.0)

    # 值侵蚀（value erosion）：核心不被侵蚀，边缘被 3D 噪声刻出形状
    rho = np.clip(p - (1.0 - p) * n * 1.25, 0.0, 1.0)
    return rho


def integrate_main_v2(dx, dy, dz, cam, textures, samples, time_s):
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
    cov = textures["cover"]
    typ = textures["type"]
    det = textures["detail"]
    for i in range(samples):
        t = t0 + (i + 0.5) * ds
        x = cam[0] + t * dx - WIND_MAIN[0] * time_s
        z = cam[2] + t * dz - WIND_MAIN[1] * time_s
        yn = (cam[1] + t * dy - MAIN_BASE_M) / (MAIN_TOP_M - MAIN_BASE_M)
        rho = sample_density(cov, typ, det, x, z, yn) * base.slab_profile(yn)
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
        mc, mT = integrate_main_v2(dx, dy, dz, cam, textures, main_samples, time_s)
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

    # cover 在 weather-map 层用：模糊成平滑覆盖率场（正式版直接采样低分辨率天气图）。
    cover = load_tex(os.path.join(args.tex, "tex_cover.png"))
    cover = np.clip(gaussian_filter(cover, 25.0, mode="wrap") * 1.15, 0.0, 1.0)
    textures = {
        "cover": cover,
        "type": load_tex(os.path.join(args.tex, "tex_type.png")),
        "detail": load_tex(os.path.join(args.tex, "tex_detail.png")),
        "high": load_tex(os.path.join(args.tex, "tex_high.png")),
    }

    views = [
        ("hero", 1280, 720, 20.0, 10.0, 100.0),
        ("low", 1280, 720, 20.0, 3.0, 100.0),
        ("up", 1280, 720, 20.0, 35.0, 85.0),
        ("away", 1280, 720, 200.0, 8.0, 100.0),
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
