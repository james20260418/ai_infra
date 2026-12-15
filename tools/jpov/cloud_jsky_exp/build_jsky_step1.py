#!/usr/bin/env python3
"""Step 1：由豆包云场视频制备低分辨率 jsky 采样 + 6 方向「左/右/上/下/前/后受光」有色 equirect。

流程（离线，可慢）：
  1. 从 mp4 逐帧抽取云密度（白=云，蓝底=无云），按高度镜像成 30km x 15km x 30km 对称 3D 纹理；
  2. 预计算每个体素的全局 6 轴受光透过率 -> L1 系数 (c0, c1)；
  3. 在 30km x 30km 内随机取 4 个地面位置，各沿上半球 equirect（4:1）视线积分；
     沿线按散射权重折叠出 texel 本地视坐标系 6 方向受光量 (s_up/down/left/right/front/back)
     + 视线透过率 T，存成 .jsky（2 x RGBA8 = 8 B/texel）；
  4. 每个天空按 6 个方向各出一张有色 equirect：
        bg = 天蓝色，cloud = 中性灰 * s_i，合成 = T*bg + (1-T)*cloud
     这样 T 由「蓝色还剩多少（B-R）」可反解，s_i 由云的整体亮度 s_i 可反解。
"""
import argparse
import json
import os
import struct
import subprocess

import numpy as np
from PIL import Image, ImageDraw
from scipy.ndimage import distance_transform_edt, map_coordinates, median_filter

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "../../.."))
OUTDIR = os.path.normpath(os.path.join(ROOT, "output/cloud_jsky_step1"))
VIDEO_DEFAULT = "/james_pm/danis/cloud/生图请求 - 豆包.mp4"

# 世界尺寸（km）与体素网格；水平 30km x 30km，云层底/顶由 CLI 指定，
# 体素水平 156.25m；垂直方向把 96 个体素铺满 [base_km, top_km]。
FIELD_KM = 30.0
TOP_KM_DEFAULT = 15.0
BASE_KM_DEFAULT = 0.0
VOL_SHAPE = (192, 96, 192)

# tex0: R=up G=down B=left A=right ; tex1: R=front G=back B=T A=0
CHANNEL_NAMES = ["up", "down", "left", "right", "front", "back"]
BG_RGB = np.array([80.0, 150.0, 225.0], np.float32)  # 天蓝色底


def decode_video_alpha(video, size=360):
    """逐帧解码 -> 0..1 云密度。背景按每帧 5% 低分位取蓝底，白用中性 0.92，投影解混。"""
    cmd = ["ffmpeg", "-v", "error", "-i", video, "-vf", f"scale={size}:{size}",
           "-f", "rawvideo", "-pix_fmt", "rgb24", "-"]
    raw = subprocess.check_output(cmd)
    frames = np.frombuffer(raw, np.uint8).reshape(-1, size, size, 3).astype(np.float32) / 255.0
    alphas = []
    for im in frames:
        bg = np.percentile(im.reshape(-1, 3), 5, axis=0)
        white = np.array([0.92, 0.92, 0.93], np.float32)
        v = white - bg
        a = np.clip(((im - bg) @ v) / max(float(v @ v), 1e-6), 0.0, 1.0)
        # 橙/红小标记（视频压缩/生成伪影）不当云
        a[(im[:, :, 0] - im[:, :, 2]) > 0.05] = 0.0
        a = median_filter(a, size=5)
        alphas.append(a.astype(np.float32))
    return np.stack(alphas)


def resize_frames(frames, nx, nz):
    out = []
    for fr in frames:
        im = Image.fromarray((np.clip(fr, 0, 1) * 255).astype(np.uint8)).resize((nx, nz), Image.BOX)
        out.append(np.asarray(im, np.float32) / 255.0)
    return np.stack(out)


