#!/usr/bin/env python3
"""L1 六方向受光量插值 —— 单朵云预实验.

问题：给一张 3D 云密度纹理，只离线烘 6 个轴向（±x/±y/±z）的受光量，
运行时对任意太阳方向用 L1（6 轴采样精确重建 L1）插值，效果够不够？

输出：
  frames/*.png   GT | L1 | diff 三联帧
  l1_shadow.mp4  视频
  report.json    数值误差
"""
import argparse, json, os
import numpy as np
from scipy.ndimage import map_coordinates, gaussian_filter
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
OUTDIR = os.path.normpath(os.path.join(HERE, "../../../output/cloud_l1_exp"))


# ---------------- 1. 3D 云纹理 ----------------
def _upsample_linear(g, shape):
    res = g.shape[0] - 1
    coords = np.meshgrid(*[np.linspace(0, res, n) for n in shape], indexing="ij")
    return map_coordinates(g, coords, order=1, mode="nearest").astype(np.float32)


def _fbm(shape, octaves, base, seed, gain=0.5):
    out = np.zeros(shape, np.float32)
    amp, tot = 1.0, 0.0
    for o in range(octaves):
        res = int(min(base * (2 ** o), min(shape) - 2))
        rng = np.random.default_rng(seed + 101 * o)
        g = rng.random((res + 1,) * 3).astype(np.float32)
        out += amp * _upsample_linear(g, shape)
        tot += amp
        amp *= gain
    return out / tot


def make_cloud(shape, seed=7):
    X, Y, Z = shape
    f1 = _fbm(shape, 4, 4, seed)
    f2 = _fbm(shape, 3, 6, seed + 977)
    billow = 1.0 - np.abs(2.0 * f2 - 1.0)          # 团块感
    n = 0.55 * f1 + 0.45 * billow

    yy = (np.arange(Y, dtype=np.float32) / (Y - 1))[None, :, None]
    # 云底陡、云顶平缓
    prof = np.clip((yy - 0.02) / 0.12, 0, 1) * np.clip((0.98 - yy) / 0.25, 0, 1)

    xs = np.linspace(-1, 1, X, dtype=np.float32)[:, None, None]
    zs = np.linspace(-1, 1, Z, dtype=np.float32)[None, None, :]
    rad = np.sqrt(0.9 * xs ** 2 + zs ** 2)
    # 积云轮廓：越高越窄
    r_of_y = 0.70 - 0.30 * yy ** 1.3
    mask = 1.0 / (1.0 + np.exp((rad - r_of_y) / 0.045))
    # 底部压平 + 顶部小塔
    mask *= 1.0 / (1.0 + np.exp(-(yy - 0.04) / 0.03))

    d = np.clip((n - 0.50) / 0.50, 0, 1) ** 1.0
    d = d * prof * mask * 1.6
    d = gaussian_filter(d, 0.7)
    return np.clip(d, 0, 1)


# ---------------- 2. 方向遮挡场 ----------------
def shadow_field(dens, pos, L, kappa, step=1.0, steps=170):
    """从每个活跃体素朝 L（指向太阳）走到域外，返回透过率。"""
    step = np.asarray(step, np.float32) if np.ndim(step) else step
    L = np.asarray(L, np.float32)
    L /= np.linalg.norm(L)
    acc = np.zeros(len(pos), np.float32)
    p = pos.astype(np.float32).copy()
    alive = np.arange(len(pos))
    sh = np.array(dens.shape)
    for _ in range(steps):
        p = p + L * step
        idx = np.rint(p).astype(np.int32)
        inside = np.all((idx >= 0) & (idx < sh), axis=1)
        if not inside.any():
            break
        ii = idx[inside]
        acc[alive[inside]] += dens[ii[:, 0], ii[:, 1], ii[:, 2]] * step
        # 只保留还在域内的射线继续走
        p = p[inside]
        alive = alive[inside]
    return np.exp(-kappa * acc)


