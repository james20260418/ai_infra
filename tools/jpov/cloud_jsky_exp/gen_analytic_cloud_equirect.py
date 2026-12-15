#!/usr/bin/env python3
"""解析生成「3~5km 云层 + 稀疏随机云」的上半球 equirect（4:1，蓝色打底）。

- 几何：相机在地面 0km，视线方向 d=(cos(el)cosφ, sin(el), cos(el)sinφ)；
  云层在 y∈[3,5] km；沿视线在云层内积分密度（8 步），得到透过率 T；
- 云场：3D hash value-noise fBm（低频大团 + 高频细节 + 水平域扭曲），阈值化得到稀疏积云团；
- 输出：out = T * blue + (1-T) * white；T 存成灰度 mask 方便 AI 只改颜色/形状参考。
"""
import argparse, os
import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "../../.."))
OUT = os.path.join(ROOT, "output/analytic_cloud_equirect")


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
        norm += amp
        amp *= gain; freq *= lac
    return total / norm


def gen(width, height, seed=20261215, coverage=0.635, outdir=OUT):
    os.makedirs(outdir, exist_ok=True)
    rng_seed = seed
    u = (np.arange(width, dtype=np.float32) + 0.5) / width
    v = (np.arange(height, dtype=np.float32) + 0.5) / height
    phi = (u - 0.5) * 2.0 * np.pi
    el = (1.0 - v) * (0.5 * np.pi)  # row0=zenith, last=horizon
    cph, sph = np.cos(phi)[None, :], np.sin(phi)[None, :]
    cel, sel = np.cos(el)[:, None], np.sin(el)[:, None]
    dx = cel * cph
    dz = cel * sph
    dy = np.broadcast_to(sel, (height, width))  # sin(elevation)
    # 视线到云层的水平位移因子（y / sin(el)）；el 太低时不出云（避免地平线奇点）
    sin_el = np.maximum(dy, 0.0)
    valid = sin_el > np.sin(np.deg2rad(0.8))
    inv_sin = np.where(valid, 1.0 / np.maximum(sin_el, 1e-3), 0.0)
    ux = dx * inv_sin
    uz = dz * inv_sin

    # 3~5 km 云层，8 步积分
    ys = np.linspace(3.05, 4.95, 8, dtype=np.float32)
    tau = np.zeros((height, width), np.float32)
    for y in ys:
        # 世界水平坐标（km）：y * (dx/dy, dz/dy)
        wx = ux * y
        wz = uz * y
        # 水平域扭曲（让云边不规则；低频）
        w1 = fbm3(wx * 0.055, np.full_like(wx, 1.7), wz * 0.055, octaves=2)
        w2 = fbm3(wx * 0.055 + 31.1, np.full_like(wx, 4.2), wz * 0.055 + 17.3, octaves=2)
        qx = wx + (w1 - 0.5) * 3.2
        qz = wz + (w2 - 0.5) * 3.2
        # 3D fBm（水平 4.0km 基频；垂直 1.5km）
        n = fbm3(qx / 4.0, np.full_like(wx, y / 1.5), qz / 4.0, octaves=5, gain=0.52)
        # 垂直廓线：中段密、上下渐消（云层 3~5km）
        vy = np.clip((y - 3.0) / 0.45, 0, 1) * np.clip((5.0 - y) / 0.45, 0, 1)
        n = n * (0.72 + 0.28 * vy)
        thr = coverage
        rho = np.clip((n - thr) / 0.032, 0.0, 1.0)
        # 距离衰减：太远的压缩云淡出（避免地平线噪声墙）
        dist = y * inv_sin
        fade = np.clip((46.0 - dist) / 18.0, 0.0, 1.0)
        rho *= fade * valid
        ds = (ys[1] - ys[0]) / np.maximum(sin_el, 0.02)
        tau += rho * ds * 0.72  # sigma 0.72 / km

    T = np.exp(-tau)
    # 蓝色打底（sRGB）+ 白色云（线性混合后写 sRGB？直接按 sRGB 值合成，供 AI 输入）
    blue = np.array([80, 150, 225], np.float32)[None, None, :] / 255.0
    white = np.array([0.985, 0.985, 0.99], np.float32)[None, None, :]
    a = (1.0 - T)[..., None]
    img = T[..., None] * blue + a * white
    # 轻微环境阴影：用 tau 的局部变化给云底一点点灰（可选，很弱）
    Image.fromarray(np.clip(np.rint(img * 255), 0, 255).astype(np.uint8), "RGB").save(
        os.path.join(outdir, "analytic_cloud_equirect.png"))
    Image.fromarray(np.clip(np.rint(T * 255), 0, 255).astype(np.uint8), "L").save(
        os.path.join(outdir, "analytic_cloud_T.png"))
    np.savez_compressed(os.path.join(outdir, "analytic_cloud_layers.npz"), T=T.astype(np.float32))
    print("saved", outdir, "coverage(1-T>0.5)=", float((T < 0.5).mean()))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--width", type=int, default=2048)
    ap.add_argument("--height", type=int, default=512)
    ap.add_argument("--out", default=OUT)
    args = ap.parse_args()
    gen(args.width, args.height, outdir=args.out)


if __name__ == "__main__":
    main()
