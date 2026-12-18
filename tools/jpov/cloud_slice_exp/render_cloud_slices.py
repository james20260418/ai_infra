#!/usr/bin/env python3
"""离线高质量渲染：验证 4 张 2D 周期云纹理的 2.5D slab 采样效果。

- 主云层：3 km - 5 km，3 张高度切片（底/中/顶）三线性插值；
- 高层薄云：8.5 km - 10.5 km，1 张 2D 图；
- 不做自遮挡：只做视线积分 + 按高度变化的简单受光色；
- 双轴周期（GL_REPEAT 语义），风只做 UV 平移；
- 可选 mode=single 做「单平面」A/B 对照。

用法：
  cd /james_pm/ai_infra_1
  python3 tools/jpov/cloud_slice_exp/render_cloud_slices.py --out output/cloud_slice_exp/renders
"""
import argparse
import math
import os

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "../../.."))
DEFAULT_TEX = os.path.join(ROOT, "output/cloud_slice_exp/textures")
DEFAULT_OUT = os.path.join(ROOT, "output/cloud_slice_exp/renders")

N = 2048
PERIOD_M = 48000.0

MAIN_BASE_M = 3000.0
MAIN_TOP_M = 5000.0
HIGH_BASE_M = 8500.0
HIGH_TOP_M = 10500.0
MAX_DIST_M = 60000.0

WIND_MAIN = (9.0 * math.cos(math.radians(70.0)), 9.0 * math.sin(math.radians(70.0)))
WIND_HIGH = (16.0 * math.cos(math.radians(35.0)), 16.0 * math.sin(math.radians(35.0)))

SIGMA_MAIN = 0.0045
SIGMA_HIGH = 0.0025

SKY_ZENITH = np.array([0.26, 0.44, 0.76], np.float32)
SKY_HORIZON = np.array([0.78, 0.84, 0.91], np.float32)
GROUND_DARK = np.array([0.36, 0.39, 0.42], np.float32)
GROUND_LIGHT = np.array([0.46, 0.49, 0.52], np.float32)
CLOUD_AMBIENT = np.array([0.50, 0.56, 0.66], np.float32)
CLOUD_SUNLIT = np.array([1.00, 0.98, 0.94], np.float32)


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def load_tex(path):
    arr = np.asarray(Image.open(path).convert("L"), dtype=np.float32) / 255.0
    assert arr.shape == (N, N), (path, arr.shape)
    return arr.astype(np.float32)


def bilinear_wrap(tex, u, v):
    """u,v 为周期 [0,1) 坐标；tex[row(z), col(x)]。"""
    xs = u * N - 0.5
    ys = v * N - 0.5
    x0 = np.floor(xs).astype(np.int64)
    y0 = np.floor(ys).astype(np.int64)
    fx = (xs - x0).astype(np.float32)
    fy = (ys - y0).astype(np.float32)
    x1 = (x0 + 1) % N
    y1 = (y0 + 1) % N
    x0 %= N
    y0 %= N
    a = tex[y0, x0] * (1.0 - fx) + tex[y0, x1] * fx
    b = tex[y1, x0] * (1.0 - fx) + tex[y1, x1] * fx
    return a * (1.0 - fy) + b * fy


def sample_main_slab(slices, x, z, y_norm):
    """3 张切片：节点 0.15 / 0.50 / 0.85，两端夹住。"""
    u = (x / PERIOD_M) % 1.0
    v = (z / PERIOD_M) % 1.0
    rho0 = bilinear_wrap(slices[0], u, v)
    rho1 = bilinear_wrap(slices[1], u, v)
    rho2 = bilinear_wrap(slices[2], u, v)
    yn = np.clip(y_norm, 0.15, 0.85)
    w1 = np.clip((yn - 0.15) / 0.35, 0.0, 1.0)
    w2 = np.clip((yn - 0.50) / 0.35, 0.0, 1.0)
    rho_mid = rho0 * (1.0 - w1) + rho1 * w1
    rho_top = rho1 * (1.0 - w2) + rho2 * w2
    return np.where(yn <= 0.5, rho_mid, rho_top)


