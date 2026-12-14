#!/usr/bin/env python3
"""360° 太阳环绕 + 三档云密度（实心 / 稀疏一 / 稀疏二）.

每一帧 3 行 × 3 列：
  行 = 密度档（κ ×1.0 / ×0.45 / ×0.20）
  列 = A 真 march（GT） | B 6 方向 L1 | C |A-B|×4

太阳方位：0°→360° 连续 18 秒
  前半 0–180：左 → 云后 → 右
  后半 180–360：右 → 正前 → 左

关键等价技巧：同一密度场上 κ 只是整体缩放，
  T(κ) = exp(-κ·A)，A 为太阳方向柱积分 ⇒ T(κ_i) = T(κ_0)^(κ_i/κ_0)，
所以每帧只需 march 一次积分，三档密度的遮挡用幂次直接得到。
"""
import argparse, json, os, sys
import numpy as np
from scipy.ndimage import map_coordinates, gaussian_filter
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from l1_shadow_exp import make_cloud, l1_fit, DIRS6, _fbm  # noqa: E402
from l1_cloud_render import make_rays, aabb, hg, sky_color, tonemap, label  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
OUTDIR = os.path.normpath(os.path.join(HERE, "../../../output/cloud_l1_exp"))


def shadow_integral(dens, pos, L, step=1.0, steps=170):
    """从每个体素朝 L 走，返回柱积分 A（未取 exp）。"""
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
        p = p[inside]
        alive = alive[inside]
    return acc


def build_cloud(shape):
    base = make_cloud(shape)
    dens = np.clip((base - 0.10) / 0.70, 0, 1) ** 0.85
    bil = 1.0 - np.abs(2.0 * _fbm(shape, 3, 14, 55) - 1.0)
    dens = np.clip(dens * (0.55 + 0.9 * bil), 0, 1)
    dens = gaussian_filter(dens, 0.35)
    return np.clip((dens - 0.05) / 0.85, 0, 1)


