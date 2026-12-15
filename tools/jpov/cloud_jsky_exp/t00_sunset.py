#!/usr/bin/env python3
"""用 t00 提取的 T map 渲染夕阳天空 + 云（暂不计算自遮挡）。

前提：把 t00 当作上半球 equirect（row0=天顶、最后一行=地平线）。
模型：out = T * sunset_sky(dir) + (1 - T) * cloud_color
- T 来自 t00_layers.npz（由 t00_extract.py 提取）；
- cloud_color 为统一暖白（没有自遮挡/方向吸收），可改。
同时输出：4:1 夕阳 equirect、朝太阳/背太阳的透视视角。
"""
import argparse
import json
import os

import numpy as np
from PIL import Image
from scipy.ndimage import map_coordinates

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "../../.."))
DEFAULT_LAYERS = os.path.join(ROOT, "output/t00_equirect_exp/t00_layers.npz")
DEFAULT_OUT = os.path.join(ROOT, "output/t00_equirect_exp")


def norm(v):
    return v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), 1e-8)


def sunset_sky(d, sun_dir, warm_cloud=(1.00, 0.87, 0.73), sun_color=(1.0, 0.85, 0.60)):
    """解析夕阳天空（y-up，d 单位向量）。返回 (...,3) 线性 RGB（0..1 左右）。"""
    y = np.clip(d[..., 1], 0.0, 1.0)
    sxz = norm(np.array([sun_dir[0], 0.0, sun_dir[2]], np.float32))
    dxz = norm(np.stack([d[..., 0], np.zeros_like(d[..., 1]), d[..., 2]], axis=-1))
    az = np.sum(dxz * sxz, axis=-1)  # -1..1，朝太阳为 1
    w = 0.5 + 0.5 * az

    zenith = np.array([0.055, 0.090, 0.240], np.float32)
    horizon_cool = np.array([0.42, 0.30, 0.43], np.float32)
    horizon_warm = np.array([1.05, 0.48, 0.16], np.float32)
    horizon = horizon_cool * (1 - w[..., None]) + horizon_warm * w[..., None]

    # 地平线暖带 + 中空粉紫过渡
    g_h = np.exp(-y / 0.10)[..., None]
    g_mid = np.exp(-((y - 0.22) / 0.16) ** 2)[..., None]
    sky = zenith * (1 - g_h) + horizon * g_h
    sky = sky * (1 - 0.18 * g_mid) + np.array([0.55, 0.28, 0.42], np.float32) * (0.18 * g_mid)

    mu = np.clip(np.sum(d * sun_dir, axis=-1), -1, 1)
    glow = (np.maximum(mu, 0.0) ** 12)[..., None] * np.array([0.75, 0.32, 0.10], np.float32) * 0.9
    sky = sky + glow
    # 日盘：直接用 sun_color 混合（不再加性 clip 成白色），保证与平行光同色
    sc = np.asarray(sun_color, np.float32)
    disc = np.clip((mu - np.cos(np.deg2rad(1.0))) / (np.cos(np.deg2rad(0.75)) - np.cos(np.deg2rad(1.0))), 0.0, 1.0)[..., None]
    sky = sky * (1.0 - disc) + sc * disc
    return np.clip(sky, 0.0, 1.0), np.array(warm_cloud, np.float32), sc


def sample_equirect(tex, u, v):
    """tex: (H,W) ; u in [0,1) wrap, v in [0,1] clamp -> bilinear."""
    H, W = tex.shape
    x = u * W - 0.5
    y = np.clip(v, 0.0, 1.0) * (H - 1)
    x0 = np.floor(x).astype(np.int64)
    tx = x - x0
    y0 = np.floor(y).astype(np.int64)
    ty = y - y0
    y1 = np.clip(y0 + 1, 0, H - 1)
    x0m = np.mod(x0, W)
    x1m = np.mod(x0 + 1, W)
    a = tex[y0, x0m] * (1 - tx) + tex[y0, x1m] * tx
    b = tex[y1, x0m] * (1 - tx) + tex[y1, x1m] * tx
    return a * (1 - ty) + b * ty


def dirs_equirect(W, H):
    u = (np.arange(W, dtype=np.float32) + 0.5) / W
    v = (np.arange(H, dtype=np.float32) + 0.5) / H
    phi = (u - 0.5) * 2 * np.pi
    el = (1.0 - v) * (0.5 * np.pi)
    cp, sp = np.cos(phi)[None, :], np.sin(phi)[None, :]
    ce, se = np.cos(el)[:, None], np.sin(el)[:, None]
    d = np.stack([ce * cp, np.broadcast_to(se, (H, W)), ce * sp], axis=-1).astype(np.float32)
    return d, u, v


def render_equirect(T_src, width, height, sun_dir, cloud_color, out_path, sun_color=(1.0,0.85,0.60)):
    d, u, v = dirs_equirect(width, height)
    sky, cc, sc = sunset_sky(d, sun_dir, cloud_color, sun_color)
    T = sample_equirect(T_src, np.broadcast_to(u[None, :], (height, width)),
                        np.broadcast_to(v[:, None], (height, width)))
    img = T[..., None] * sky + (1 - T[..., None]) * np.asarray(cloud_color, np.float32)[None, None, :]
    Image.fromarray(np.clip(np.rint(img * 255), 0, 255).astype(np.uint8), "RGB").save(out_path)
    return img


