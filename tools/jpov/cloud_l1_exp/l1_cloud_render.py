#!/usr/bin/env python3
"""L1 六方向受光量 —— 接近真实渲染的过渡实验.

真实感的三个要素（GT 与 L1 完全相同，只替换"太阳方向透过率"的求值方式）：
  1. Henyey-Greenstein 相函数（g=0.75）
  2. 多次散射近似（Wrenninge：3 个八度，衰减系数 1 / 0.5 / 0.25）
  3. 天空背景 + 太阳光晕 + filmic tonemap

GT   ：每帧沿太阳方向真 march，得到逐体素透过率
L1   ：只烘 6 个轴向透过率，用 6 轴精确 L1 解析式重建任意太阳方向
"""
import argparse, json, os, sys
import numpy as np
from scipy.ndimage import map_coordinates, gaussian_filter
from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from l1_shadow_exp import make_cloud, shadow_field, l1_fit, DIRS6, _fbm  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
OUTDIR = os.path.normpath(os.path.join(HERE, "../../../output/cloud_l1_exp"))
FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"   # 没有就退回 PIL 内置位图字体


# ---------------- 相机 / 射线 ----------------
def make_rays(cam, target, fov_deg, W, H):
    fwd = np.array(target, np.float32) - np.array(cam, np.float32)
    fwd /= np.linalg.norm(fwd)
    right = np.cross(fwd, np.array([0, 1, 0], np.float32)); right /= np.linalg.norm(right)
    up = np.cross(right, fwd)
    t = np.tan(np.deg2rad(fov_deg) / 2)
    xs = (np.arange(W, dtype=np.float32) + 0.5) / W * 2 - 1
    ys = (np.arange(H, dtype=np.float32) + 0.5) / H * 2 - 1
    xx, yy = np.meshgrid(xs, ys)
    d = fwd[None, :] + xx.reshape(-1, 1) * t * right[None, :] * (W / H) + yy.reshape(-1, 1) * t * up[None, :]
    d /= np.linalg.norm(d, axis=1, keepdims=True)
    return d.astype(np.float32), fwd


def aabb(cam, d, lo, hi):
    cam = np.asarray(cam, np.float32)
    inv = 1.0 / np.where(np.abs(d) < 1e-6, 1e-6, d)
    t0 = (lo - cam) * inv
    t1 = (hi - cam) * inv
    tmin = np.minimum(t0, t1).max(axis=1)
    tmax = np.maximum(t0, t1).min(axis=1)
    return np.maximum(tmin, 0), tmax


# ---------------- 散射 ----------------
def hg(cos_t, g):
    return (1 - g * g) / (4 * np.pi * np.power(1 + g * g - 2 * g * cos_t, 1.5))


def sky_color(d, sun_dir, sun_col):
    """天顶蓝 -> 地平线暖白，加太阳光晕。"""
    up = np.clip(d[:, 1], -1, 1)
    grad = np.clip(up * 0.5 + 0.5, 0, 1)[:, None]
    zen = np.array([0.10, 0.22, 0.55], np.float32)
    hor = np.array([0.55, 0.62, 0.72], np.float32)
    base = hor * (1 - grad) + zen * grad
    # 地面（视线朝下时）
    down = np.clip(-d[:, 1], 0, 1)[:, None]
    ground = np.array([0.30, 0.27, 0.22], np.float32) * (1 - grad * 0.3)
    base = base * (1 - down ** 0.45) + ground * down ** 0.45 * 0.9
    c = np.clip(d @ sun_dir, -1, 1)
    glow = 0.9 * np.exp((c - 1) * 55.0)[:, None] + 0.25 * np.exp((c - 1) * 8.0)[:, None]
    disk = (c > 0.9993)[:, None] * 12.0
    return base * 0.55 + sun_col[None, :] * (glow + disk)


