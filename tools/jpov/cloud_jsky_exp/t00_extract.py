#!/usr/bin/env python3
"""从 AI 彩色 equirect 提取云视线透过率 T（sky/cloud 两向量线性解混），并出调试图。

模型：C(pixel) = T * B(row) + (1 - T) * s * U
- B(row)：逐行天光底色，由该行最蓝的 1% 像素估计并沿行平滑；
- U：云的恒定色度方向（含 AI 给云的轻微蓝偏），由厚云核估计；
- 每像素对 [T, k=(1-T)s] 做最小二乘（3 通道、2 未知），残差就是模型/云色度变化。
"""
import argparse
import json
import os

import numpy as np
from PIL import Image
from scipy.ndimage import uniform_filter1d

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "../../.."))
DEFAULT_IN = "/james_pm/danis/equirect/t00.png"
DEFAULT_OUT = os.path.join(ROOT, "output/t00_equirect_exp")


def row_background(a):
    """逐行从最蓝 1% 像素估天光色，并做行向平滑。返回 (H,3)。"""
    H, W, _ = a.shape
    br = a[..., 2] - a[..., 0]
    b = np.empty((H, 3), np.float32)
    n = max(30, int(W * 0.01))
    for r in range(H):
        idx = np.argsort(br[r])[-n:]
        b[r] = a[r, idx].mean(axis=0)
    b = uniform_filter1d(b, size=31, axis=0, mode="nearest")
    return b


def extract_t(a, b_rows, n_iter=2):
    H, W, _ = a.shape
    B = np.broadcast_to(b_rows[:, None, :], (H, W, 3))
    br = a[..., 2] - a[..., 0]
    br_bg = b_rows[:, 2] - b_rows[:, 0]
    # 初值：用蓝差（扣掉云自身的轻微蓝偏）
    T = np.clip((br - 0.03) / np.maximum(br_bg[:, None] - 0.03, 1e-3), 0, 1)
    U = np.ones(3, np.float32)
    for it in range(n_iter + 1):
        # 估计云色度方向 U：取不透明云（T小）且较亮的像素
        lum = a.mean(axis=2)
        m = (T < 0.08) & (lum > 0.80)
        if m.sum() > 100:
            c = a[m] - T[m, None] * B[m]
            scale = np.maximum(1.0 - T[m], 1e-3)
            cc = c / scale[:, None]
            U = cc.mean(axis=0)
            U = U / U.mean()
        if it == n_iter:
            break
        # 每像素解 [T,k] = argmin ||C - T B - k U||^2
        BB = (B * B).sum(axis=2)
        BU = (B * U[None, None, :]).sum(axis=2)
        UU = float(U @ U)
        BC = (B * a).sum(axis=2)
        UC = (a * U[None, None, :]).sum(axis=2)
        det = BB * UU - BU * BU
        det = np.where(np.abs(det) < 1e-8, 1e-8, det)
        T = (BC * UU - UC * BU) / det
        k = (UC * BB - BC * BU) / det
        T = np.clip(T, 0.0, 1.0)
        k = np.maximum(k, 0.0)
    s = k / np.maximum(1.0 - T, 1e-4)
    recon = T[..., None] * B + k[..., None] * U[None, None, :]
    resid = a - recon
    return T.astype(np.float32), s.astype(np.float32), U.astype(np.float32), recon, resid


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--in", dest="inp", default=DEFAULT_IN)
    ap.add_argument("--out", default=DEFAULT_OUT)
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    a = np.asarray(Image.open(args.inp).convert("RGB"), np.float32) / 255.0
    H, W, _ = a.shape
    b_rows = row_background(a)
    T, s, U, recon, resid = extract_t(a, b_rows)
    np.savez_compressed(os.path.join(args.out, "t00_layers.npz"),
                        T=T, cloud_brightness=s, bg_rows=b_rows, cloud_basis=U)
    extra = {
        "input": os.path.abspath(args.inp),
        "size": [W, H],
        "cloud_basis_U": [float(x) for x in U],
        "T_percentiles": {str(p): float(np.percentile(T, p)) for p in (1, 5, 25, 50, 75, 95, 99)},
        "T_frac_lt_0.05": float((T < 0.05).mean()),
        "T_frac_gt_0.95": float((T > 0.95).mean()),
        "resid_rmse": float(np.sqrt((resid ** 2).mean())),
        "resid_abs_p99": float(np.percentile(np.abs(resid), 99)),
        "recon_p99_err": float(np.percentile(np.abs(resid).max(axis=2), 99)),
        "row_bg_top": [float(x) for x in b_rows[0]],
        "row_bg_bottom": [float(x) for x in b_rows[-1]],
    }
    with open(os.path.join(args.out, "t00_extract_stats.json"), "w") as f:
        json.dump(extra, f, indent=2)
    print(json.dumps(extra, indent=2))

    def save_rgb(arr, path):
        Image.fromarray(np.clip(np.rint(arr * 255), 0, 255).astype(np.uint8), "RGB").save(path)

    Image.fromarray(np.clip(np.rint(T * 255), 0, 255).astype(np.uint8), "L").save(
        os.path.join(args.out, "t00_T.png"))
    save_rgb(recon, os.path.join(args.out, "t00_recompose.png"))
    save_rgb(np.clip(0.5 + resid * 8.0, 0, 1), os.path.join(args.out, "t00_resid_x8.png"))
    # side-by-side sheet
    panels = [a, np.repeat(T[..., None], 3, axis=2), recon,
              np.clip(0.5 + resid * 8.0, 0, 1)]
    sheet = np.concatenate(panels, axis=0)
    save_rgb(sheet, os.path.join(args.out, "t00_extract_sheet.png"))


if __name__ == "__main__":
    main()
