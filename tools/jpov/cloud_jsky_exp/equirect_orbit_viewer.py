#!/usr/bin/env python3
"""把一张上半球 4:1 equirect（row0=天顶、last=地平线）当天空球壳，相机原地 360° 环视输出 mp4。"""
import argparse, os, subprocess, shutil
import numpy as np
from PIL import Image
from scipy.ndimage import map_coordinates


def dirs_persp(W, H, az_deg, pitch_deg, fov_x_deg):
    fx = 0.5 * W / np.tan(np.deg2rad(fov_x_deg) * 0.5)
    xs = (np.arange(W, dtype=np.float32) + 0.5 - W * 0.5) / fx
    ys = (H * 0.5 - (np.arange(H, dtype=np.float32) + 0.5)) / fx
    X, Y = np.meshgrid(xs, ys)
    az = np.deg2rad(az_deg); pitch = np.deg2rad(pitch_deg)
    fwd = np.array([np.cos(pitch) * np.cos(az), np.sin(pitch), np.cos(pitch) * np.sin(az)], np.float32)
    right = np.array([-np.sin(az), 0.0, np.cos(az)], np.float32)
    up = np.cross(right, fwd).astype(np.float32)
    d = fwd[None, None, :] + X[..., None] * right[None, None, :] + Y[..., None] * up[None, None, :]
    return d / np.maximum(np.linalg.norm(d, axis=-1, keepdims=True), 1e-8)


def sample(tex, d):
    H, W = tex.shape[:2]
    u = (np.arctan2(d[..., 2], d[..., 0]) / (2 * np.pi) + 0.5) % 1.0
    el = np.arcsin(np.clip(d[..., 1], -1.0, 1.0))
    v = np.clip(1.0 - el / (0.5 * np.pi), 0.0, 1.0)
    x = u * W - 0.5
    y = v * (H - 1)
    coords = np.stack([y, x], axis=0)
    out = [map_coordinates(tex[..., c], coords, order=1, mode="nearest") for c in range(3)]
    return np.stack(out, axis=-1)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--equirect", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--width", type=int, default=1280)
    ap.add_argument("--height", type=int, default=720)
    ap.add_argument("--pitch", type=float, default=24.0)
    ap.add_argument("--fovx", type=float, default=100.0)
    ap.add_argument("--frames", type=int, default=360)
    ap.add_argument("--fps", type=int, default=30)
    ap.add_argument("--preview-az", type=float, default=None)
    args = ap.parse_args()
    tex = np.asarray(Image.open(args.equirect).convert("RGB"), np.float32) / 255.0
    if args.preview_az is not None:
        d = dirs_persp(args.width, args.height, args.preview_az, args.pitch, args.fovx)
        img = sample(tex, d)
        Image.fromarray(np.clip(np.rint(img * 255), 0, 255).astype(np.uint8), "RGB").save(args.out)
        print("saved", args.out)
        return
    tmp = os.path.join(os.path.dirname(args.out), "_eqv_frames")
    os.makedirs(tmp, exist_ok=True)
    for i in range(args.frames):
        az = i * 360.0 / args.frames
        d = dirs_persp(args.width, args.height, az, args.pitch, args.fovx)
        img = sample(tex, d)
        Image.fromarray(np.clip(np.rint(img * 255), 0, 255).astype(np.uint8), "RGB").save(
            os.path.join(tmp, f"f{i:04d}.png"))
        if i % 60 == 0:
            print("frame", i, flush=True)
    subprocess.check_call(["ffmpeg", "-y", "-v", "error", "-framerate", str(args.fps),
                           "-i", os.path.join(tmp, "f%04d.png"), "-c:v", "libx264",
                           "-pix_fmt", "yuv420p", "-crf", "16", "-movflags", "+faststart", args.out])
    shutil.rmtree(tmp)
    print("done", args.out, flush=True)


if __name__ == "__main__":
    main()