def build_mirrored_volume(alphas, shape=VOL_SHAPE):
    """视频时间轴 = 离中平面的高度；frame0 最密在 h=0.5，最后稀疏在 h=0/1，上下镜像。"""
    nx, ny, nz = shape
    frames = np.clip((resize_frames(alphas, nx, nz) - 0.04) / 0.96, 0.0, 1.0)
    nf = len(frames)
    vol = np.empty((nx, ny, nz), np.float32)
    for y in range(ny):
        s = abs(2.0 * (y + 0.5) / ny - 1.0)  # 0=中平面, 1=顶/底
        f = s * (nf - 1)
        i0 = int(np.floor(f))
        i1 = min(i0 + 1, nf - 1)
        t = f - i0
        vol[:, y, :] = (1.0 - t) * frames[i0] + t * frames[i1]
    return vol


def axis_taus(dens):
    """每个体素朝 ±x/±y/±z 到域外的柱积分（体素单位）。顺序 +x,-x,+y,-y,+z,-z。"""
    out = []
    for axis in range(3):
        pos = np.flip(np.cumsum(np.flip(dens, axis), axis), axis) - dens
        neg = np.cumsum(dens, axis) - dens
        out.extend([pos, neg])
    return out


def bake_visibility(vol, kappa_voxel):
    """全局 6 轴透过率 -> L1 系数场。返回 fields [5, nx, ny, nz] = (rho, c0, c1x, c1y, c1z)。"""
    taus = axis_taus(vol)
    s6 = [np.exp(-kappa_voxel * t) for t in taus]
    c0 = sum(s6) / 6.0
    c1 = np.stack([
        0.5 * (s6[0] - s6[1]),
        0.5 * (s6[2] - s6[3]),
        0.5 * (s6[4] - s6[5]),
    ])
    return np.stack([vol, c0, c1[0], c1[1], c1[2]]).astype(np.float32)


def equirect_basis(width, height):
    """上半球 4:1 equirect。row0=天顶。返回 (dirs, local_dirs) 形状 (N,3) / (6,N,3)。"""
    u = (np.arange(width, dtype=np.float32) + 0.5) / width
    v = (np.arange(height, dtype=np.float32) + 0.5) / height
    phi = (u - 0.5) * 2.0 * np.pi
    theta = v * 0.5 * np.pi
    ph = phi[None, :]
    th = theta[:, None]
    d = np.stack([
        np.sin(th) * np.cos(ph),
        np.repeat(np.cos(th), width, axis=1),
        np.sin(th) * np.sin(ph),
    ], axis=-1).reshape(-1, 3).astype(np.float32)

    up_world = np.array([0.0, 1.0, 0.0], np.float32)
    right = np.cross(d, up_world)
    norm = np.linalg.norm(right, axis=1, keepdims=True)
    # 天顶奇点：任取一个方向（+X）
    deg = norm[:, 0] < 1e-6
    right[deg] = np.array([1.0, 0.0, 0.0], np.float32)
    right /= np.linalg.norm(right, axis=1, keepdims=True)
    up = np.cross(right, d)
    up /= np.linalg.norm(up, axis=1, keepdims=True)

    # 与 CHANNEL_NAMES 对齐：up, down, left, right, front, back
    local = np.stack([up, -up, -right, right, d, -d], axis=0).astype(np.float32)
    return d, local


def mirror_to_tile(coord, field_km):
    """三角波镜像到 [0, field_km]，保证水平无缝衔接。"""
    u = coord / field_km
    t = np.mod(u, 2.0)
    t = np.where(t > 1.0, 2.0 - t, t)
    return t * field_km


def sample_fields(fields, pos_km, shape, field_km, base_km, top_km):
    """pos_km: (3,N) -> fields (5,N)，水平镜像 tiling，垂直 clamp。"""
    nx, ny, nz = shape
    x = mirror_to_tile(pos_km[0], field_km) / field_km * (nx - 1)
    y = np.clip((pos_km[1] - base_km) / (top_km - base_km), 0.0, 1.0) * (ny - 1)
    z = mirror_to_tile(pos_km[2], field_km) / field_km * (nz - 1)
    coords = np.stack([x, y, z], axis=0)
    return np.stack([map_coordinates(f, coords, order=1, mode="nearest") for f in fields])