def render(dens, shadow, cam, rays, tmin, tmax, sun_dir, sun_col, kappa, steps=150,
           g=0.75, ms=True):
    """shadow(points) -> 透过率, 由调用方决定是 GT 还是 L1。"""
    P = rays.shape[0]
    dt = (tmax - tmin) / steps
    ok = (tmax > tmin) & np.isfinite(tmin) & np.isfinite(tmax)

    T = np.ones(P, np.float32)
    Lsum = np.zeros((P, 3), np.float32)

    cos_t = np.clip(rays @ sun_dir, -1, 1)
    phase = hg(cos_t, g).astype(np.float32)

    for k in range(steps):
        tt = tmin + (k + 0.5) * dt
        p = cam[None, :] + rays * tt[:, None]
        d = map_coordinates(dens, p.T, order=1, mode="nearest")
        d = np.where(ok, d, 0.0).astype(np.float32)
        sig = d * kappa
        a = 1.0 - np.exp(-sig * dt)

        s = shadow(p)                                  # 太阳方向透过率
        if ms:
            # 多次散射：三阶衰减，各向同性
            lit = (0.5 * (1 - s) + 0.3 * (1 - s ** 0.5) + 0.2 * (1 - s ** 0.25))
        else:
            lit = 1.0 - s
        src = (phase[:, None] * s[:, None] + 0.12 * lit[:, None]) * sun_col[None, :]
        # powder：边缘薄处压暗
        src *= (1.0 - np.exp(-2.0 * sig))[:, None] * 2.0 + 0.2

        Lsum += (T * a)[:, None] * src
        T *= np.exp(-sig * dt)

    sky = sky_color(rays, sun_dir, sun_col)
    img = Lsum + T[:, None] * sky
    return img


def tonemap(x):
    x = np.maximum(x, 0)
    y = (x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14)
    return np.clip(y, 0, 1) ** (1 / 2.2)


def to_img(buf, W, H):
    return Image.fromarray((np.clip(buf, 0, 1).reshape(H, W, 3) * 255).astype(np.uint8))