def slab_profile(yn, edge=0.12):
    return smoothstep(0.0, edge, yn) * (1.0 - smoothstep(1.0 - edge, 1.0, yn))


def cloud_emission(yn):
    k = np.clip(0.30 + 0.70 * yn, 0.0, 1.0)[..., None]
    return CLOUD_AMBIENT * (1.0 - k) + CLOUD_SUNLIT * k


def camera_dirs(width, height, yaw_deg, pitch_deg, hfov_deg):
    aspect = width / float(height)
    tan_half = math.tan(math.radians(hfov_deg) * 0.5)
    xs = (np.arange(width, dtype=np.float32) + 0.5) / width * 2.0 - 1.0
    ys = 1.0 - (np.arange(height, dtype=np.float32) + 0.5) / height * 2.0
    px, py = np.meshgrid(xs, ys)
    yaw = math.radians(yaw_deg)
    pitch = math.radians(pitch_deg)
    fwd = np.array([math.sin(yaw) * math.cos(pitch), math.sin(pitch),
                    math.cos(yaw) * math.cos(pitch)], np.float32)
    world_up = np.array([0.0, 1.0, 0.0], np.float32)
    right = np.cross(world_up, fwd)
    right /= np.linalg.norm(right)
    up = np.cross(fwd, right)
    dx = fwd[0] + px * tan_half * right[0] + py * (tan_half / aspect) * up[0]
    dy = fwd[1] + px * tan_half * right[1] + py * (tan_half / aspect) * up[1]
    dz = fwd[2] + px * tan_half * right[2] + py * (tan_half / aspect) * up[2]
    inv = 1.0 / np.sqrt(dx * dx + dy * dy + dz * dz)
    return dx * inv, dy * inv, dz * inv


def sky_color(dy):
    # 天顶到地平线的简单渐变
    t = np.clip(np.sqrt(np.maximum(dy, 0.0)), 0.0, 1.0)[..., None]
    return SKY_HORIZON * (1.0 - t) + SKY_ZENITH * t


def integrate_slab(dx, dy, dz, cam, base_y, top_y, tex_args, sigma, samples,
                   wind, time_s, single=False):
    """返回 (color, transmittance)，只处理命中的像素；未命中返回 T=1。"""
    h, w = dx.shape
    color = np.zeros((h, w, 3), np.float32)
    trans = np.ones((h, w), np.float32)
    if single:
        # 单平面：固定在中面，一次采样，按等效厚度给 alpha
        mid_y = 0.5 * (base_y + top_y)
        hit = dy > 1e-4
        t = np.where(hit, (mid_y - cam[1]) / np.maximum(dy, 1e-6), 0.0)
        ok = hit & (t > 0.0) & (t < MAX_DIST_M)
        if not np.any(ok):
            return color, trans
        x = cam[0] + t * dx - wind[0] * time_s
        z = cam[2] + t * dz - wind[1] * time_s
        rho = bilinear_wrap(tex_args[1], (x / PERIOD_M) % 1.0, (z / PERIOD_M) % 1.0)
        tau = sigma * rho * (top_y - base_y)
        a = 1.0 - np.exp(-tau)
        emit = cloud_emission(np.full_like(rho, 0.5))
        color[ok] = emit[ok] * a[ok, None]
        trans[ok] = 1.0 - a[ok]
        return color, trans

    hit = dy > 1e-4
    t0 = np.where(hit, (base_y - cam[1]) / np.maximum(dy, 1e-6), 0.0)
    t1 = np.where(hit, (top_y - cam[1]) / np.maximum(dy, 1e-6), 0.0)
    ok = hit & (t1 > 0.0) & (t0 < MAX_DIST_M)
    if not np.any(ok):
        return color, trans
    t1 = np.minimum(t1, MAX_DIST_M)
    ds = (t1 - t0) / samples
    acc = np.zeros((h, w, 3), np.float32)
    T = np.ones((h, w), np.float32)
    for i in range(samples):
        t = t0 + (i + 0.5) * ds
        x = cam[0] + t * dx - wind[0] * time_s
        z = cam[2] + t * dz - wind[1] * time_s
        yn = (cam[1] + t * dy - base_y) / (top_y - base_y)
        rho = sample_main_slab(tex_args, x, z, yn) * slab_profile(yn)
        rho = np.where(ok, rho, 0.0)
        a = 1.0 - np.exp(-sigma * rho * ds)
        # 远距离淡出，避免云底在 60km 处硬切出一条天际线
        fade = np.clip((MAX_DIST_M - t) / 14000.0, 0.0, 1.0)
        a = a * fade
        emit = cloud_emission(yn)
        # 空气透视：距离越远越融进地平线霾
        haze = 1.0 - np.exp(-t / 220000.0)
        emit = emit * (1.0 - haze[..., None]) + SKY_HORIZON * haze[..., None]
        acc += (T * a)[..., None] * emit
        T *= (1.0 - a)
    color = acc
    trans = T
    return color, trans