def bake_sky(fields, kappa_voxel, cam_xz, width, height, shape=VOL_SHAPE,
             field_km=FIELD_KM, base_km=BASE_KM_DEFAULT, top_km=TOP_KM_DEFAULT,
             half_extent_km=45.0, dt_km=0.15):
    d, local = equirect_basis(width, height)
    n_pix = d.shape[0]
    voxel_km = field_km / shape[0]
    kappa_km = kappa_voxel / voxel_km
    cam_y = 0.0
    origin = np.array([cam_xz[0], cam_y, cam_xz[1]], np.float32)

    # 光线与扩展盒 [cam±R] x [base,top] x [cam±R] 求交（相机在盒底下方/边界）。
    # base=0 时退化为原来的 [0,top]；base>0 时向上看的视线先空走到云底才开始积分。
    with np.errstate(divide="ignore", invalid="ignore"):
        inv = np.where(np.abs(d) < 1e-8, np.inf, 1.0 / d)
        tx = np.where(d[:, 0] > 1e-8, half_extent_km * inv[:, 0],
                      np.where(d[:, 0] < -1e-8, (-half_extent_km) * inv[:, 0], np.inf))
        tz = np.where(d[:, 2] > 1e-8, half_extent_km * inv[:, 2],
                      np.where(d[:, 2] < -1e-8, (-half_extent_km) * inv[:, 2], np.inf))
        ty_lo = (base_km - origin[1]) * inv[:, 1]
        ty_hi = (top_km - origin[1]) * inv[:, 1]
        ty_min = np.minimum(ty_lo, ty_hi)
        ty_max = np.maximum(ty_lo, ty_hi)
        ty_min = np.where(np.abs(d[:, 1]) < 1e-8,
                          0.0 if base_km <= 0.0 <= top_km else np.inf, ty_min)
        ty_max = np.where(np.abs(d[:, 1]) < 1e-8,
                          np.inf if base_km <= 0.0 <= top_km else -np.inf, ty_max)
    tmax = np.minimum(np.minimum(tx, tz), ty_max)
    tmax = np.where(np.isfinite(tmax) & (tmax > 0), tmax, 0.0)
    tmin = np.maximum(ty_min, 0.0)

    T_acc = np.ones(n_pix, np.float32)
    tau_acc = np.zeros(n_pix, np.float32)
    den = np.zeros(n_pix, np.float32)
    num = np.zeros((6, n_pix), np.float32)

    valid = tmax > (tmin + 1e-4)
    max_steps = int(np.ceil(float((tmax - tmin).max()) / dt_km)) if n_pix else 0
    active = np.where(valid)[0]
    for step in range(max_steps):
        t_mid = tmin[active] + (step + 0.5) * dt_km
        keep = t_mid < tmax[active]
        alive = active[keep]
        if alive.size == 0:
            break
        t_mid = t_mid[keep]
        pos = origin[:, None] + d[alive].T * t_mid  # (3, n_alive)
        vals = sample_fields(fields, pos, shape, field_km, base_km, top_km)  # (5, n_alive)
        rho = np.clip(vals[0], 0.0, 1.0)
        c0, c1x, c1y, c1z = vals[1], vals[2], vals[3], vals[4]

        sigma = kappa_km * rho
        tau_step = sigma * dt_km
        atten = np.exp(-tau_step)
        tprev = T_acc[alive]
        a = 1.0 - atten
        w = tprev * a
        T_acc[alive] = tprev * atten
        tau_acc[alive] += tau_step
        den[alive] += w

        ld = local[:, alive, :]  # (6, n_alive, 3)
        s_loc = c0[None, :] + (c1x[None, :] * ld[:, :, 0]
                               + c1y[None, :] * ld[:, :, 1]
                               + c1z[None, :] * ld[:, :, 2])
        s_loc = np.clip(s_loc, 0.0, 1.0)
        num[:, alive] += w[None, :] * s_loc

    s6 = np.ones((6, n_pix), np.float32)
    ok = den > 1e-6
    s6[:, ok] = num[:, ok] / den[None, ok]
    T = np.exp(-tau_acc)
    s6 = s6.reshape(6, height, width)
    T = T.reshape(height, width)

    # 边缘扩张：把云内 tap 向外扩 4 px，T 保持 1（格式文档 §6）
    cloud = T < 0.999
    if cloud.any() and (~cloud).any():
        dist, (iy, ix) = distance_transform_edt(~cloud, return_indices=True)
        near = (~cloud) & (dist <= 4.0)
        for k in range(6):
            s6[k][near] = s6[k][iy[near], ix[near]]
    return s6, T


