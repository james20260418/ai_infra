#!/usr/bin/env python3
"""从 t00 提取「去烘焙阴影」的 T：彩色线性解混 + 云色度随亮度模型。

t00 的云带顶光阴影：暗部更蓝（G/R、B/R 随亮度升高）。之前把云当恒定色度，
暗部蓝色被当成"半透明"。这里把云色建模为
    U(s) = (1, 1 + a(1-s), 1 + b(1-s))
（a,b 由不透明云核拟合），逐像素迭代解
    C = T*B(row) + (1-T)*s*U(s)
未知 T,s。输出 t00_layers_shadowfree.npz / T 图。
"""
import os
import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "../../.."))
OUT = os.path.join(ROOT, "output/t00_equirect_exp")


def main():
    a = np.asarray(Image.open("/james_pm/danis/equirect/t00.png").convert("RGB"), np.float32) / 255.0
    H, W, _ = a.shape
    L = np.load(os.path.join(OUT, "t00_layers.npz"))
    bg = L["bg_rows"].astype(np.float32)
    T = L["T"].astype(np.float32).copy()
    Tm = np.load(os.path.join(OUT, "t00_layers_mask.npz"))["T"]
    B = np.broadcast_to(bg[:, None, :], (H, W, 3))

    # 由不透明云核拟合云色度模型参数（线性）
    core = (Tm < 0.02) & (T < 0.1)
    sr = a[..., 0]; sg = a[..., 1]; sb = a[..., 2]
    x = sr[core]
    yg = sg[core] / sr[core]
    yb = sb[core] / sr[core]
    # 以 (1-s) 为自变量的二次多项式（不透明云核 R≈s）
    t = 1.0 - sr[core]
    ag1 = float(np.dot(t, (sg[core] / sr[core]) - 1.0) / np.dot(t, t))
    ab1 = float(np.dot(t, (sb[core] / sr[core]) - 1.0) / np.dot(t, t))
    ag2 = ab2 = 0.0
    print("cloud chroma model G/R=1+", ag1, "t ; B/R=1+", ab1, "t")

    for it in range(20):
        one_m_T = np.maximum(1.0 - T, 1e-4)
        q = (a - T[..., None] * B) / one_m_T[..., None]
        s = np.clip(q[..., 0], 0.05, 1.05)
        tt = 1.0 - s
        ug = 1.0 + ag1 * tt + ag2 * tt * tt
        ub = 1.0 + ab1 * tt + ab2 * tt * tt
        U = np.stack([np.ones_like(s), ug, ub], axis=-1)
        BB = (B * B).sum(-1)
        BU = (B * U).sum(-1)
        UU = (U * U).sum(-1)
        BC = (B * a).sum(-1)
        UC = (U * a).sum(-1)
        det = np.maximum(BB * UU - BU * BU, 1e-8)
        T_new = np.clip((BC * UU - UC * BU) / det, 0.0, 1.0)
        delta = float(np.abs(T_new - T).mean())
        T = T_new
        if it % 5 == 0 or delta < 1e-5:
            print(f"it {it} delta {delta:.2e} T mean {T.mean():.3f}")

    # 统计
    To = L["T"]
    lum = a.mean(2)
    cloud = To < 0.5
    print("corr(T,lum) in old-cloud", float(np.corrcoef(T[cloud], lum[cloud])[0, 1]))
    print("T pct", np.percentile(T, [1, 5, 25, 50, 75, 95, 99]))

    np.savez_compressed(os.path.join(OUT, "t00_layers_shadowfree.npz"), T=T,
                        cloud_chroma=(ag1, ag2, ab1, ab2))
    Image.fromarray(np.clip(np.rint(T * 255), 0, 255).astype(np.uint8), "L").save(
        os.path.join(OUT, "t00_T_shadowfree.png"))
    Image.fromarray(np.clip(np.rint((1 - T) * 255), 0, 255).astype(np.uint8), "L").save(
        os.path.join(OUT, "t00_alpha_shadowfree.png"))


if __name__ == "__main__":
    main()