def integrate_high(dx, dy, dz, cam, tex, sigma, samples, wind, time_s):
    h, w = dx.shape
    color = np.zeros((h, w, 3), np.float32)
    trans = np.ones((h, w), np.float32)
    hit = dy > 1e-4
    t0 = np.where(hit, (HIGH_BASE_M - cam[1]) / np.maximum(dy, 1e-6), 0.0)
    t1 = np.where(hit, (HIGH_TOP_M - cam[1]) / np.maximum(dy, 1e-6), 0.0)
    ok = hit & (t1 > 0.0) & (t0 < MAX_DIST_M)
    if not np.any(ok):
        return color, trans
    t1 = np.minimum(t1, MAX_DIST_M)
    ds = (t1 - t0) / samples
    acc = np.zeros((h, w, 3), np.float32)
    T = np.ones((h, w), np.float32)
    for i in range(samples):
        t = t0 + (i + 0.5) * ds
        x = cam[0] + t * dx - wind[0] * time_s
        z = cam[2] + t * dz - wind[1] * time_s
        yn = (cam[1] + t * dy - HIGH_BASE_M) / (HIGH_TOP_M - HIGH_BASE_M)
        rho = bilinear_wrap(tex, (x / PERIOD_M) % 1.0, (z / PERIOD_M) % 1.0)
        rho = rho * slab_profile(yn, edge=0.2)
        rho = np.where(ok, rho, 0.0)
        a = 1.0 - np.exp(-sigma * rho * ds)
        fade = np.clip((MAX_DIST_M - t) / 14000.0, 0.0, 1.0)
        a = a * fade
        emit = cloud_emission(np.full_like(yn, 0.65))
        haze = 1.0 - np.exp(-t / 220000.0)
        emit = emit * (1.0 - haze[..., None]) + SKY_HORIZON * haze[..., None]
        acc += (T * a)[..., None] * emit
        T *= (1.0 - a)
    return acc, T


def ground_color(dx, dy, dz, cam):
    h, w = dx.shape
    out = np.zeros((h, w, 3), np.float32)
    down = dy < -1e-4
    t = np.where(down, -cam[1] / np.minimum(dy, -1e-6), 0.0)
    x = cam[0] + t * dx
    z = cam[2] + t * dz
    # 100m 软棋盘（三角波插值），避免硬边摩尔纹；远处融入地平线霾。
    sx = (x / 100.0) % 1.0
    sz = (z / 100.0) % 1.0
    tri = (np.abs(sx - 0.5) + np.abs(sz - 0.5)) * 0.5
    edge = smoothstep(0.34, 0.5, tri)
    base = GROUND_LIGHT * (1.0 - edge[..., None]) + GROUND_DARK * edge[..., None]
    fog = 1.0 - np.exp(-t / 15000.0)
    col = base * (1.0 - fog[..., None]) + SKY_HORIZON * fog[..., None]
    out[down] = col[down]
    # 地平线以下但极接近 0 的缝
    near_h = (~down) & (dy < 1e-3)
    out[near_h] = SKY_HORIZON
    return out, down