def quantize_jsky(s6, T):
    arr = np.empty((8, T.shape[0], T.shape[1]), np.uint8)
    for k in range(6):
        arr[k] = np.rint(np.clip(s6[k], 0.0, 1.0) * 255.0).astype(np.uint8)
    arr[6] = np.rint(np.clip(T, 0.0, 1.0) * 255.0).astype(np.uint8)
    arr[7] = 0
    return arr


def write_jsky(path, quant):
    _, height, width = quant.shape
    header = struct.pack("<4sHHIIII", b"JSKY", 1, 32, width, height, 8, 0) + b"\0" * 8
    # 每 texel 8 字节：up,down,left,right,front,back,T,spare；行主序(row0=顶)
    data = quant.transpose(1, 2, 0).reshape(height, width, 8)
    with open(path, "wb") as f:
        f.write(header)
        f.write(data.tobytes())


def write_colored(path, s_val, T, bg=BG_RGB):
    """blue bottom + neutral cloud brightness s；蓝底剩多少=B-R 反解 T，亮度反解 s。"""
    s = np.clip(s_val, 0.0, 1.0)
    t = np.clip(T, 0.0, 1.0)[..., None]
    cloud = s[..., None] * 255.0
    img = t * bg[None, None, :] + (1.0 - t) * cloud
    img = np.clip(np.rint(img), 0, 255).astype(np.uint8)
    Image.fromarray(img, "RGB").save(path)


def label_panel(im, text):
    out = Image.new("RGB", (im.width, im.height + 18), (0, 0, 0))
    out.paste(im, (0, 18))
    ImageDraw.Draw(out).text((4, 3), text, fill=(255, 255, 255))
    return out


