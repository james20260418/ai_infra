#!/usr/bin/env python3
"""云图通道语义分析：一张 RGBA16F 到底装不装得下「6 方向受光量 + 视线透过率」。

做法：按真正的产品形态（equirect 每个像素 = 一根云柱）做列级烘焙，
对比几种通道布局在「云的散射源项」上的误差：
  A 逐体素 6-tap L1        （参考，视频里的上限）
  B 列级 (c0, c1)          （每像素 5 个数：c0 + c1 + T）
  C 列级 (c1, T)，c0 由 T 拟合恢复（每像素 4 个数，正好一张 RGBA16F）
  D 列级 c0 only（丢掉方向项）
"""
import json, os, sys
import numpy as np
from scipy.ndimage import map_coordinates
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from l1_shadow_exp import l1_fit, DIRS6
from l1_cloud_sweep import build_cloud, shadow_integral, hg

HERE = os.path.dirname(os.path.abspath(__file__))
OUTDIR = os.path.normpath(os.path.join(HERE, "../../../output/cloud_l1_exp"))
W, H = 160, 80
SHAPE = (96, 48, 96)


def ray_box(o, d, lo, hi):
    inv = 1.0 / np.where(np.abs(d) < 1e-8, 1e-8, d)
    t0 = (lo - o) * inv
    t1 = (hi - o) * inv
    tn = np.minimum(t0, t1)
    tf = np.maximum(t0, t1)
    return tn.max(axis=1), tf.min(axis=1)


