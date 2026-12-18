#!/usr/bin/env python3
"""从一张 AI 顶视云量母图派生 4 张 2D 周期云纹理。

产出（output/cloud_slice_exp/textures/）：
  tex_main_0.png  主云层底切片（3.0-3.4 km 附近）
  tex_main_1.png  主云层中切片（4.0 km 附近）
  tex_main_2.png  主云层顶切片（4.6-5.0 km 附近）
  tex_high.png    高层薄云 deck（8.5-10.5 km）
  textures_sheet.png / tiles_2x2.png

三张主切片共享同一张母图与厚度场，只按高度做阈值、侵蚀和域扭曲，
保证「同一朵云的底/中/顶」对齐；高层另出一张。

用法：
  cd /james_pm/ai_infra_1
  python3 tools/jpov/cloud_slice_exp/build_cloud_slices.py
"""
import argparse
import os

import numpy as np
from PIL import Image, ImageDraw
from scipy.ndimage import distance_transform_edt, gaussian_filter

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "../../.."))
DEFAULT_OUT = os.path.join(ROOT, "output/cloud_slice_exp")

MAIN_SRC = "ai_raw/mother_stitch2048.png"  # 4 张 1024 AI 顶视积云图拼 2x2 的 2048 母图

N = 2048
BLEND_W = 64


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def load_gray(path):
    img = Image.open(path).convert("L")
    return np.asarray(img, dtype=np.float32) / 255.0


def resize_float(arr, w, h):
    img = Image.fromarray(arr.astype(np.float32), mode="F").resize((w, h), Image.LANCZOS)
    return np.asarray(img, dtype=np.float32)


def make_periodic(img, blend_w):
    """把非周期的图改成双轴周期图：裁掉一圈 overlap 并做环绕交叉淡化。

    输出尺寸 = (H - blend_w) x (W - blend_w)，输出首尾相接处连续。
    """
    h, w = img.shape
    cw = w - blend_w
    ch = h - blend_w
    t_x = np.linspace(1.0, 0.0, blend_w, endpoint=False, dtype=np.float32)[None, :]
    out_h = img[:, :cw].copy()
    out_h[:, :blend_w] = (1.0 - t_x) * img[:, :blend_w] + t_x * img[:, cw:cw + blend_w]
    t_y = np.linspace(1.0, 0.0, blend_w, endpoint=False, dtype=np.float32)[:, None]
    out = out_h[:ch, :].copy()
    out[:blend_w, :] = (1.0 - t_y) * out_h[:blend_w, :] + t_y * out_h[ch:ch + blend_w, :]
    return out


def periodic_resize_and_fix(img, n, blend_w):
    """先放大到 n+blend_w 再周期化裁到 n，最终尺寸正好 n x n。"""
    big = resize_float(img, n + blend_w, n + blend_w)
    out = make_periodic(big, blend_w)
    assert out.shape == (n, n), out.shape
    return np.clip(out, 0.0, 1.0)


def periodic_noise(n, sigma, seed):
    rng = np.random.default_rng(seed)
    field = rng.normal(size=(n, n)).astype(np.float32)
    field = gaussian_filter(field, sigma=sigma, mode="wrap")
    field -= field.mean()
    std = float(field.std())
    if std > 1e-6:
        field /= std
    return field


def sample_wrap(arr, xs, ys):
    h, w = arr.shape
    x0 = np.floor(xs).astype(np.int64)
    y0 = np.floor(ys).astype(np.int64)
    fx = (xs - x0).astype(np.float32)
    fy = (ys - y0).astype(np.float32)
    x1 = (x0 + 1) % w
    y1 = (y0 + 1) % h
    x0 %= w
    y0 %= h
    a = arr[y0, x0] * (1.0 - fx) + arr[y0, x1] * fx
    b = arr[y1, x0] * (1.0 - fx) + arr[y1, x1] * fx
    return a * (1.0 - fy) + b * fy


def warp_field(arr, dx, dy, n):
    grid_y, grid_x = np.mgrid[0:n, 0:n].astype(np.float32)
    return sample_wrap(arr, grid_x + dx, grid_y + dy)


def make_high_deck(n):
    """高层：程序化各向异性稀疏丝缕（AI 尝试产出的卷云都是致密噪声片，弃用）。

    做法：对细噪声做沿风向（+x）的各向异性高斯拉伸 → 得到长条丝缕，
    取上尾稀疏阈值 → 再乘一个低频周期调制让丝缕成簇、有疏有密。
    """
    fine = periodic_noise(n, 5.0, 20261216)
    stretched = gaussian_filter(fine, sigma=(2.5, 16.0), mode="wrap")  # (y, x)：沿 x 拉长
    stretched -= stretched.mean()
    std = float(stretched.std())
    if std > 1e-6:
        stretched /= std
    wisps = smoothstep(0.85, 1.6, stretched)
    mod = gaussian_filter(periodic_noise(n, 90.0, 20261217), sigma=(8.0, 8.0), mode="wrap")
    mod = 0.25 + 0.75 * np.clip(0.5 + 0.5 * mod / 2.2, 0.0, 1.0)
    return np.clip(wisps * mod, 0.0, 1.0)