def render_view(width, height, yaw, pitch, hfov, textures, time_s, mode, main_samples, high_samples, ss=1):
    width = width * ss
    height = height * ss
    dx, dy, dz = camera_dirs(width, height, yaw, pitch, hfov)
    cam = np.array([0.0, 1.7, 0.0], np.float32)
    sky = sky_color(dy)
    out = sky.copy()

    gcol, ground_mask = ground_color(dx, dy, dz, cam)
    out[ground_mask] = gcol[ground_mask]

    # 天空（含云）只在地平线以上绘制
    above = dy > 0.0
    if np.any(above):
        # 高层在远，先积分
        hc, hT = integrate_high(dx, dy, dz, cam, textures["high"],
                                SIGMA_HIGH, high_samples, WIND_HIGH, time_s)
        bg = out.copy()
        high_layer = hc + hT[..., None] * bg
        layer = high_layer
        if mode == "slab":
            mc, mT = integrate_slab(dx, dy, dz, cam, MAIN_BASE_M, MAIN_TOP_M,
                                    textures["main_slices"], SIGMA_MAIN, main_samples,
                                    WIND_MAIN, time_s)
        else:
            mc, mT = integrate_slab(dx, dy, dz, cam, MAIN_BASE_M, MAIN_TOP_M,
                                    textures["main_slices"], SIGMA_MAIN, 1,
                                    WIND_MAIN, time_s, single=True)
        layer = mc + mT[..., None] * layer
        out = np.where(above[..., None], layer, out)

    return np.clip(out, 0.0, 1.0)


def save_rgb(path, arr):
    # 加 1/255 量级的蓝噪声抖动，抑制平滑渐变处的 8-bit 色带。
    rng = np.random.default_rng(12345)
    dither = (rng.random(arr.shape, dtype=np.float32) - 0.5) / 255.0
    img = Image.fromarray((np.clip(arr + dither, 0, 1) * 255.0 + 0.5).astype(np.uint8), mode="RGB")
    img.save(path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tex", default=DEFAULT_TEX)
    ap.add_argument("--out", default=DEFAULT_OUT)
    ap.add_argument("--time", type=float, default=300.0)
    ap.add_argument("--main-samples", type=int, default=24)
    ap.add_argument("--high-samples", type=int, default=10)
    ap.add_argument("--ss", type=int, default=2, help="超采样倍数（离线抗锯齿）")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)

    textures = {
        "main_slices": [
            load_tex(os.path.join(args.tex, "tex_main_0.png")),
            load_tex(os.path.join(args.tex, "tex_main_1.png")),
            load_tex(os.path.join(args.tex, "tex_main_2.png")),
        ],
        "high": load_tex(os.path.join(args.tex, "tex_high.png")),
    }

    views = [
        ("hero", 1280, 720, 20.0, 10.0, 100.0, "slab"),
        ("low", 1280, 720, 20.0, 3.0, 100.0, "slab"),
        ("up", 1280, 720, 20.0, 35.0, 85.0, "slab"),
        ("away", 1280, 720, 200.0, 8.0, 100.0, "slab"),
        ("hero_single", 1280, 720, 20.0, 10.0, 100.0, "single"),
        ("low_single", 1280, 720, 20.0, 3.0, 100.0, "single"),
    ]
    for name, w, h, yaw, pitch, fov, mode in views:
        arr = render_view(w, h, yaw, pitch, fov, textures, args.time, mode,
                          args.main_samples, args.high_samples, ss=args.ss)
        if args.ss > 1:
            img = Image.fromarray((np.clip(arr, 0, 1) * 255.0 + 0.5).astype(np.uint8), mode="RGB")
            img = img.resize((w, h), Image.LANCZOS)
            arr = np.asarray(img, np.float32) / 255.0
        path = os.path.join(args.out, f"render_{name}.png")
        save_rgb(path, arr)
        print("saved", path)


if __name__ == "__main__":
    main()
