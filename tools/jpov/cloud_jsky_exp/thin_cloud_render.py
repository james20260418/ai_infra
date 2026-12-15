#!/usr/bin/env python3
"""薄片云 equirect T + JPOV 当前解析天光链路 → 球壳薄片云渲染（正午/夕阳/夜间）。"""
import argparse, os, sys, subprocess, shutil
import numpy as np
from PIL import Image
from scipy.ndimage import map_coordinates

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import jpov_sky_py as JS

ROOT = os.path.normpath(os.path.join(HERE, "../../.."))
OUT = os.path.join(ROOT, "output/thin_cloud_exp")
T_NPZ = os.path.join(OUT, "t00_layers.npz")

PRESETS = {
    "noon":   dict(sun_el=55.0, sun_az=20.0, moon_el=None, moon_az=None),
    "sunset": dict(sun_el=4.0,  sun_az=20.0, moon_el=None, moon_az=None),
    "night":  dict(sun_el=-30.0, sun_az=20.0, moon_el=30.0, moon_az=200.0),
}

# cloud thin-shell model constants
HG_G = 0.70
K_PHASE = 0.30
K_MS = 0.11
AMB_SCALE = 0.38
CLOUD_ALBEDO = 0.92
SUN_INT=2.2


def make_sun_moon(preset):
    p = PRESETS[preset]
    e = np.deg2rad(p["sun_el"]); az = np.deg2rad(p["sun_az"])
    sun = np.array([np.cos(e)*np.cos(az), np.sin(e), np.cos(e)*np.sin(az)], np.float32)
    if p["moon_el"] is None:
        moon = np.array([0.0, -1.0, 0.0], np.float32)
    else:
        me = np.deg2rad(p["moon_el"]); maz = np.deg2rad(p["moon_az"])
        moon = np.array([np.cos(me)*np.cos(maz), np.sin(me), np.cos(me)*np.sin(maz)], np.float32)
    return JS.norm(sun), JS.norm(moon)


def sky_params(preset):
    sun, moon = make_sun_moon(preset)
    turb = 2.0
    sun_col, sun_int = JS.sun_directional(sun, turb)
    moon_col, moon_int = JS.moon_directional(moon, sun, turb)
    return dict(sun=sun, moon=moon, turb=turb, sun_col=sun_col, sun_int=sun_int,
                moon_col=moon_col, moon_int=moon_int)


def ambient_from_sky(params):
    W, H = 256, 128
    u = (np.arange(W, dtype=np.float32)+0.5)/W
    v = (np.arange(H, dtype=np.float32)+0.5)/H
    ph = (u-0.5)*2*np.pi
    th = v*np.pi
    d = np.stack([np.sin(th)[:,None]*np.cos(ph)[None,:],
                  np.cos(th)[:,None]*np.ones((1,W),np.float32),
                  np.sin(th)[:,None]*np.sin(ph)[None,:]], axis=-1).astype(np.float32)
    sky, dl = JS.sky_no_discs(d, params["sun"], params["moon"], params["turb"])
    up = d[...,1] > 0.02
    w = np.maximum(d[...,1], 0.0)[up]
    return (sky[up] * w[:,None]).sum(axis=0) / max(w.sum(), 1e-6)


# cache sky base equirect (no discs) for a preset
_CACHE = {}
def get_sky_base(params):
    key = (tuple(np.round(params["sun"],4)), tuple(np.round(params["moon"],4)), params["turb"])
    if key in _CACHE:
        return _CACHE[key]
    W, H = 2048, 1024
    u = (np.arange(W, dtype=np.float32)+0.5)/W
    v = (np.arange(H, dtype=np.float32)+0.5)/H
    ph = (u-0.5)*2*np.pi
    th = v*np.pi
    cph, sph = np.cos(ph)[None,:], np.sin(ph)[None,:]
    sth, cth = np.sin(th)[:,None], np.cos(th)[:,None]
    d = np.stack([np.broadcast_to(sth*cph,(H,W)), np.broadcast_to(cth,(H,W)), np.broadcast_to(sth*sph,(H,W))], axis=-1).astype(np.float32)
    sky, _ = JS.sky_no_discs(d, params["sun"], params["moon"], params["turb"])
    _CACHE[key] = sky
    return sky