def make_slices(cov, n):
    """从覆盖图 cov 派生厚度场 H 以及三层切片（底/中/顶）。"""
    # 云体厚度：大尺度模糊 + 到云边缘的距离变换 + 低频周期噪声扰动。
    mass = gaussian_filter(cov, sigma=18.0, mode="wrap")
    mass = mass / max(float(np.percentile(mass, 99.5)), 1e-4)
    dist = distance_transform_edt(cov > 0.12)
    dist = gaussian_filter(dist.astype(np.float32), sigma=8.0, mode="wrap")
    dist = dist / max(float(np.percentile(dist, 99.0)), 1e-4)
    low_noise = periodic_noise(n, 45.0, 20261216)
    low_noise = 0.5 + 0.5 * low_noise / 2.2
    thickness = 0.48 * np.clip(mass, 0.0, 1.0) + 0.52 * np.clip(dist, 0.0, 1.0)
    thickness = np.clip(0.78 * thickness + 0.22 * low_noise, 0.0, 1.0)

    cloud = cov > 0.10
    vals = thickness[cloud]
    h_mid = float(np.quantile(vals, 0.50))
    h_top = float(np.quantile(vals, 0.87))

    # 域扭曲：越顶层越歪，形成倾斜的云塔。
    wx = periodic_noise(n, 42.0, 101)
    wy = periodic_noise(n, 42.0, 102)
    wx = wx / max(float(np.max(np.abs(wx))), 1e-4)
    wy = wy / max(float(np.max(np.abs(wy))), 1e-4)
    # 只用中低频侵蚀噪声，避免高频细纹在远处产生摩尔纹/编织感。
    erode_coarse = periodic_noise(n, 10.0, 201)

    specs = [
        # name, threshold, softness, warp_px, erode
        ("tex_main_0.png", -0.20, 0.25, 0.0, 0.00),
        ("tex_main_1.png", h_mid - 0.16, 0.16, 12.0, 0.07),
        ("tex_main_2.png", h_top - 0.08, 0.14, 40.0, 0.14),
    ]
    slices = []
    for _, thr, soft, warp_px, er in specs:
        cw = warp_field(cov, wx * warp_px, wy * warp_px, n)
        tw = warp_field(thickness, wx * warp_px * 0.6, wy * warp_px * 0.6, n)
        field = tw + er * erode_coarse
        mask = smoothstep(thr - soft * 0.5, thr + soft * 0.5, field)
        rho = np.clip(cw * mask, 0.0, 1.0)
        slices.append(rho)
    return slices, thickness


def save_gray(path, arr):
    Image.fromarray((np.clip(arr, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8), mode="L").save(path)


def seam_metrics(arr):
    lr = float(np.abs(arr[:, 0] - arr[:, -1]).mean())
    tb = float(np.abs(arr[0, :] - arr[-1, :]).mean())
    base_lr = float(np.abs(arr[:, 0] - arr[:, 1]).mean())
    base_tb = float(np.abs(arr[0, :] - arr[1, :]).mean())
    return lr, tb, base_lr, base_tb


def make_sheet(items, path, cell=512, cols=2):
    rows = (len(items) + cols - 1) // cols
    sheet = Image.new("RGB", (cols * cell, rows * (cell + 28)), (18, 18, 18))
    draw = ImageDraw.Draw(sheet)
    for i, (label, arr) in enumerate(items):
        r, c = divmod(i, cols)
        im = Image.fromarray((np.clip(arr, 0, 1) * 255).astype(np.uint8)).resize((cell, cell), Image.LANCZOS)
        sheet.paste(im.convert("RGB"), (c * cell, r * (cell + 28) + 28))
        draw.text((c * cell + 8, r * (cell + 28) + 7), label, fill=(230, 230, 230))
    sheet.save(path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=DEFAULT_OUT)
    args = ap.parse_args()
    out = args.out
    tex_dir = os.path.join(out, "textures")
    os.makedirs(tex_dir, exist_ok=True)

    main_src = os.path.join(out, MAIN_SRC)
    cov_raw = load_gray(main_src)
    cov = periodic_resize_and_fix(cov_raw, N, BLEND_W)
    # 母图亮度归一：黑底拉到 0，亮云保留层次；不改覆盖率太多。
    cov = np.clip((cov - 0.015) / 0.94, 0.0, 1.0)

    slices, thickness = make_slices(cov, N)
    high = make_high_deck(N)

    save_gray(os.path.join(tex_dir, "tex_main_0.png"), slices[0])
    save_gray(os.path.join(tex_dir, "tex_main_1.png"), slices[1])
    save_gray(os.path.join(tex_dir, "tex_main_2.png"), slices[2])
    save_gray(os.path.join(tex_dir, "tex_high.png"), high)
    save_gray(os.path.join(tex_dir, "debug_thickness.png"), thickness)

    for name, arr in [
        ("tex_main_0", slices[0]),
        ("tex_main_1", slices[1]),
        ("tex_main_2", slices[2]),
        ("tex_high", high),
    ]:
        lr, tb, blr, btb = seam_metrics(arr)
        print(f"{name}: mean={arr.mean():.4f} seam_lr={lr:.4f} (base {blr:.4f}) "
              f"seam_tb={tb:.4f} (base {btb:.4f})")

    make_sheet(
        [
            ("tex_main_0  (bottom slice)", slices[0]),
            ("tex_main_1  (mid slice)", slices[1]),
            ("tex_main_2  (top slice)", slices[2]),
            ("tex_high    (8.5-10.5km deck)", high),
        ],
        os.path.join(out, "textures_sheet.png"),
    )
    # 2x2 平铺检查（每张取 512 缩放后拼 2x2）
    tiles = []
    for label, arr in [("main_0", slices[0]), ("main_1", slices[1]), ("main_2", slices[2]), ("high", high)]:
        small = np.asarray(Image.fromarray((arr * 255).astype(np.uint8)).resize((512, 512), Image.LANCZOS), np.float32) / 255.0
        tile = np.tile(small, (2, 2))
        Image.fromarray((tile * 255).astype(np.uint8)).save(os.path.join(out, f"tile_{label}_2x2.png"))
        tiles.append((label, small))
    print("saved textures to", tex_dir)


if __name__ == "__main__":
    main()
