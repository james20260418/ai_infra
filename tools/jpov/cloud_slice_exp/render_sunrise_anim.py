#!/usr/bin/env python3
"""sunrise 动画：太阳从地平线（el≈0.6°）升到高仰角（el≈55°），场景色从 sunset 渐变到 day。

每帧：
  - 按仰角插值 scene（sunset → day 调色板 / sun_color / ambient / exposure / glow）
  - 按当前 sun_dir 重建太阳透过率体积（res_div=2, 40 步 × 160 m）
  - 1280×720 原生、128 步（2026-12-18：原生分辨率去掉上采样模糊；步数 48→128 消远云片状）

用法：
  cd /james_pm/ai_infra_1
  python3 tools/jpov/cloud_slice_exp/render_sunrise_anim.py --frames 48 \
      --out output/cloud_slice_exp/anim_sunrise
"""
import argparse
import math
import os
import shutil
import subprocess
import sys
import time

import numpy as np
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import render_cloud_v4 as r  # noqa: E402

OUT_ROOT = os.path.join(r.OUT, "anim_sunrise")

W, H = 1280, 720
STEPS = 128
YAW, PITCH, FOV = 20.0, 28.0, 100.0
EL_START, EL_END = 0.6, 55.0

COLOR_KEYS = ["sun_color", "sky_zenith", "sky_horizon", "amb_top", "amb_hor",
              "bounce_color", "sun_disk_color", "ground_near"]
SCALAR_KEYS = ["amb_gain", "bounce_gain", "exposure", "sun_radius", "haze_scale"]


def smoothstep(e0, e1, x):
    t = float(np.clip((x - e0) / (e1 - e0), 0.0, 1.0))
    return t * t * (3.0 - 2.0 * t)


GOLDEN = dict(
    sun_color=np.array([1.25, 0.95, 0.66], np.float32),
    sky_zenith=np.array([0.22, 0.34, 0.62], np.float32),
    sky_horizon=np.array([0.95, 0.72, 0.45], np.float32),
    amb_top=np.array([0.30, 0.38, 0.56], np.float32),
    amb_hor=np.array([0.62, 0.52, 0.42], np.float32),
    amb_gain=0.56, bounce_color=np.array([0.50, 0.40, 0.30], np.float32),
    bounce_gain=0.15,
    exposure=1.10,
    sun_radius=math.radians(0.53),
    sun_disk_color=np.array([4.3, 3.1, 1.7], np.float32),
    glow_hi=(0.30, 24.0), glow_lo=(0.18, 3.0),
    haze_scale=85000.0,
    ground_near=np.array([0.27, 0.26, 0.26], np.float32),
    stars=False,
)


def _mix(a, b, t):
    out = {}
    for k in COLOR_KEYS:
        out[k] = (np.array(a[k], np.float32) * (1 - t) + np.array(b[k], np.float32) * t).astype(np.float32)
    for k in SCALAR_KEYS:
        out[k] = float(a[k] * (1 - t) + b[k] * t)
    for k in ("glow_hi", "glow_lo"):
        out[k] = (float(a[k][0] * (1 - t) + b[k][0] * t),
                  float(a[k][1] * (1 - t) + b[k][1] * t))
    return out


def make_scene(el_deg):
    """el_deg 处的场景：sunset → golden → day 三段插值 + 当前太阳方向。"""
    if el_deg <= 2.2:
        sc = dict(r.SCENES["sunset"])
    elif el_deg <= 10.0:
        t = smoothstep(2.2, 10.0, el_deg)
        sc = _mix(r.SCENES["sunset"], GOLDEN, t)
    elif el_deg <= 24.0:
        t = smoothstep(10.0, 24.0, el_deg)
        sc = _mix(GOLDEN, r.SCENES["day"], t)
    else:
        sc = dict(r.SCENES["day"])
    az = math.radians(20.0)
    e = math.radians(el_deg)
    sc["sun_dir"] = r.unit([math.sin(az) * math.cos(e), math.sin(e), math.cos(az) * math.cos(e)])
    sc["stars"] = False
    return sc


def render_frame(dens, tup, vol, el_deg, w=W, h=H, steps=STEPS, factors=None, cover=None, typ=None):
    r.set_scene_dict(make_scene(el_deg))
    trans = r.build_sun_grid(dens, None, None, None, r.SUN_DIR, res_div=2, nsteps=40, step_m=160.0)
    return r.render_view(w, h, YAW, PITCH, FOV, dens, trans, None,
                         ss=1, steps=steps, vol=vol, tup_grid=tup, factors=factors, cover=cover, typ=typ)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--frames", type=int, default=48)
    ap.add_argument("--out", default=OUT_ROOT)
    ap.add_argument("--factors", default="1.0")
    ap.add_argument("--preview", action="store_true")
    ap.add_argument("--start", type=int, default=0)
    ap.add_argument("--end", type=int, default=-1)
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    factors = tuple(float(x) for x in args.factors.split(","))
    multi = len(factors) > 1

    def frame_dir(f):
        if not multi and f == 1.0:
            return os.path.join(args.out, "frames")
        return os.path.join(args.out, "frames_x%s" % ("%g" % f))

    for f in factors:
        os.makedirs(frame_dir(f), exist_ok=True)

    cover, typ, high, vol = r.load_textures()
    dens = np.load(os.path.join(r.CACHE_DIR, "dens.npz"))["dens"]
    tup = r.build_tup_grid(dens)

    n = args.frames

    def elev(i):
        f = i / float(n - 1)
        return EL_START + (EL_END - EL_START) * (f ** 1.5)

    if args.preview:
        idxs = [0, n // 6, n // 3, n // 2, 2 * n // 3, n - 1]
        Wp, Hp, sp = 480, 270, 32
        tiles = []
        for i in idxs:
            el = elev(i)
            t0 = time.time()
            arr = render_frame(dens, tup, vol, el, w=Wp, h=Hp, steps=sp)
            p = os.path.join(args.out, "preview_%02d.png" % i)
            r.save_rgb(p, arr)
            tiles.append((el, arr))
            print("preview frame", i, "el=%.1f" % el, "%.1fs" % (time.time() - t0), flush=True)
        sheet = Image.new("RGB", (Wp * 3, (Hp + 24) * 2), (12, 12, 12))
        d = ImageDraw.Draw(sheet)
        for k, (el, arr) in enumerate(tiles):
            rr, cc = divmod(k, 3)
            im = Image.fromarray((np.clip(arr, 0, 1) * 255).astype(np.uint8))
            sheet.paste(im, (cc * Wp, rr * (Hp + 24) + 24))
            d.text((cc * Wp + 8, rr * (Hp + 24) + 6), "el=%.1f" % el, fill=(230, 230, 230))
        sheet.save(os.path.join(args.out, "preview_sheet.png"))
        print("saved preview sheet")
        return

    end = n if args.end < 0 else min(n, args.end)
    t_all = time.time()
    for i in range(args.start, end):
        ps = [os.path.join(frame_dir(f), "frame_%03d.png" % i) for f in factors]
        if all(os.path.exists(p) for p in ps):
            continue
        el = elev(i)
        t0 = time.time()
        arrs = render_frame(dens, tup, vol, el, factors=factors, cover=cover, typ=typ)
        if not multi:
            arrs = [arrs]
        for f, p, arr in zip(factors, ps, arrs):
            r.save_rgb(p, arr)
        print("frame %03d/%d el=%.2f %.1fs" % (i, n, el, time.time() - t0), flush=True)
    print("all frames done %.1fs" % (time.time() - t_all))


if __name__ == "__main__":
    main()