def fix_seam_periodic(tex, n=48):
    """把左右接缝附近 2n 列做对称交叉混合（AI equirect 接缝不连续），避免环视时出现竖线。"""
    out = tex.copy()
    W = tex.shape[1]
    for d in range(1, n + 1):
        x = W - d
        y = d - 1
        w = 0.5 * (1.0 - (d - 1) / n)
        a = tex[:, x]
        b = tex[:, y]
        out[:, x] = (1.0 - w) * a + w * b
        out[:, y] = (1.0 - w) * b + w * a
    return out


def sample_eq(tex, u, v):
    H, W = tex.shape[:2]
    x = u * W - 0.5
    y = np.clip(v, 0.0, 1.0) * (H - 1)
    # scipy map_coordinates supports 3D coordinates; per-channel
    xs = np.stack([y, x], axis=0)
    if tex.ndim == 2:
        return map_coordinates(tex, xs, order=1, mode="nearest")
    out = [map_coordinates(tex[...,c], xs, order=1, mode="nearest") for c in range(tex.shape[2])]
    return np.stack(out, axis=-1)


def dirs_persp(W, H, az_deg, pitch_deg, fov_x_deg):
    fx = 0.5 * W / np.tan(np.deg2rad(fov_x_deg)*0.5)
    xs = (np.arange(W, dtype=np.float32)+0.5-W*0.5)/fx
    ys = (H*0.5-(np.arange(H, dtype=np.float32)+0.5))/fx
    X, Y = np.meshgrid(xs, ys)
    az = np.deg2rad(az_deg); pitch = np.deg2rad(pitch_deg)
    fwd = np.array([np.cos(pitch)*np.cos(az), np.sin(pitch), np.cos(pitch)*np.sin(az)], np.float32)
    right = np.array([-np.sin(az), 0.0, np.cos(az)], np.float32)
    up = np.cross(right, fwd).astype(np.float32)
    d = fwd[None,None,:] + X[...,None]*right[None,None,:] + Y[...,None]*up[None,None,:]
    return JS.norm(d.astype(np.float32))


def aces_tonemap(color):
    lum = color @ np.array([0.2126,0.7152,0.0722], np.float32)
    a,b,c,d,e = 2.51,0.03,2.43,0.59,0.14
    tone = np.clip((lum*(a*lum+b))/(lum*(c*lum+d)+e),0,1)
    return color * (tone/np.maximum(lum,1e-5))[...,None]


def srgb_encode(x):
    x = np.clip(x,0,1)
    return np.where(x <= 0.0031308, 12.92*x, 1.055*np.power(x,1/2.4)-0.055)


