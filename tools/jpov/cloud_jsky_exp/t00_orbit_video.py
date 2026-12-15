#!/usr/bin/env python3
"""相机原地环视一周的 mp4（t00 去阴影 T + 匹配日盘/平行光颜色的夕阳）。"""
import os, sys, subprocess, shutil
import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import t00_sunset as S

ROOT = os.path.normpath(os.path.join(HERE, "../../.."))
OUT = os.path.join(ROOT, "output/t00_equirect_exp")
LAYERS = os.path.join(OUT, "t00_layers_shadowfree.npz")
MP4 = os.path.join(OUT, "t00_orbit_shadowfree_match.mp4")
W, H = 1280, 720
N = 360
FPS = 30
PITCH = 24.0
FOVX = 100.0
SUN_AZ = 20.0
SUN_EL = 4.0
SUN_COLOR = (1.00, 0.92, 0.78)


def main():
    T = np.load(LAYERS)["T"].astype(np.float32)
    el, az = np.deg2rad(SUN_EL), np.deg2rad(SUN_AZ)
    sun_dir = np.array([np.cos(el) * np.cos(az), np.sin(el), np.cos(el) * np.sin(az)], np.float32)
    tmp = os.path.join(OUT, "_orbit_frames")
    os.makedirs(tmp, exist_ok=True)
    for i in range(N):
        cam_az = i * 360.0 / N
        d = S.dirs_persp(W, H, cam_az, PITCH, FOVX)
        sky, cc, sc = S.sunset_sky(d, sun_dir, SUN_COLOR, SUN_COLOR)
        u = (np.arctan2(d[..., 2], d[..., 0]) / (2 * np.pi) + 0.5) % 1.0
        elv = np.arcsin(np.clip(d[..., 1], -1, 1))
        v = np.clip(1.0 - elv / (0.5 * np.pi), 0.0, 1.0)
        Tf = S.sample_equirect(T, u, v)
        img = Tf[..., None] * sky + (1 - Tf[..., None]) * np.array(SUN_COLOR, np.float32)[None, None, :]
        below = d[..., 1] < 0
        g = np.clip(-d[..., 1] / 0.08, 0, 1)[..., None]
        ground_col = np.array([0.10, 0.08, 0.11], np.float32)[None, None, :] * (1 - g) + \
                     np.array([0.25, 0.17, 0.18], np.float32)[None, None, :] * g
        img = np.where(below[..., None], ground_col, img)
        Image.fromarray(np.clip(np.rint(img * 255), 0, 255).astype(np.uint8), "RGB").save(
            os.path.join(tmp, f"f{i:04d}.png"))
        if i % 30 == 0:
            print("frame", i, flush=True)
    cmd = ["ffmpeg", "-y", "-v", "error", "-framerate", str(FPS), "-i", os.path.join(tmp, "f%04d.png"),
           "-c:v", "libx264", "-pix_fmt", "yuv420p", "-crf", "18", "-movflags", "+faststart", MP4]
    subprocess.check_call(cmd)
    shutil.rmtree(tmp)
    print("done", MP4, flush=True)


if __name__ == "__main__":
    main()