def render_pair(dens, grid_gt, grids_l1, cam, rays, tmin, tmax, sun, suncol,
                kappas, ratios, steps, g=0.75, ms=0.12):
    """返回 (imgs_gt, imgs_l1)，各 n 张 HDR。T 每次推进只做一次。"""
    P = rays.shape[0]
    dt = (tmax - tmin) / steps
    ok = (tmax > tmin) & np.isfinite(tmin) & np.isfinite(tmax)
    cos_t = np.clip(rays @ sun, -1, 1)
    phase = hg(cos_t, g).astype(np.float32)
    n = len(kappas)

    T = np.ones((n, P), np.float32)
    Lg = np.zeros((n, P, 3), np.float32)
    Ll = np.zeros((n, P, 3), np.float32)

    for k in range(steps):
        tt = tmin + (k + 0.5) * dt
        p = cam[None, :] + rays * tt[:, None]
        d = map_coordinates(dens, p.T, order=1, mode="nearest")
        d = np.where(ok, d, 0.0).astype(np.float32)
        sgt0 = np.clip(map_coordinates(grid_gt, p.T, order=1, mode="nearest"), 0, 1).astype(np.float32)
        sl = [np.clip(map_coordinates(g, p.T, order=1, mode="nearest"), 0, 1).astype(np.float32)
              for g in grids_l1]

        for i in range(n):
            sig = d * kappas[i]
            a = 1.0 - np.exp(-sig * dt)
            pw = ((1.0 - np.exp(-2.0 * sig)) * 2.0 + 0.2)[:, None]
            for s0, acc in ((np.power(sgt0, ratios[i]) if ratios[i] != 1.0 else sgt0, Lg),
                            (sl[i], Ll)):
                s = s0
                lit = 0.5 * (1 - s) + 0.3 * (1 - np.power(s, 0.5)) + 0.2 * (1 - np.power(s, 0.25))
                src = (phase[:, None] * s[:, None] + ms * lit[:, None]) * suncol[None, :] * pw
                acc[i] += (T[i] * a)[:, None] * src
            T[i] *= np.exp(-sig * dt)

    sky = sky_color(rays, sun, suncol)
    imgs_g = [Lg[i] + T[i][:, None] * sky for i in range(n)]
    imgs_l = [Ll[i] + T[i][:, None] * sky for i in range(n)]
    return imgs_g, imgs_l


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--quick", action="store_true")
    ap.add_argument("--frames", type=int, default=180)
    ap.add_argument("--w", type=int, default=400)
    ap.add_argument("--h", type=int, default=225)
    ap.add_argument("--steps", type=int, default=130)
    ap.add_argument("--out", default=OUTDIR, help="输出目录（默认仓库 output/，已 gitignore）")
    ap.add_argument("--ms", type=float, default=0.8,
                    help="多次散射各向同性项（视频验收用的是 0.8）")
    args = ap.parse_args()

    shape = (96, 48, 96) if not args.quick else (48, 24, 48)
    dens = build_cloud(shape)
    X, Y, Z = shape
    col = dens.sum(axis=1).max()
    kappa0 = 16.0 / max(col, 1e-6)
    ratios = [1.0, 0.45, 0.20]
    kappas = [kappa0 * r for r in ratios]
    active = dens > 2e-3
    pos = np.argwhere(active).astype(np.float32)
    print(f"[vol] {shape} active={len(pos)} kappa0={kappa0:.3f} variants={ratios}", flush=True)

    # 6 方向柱积分
    a6 = np.stack([shadow_integral(dens, pos, d) for d in DIRS6])
    cs = []
    for k in kappas:
        s6 = np.exp(-k * a6)
        cs.append(l1_fit(s6))
    print(f"[l1] per-variant c0={[round(float(x[0].mean()),3) for x in cs]}", flush=True)

    W, H = args.w, args.h
    cam = np.array([X * 0.5, Y * 0.18, -Z * 0.55], np.float32)
    target = np.array([X * 0.5, Y * 0.55, Z * 0.5], np.float32)
    rays, _ = make_rays(cam, target, 52.0, W, H)
    tmin, tmax = aabb(cam, rays, np.zeros(3, np.float32), np.array([X, Y, Z], np.float32))
    suncol = np.array([1.0, 0.93, 0.82], np.float32) * 1.7
    el = np.deg2rad(16.0)

    grid_gt = np.zeros(shape, np.float32)
    grids_l1 = [np.zeros(shape, np.float32) for _ in kappas]
    fr = os.path.join(args.out, "frames_sweep")
    os.makedirs(fr, exist_ok=True)

    errs = []
    for f in range(args.frames):
        az = 2 * np.pi * f / args.frames
        sun = np.array([np.cos(el) * np.cos(az), np.sin(el), np.cos(el) * np.sin(az)], np.float32)

        A = shadow_integral(dens, pos, sun)
        grid_gt[:] = 0
        grid_gt[active] = np.exp(-kappa0 * A)

        for i, k in enumerate(kappas):
            c0, c = cs[i]
            s = np.clip(c0 + c[0] * sun[0] + c[1] * sun[1] + c[2] * sun[2], 0, 1)
            grids_l1[i][:] = 0
            grids_l1[i][active] = s
        errs.append(float(np.abs(np.exp(-kappa0 * A) - grids_l1[0][active]).mean()))

        imgs_g, imgs_l = render_pair(dens, grid_gt, grids_l1, cam, rays, tmin, tmax,
                                     sun, suncol, kappas, ratios, args.steps, ms=args.ms)

        rows = []
        for i, lab in enumerate(["density 1.00x", "density 0.45x", "density 0.20x"]):
            a_gt = tonemap(imgs_g[i]); a_l1 = tonemap(imgs_l[i])
            dd = np.clip(np.abs(a_gt - a_l1) * 4.0, 0, 1)
            dd = dd[:, None] * np.array([1.0, 0.25, 0.2], np.float32)[None, :]
            def mk(buf, txt):
                return label(Image.fromarray((np.clip(buf, 0, 1) * 255).astype(np.uint8)
                                            .reshape(H, W, 3)), txt)
            ims = [mk(a_gt, f"A GT  az={np.rad2deg(az):5.1f}"),
                   mk(a_l1, "B L1 6-tap"),
                   mk(dd, f"C diff x4   {lab}")]
            row = Image.new("RGB", (W * 3 + 16, H), (0, 0, 0))
            for j, im in enumerate(ims):
                row.paste(im, (j * (W + 8), 0))
            rows.append(row)
        sheet = Image.new("RGB", (rows[0].width, H * 3 + 16), (0, 0, 0))
        for i, r in enumerate(rows):
            sheet.paste(r, (0, i * (H + 8)))
        sheet.save(os.path.join(fr, f"f{f:04d}.png"))
        if f % 20 == 0:
            print(f"[frame] {f}/{args.frames} err={errs[-1]:.4f}", flush=True)

    json.dump({"frames": args.frames, "ratios": ratios,
               "shadow_mae": float(np.mean(errs)), "per_frame": errs},
              open(os.path.join(args.out, "report_sweep.json"), "w"), indent=2)
    print("shadow MAE %.4f" % np.mean(errs))


if __name__ == "__main__":
    main()