DIRS6 = np.array([[1, 0, 0], [-1, 0, 0], [0, 1, 0], [0, -1, 0], [0, 0, 1], [0, 0, -1]], np.float32)


def l1_fit(s6):
    """6 轴采样 -> L1 系数 (c0, c)。s6: (6, N)"""
    c0 = s6.mean(axis=0)
    c = 0.5 * (s6[:, None, :] * DIRS6[:, :, None]).sum(axis=0)      # (3, N)
    return c0, c


# ---------------- 3. 渲染 ----------------
def upsampling_coords(shape, U):
    X, Y, Z = shape
    ax = np.linspace(0, X - 1, X * U)
    ay = np.linspace(0, Y - 1, Y * U)
    az = np.linspace(0, Z - 1, Z * U)
    return np.meshgrid(ax, ay, az, indexing="ij")


def render(dens_up, s_up, kappa, dz, exposure):
    # 轴序转成 (Y, X, Z)，图像行为 y、列为 x
    dens_up = dens_up.transpose(1, 0, 2)
    s_up = s_up.transpose(1, 0, 2)
    T = np.ones(dens_up.shape[:2], np.float32)
    img = np.zeros(dens_up.shape[:2], np.float32)
    for k in range(dens_up.shape[2]):
        sig = dens_up[:, :, k] * kappa * dz
        a = 1.0 - np.exp(-sig)
        img += T * s_up[:, :, k] * a
        T *= np.exp(-sig)
    return 1.0 - np.exp(-img * exposure)


def tonemap(x):
    return np.clip(x, 0, 1) ** (1 / 2.2)