def label(im, text):
    d = ImageDraw.Draw(im)
    f = ImageFont.truetype(FONT, 13) if os.path.exists(FONT) else ImageFont.load_default()
    d.rectangle([0, 0, im.width, 18], fill=(0, 0, 0))
    d.text((5, 3), text, font=f, fill=(235, 235, 235))
    return im


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--quick", action="store_true")
    ap.add_argument("--frames", type=int, default=36)
    ap.add_argument("--w", type=int, default=480)
    ap.add_argument("--h", type=int, default=270)
    ap.add_argument("--out", default=OUTDIR, help="输出目录（默认仓库 output/，已 gitignore）")
    ap.add_argument("--tag", default="")
    args = ap.parse_args()

    shape = (96, 48, 96) if not args.quick else (48, 24, 48)
    base = make_cloud(shape)
    dens = np.clip((base - 0.10) / 0.70, 0, 1) ** 0.85          # 锐化轮廓
    bil = 1.0 - np.abs(2.0 * _fbm(shape, 3, 14, 55) - 1.0)      # 花椰菜表面
    dens = np.clip(dens * (0.55 + 0.9 * bil), 0, 1)
    dens = gaussian_filter(dens, 0.35)
    dens = np.clip((dens - 0.05) / 0.85, 0, 1)
    X, Y, Z = shape

    col = dens.sum(axis=1).max()
    kappa = 16.0 / max(col, 1e-6)
    active = dens > 2e-3
    pos = np.argwhere(active).astype(np.float32)
    print(f"[vol] {shape} active={len(pos)} kappa={kappa:.3f}", flush=True)

    s6 = np.stack([shadow_field(dens, pos, d, kappa) for d in DIRS6])
    c0, c = l1_fit(s6)
    print(f"[l1] c0={c0.mean():.3f} |c|={np.linalg.norm(c, axis=0).mean():.3f}", flush=True)

    # 6 张基准图（供说明用）
    os.makedirs(args.out, exist_ok=True)
    tiles = []
    for i, nm in enumerate(["+X", "-X", "+Y", "-Y", "+Z", "-Z"]):
        g = np.zeros(shape, np.float32); g[active] = s6[i]
        sl = g[:, Y // 2, :].T          # (Z, X) 俯视切片
        tile = Image.fromarray((sl * 255).astype(np.uint8)).resize((256, 256), Image.BILINEAR)
        tiles.append(label(tile.convert("RGB"), f"tap {nm}"))
    sheet = Image.new("RGB", (256 * 3 + 16, 256 * 2 + 26), (0, 0, 0))
    for i, t in enumerate(tiles):
        sheet.paste(t, ((i % 3) * (256 + 8), (i // 3) * (256 + 8)))
    sheet.save(os.path.join(args.out, "taps.png"))

    W, H = args.w, args.h
    cam = np.array([X * 0.5, Y * 0.18, -Z * 0.55], np.float32)
    target = np.array([X * 0.5, Y * 0.55, Z * 0.5], np.float32)
    rays, fwd = make_rays(cam, target, 52.0, W, H)
    tmin, tmax = aabb(cam, rays, np.array([0, 0, 0], np.float32), np.array([X, Y, Z], np.float32))
    print(f"[cam] hit={np.isfinite(tmax).mean()*100:.0f}%", flush=True)

    suncol = np.array([1.0, 0.93, 0.82], np.float32) * 1.7
    el = np.deg2rad(16.0)

    grid_gt = np.zeros(shape, np.float32)
    fr_dir = os.path.join(args.out, "frames_render")
    os.makedirs(fr_dir, exist_ok=True)

    errs = []
    for f in range(args.frames):
        az = 2 * np.pi * f / args.frames
        sun = np.array([np.cos(el) * np.cos(az), np.sin(el), np.cos(el) * np.sin(az)], np.float32)

        # ---- GT：真 march ----
        sg = shadow_field(dens, pos, sun, kappa)
        grid_gt[:] = 0
        grid_gt[active] = sg
        def shadow_gt(p, _g=grid_gt):
            return map_coordinates(_g, p.T, order=1, mode="nearest")
        img_gt = render(dens, shadow_gt, cam, rays, tmin, tmax, sun, suncol, kappa)

        # ---- L1：6 方向重建 ----
        s_l1 = np.clip(c0 + c[0] * sun[0] + c[1] * sun[1] + c[2] * sun[2], 0, 1)
        grid_l1 = np.zeros(shape, np.float32)
        grid_l1[active] = s_l1
        def shadow_l1(p, _g=grid_l1):
            return map_coordinates(_g, p.T, order=1, mode="nearest")
        img_l1 = render(dens, shadow_l1, cam, rays, tmin, tmax, sun, suncol, kappa)

        errs.append(float(np.abs(sg - s_l1).mean()))

        a_gt = tonemap(img_gt); a_l1 = tonemap(img_l1)
        diff = np.clip(np.abs(a_gt - a_l1) * 4.0, 0, 1)
        diffc = diff[:, None] * np.array([1.0, 0.25, 0.2], np.float32)[None, :]

        ims = [label(to_img(a_gt, W, H), f"A  GT  (az={np.rad2deg(az):5.1f})"),
               label(to_img(a_l1, W, H), "B  L1 6-tap"),
               label(to_img(diffc, W, H), "C  |A-B| x4")]
        sh = Image.new("RGB", (W * 3 + 16, H), (0, 0, 0))
        for i, im in enumerate(ims):
            sh.paste(im, (i * (W + 8), 0))
        sh.save(os.path.join(fr_dir, f"f{f:04d}.png"))
        if f % 6 == 0:
            print(f"[frame] {f}/{args.frames} err={errs[-1]:.4f}", flush=True)

    rep = {"shape": shape, "kappa": float(kappa), "frames": args.frames,
           "shadow_mae": float(np.mean(errs)), "per_frame": errs}
    json.dump(rep, open(os.path.join(args.out, "report_render.json"), "w"), indent=2)
    print(json.dumps({k: v for k, v in rep.items() if k != "per_frame"}, indent=2))


if __name__ == "__main__":
    main()
