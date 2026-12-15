#!/usr/bin/env python3
"""更丰富细节版解析云 equirect（3~5km 云层，稀疏云，蓝色打底）。

相对基础版：
- 垂直积分 12 步（原来 8 步）
- 主 3D fBm 6 octaves + 高频侵蚀噪声（cauliflower 边缘）
- 双尺度水平域扭曲（大 3.2km + 细 0.9km）
- 累积垂直顶部受光亮度（云底略灰、云顶亮），仍是纯解析、无自遮挡
"""
import argparse, os, sys
import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "../../.."))
OUT = os.path.join(ROOT, "output/analytic_cloud_equirect")
sys.path.insert(0, HERE)


def hash3(ix, iy, iz):
    n = (ix.astype(np.int64) * 73856093) ^ (iy.astype(np.int64) * 19349663) ^ (iz.astype(np.int64) * 83492791)
    n = (n ^ (n >> 13)) * 1274126177
    n = n ^ (n >> 16)
    return ((n & 0xFFFFFF).astype(np.float32)) / float(0x1000000)


def vnoise3(x, y, z):
    ix = np.floor(x).astype(np.int64); iy = np.floor(y).astype(np.int64); iz = np.floor(z).astype(np.int64)
    fx = x - ix; fy = y - iy; fz = z - iz
    ux = fx*fx*(3-2*fx); uy = fy*fy*(3-2*fy); uz = fz*fz*(3-2*fz)
    def h(dx, dy, dz):
        return hash3(ix+dx, iy+dy, iz+dz)
    c000=h(0,0,0); c100=h(1,0,0); c010=h(0,1,0); c110=h(1,1,0)
    c001=h(0,0,1); c101=h(1,0,1); c011=h(0,1,1); c111=h(1,1,1)
    x00 = c000*(1-ux) + c100*ux
    x10 = c010*(1-ux) + c110*ux
    x01 = c001*(1-ux) + c101*ux
    x11 = c011*(1-ux) + c111*ux
    y0 = x00*(1-uy) + x10*uy
    y1 = x01*(1-uy) + x11*uy
    return y0*(1-uz) + y1*uz


def fbm3(x, y, z, octaves=4, lac=2.0, gain=0.5):
    amp = 1.0; freq = 1.0; total = 0.0; norm = 0.0
    for o in range(octaves):
        total = total + amp * vnoise3(x*freq + 13.7*o, y*freq + 7.3*o, z*freq + 3.1*o)
        norm += amp; amp *= gain; freq *= lac
    return total / norm


def gen(width, height, outdir=OUT, steps=12, octaves=6, coverage=0.565, hd=True):
    os.makedirs(outdir, exist_ok=True)
    u = (np.arange(width, dtype=np.float32) + 0.5) / width
    v = (np.arange(height, dtype=np.float32) + 0.5) / height
    phi = (u - 0.5) * 2.0 * np.pi
    el = (1.0 - v) * (0.5 * np.pi)
    cph, sph = np.cos(phi)[None, :], np.sin(phi)[None, :]
    cel, sel = np.cos(el)[:, None], np.sin(el)[:, None]
    dx = cel * cph; dz = cel * sph
    dy = np.broadcast_to(sel, (height, width))
    sin_el = np.maximum(dy, 0.0)
    valid = sin_el > np.sin(np.deg2rad(0.8))
    inv_sin = np.where(valid, 1.0 / np.maximum(sin_el, 1e-3), 0.0)
    ux = dx * inv_sin; uz = dz * inv_sin

    ys = np.linspace(3.02, 4.98, steps, dtype=np.float32)
    T = np.ones((height, width), np.float32)
    col = np.zeros((height, width, 3), np.float32)
    # 白色云，亮度随高度：云底略灰、云顶亮（近似顶部受光，无方向自遮挡）
    for y in ys:
        wx = ux * y; wz = uz * y
        w1 = fbm3(wx * 0.055, np.full_like(wx, 1.7), wz * 0.055, octaves=2)
        w2 = fbm3(wx * 0.055 + 31.1, np.full_like(wx, 4.2), wz * 0.055 + 17.3, octaves=2)
        w3 = fbm3(wx * 0.16 + 5.3, np.full_like(wx, 9.1), wz * 0.16 + 2.7, octaves=2)
        w4 = fbm3(wx * 0.16 + 21.7, np.full_like(wx, 3.4), wz * 0.16 + 11.9, octaves=2)
        qx = wx + (w1 - 0.5) * 3.2 + (w3 - 0.5) * 0.9
        qz = wz + (w2 - 0.5) * 3.2 + (w4 - 0.5) * 0.9
        n = fbm3(qx / 4.0, np.full_like(wx, y / 1.5), qz / 4.0, octaves=octaves, gain=0.52)
        # 高频侵蚀，让云团边缘更碎、更像絮状
        ne = fbm3(qx / 1.25 + 41.0, np.full_like(wx, y / 0.62 + 13.0), qz / 1.25 + 17.0, octaves=2)
        n_eff = n - 0.14 * (1.0 - ne)
        vy = np.clip((y - 3.0) / 0.42, 0, 1) * np.clip((5.0 - y) / 0.42, 0, 1)
        n_eff = n_eff * (0.72 + 0.28 * vy)
        rho = np.clip((n_eff - coverage) / 0.028, 0.0, 1.0)
        dist = y * inv_sin
        fade = np.clip((46.0 - dist) / 18.0, 0.0, 1.0)
        rho *= fade * valid
        ds = (ys[1] - ys[0]) / np.maximum(sin_el, 0.02)
        dtau = rho * ds * 0.72
        a = 1.0 - np.exp(-dtau)
        w = T * a
        # 亮度随高度（底部 0.78，顶部 1.0），并带一点点自阴影般的密度加权
        height01 = np.clip((y - 3.0) / 2.0, 0.0, 1.0)
        bright = 0.80 + 0.20 * height01 + 0.04 * np.clip(rho * 2.0, 0.0, 1.0)
        white = np.array([0.99, 0.99, 0.995], np.float32)[None, None, :]
        col += w[..., None] * bright[..., None] * white
        T = T * np.exp(-dtau)

    blue = np.array([80, 150, 225], np.float32)[None, None, :] / 255.0
    alpha = 1.0 - T
    # col 是累加 premultiplied 云色；out = T*blue + col
    img = T[..., None] * blue + col
    suffix = "_hd" if hd else ""
    Image.fromarray(np.clip(np.rint(img * 255), 0, 255).astype(np.uint8), "RGB").save(
        os.path.join(outdir, f"analytic_cloud_equirect{suffix}.png"))
    Image.fromarray(np.clip(np.rint(T * 255), 0, 255).astype(np.uint8), "L").save(
        os.path.join(outdir, f"analytic_cloud_T{suffix}.png"))
    np.savez_compressed(os.path.join(outdir, f"analytic_cloud_layers{suffix}.npz"), T=T.astype(np.float32))
    print("saved", outdir, "coverage(1-T>0.5)=", float((T < 0.5).mean()))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--width", type=int, default=2048)
    ap.add_argument("--height", type=int, default=512)
    ap.add_argument("--out", default=OUT)
    ap.add_argument("--steps", type=int, default=12)
    ap.add_argument("--octaves", type=int, default=6)
    args = ap.parse_args()
    gen(args.width, args.height, outdir=args.out, steps=args.steps, octaves=args.octaves)


if __name__ == "__main__":
    main()