def render_frame(T, preset, az_deg, W, H, pitch=24.0, fovx=100.0, cloud=True, sky_only=False, cloud_gain=1.0):
    params = sky_params(preset)
    sky_base = get_sky_base(params)
    amb = ambient_from_sky(params)
    d = dirs_persp(W, H, az_deg, pitch, fovx)
    # sample sky base (2:1 full sphere)
    u = (np.arctan2(d[...,2], d[...,0])/(2*np.pi) + 0.5) % 1.0
    el = np.arcsin(np.clip(d[...,1], -1.0, 1.0))
    v_sky = np.clip(0.5 - el/np.pi, 0.0, 1.0)
    sky = sample_eq(sky_base, u, v_sky)
    # add discs/glow analytically (JPOV shader)
    sky = JS.add_discs(d, sky, params["sun"], params["moon"], params["turb"])
    if sky_only:
        img = sky
    else:
        # cloud T sampled as upper hemisphere equirect (row0 zenith, last row horizon)
        v_t = np.clip(1.0 - el/(0.5*np.pi), 0.0, 1.0)
        Tf = sample_eq(T, u, v_t).astype(np.float32)
        Tf = np.where(d[...,1] < 0.0, 1.0, Tf)
        Tf = np.clip(Tf, 0.0, 1.0)
        alpha = 1.0 - Tf
        tau = np.clip(-np.log(np.maximum(Tf, 1e-4)), 0.0, 6.0)
        mu_sun = np.sum(d * params["sun"], axis=-1)
        mu_moon = np.sum(d * params["moon"], axis=-1)
        # 自遮挡已舍弃：不做邻域云 texel 的太阳遮挡/斜程消光；
        # (1-T) 就是该 texel 自身的吸收/散射权重，太阳色/强度来自 JPOV SkyCommand。
        phase_sun = JS.hg_phase(mu_sun, HG_G)
        phase_moon = JS.hg_phase(mu_moon, HG_G)
        direct_sun = params["sun_col"][None,None,:] * params["sun_int"] * (K_PHASE*phase_sun[...,None] + K_MS)
        direct_moon = params["moon_col"][None,None,:] * params["moon_int"] * (K_PHASE*phase_moon[...,None] + K_MS)
        ambient = amb[None,None,:] * AMB_SCALE
        L_cloud = alpha[...,None] * CLOUD_ALBEDO * cloud_gain * (direct_sun + direct_moon + ambient)
        img = Tf[...,None] * sky + L_cloud
    # exposure / tonemap (JPOV: ACES luminance-only + sRGB)
    exposed = img * 1.0
    ldr = aces_tonemap(exposed)
    out = srgb_encode(np.clip(ldr,0,1))
    return np.clip(out*255,0,255).astype(np.uint8)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--preset", choices=list(PRESETS), default="noon")
    ap.add_argument("--preview", action="store_true")
    ap.add_argument("--az", type=float, default=20.0)
    ap.add_argument("--out", default=OUT)
    ap.add_argument("--frames", type=int, default=360)
    ap.add_argument("--fps", type=int, default=30)
    ap.add_argument("--width", type=int, default=1280)
    ap.add_argument("--height", type=int, default=720)
    ap.add_argument("--t-npz", default=T_NPZ)
    ap.add_argument("--out-name", default="thin_cloud")
    ap.add_argument("--cloud-gain", type=float, default=1.0)
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    T = fix_seam_periodic(np.load(args.t_npz)["T"].astype(np.float32))
    if args.preview:
        img = render_frame(T, args.preset, args.az, args.width, args.height, cloud_gain=args.cloud_gain)
        p = os.path.join(args.out, f"{args.out_name}_{args.preset}_az{int(args.az)}.png")
        Image.fromarray(img).save(p)
        print("saved", p)
        return
    tmp = os.path.join(args.out, f"_frames_{args.out_name}_{args.preset}")
    os.makedirs(tmp, exist_ok=True)
    for i in range(args.frames):
        az = i * 360.0 / args.frames
        img = render_frame(T, args.preset, az, args.width, args.height, cloud_gain=args.cloud_gain)
        Image.fromarray(img).save(os.path.join(tmp, f"f{i:04d}.png"))
        if i % 30 == 0:
            print(args.preset, "frame", i, flush=True)
    mp4 = os.path.join(args.out, f"{args.out_name}_{args.preset}_orbit.mp4")
    subprocess.check_call(["ffmpeg","-y","-v","error","-framerate",str(args.fps),
                           "-i",os.path.join(tmp,"f%04d.png"),"-c:v","libx264",
                           "-pix_fmt","yuv420p","-crf","18","-movflags","+faststart",mp4])
    shutil.rmtree(tmp)
    print("done", mp4, flush=True)


if __name__ == "__main__":
    main()