def contact_sheet(skys_dir, sky_idx, full_width, full_height):
    panels = []
    for name in CHANNEL_NAMES:
        p = os.path.join(skys_dir, f"sky_{sky_idx:02d}_{name}.png")
        im = Image.open(p).convert("RGB")
        panels.append(label_panel(im, f"sky {sky_idx:02d}  light dir = {name} (local)"))
    pw, ph = panels[0].width, panels[0].height
    sheet = Image.new("RGB", (pw * 2 + 8, ph * 3 + 16), (0, 0, 0))
    for k, im in enumerate(panels):
        sheet.paste(im, ((k % 2) * (pw + 8), (k // 2) * (ph + 8)))
    return sheet


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--video", default=VIDEO_DEFAULT)
    ap.add_argument("--out", default=OUTDIR)
    ap.add_argument("--width", type=int, default=512)
    ap.add_argument("--height", type=int, default=128)
    ap.add_argument("--kappa", type=float, default=0.04, help="每体素密度单位的光学厚度系数")
    ap.add_argument("--seed", type=int, default=20261214)
    ap.add_argument("--skies", type=int, default=4)
    ap.add_argument("--base-km", type=float, default=BASE_KM_DEFAULT, help="云底高度（km），相机在 0")
    ap.add_argument("--top-km", type=float, default=TOP_KM_DEFAULT, help="云顶高度（km）")
    args = ap.parse_args()
    if not (args.top_km > args.base_km >= 0.0):
        raise SystemExit(f"invalid cloud altitude range: base={args.base_km} top={args.top_km}")

    os.makedirs(args.out, exist_ok=True)
    print("[1/5] decode video alpha ...", flush=True)
    alphas = decode_video_alpha(args.video)
    print(f"      frames={len(alphas)}", flush=True)
    print("[2/5] build mirrored 3D density ...", flush=True)
    vol = build_mirrored_volume(alphas)
    print(f"      shape={vol.shape} mean={vol.mean():.3f} frac>0.05={(vol > 0.05).mean():.3f}", flush=True)
    print("[3/5] bake global 6-axis visibility -> L1 fields ...", flush=True)
    fields = bake_visibility(vol, args.kappa)
    np.savez_compressed(os.path.join(args.out, "volume_density.npz"), vol=vol)

    rng = np.random.default_rng(args.seed)
    positions = rng.uniform(0.0, FIELD_KM, size=(args.skies, 2))
    meta = {
        "video": os.path.abspath(args.video),
        "field_km": FIELD_KM,
        "base_km": args.base_km,
        "top_km": args.top_km,
        "volume_shape": list(VOL_SHAPE),
        "kappa_voxel": args.kappa,
        "voxel_km": FIELD_KM / VOL_SHAPE[0],
        "vertical_mapping": "frame0 dense at midplane h=0.5; last frame sparse at h=0/1; mirrored",
        "equirect": "upper hemisphere 4:1; row0=zenith; theta=v*pi/2; phi=(u-0.5)*2*pi",
        "channel_order": CHANNEL_NAMES + ["T", "spare"],
        "bg_rgb": BG_RGB.tolist(),
        "seed": args.seed,
        "skies": [],
    }

    for i, pos in enumerate(positions):
        print(f"[4/5] sky {i:02d} pos=({pos[0]:.2f}, {pos[1]:.2f}) km ...", flush=True)
        s6, T = bake_sky(fields, args.kappa, pos, args.width, args.height,
                         base_km=args.base_km, top_km=args.top_km)
        quant = quantize_jsky(s6, T)
        write_jsky(os.path.join(args.out, f"sky_{i:02d}.jsky"), quant)
        for k, name in enumerate(CHANNEL_NAMES):
            write_colored(os.path.join(args.out, f"sky_{i:02d}_{name}.png"), s6[k], T)
        # debug: T 灰度图 & 2x4 有色总览
        Image.fromarray(np.rint(np.clip(T, 0, 1) * 255).astype(np.uint8), "L").save(
            os.path.join(args.out, f"sky_{i:02d}_T.png"))
        contact_sheet(args.out, i, args.width, args.height).save(
            os.path.join(args.out, f"sky_{i:02d}_sheet.png"))
        cloud = T < 0.999
        stats = {
            "index": i,
            "pos_km": [float(pos[0]), float(pos[1])],
            "T_p": {"p05": float(np.percentile(T, 5)), "p50": float(np.percentile(T, 50)),
                    "p95": float(np.percentile(T, 95))},
            "cloud_fraction": float(cloud.mean()),
            "s_means_cloud": {name: float(s6[k][cloud].mean()) for k, name in enumerate(CHANNEL_NAMES)},
        }
        meta["skies"].append(stats)
        print("      " + json.dumps(stats, ensure_ascii=False), flush=True)

    with open(os.path.join(args.out, "metadata.json"), "w") as f:
        json.dump(meta, f, ensure_ascii=False, indent=2)
    print("[5/5] done:", args.out, flush=True)


if __name__ == "__main__":
    main()