def label(im, text):
    d = ImageDraw.Draw(im)
    d.rectangle([0, 0, im.width, 16], fill=(0, 0, 0))
    d.text((4, 3), text, fill=(255, 255, 255))
    return im


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--quick", action="store_true")
    ap.add_argument("--frames", type=int, default=48)
    ap.add_argument("--res", type=int, default=3, help="体素上采样倍数")
    ap.add_argument("--out", default=OUTDIR, help="输出目录（默认仓库 output/，已 gitignore）")
    args = ap.parse_args()

    shape = (96, 48, 96) if not args.quick else (36, 18, 36)
    dens = make_cloud(shape)
    X, Y, Z = shape
    print(f"[vol] {shape} density>0.01 = {(dens > 0.01).mean() * 100:.1f}%", flush=True)

    # kappa：让中心柱垂直光学厚度 ~ 12
    col = dens.sum(axis=1).max()
    kappa = 14.0 / max(col, 1e-6)
    print(f"[vol] kappa={kappa:.4f} max column tau={col * kappa:.1f}", flush=True)

    active = dens > 2e-3
    pos = np.argwhere(active).astype(np.float32)
    print(f"[shadow] active voxels {len(pos)}", flush=True)

    # 6 轴遮挡
    s6 = np.stack([shadow_field(dens, pos, d, kappa) for d in DIRS6])
    c0, c = l1_fit(s6)
    # 对数空间（光学厚度）版本：tau = -ln T 可加、更平滑
    t6 = -np.log(np.clip(s6, 1e-4, 1.0))
    t0, tc = l1_fit(t6)
    print(f"[l1] c0 mean {c0.mean():.3f}  |c| mean {np.linalg.norm(c, axis=0).mean():.3f}", flush=True)

    # 上采样
    U = args.res
    coords = upsampling_coords(shape, U)
    dens_up = map_coordinates(dens, coords, order=1, mode="nearest").astype(np.float32)
    dz = 1.0 / U
    H, W = dens_up.shape[1], dens_up.shape[0]
    print(f"[render] {W}x{H}x{dens_up.shape[2]}", flush=True)

    # 把稀疏的 S 铺回网格，供上采样
    grid = np.zeros((6,) + shape, np.float32)
    for i in range(6):
        grid[i][active] = s6[i]

    suncol = np.array([1.0, 0.96, 0.9], np.float32)
    exposure = 1.6
    fr_dir = os.path.join(args.out, "frames")
    os.makedirs(fr_dir, exist_ok=True)

    el = np.deg2rad(28.0)
    errs, errs_log, negs = [], [], []
    for f in range(args.frames):
        az = 2 * np.pi * f / args.frames
        L = np.array([np.cos(el) * np.cos(az), np.sin(el), np.cos(el) * np.sin(az)], np.float32)

        # GT
        s_gt = shadow_field(dens, pos, L, kappa)
        # L1（线性空间，直接插值透过率）
        raw = c0 + c[0] * L[0] + c[1] * L[1] + c[2] * L[2]
        s_l1 = np.clip(raw, 0, 1)
        # L1（对数空间，插值光学厚度再 exp）
        tau_raw = t0 + tc[0] * L[0] + tc[1] * L[1] + tc[2] * L[2]
        s_log = np.exp(-np.clip(tau_raw, 0, 30))

        err = np.abs(s_gt - s_l1)
        errs.append(float(err.mean()))
        errs_log.append(float(np.abs(s_gt - s_log).mean()))
        negs.append(float((raw < 0).mean()))

        g_gt = np.zeros(shape, np.float32); g_gt[active] = s_gt
        g_l1 = np.zeros(shape, np.float32); g_l1[active] = s_l1
        g_log = np.zeros(shape, np.float32); g_log[active] = s_log
        up_gt = map_coordinates(g_gt, coords, order=1, mode="nearest").astype(np.float32)
        up_l1 = map_coordinates(g_l1, coords, order=1, mode="nearest").astype(np.float32)
        up_log = map_coordinates(g_log, coords, order=1, mode="nearest").astype(np.float32)

        i_gt = tonemap(render(dens_up, up_gt, kappa, dz, exposure))
        i_l1 = tonemap(render(dens_up, up_l1, kappa, dz, exposure))
        i_log = tonemap(render(dens_up, up_log, kappa, dz, exposure))
        diff = np.clip(np.abs(i_gt - i_l1) * 6.0, 0, 1)
        diff_log = np.clip(np.abs(i_gt - i_log) * 6.0, 0, 1)

        def col(im, tint):
            rgb = np.clip(np.repeat(im[:, :, None], 3, axis=2) * tint, 0, 1) * 255.0
            a = rgb.astype(np.uint8)
            return Image.fromarray(a[::-1])

        ims = [label(col(i_gt, suncol), f"GT  az={np.rad2deg(az):5.1f}"),
               label(col(i_l1, suncol), "L1 on T"),
               label(col(i_log, suncol), "L1 on tau"),
               label(col(diff, np.array([1.0, 0.35, 0.35], np.float32)), "diff(T) x6"),
               label(col(diff_log, np.array([0.35, 0.8, 1.0], np.float32)), "diff(tau) x6")]
        sheet = Image.new("RGB", (sum(i.width for i in ims) + 8 * 2, ims[0].height), (0, 0, 0))
        x = 0
        for im in ims:
            sheet.paste(im, (x, 0)); x += im.width + 8
        sheet.save(os.path.join(fr_dir, f"f{f:04d}.png"))
        if f % 6 == 0:
            print(f"[frame] {f}/{args.frames} errT={errs[-1]:.4f} errLog={errs_log[-1]:.4f}", flush=True)

    rep = {
        "shape": shape, "active_voxels": int(len(pos)), "kappa": float(kappa),
        "frames": args.frames, "sun_elevation_deg": 28.0,
        "shadow_mean_abs_error": float(np.mean(errs)),
        "shadow_mean_abs_error_logspace": float(np.mean(errs_log)),
        "shadow_max_frame_abs_error": float(np.max(errs)),
        "negative_recon_fraction": float(np.mean(negs)),
        "per_frame_err": errs,
        "per_frame_err_logspace": errs_log,
    }
    with open(os.path.join(args.out, "report.json"), "w") as fh:
        json.dump(rep, fh, indent=2)
    print(json.dumps({k: v for k, v in rep.items() if k != "per_frame_err"}, indent=2))


if __name__ == "__main__":
    main()