def main():
    os.makedirs(OUTDIR, exist_ok=True)
    dens = build_cloud(SHAPE)
    X, Y, Z = SHAPE
    col = dens.sum(axis=1).max()
    kappa = 16.0 / max(col, 1e-6)
    active = dens > 2e-3
    pos = np.argwhere(active).astype(np.float32)
    a6 = np.stack([shadow_integral(dens, pos, d) for d in DIRS6])
    s6 = np.exp(-kappa * a6)
    c0v, c1v = l1_fit(s6)                       # (N,), (3,N)
    vol_c0 = np.zeros(SHAPE, np.float32); vol_c0[active] = c0v
    vol_c1 = np.zeros((3,) + SHAPE, np.float32)
    for k in range(3):
        vol_c1[k][active] = c1v[k]
    vol_s6 = np.zeros((6,) + SHAPE, np.float32)
    for k in range(6):
        vol_s6[k][active] = s6[k]
    print(f"kappa={kappa:.3f}  voxels={len(pos)}")
    print("|c1|/c0 voxel  p50=%.3f p90=%.3f p99=%.3f  max=%.3f" % tuple(
        np.percentile(np.linalg.norm(c1v, axis=0) / np.maximum(c0v, 1e-6), [50, 90, 99, 100])))

    # ---- equirect 列烘焙（上半球）----
    u = (np.arange(W) + 0.5) / W
    v = (np.arange(H) + 0.5) / H
    phi = 2 * np.pi * u
    th = 0.5 * np.pi * v                     # v=0 地平线, v=1 天顶
    D = np.zeros((W * H, 3), np.float32)
    D[:, 0] = (np.sin(th)[:, None] * np.cos(phi)[None, :]).ravel()
    D[:, 1] = np.repeat(np.cos(th), W)
    D[:, 2] = (np.sin(th)[:, None] * np.sin(phi)[None, :]).ravel()

    o = np.array([X * 0.5, -3.0 * Y, Z * 0.5], np.float32)   # 单一视点，位于云层下方
    tn, tf = ray_box(o, D, np.zeros(3, np.float32), np.array(SHAPE, np.float32) - 1e-3)
    hit = (tf > tn) & (tf > 0)

    dt = 0.75
    pix = np.where(hit)[0]
    Wsum = np.zeros(len(D)); tau = np.zeros(len(D))
    c0c = np.zeros(len(D)); c1c = np.zeros((len(D), 3))
    # 逐体素模型需要的量
    suns = []
    for a in range(0, 360, 15):
        az = np.deg2rad(a); el = np.deg2rad(16)
        suns.append(np.array([np.cos(el) * np.cos(az), np.sin(el), np.cos(el) * np.sin(az)], np.float32))

    ph = np.zeros((len(D), len(suns)), np.float32)
    for j, s in enumerate(suns):
        ph[:, j] = hg(D @ s, 0.75)

    src = {k: np.zeros((len(D), len(suns))) for k in ("vox", "colB", "colC", "colD")}


    n = np.maximum(((tf - tn) / dt).astype(int) + 1, 0)
    for i in pix:
        m = n[i]
        if m == 0:
            continue
        tt = tn[i] + (np.arange(m) + 0.5) * dt
        p = (o[None, :] + D[i][None, :] * tt[:, None]).T
        d = np.clip(map_coordinates(dens, p, order=1, mode="nearest"), 0, 1).astype(np.float32)
        sig = d * kappa
        Tst = np.concatenate([[1.0], np.cumprod(np.exp(-sig * dt))[:-1]])
        w = sig * Tst * dt
        Ws = w.sum()
        tau[i] = (sig * dt).sum()
        Wsum[i] = Ws
        if Ws <= 1e-6:
            continue
        g0 = map_coordinates(vol_c0, p, order=1, mode="nearest")
        g1 = [map_coordinates(vol_c1[k], p, order=1, mode="nearest") for k in range(3)]
        sv = [map_coordinates(vol_s6[k], p, order=1, mode="nearest") for k in range(6)]
        c0c[i] = (w * g0).sum() / Ws
        for k in range(3):
            c1c[i, k] = (w * g1[k]).sum() / Ws
        for j, s in enumerate(suns):
            # A: 逐体素 L1
            ssv = np.clip(g0 + g1[0] * s[0] + g1[1] * s[1] + g1[2] * s[2], 0, 1)
            lit = 0.5 * (1 - ssv) + 0.3 * (1 - ssv ** 0.5) + 0.2 * (1 - ssv ** 0.25)
            src["vox"][i, j] = (w * ((ph[i, j]) * ssv + 0.12 * lit)).sum()
            ssc = np.clip(c0c[i] + c1c[i, 0] * s[0] + c1c[i, 1] * s[1] + c1c[i, 2] * s[2], 0, 1)
            litc = 0.5 * (1 - ssc) + 0.3 * (1 - ssc ** 0.5) + 0.2 * (1 - ssc ** 0.25)
            src["colB"][i, j] = Ws * (ph[i, j] * ssc + 0.12 * litc)
        for j, s in enumerate(suns):
            ssc = np.clip(c1c[i, 0] * s[0] + c1c[i, 1] * s[1] + c1c[i, 2] * s[2], 0, 1)
            litc = 0.5 * (1 - ssc) + 0.3 * (1 - ssc ** 0.5) + 0.2 * (1 - ssc ** 0.25)
            src.setdefault("colE", np.zeros((len(D), len(suns))))[i, j] = Ws * (ph[i, j] * ssc + 0.12 * litc)
        # D: c0 only
        for j, s in enumerate(suns):
            ssc = np.clip(c0c[i], 0, 1)
            litc = 0.5 * (1 - ssc) + 0.3 * (1 - ssc ** 0.5) + 0.2 * (1 - ssc ** 0.25)
            src["colD"][i, j] = Ws * (ph[i, j] * ssc + 0.12 * litc)

    Tv = np.exp(-tau)
    m = (Wsum > 1e-6) & hit
    print("columns with cloud:", int(m.sum()), "/", len(D))

    # ---- c0 与 T 的关系 ----
    T_, c0_ = Tv[m].astype(np.float64), c0c[m]
    ok = (T_ > 1e-4) & (c0_ > 1e-4)
    A = np.stack([np.ones(ok.sum()), np.log(T_[ok])], 1)
    coef, *_ = np.linalg.lstsq(A, np.log(c0_[ok]), rcond=None)
    c0_fit = np.exp(coef[0] + coef[1] * np.log(np.maximum(Tv, 1e-4)))
    alt = np.clip(c0_fit, 0, 1)
    relerr = np.abs(alt[m] - c0c[m]) / np.maximum(c0c[m], 1e-3)
    print("fit log c0 = %.3f + %.3f*log T  -> c0 ~= %.3f * T^%.3f" % (coef[0], coef[1], np.exp(coef[0]), coef[1]))
    print("c0 由 T 恢复的相对误差  p50=%.1f%% p90=%.1f%% p99=%.1f%%  (整体 MAE=%.3f)"
          % (100 * np.percentile(relerr, 50), 100 * np.percentile(relerr, 90),
             100 * np.percentile(relerr, 99), np.abs(alt[m] - c0c[m]).mean()))
    print("c0 范围  p5=%.3f p50=%.3f p95=%.3f | T 范围 p5=%.3f p50=%.3f p95=%.3f" % (
        np.percentile(c0c[m], 5), np.percentile(c0c[m], 50), np.percentile(c0c[m], 95),
        np.percentile(Tv[m], 5), np.percentile(Tv[m], 50), np.percentile(Tv[m], 95)))
    print("|c1|/c0 column  p50=%.3f p90=%.3f p99=%.3f" % tuple(
        np.percentile(np.linalg.norm(c1c[m], axis=1) / np.maximum(c0c[m], 1e-6), [50, 90, 99])))

    # ---- 能否用 L1 场本身推出视线透过率 T ≈ s(-view)^2 ----
    s_neg = np.clip(c0c + c1c[:, 0] * (-D[:, 0]) + c1c[:, 1] * (-D[:, 1]) + c1c[:, 2] * (-D[:, 2]), 0, 1)
    Tpred = s_neg ** 2
    sel = m & (Tv > 0.05)
    eT = np.abs(Tpred[sel] - Tv[sel]) / Tv[sel]
    print("T ≈ s(-view)^2 : n=%d  T 相对误差 p50=%.1f%% p90=%.1f%% p99=%.1f%%" % (
        sel.sum(), 100 * np.percentile(eT, 50), 100 * np.percentile(eT, 90), 100 * np.percentile(eT, 99)))
    out_T = [float(np.percentile(eT, 50)), float(np.percentile(eT, 90))]

    # ---- 源项误差（相对逐体素 L1 参考）----
    ref = src["vox"][m]
    out = {"fit": [float(np.exp(coef[0])), float(coef[1])],
           "c0_relerr_p50": float(np.percentile(relerr, 50)),
           "c0_relerr_p90": float(np.percentile(relerr, 90)),
           "c0_mae": float(np.abs(alt[m] - c0c[m]).mean())}
    for key in ("colB", "colD", "colE"):
        e = np.abs(src[key][m] - ref) / np.maximum(np.abs(ref).mean(axis=0, keepdims=True), 1e-6)
        print("%-5s 源项相对误差: 平均 %.2f%%  p90 %.2f%%  p99 %.2f%%" % (
            key, 100 * e.mean(), 100 * np.percentile(e, 90), 100 * np.percentile(e, 99)))
        out[key] = [float(e.mean()), float(np.percentile(e, 90))]
    # C: c0 换成拟合值（列级 c1 不变）—— 逐像素重算
    c0m = alt
    for j, s in enumerate(suns):
        ssc = np.clip(c0m + c1c[:, 0] * s[0] + c1c[:, 1] * s[1] + c1c[:, 2] * s[2], 0, 1)
        litc = 0.5 * (1 - ssc) + 0.3 * (1 - ssc ** 0.5) + 0.2 * (1 - ssc ** 0.25)
        src["colC"][:, j] = Wsum * (ph[:, j] * ssc + 0.12 * litc)
    e = np.abs(src["colC"][m] - ref) / np.maximum(np.abs(ref).mean(axis=0, keepdims=True), 1e-6)
    print("colC 源项相对误差: 平均 %.2f%%  p90 %.2f%%  p99 %.2f%%" % (
        100 * e.mean(), 100 * np.percentile(e, 90), 100 * np.percentile(e, 99)))
    out["colC"] = [float(e.mean()), float(np.percentile(e, 90))]
    out["T_from_L1"] = out_T
    json.dump(out, open(os.path.join(OUTDIR, "channel_analysis.json"), "w"), indent=2)


if __name__ == "__main__":
    main()
