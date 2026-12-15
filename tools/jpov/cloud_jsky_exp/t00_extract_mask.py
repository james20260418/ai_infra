#!/usr/bin/env python3
"""从 t00 提取「去烘焙阴影」的云覆盖/T map：用饱和度做 matte，再填洞，不看亮度。

t00 是带顶光/自阴影的 AI 图：云底灰蓝（饱和度升高、亮度降低），
之前逐像素颜色解混会把"阴影=更蓝"误当成"更透明"（T 与亮度相关 -0.59）。
这里改成交互式 matte：
  sat = (max-min)/max
  cov_soft = clip(2*(1 - sat/sat_bg(row)), 0, 1)   # 晴空 sat≈sat_bg → 0；云 sat<0.5 sat_bg → 1
  对 cov_soft>0.5 的区域做 hole fill（内部阴影无论如何都置 1）
  T = 1 - cov
输出 t00_layers_mask.npz + t00_T_mask.png / t00_alpha_mask.png
"""
import os
import numpy as np
from PIL import Image
from scipy.ndimage import binary_fill_holes, binary_closing, gaussian_filter

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "../../.."))
OUT = os.path.join(ROOT, "output/t00_equirect_exp")


def main():
    a = np.asarray(Image.open("/james_pm/danis/equirect/t00.png").convert("RGB"), np.float32) / 255.0
    L = np.load(os.path.join(OUT, "t00_layers.npz"))
    bg = L["bg_rows"]
    H, W, _ = a.shape
    mx = a.max(axis=2); mn = a.min(axis=2)
    sat = (mx - mn) / np.maximum(mx, 1e-3)
    b_mx = bg.max(axis=1); b_mn = bg.min(axis=1)
    sat_bg = (b_mx - b_mn) / np.maximum(b_mx, 1e-3)
    sat_bg = np.clip(sat_bg, 0.05, 1.0)
    # 死区：sat >= 0.85*sat_bg 视为晴空(cov=0)；sat <= 0.55*sat_bg 视为云(cov=1)
    t_hi = 0.85 * sat_bg[:, None]
    t_lo = 0.55 * sat_bg[:, None]
    cov = np.clip((t_hi - sat) / np.maximum(t_hi - t_lo, 1e-4), 0.0, 1.0)
    T = np.clip(1.0 - cov, 0.0, 1.0).astype(np.float32)
    np.savez_compressed(os.path.join(OUT, "t00_layers_mask.npz"), T=T)
    Image.fromarray(np.clip(np.rint(T * 255), 0, 255).astype(np.uint8), "L").save(
        os.path.join(OUT, "t00_T_mask.png"))
    Image.fromarray(np.clip(np.rint((1 - T) * 255), 0, 255).astype(np.uint8), "L").save(
        os.path.join(OUT, "t00_alpha_mask.png"))
    print("T mask stats: T<0.05", float((T < 0.05).mean()), "T>0.95", float((T > 0.95).mean()))


if __name__ == "__main__":
    main()
