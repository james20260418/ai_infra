#!/usr/bin/env python3
"""云图通道方案 —— 物理公式自检。

验证五件事：
  1. 望远镜恒等式  Σ T_i(1-exp(-σ_i dt)) == 1 - T_end
  2. L1 拟合对 ±轴 6 采样是精确重建（c0=mean, c1=0.5·Σ s_i d_i）
  3. 「每柱一套 s」折叠 = 逐样本加权平均（线性项必须零误差）
  4. 折叠误差只来自 ms 的非线性项（Jensen 不等式）
  5. 6-tap L1 vs 真 march 的误差（模型本身的代价）
"""
import json, os, sys
import numpy as np
from scipy.ndimage import map_coordinates
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from l1_shadow_exp import l1_fit, DIRS6
from l1_cloud_sweep import build_cloud, shadow_integral, hg

HERE = os.path.dirname(os.path.abspath(__file__))
OUTDIR = os.path.normpath(os.path.join(HERE, "../../../output/cloud_l1_exp"))
SHAPE = (96, 48, 96)
W, H = 96, 48
MS = 0.8


def lit(s):
    return 0.5 * (1 - s) + 0.3 * (1 - np.sqrt(s)) + 0.2 * (1 - np.power(s, 0.25))


def telescoping_test():
    rng = np.random.default_rng(3)
    sig = rng.uniform(0, 3, 200)
    dt = 0.75
    T, a_sum, s_sum = 1.0, 0.0, 0.0
    for s in sig:
        a_sum += T * (1 - np.exp(-s * dt))
        s_sum += T * s * dt
        T *= np.exp(-s * dt)
    return {"alpha_sum": a_sum, "one_minus_T": 1.0 - T, "sigma_dt_sum": s_sum,
            "abs_err_alpha": abs(a_sum - (1.0 - T))}


def l1_exactness_test():
    rng = np.random.default_rng(4)
    a = rng.uniform(0, 1)
    b = rng.normal(0, 0.4, 3)
    s6 = np.array([a + b @ d for d in DIRS6])[:, None]
    c0, c = l1_fit(s6)
    c0 = float(c0[0])
    c = c[:, 0]
    err = max(abs((c0 + c @ d) - (a + b @ d)) for d in DIRS6)
    d2 = rng.normal(0, 1, (200, 3))
    d2 /= np.linalg.norm(d2, axis=1, keepdims=True)
    err2 = np.abs(c0 + d2 @ c - (a + d2 @ b)).max()
    return {"axis_max_err": float(err), "random_dir_max_err": float(err2)}