def dirs_persp(W, H, az_deg, pitch_deg, fov_x_deg):
    fx = 0.5 * W / np.tan(np.deg2rad(fov_x_deg) * 0.5)
    xs = (np.arange(W, dtype=np.float32) + 0.5 - W * 0.5) / fx
    ys = (H * 0.5 - (np.arange(H, dtype=np.float32) + 0.5)) / fx
    X, Y = np.meshgrid(xs, ys)
    # camera basis: forward at azimuth az, pitch up
    az = np.deg2rad(az_deg); pitch = np.deg2rad(pitch_deg)
    fwd = np.array([np.cos(pitch) * np.cos(az), np.sin(pitch), np.cos(pitch) * np.sin(az)], np.float32)
    right = np.array([-np.sin(az), 0.0, np.cos(az)], np.float32)
    up = np.cross(right, fwd).astype(np.float32)
    d = fwd[None, None, :] + X[..., None] * right[None, None, :] + Y[..., None] * up[None, None, :]
    return norm(d.astype(np.float32))


def render_persp(T_src, width, height, az_deg, pitch_deg, fov_x_deg, sun_dir,
                 cloud_color, out_path, ground=True, sun_color=(1.0,0.85,0.60)):
    d = dirs_persp(width, height, az_deg, pitch_deg, fov_x_deg)
    sky, cc, sc = sunset_sky(d, sun_dir, cloud_color, sun_color)
    u = (np.arctan2(d[..., 2], d[..., 0]) / (2 * np.pi) + 0.5) % 1.0
    el = np.arcsin(np.clip(d[..., 1], -1, 1))
    v = np.clip(1.0 - el / (0.5 * np.pi), 0.0, 1.0)
    T = sample_equirect(T_src, u, v)
    img = T[..., None] * sky + (1 - T[..., None]) * cc[None, None, :]
    if ground:
        below = d[..., 1] < 0
        g = np.clip(-d[..., 1] / 0.08, 0, 1)[..., None]
        ground_col = np.array([0.10, 0.08, 0.11], np.float32)[None, None, :] * (1 - g) + \
                     np.array([0.25, 0.17, 0.18], np.float32)[None, None, :] * g
        img = np.where(below[..., None], ground_col, img)
    Image.fromarray(np.clip(np.rint(img * 255), 0, 255).astype(np.uint8), "RGB").save(out_path)
    return img


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--layers", default=DEFAULT_LAYERS)
    ap.add_argument("--out", default=DEFAULT_OUT)
    ap.add_argument("--sun-el", type=float, default=4.0)
    ap.add_argument("--sun-az", type=float, default=20.0)
    ap.add_argument("--cloud-r", type=float, default=1.00)
    ap.add_argument("--cloud-g", type=float, default=0.87)
    ap.add_argument("--cloud-b", type=float, default=0.73)
    ap.add_argument("--suffix", default="", help="输出文件名后缀，例如 _mask")
    ap.add_argument("--sun-color-r", type=float, default=1.00)
    ap.add_argument("--sun-color-g", type=float, default=0.85)
    ap.add_argument("--sun-color-b", type=float, default=0.60)
    ap.add_argument("--match-sun", action="store_true", help="云色直接取日盘 sun_color（平行光与日盘同色）")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    L = np.load(args.layers)
    T = L["T"].astype(np.float32)
    el = np.deg2rad(args.sun_el); az = np.deg2rad(args.sun_az)
    sun_dir = np.array([np.cos(el) * np.cos(az), np.sin(el), np.cos(el) * np.sin(az)], np.float32)
    sun_color = (args.sun_color_r, args.sun_color_g, args.sun_color_b)
    if args.match_sun:
        cc = sun_color
    else:
        cc = (args.cloud_r, args.cloud_g, args.cloud_b)
    sfx = args.suffix
    render_equirect(T, 2048, 512, sun_dir, cc, os.path.join(args.out, f"t00_sunset_equirect{sfx}.png"), sun_color)
    render_persp(T, 1280, 720, args.sun_az, 30.0, 100.0, sun_dir, cc,
                 os.path.join(args.out, f"t00_sunset_sun_view{sfx}.png"), sun_color=sun_color)
    render_persp(T, 1280, 720, args.sun_az + 95.0, 30.0, 100.0, sun_dir, cc,
                 os.path.join(args.out, f"t00_sunset_away_view{sfx}.png"), sun_color=sun_color)
    render_persp(T, 1280, 720, args.sun_az + 55.0, 30.0, 100.0, sun_dir, cc,
                 os.path.join(args.out, f"t00_sunset_side_view{sfx}.png"), sun_color=sun_color)
    with open(os.path.join(args.out, f"t00_sunset_config{sfx}.json"), "w") as f:
        json.dump({"sun_az_deg": args.sun_az, "sun_el_deg": args.sun_el,
                   "cloud_color": list(cc),
                   "sun_color": list(sun_color),
                   "mapping": "t00 rows: row0=zenith, last=horizon; out=T*sky+(1-T)*cloud",
                   "self_occlusion": False}, f, indent=2)
    print("done", args.out)


if __name__ == "__main__":
    main()