def main():
    os.makedirs(OUTDIR, exist_ok=True)
    out = {"telescoping": telescoping_test(), "l1_exact": l1_exactness_test()}
    print(json.dumps(out, indent=2))

    dens = build_cloud(SHAPE)
    X, Y, Z = SHAPE
    kappa = 16.0 / max(dens.sum(axis=1).max(), 1e-6)
    active = dens > 2e-3
    pos = np.argwhere(active).astype(np.float32)
    s6 = np.exp(-kappa * np.stack([shadow_integral(dens, pos, d) for d in DIRS6]))
    c0v, c1v = l1_fit(s6)
    vol = {"c0": np.zeros(SHAPE, np.float32), "s6": np.zeros((6,) + SHAPE, np.float32)}
    vol["c0"][active] = c0v
    for k in range(6):
        vol["s6"][k][active] = s6[k]
    vol["c1"] = [np.zeros(SHAPE, np.float32) for _ in range(3)]
    for k in range(3):
        vol["c1"][k][active] = c1v[k]

    # ---- 视线 ----
    u = (np.arange(W) + 0.5) / W
    v = (np.arange(H) + 0.5) / H
    phi = 2 * np.pi * u
    th = 0.5 * np.pi * v
    D = np.zeros((W * H, 3), np.float32)
    D[:, 0] = (np.sin(th)[:, None] * np.cos(phi)[None, :]).ravel()
    D[:, 1] = np.repeat(np.cos(th), W)
    D[:, 2] = (np.sin(th)[:, None] * np.sin(phi)[None, :]).ravel()
    o = np.array([X * 0.5, -3.0 * Y, Z * 0.5], np.float32)
    inv = 1.0 / np.where(np.abs(D) < 1e-8, 1e-8, D)
    t0 = (np.zeros(3, np.float32) - o) * inv
    t1 = (np.array(SHAPE, np.float32) - 1e-3 - o) * inv
    tn = np.minimum(t0, t1).max(axis=1)
    tf = np.maximum(t0, t1).min(axis=1)
    hit = (tf > tn) & (tf > 0)

    suns = []
    for a in range(0, 360, 45):
        az = np.deg2rad(a)
        el = np.deg2rad(16)
        suns.append(np.array([np.cos(el) * np.cos(az), np.sin(el), np.cos(el) * np.sin(az)], np.float32))

    # 每个太阳方向：逐体素真 march
    s_true = {}
    for j, s in enumerate(suns):
        st = np.zeros(SHAPE, np.float32)
        st[active] = np.exp(-kappa * shadow_integral(dens, pos, s))
        s_true[j] = st
        print("march sun", j, flush=True)

    dt = 0.75
    rows = {k: [] for k in ("S_l1", "S_tv", "S_o1", "S_l1_lin", "S_o1_lin",
                            "S_l1_lin_nc", "S_o1_lin_nc", "S_ms_l1", "S_ms_o1")}
    ncol = 0
    for i in np.where(hit)[0]:
        m = int((tf[i] - tn[i]) / dt) + 1
        if m <= 0:
            continue
        tt = tn[i] + (np.arange(m) + 0.5) * dt
        p = (o[None, :] + D[i][None, :] * tt[:, None]).T
        d = np.clip(map_coordinates(dens, p, order=1, mode="nearest"), 0, 1).astype(np.float32)
        sig = d * kappa
        Tst = np.concatenate([[1.0], np.cumprod(np.exp(-sig * dt))[:-1]])
        alpha = Tst * (1 - np.exp(-sig * dt))
        Ws = alpha.sum()
        if Ws < 1e-5:
            continue
        ncol += 1
        g0 = map_coordinates(vol["c0"], p, order=1, mode="nearest")
        g1 = [map_coordinates(vol["c1"][k], p, order=1, mode="nearest") for k in range(3)]
        c0c = (alpha * g0).sum() / Ws
        c1c = np.array([(alpha * g).sum() / Ws for g in g1])
        for j, s in enumerate(suns):
            raw_l1 = g0 + g1[0] * s[0] + g1[1] * s[1] + g1[2] * s[2]
            raw_c = c0c + c1c @ s
            sl1 = np.clip(raw_l1, 0, 1)
            stv = np.clip(map_coordinates(s_true[j], p, order=1, mode="nearest"), 0, 1)
            sbar = max(0.0, min(1.0, raw_c))
            ph = hg(D[i] @ s, 0.75)
            rows["S_l1"].append((alpha * (ph * sl1 + MS * lit(sl1))).sum())
            rows["S_tv"].append((alpha * (ph * stv + MS * lit(stv))).sum())
            rows["S_o1"].append(Ws * (ph * sbar + MS * lit(sbar)))
            rows["S_l1_lin"].append((alpha * ph * sl1).sum())
            rows["S_o1_lin"].append(Ws * ph * sbar)
            rows["S_l1_lin_nc"].append((alpha * ph * raw_l1).sum())
            rows["S_o1_lin_nc"].append(Ws * ph * raw_c)
            rows["S_ms_l1"].append((alpha * MS * lit(sl1)).sum())
            rows["S_ms_o1"].append(Ws * MS * lit(sbar))

    R = {k: np.array(v) for k, v in rows.items()}
    scale = R["S_l1"].mean()
    print(f"\ncolumns={ncol}  sun_dirs={len(suns)}  MS={MS}  mean(S_l1)={scale:.4f}")

    def rel(a, b, label):
        d = np.abs(a - b)
        e = 100 * d.sum() / max(np.abs(b).sum(), 1e-9)
        rel_p = 100 * (d / np.maximum(np.abs(b), 0.05 * scale))
        print("%-28s 能量加权 %6.2f%%   逐像素 p50 %6.2f%% p90 %6.2f%%" % (
            label, e, np.percentile(rel_p, 50), np.percentile(rel_p, 90)))
        out[label] = [float(e), float(np.percentile(rel_p, 50)), float(np.percentile(rel_p, 90))]

    rel(R["S_o1"], R["S_l1"], "O1 vs 逐体素L1")
    rel(R["S_l1"], R["S_tv"], "逐体素L1 vs 真march")
    rel(R["S_o1"], R["S_tv"], "O1 vs 真march")
    rel(R["S_o1_lin_nc"], R["S_l1_lin_nc"], "线性项不clamp(应=0)")
    rel(R["S_o1_lin"], R["S_l1_lin"], "线性项 clamp 后")
    rel(R["S_ms_o1"], R["S_ms_l1"], "多次散射项")
    out["ncol"] = ncol
    out["ms"] = MS
    json.dump(out, open(os.path.join(OUTDIR, "physics_check.json"), "w"), indent=2)


if __name__ == "__main__":
    main()
