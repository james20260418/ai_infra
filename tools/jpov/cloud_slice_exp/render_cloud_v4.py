#!/usr/bin/env python3
"""v4 离线渲染：4×2D 周期资源（cover / type / 3D-noise atlas / high）→
Nubis/HZD 2.5D 垂直剖面密度 + Perlin-Worley 侵蚀 + 散射光照。

支持场景预设：
  day          晴天（默认）
  sunset       夕阳（太阳低仰角，天体在画面内）
  sunset_block 夕阳 + 云遮日（太阳正好被云挡住）
  night        夜晚（月亮 + 星空）

用法：
  cd /james_pm/ai_infra_1
  python3 tools/jpov/cloud_slice_exp/render_cloud_v4.py --preset day \
      --out output/cloud_slice_exp/renders_v4
"""
import argparse
import math
import os
import time

import numpy as np
from PIL import Image

import render_cloud_slices as base

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "../../.."))
OUT = os.path.join(ROOT, "output/cloud_slice_exp")
TEX = os.path.join(OUT, "textures_v4")
DEFAULT_OUT = os.path.join(OUT, "renders_v4")
CACHE_DIR = os.path.join(OUT, "v4_cache")

N = base.N
PERIOD_M = base.PERIOD_M
MAIN_BASE_M = base.MAIN_BASE_M
MAIN_TOP_M = base.MAIN_TOP_M
MAX_DIST_M = base.MAX_DIST_M

# --- 网格 ---
NX = 768
NY = 128
NZ = 768
Y_MIN = 2800.0
Y_MAX = 5200.0

# --- 密度参数 ---
NOISE_SCALE_1 = 12000.0
NOISE_SCALE_2 = 3000.0
COVER_TH = 0.06
DENSITY_SHARP = 3.0
DETAIL_ERODE = 0.40
WIND_X = base.WIND_MAIN[0]
WIND_Z = base.WIND_MAIN[1]

SIGMA_EXT = 0.018
MARCH_DETAIL_AMP_1 = 2.8
MARCH_DETAIL_AMP_2 = 1.2
MARCH_DETAIL_AMP_3 = 1.4

# 云体三维形状（2026-12-18 修远云「切糕」）：
# 原版云顶高度只由 type 决定、且顶/底过渡只有 ~0.1 层厚，云被「2D cover 轮廓竖直挤出」
# → 远距离侧视是一块块平顶竖壁的板。这里用 3D billow 噪声让云顶起伏、云核隆起、
# 云底微起伏，并对 cover 做随高度变化的三维域扭曲，消除竖直侧壁。
TOP_NOISE_AMP = 0.8
TOP_NOISE_SCALE_A = 12000.0   # 云顶噪声主尺度（12km 周期，主波长 ~2km）；用 3.2km 会周期性重复成竖纹
TOP_NOISE_SCALE_B = 6000.0
TOP_BASE_TAPER = 0.65
TOP_RAMP = 0.22
BASE_NOISE_AMP = 0.30
CLOUD_WARP_M = 1000.0
CLOUD_WARP_SCALE_M = 9000.0
CLOUD_WARP_DETAIL_M = 400.0    # 域扭曲细分量（HF Worley，12km 周期 → 边缘 200-400m 起伏）
CLOUD_WARP_DETAIL_SCALE_M = 12000.0
SHAPE_DETAIL_AMP = 0.15         # 3D 细碎形状（3D 而不是 2D 高度场：不会形成竖直柱/竖纹）
SHAPE_DETAIL_SCALE_M = 6000.0
DENSITY_DETAIL_AMP = 0.15       # 3D 密度细调制（提供云内部明暗细节）

# 远景云雾（无限远云海）：填满地平线，消除 48km 周期/60km cutoff 造成的云海硬边
FAR_SEA_START_M = 45000.0
FAR_SEA_MAX_DIST_M = 1200000.0
FAR_SEA_STEPS = 24
FAR_SEA_COVER = 0.55
FAR_SEA_SIGMA = 0.32
FAR_SEA_SUN_SCALE = 0.55
FAR_SEA_FILL = 0.60


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def unit(v):
    v = np.array(v, np.float32)
    return v / np.linalg.norm(v)


# ---------------------------------------------------------------- 场景预设

SCENES = {
    "day": dict(
        sun_dir=unit([-0.77, 0.574, -0.278]),
        sun_color=np.array([1.10, 1.04, 0.94], np.float32),
        sky_zenith=np.array([0.17, 0.36, 0.74], np.float32),
        sky_horizon=np.array([0.72, 0.80, 0.90], np.float32),
        amb_top=np.array([0.42, 0.56, 0.82], np.float32),
        amb_hor=np.array([0.72, 0.78, 0.86], np.float32),
        amb_gain=0.45, bounce_color=np.array([0.55, 0.50, 0.42], np.float32),
        bounce_gain=0.16,
        exposure=1.15,
        sun_radius=math.radians(0.53), sun_disk_color=np.array([4.0, 3.7, 3.2], np.float32),
        glow_hi=(0.16, 8.0), glow_lo=(0.06, 2.0),
        haze_scale=90000.0,
        ground_near=np.array([0.33, 0.36, 0.39], np.float32),
        stars=False,
    ),
    "sunset": dict(
        # 太阳方位 az=20°, 仰角 4.0°（τ≈0.3，日盘可见、被薄云轻掠）
        sun_dir=unit([math.sin(math.radians(20)) * math.cos(math.radians(2.6)),
                      math.sin(math.radians(2.6)),
                      math.cos(math.radians(20)) * math.cos(math.radians(2.6))]),
        sun_color=np.array([1.55, 0.70, 0.28], np.float32),
        sky_zenith=np.array([0.09, 0.14, 0.36], np.float32),
        sky_horizon=np.array([0.95, 0.48, 0.20], np.float32),
        amb_top=np.array([0.16, 0.20, 0.34], np.float32),
        amb_hor=np.array([0.50, 0.30, 0.18], np.float32),
        amb_gain=0.66, bounce_color=np.array([0.45, 0.28, 0.16], np.float32),
        bounce_gain=0.14,
        exposure=1.05,
        sun_radius=math.radians(0.53), sun_disk_color=np.array([4.5, 2.0, 0.65], np.float32),
        glow_hi=(0.55, 64.0), glow_lo=(0.35, 4.0),
        haze_scale=80000.0,
        ground_near=np.array([0.20, 0.16, 0.14], np.float32),
        stars=False,
    ),
    "sunset_block": dict(
        # 同夕阳调色，太阳仰角 4.6°（τ≈5.4，日盘被云完全遮住）
        sun_dir=unit([math.sin(math.radians(20)) * math.cos(math.radians(6.0)),
                      math.sin(math.radians(6.0)),
                      math.cos(math.radians(20)) * math.cos(math.radians(6.0))]),
        sun_color=np.array([1.55, 0.70, 0.28], np.float32),
        sky_zenith=np.array([0.09, 0.14, 0.36], np.float32),
        sky_horizon=np.array([0.95, 0.48, 0.20], np.float32),
        amb_top=np.array([0.16, 0.20, 0.34], np.float32),
        amb_hor=np.array([0.50, 0.30, 0.18], np.float32),
        amb_gain=0.66, bounce_color=np.array([0.45, 0.28, 0.16], np.float32),
        bounce_gain=0.14,
        exposure=1.05,
        sun_radius=math.radians(0.53), sun_disk_color=np.array([4.5, 2.0, 0.65], np.float32),
        glow_hi=(0.55, 64.0), glow_lo=(0.35, 4.0),
        haze_scale=80000.0,
        ground_near=np.array([0.20, 0.16, 0.14], np.float32),
        stars=False,
    ),
    "night": dict(
        # 月亮：az=20°, el=22°（τ≈0，正好在天上云隙中）
        sun_dir=unit([math.sin(math.radians(20)) * math.cos(math.radians(22)),
                      math.sin(math.radians(22)),
                      math.cos(math.radians(20)) * math.cos(math.radians(22))]),
        sun_color=np.array([0.34, 0.42, 0.62], np.float32),
        sky_zenith=np.array([0.010, 0.016, 0.034], np.float32),
        sky_horizon=np.array([0.040, 0.055, 0.085], np.float32),
        amb_top=np.array([0.020, 0.026, 0.045], np.float32),
        amb_hor=np.array([0.045, 0.055, 0.080], np.float32),
        amb_gain=0.75, bounce_color=np.array([0.10, 0.12, 0.16], np.float32),
        bounce_gain=0.08,
        exposure=2.6,
        sun_radius=math.radians(0.62), sun_disk_color=np.array([2.2, 2.4, 2.8], np.float32),
        glow_hi=(0.30, 220.0), glow_lo=(0.06, 6.0),
        haze_scale=90000.0,
        ground_near=np.array([0.012, 0.015, 0.020], np.float32),
        stars=True,
    ),
}


def set_scene_dict(sc):
    """直接设置模块级全局场景字典（动画帧/插值用）。"""
    global SCENE, SUN_DIR, SUN_COLOR, SKY_ZENITH, SKY_HORIZON
    global SKY_AMB_TOP, SKY_AMB_HOR, EXPOSURE, GROUND_NEAR
    SCENE = sc
    SUN_DIR = sc["sun_dir"]
    SUN_COLOR = sc["sun_color"]
    SKY_ZENITH = sc["sky_zenith"]
    SKY_HORIZON = sc["sky_horizon"]
    SKY_AMB_TOP = sc["amb_top"]
    SKY_AMB_HOR = sc["amb_hor"]
    EXPOSURE = sc["exposure"]
    GROUND_NEAR = sc["ground_near"]


def apply_scene(name):
    """按 preset 名设置模块级全局（旧的 render_view 签名兼容）。"""
    if name not in SCENES:
        raise SystemExit("unknown preset %s; choose %s" % (name, list(SCENES)))
    set_scene_dict(SCENES[name])


# 缺省场景（模块 import 后可用）
SCENE = SCENES["day"]
SUN_DIR = SCENE["sun_dir"]
SUN_COLOR = SCENE["sun_color"]
SKY_ZENITH = SCENE["sky_zenith"]
SKY_HORIZON = SCENE["sky_horizon"]
SKY_AMB_TOP = SCENE["amb_top"]
SKY_AMB_HOR = SCENE["amb_hor"]
EXPOSURE = SCENE["exposure"]
GROUND_NEAR = SCENE["ground_near"]


def load_gray(path):
    a = np.asarray(Image.open(path).convert("L"), np.float32) / 255.0
    assert a.shape == (N, N), (path, a.shape)
    return a


def bilinear_wrap(tex, u, v):
    xs = u * N - 0.5
    ys = v * N - 0.5
    x0 = np.floor(xs).astype(np.int64)
    y0 = np.floor(ys).astype(np.int64)
    fx = (xs - x0).astype(np.float32)
    fy = (ys - y0).astype(np.float32)
    x1 = (x0 + 1) % N
    y1 = (y0 + 1) % N
    x0 %= N
    y0 %= N
    a = tex[y0, x0] * (1.0 - fx) + tex[y0, x1] * fx
    b = tex[y1, x0] * (1.0 - fx) + tex[y1, x1] * fx
    return a * (1.0 - fy) + b * fy


def bilinear_tex(tex, u, v):
    """任意尺寸、双轴周期、行=v 列=u。"""
    h, w = tex.shape[:2]
    xs = u * w - 0.5
    ys = v * h - 0.5
    x0 = np.floor(xs).astype(np.int64)
    y0 = np.floor(ys).astype(np.int64)
    fx = (xs - x0).astype(np.float32)
    fy = (ys - y0).astype(np.float32)
    x1 = (x0 + 1) % w
    y1 = (y0 + 1) % h
    x0 %= w
    y0 %= h
    a = tex[y0, x0] * (1.0 - fx) + tex[y0, x1] * fx
    b = tex[y1, x0] * (1.0 - fx) + tex[y1, x1] * fx
    return a * (1.0 - fy) + b * fy


# ---------------------------------------------------------------- 星空

_STAR_CACHE = {}


def get_stars():
    if "tex" in _STAR_CACHE:
        return _STAR_CACHE["tex"]
    rng = np.random.default_rng(20261217)
    SH, SW = 1024, 2048
    tex = np.zeros((SH, SW), np.float32)
    n = 2200
    u = rng.random(n) * SW
    # 均匀球面：z=sin(lat) 均匀
    z = rng.random(n) * 2 - 1
    lat = np.arcsin(z)  # [-pi/2, pi/2]
    v = (lat / math.pi + 0.5) * SH
    # 亮度分布：多数暗星，少数亮星
    mag = rng.exponential(0.22, n) + 0.02
    mag = np.clip(mag, 0.02, 0.8) ** 1.8
    x0 = u.astype(np.int64) % SW
    y0 = v.astype(np.int64) % SH
    np.add.at(tex, (y0, x0), mag)
    _STAR_CACHE["tex"] = tex
    return tex


def star_field(dx, dy, dz):
    tex = get_stars()
    u = (np.arctan2(dz, dx) / (2.0 * math.pi) + 0.5)
    v = (np.arcsin(np.clip(dy, -1.0, 1.0)) / math.pi + 0.5)
    s = bilinear_tex(tex, u % 1.0, v % 1.0)
    # 地平线以上才亮
    return s * np.clip(dy * 6.0, 0.0, 1.0)


# ---------------------------------------------------------------- 纹理加载

def load_textures():
    cover = load_gray(os.path.join(TEX, "tex_cover.png"))
    typ = load_gray(os.path.join(TEX, "tex_type.png"))
    high = load_gray(os.path.join(TEX, "tex_high.png"))
    vol = np.load(os.path.join(TEX, "noise_vol.npy")).astype(np.float32)
    return cover, typ, high, vol


# ---------------------------------------------------------------- 密度

def vertical_profile(h, t, top_h, base_h):
    """t: 0=层云(低而薄) .. 1=积云(高而厚)
    top_h/base_h: 由密度场按云尺度噪声算出的云顶/云底高度（归一化 h）。"""
    bottom = smoothstep(base_h, base_h + 0.11 + 0.05 * (1.0 - t), h)
    top = 1.0 - smoothstep(top_h - TOP_RAMP, top_h + 0.02, h)
    return bottom * top


def sample_vol(vol, u, v, w):
    """周期 3D 采样（trilinear，u/v/w ∈ [0,1)）。vol: (n,n,n) 或 (n,n,n,c)"""
    n = vol.shape[0]
    xs = u * n - 0.5
    ys = v * n - 0.5
    zs = w * n - 0.5
    x0 = np.floor(xs).astype(np.int64)
    y0 = np.floor(ys).astype(np.int64)
    z0 = np.floor(zs).astype(np.int64)
    fx = (xs - x0).astype(np.float32)
    fy = (ys - y0).astype(np.float32)
    fz = (zs - z0).astype(np.float32)
    x1 = (x0 + 1) % n
    y1 = (y0 + 1) % n
    z1 = (z0 + 1) % n
    x0 %= n
    y0 %= n
    z0 %= n

    if vol.ndim == 3:
        c000 = vol[x0, y0, z0]; c100 = vol[x1, y0, z0]
        c010 = vol[x0, y1, z0]; c110 = vol[x1, y1, z0]
        c001 = vol[x0, y0, z1]; c101 = vol[x1, y0, z1]
        c011 = vol[x0, y1, z1]; c111 = vol[x1, y1, z1]
        c00 = c000 * (1 - fx) + c100 * fx
        c10 = c010 * (1 - fx) + c110 * fx
        c01 = c001 * (1 - fx) + c101 * fx
        c11 = c011 * (1 - fx) + c111 * fx
        c0 = c00 * (1 - fy) + c10 * fy
        c1 = c01 * (1 - fy) + c11 * fy
        return c0 * (1 - fz) + c1 * fz
    out = []
    for ch in range(vol.shape[-1]):
        out.append(sample_vol(vol[..., ch], u, v, w))
    return np.stack(out, axis=-1)


def density_field(cover, typ, vol, X, Y, Z):
    """X,Z: 世界坐标(m)；Y: 高度(m)。返回 density ∈ [0,1]。"""
    h = (Y - MAIN_BASE_M) / (MAIN_TOP_M - MAIN_BASE_M)
    inside = (h > 0.0) & (h < 1.0)
    hc = np.clip(h, 0.0, 1.0)

    # 水平域扭曲（3D billow，随高度变化）→ 云体不是 2D 轮廓的竖直挤出，侧壁有起伏
    wdx = sample_vol(vol[..., 2], (X / CLOUD_WARP_SCALE_M) % 1.0,
                     (Z / CLOUD_WARP_SCALE_M) % 1.0, (Y / CLOUD_WARP_SCALE_M) % 1.0) - 0.5
    wdz = sample_vol(vol[..., 2], ((X + 3500.0) / CLOUD_WARP_SCALE_M) % 1.0,
                     ((Z + 1700.0) / CLOUD_WARP_SCALE_M) % 1.0,
                     ((Y + 2600.0) / CLOUD_WARP_SCALE_M) % 1.0) - 0.5
    wdx_d = sample_vol(vol[..., 3], ((0.83 * X + 0.56 * Z + 4300.0) / CLOUD_WARP_DETAIL_SCALE_M) % 1.0,
                       ((Y + 1900.0) / (CLOUD_WARP_DETAIL_SCALE_M * 1.07)) % 1.0,
                       ((-0.56 * X + 0.83 * Z + 1100.0) / (CLOUD_WARP_DETAIL_SCALE_M * 0.93)) % 1.0) - 0.5
    wdz_d = sample_vol(vol[..., 3], ((0.83 * X + 0.56 * Z + 9100.0) / CLOUD_WARP_DETAIL_SCALE_M) % 1.0,
                       ((Y + 5100.0) / (CLOUD_WARP_DETAIL_SCALE_M * 1.11)) % 1.0,
                       ((-0.56 * X + 0.83 * Z + 7300.0) / (CLOUD_WARP_DETAIL_SCALE_M * 0.89)) % 1.0) - 0.5
    xw = X + CLOUD_WARP_M * wdx + CLOUD_WARP_DETAIL_M * wdx_d
    zw = Z + CLOUD_WARP_M * wdz + CLOUD_WARP_DETAIL_M * wdz_d
    u = (xw / PERIOD_M) % 1.0
    v = (zw / PERIOD_M) % 1.0
    C = bilinear_wrap(cover, u, v)
    T = bilinear_wrap(typ, u, v)

    # 垂直方向域扭曲：用低频 billow 噪声扰动 h，让云底/云顶起伏
    warp = (0.5 * (sample_vol(vol[..., 2], (X / 6500.0) % 1.0,
                              (Z / 6500.0) % 1.0, (Y / 6500.0) % 1.0)) - 0.5) * 0.20
    hw = np.clip(hc + warp, 0.0, 1.0)

    # 云顶高度：type 定基础 + 云核（cover 高值）让云顶隆起 + 云尺度 billow 噪声让每朵云顶起伏
    core = smoothstep(0.03, 0.6, C)
    n_top = sample_vol(vol[..., 2], (X / TOP_NOISE_SCALE_A) % 1.0,
                       (Z / TOP_NOISE_SCALE_A) % 1.0, np.full(X.shape, 0.37, np.float32))
    n_top_b = sample_vol(vol[..., 2], (X / TOP_NOISE_SCALE_B) % 1.0,
                         (Z / TOP_NOISE_SCALE_B) % 1.0, np.full(X.shape, 0.63, np.float32))
    top_h = 0.24 + 0.66 * T * (1.0 - TOP_BASE_TAPER + TOP_BASE_TAPER * core)
    top_h = top_h + TOP_NOISE_AMP * ((n_top - 0.5) + 0.5 * (n_top_b - 0.5))
    top_h = np.clip(top_h, 0.14, 0.96)

    # 云底高度：轻微 3D 噪声起伏，避免所有云底在同一个水平面上叠成「托盘」
    base_h = np.clip(0.03 + BASE_NOISE_AMP * (wdx + wdz), 0.0, 0.20)

    P = vertical_profile(hw, T, top_h, base_h)
    dim = np.clip(C * P, 0.0, 1.0)

    # 低 freq 形状：Perlin-Worley (R) + billow (B)
    nlf = sample_vol(vol[..., 0], (X / NOISE_SCALE_1) % 1.0,
                     (Z / NOISE_SCALE_1) % 1.0, (Y / NOISE_SCALE_1) % 1.0)
    nbil = sample_vol(vol[..., 2], (X / (NOISE_SCALE_1 * 0.5)) % 1.0,
                      (Z / (NOISE_SCALE_1 * 0.5)) % 1.0, (Y / (NOISE_SCALE_1 * 0.5)) % 1.0)
    comp = np.clip((0.55 * nlf + 0.45 * nbil) * 1.4 + 0.05, 0.0, 1.0)
    # 细碎形状噪声：坐标旋转 + 非等比缩放 + 偏移（不改周期，打破体素轴对齐和规则格子感）
    xd = 0.83 * X + 0.56 * Z + 1700.0
    yd = Y + 900.0
    zd = -0.56 * X + 0.83 * Z + 2600.0
    n_mid = sample_vol(vol[..., 3], (xd / SHAPE_DETAIL_SCALE_M) % 1.0,
                       (yd / (SHAPE_DETAIL_SCALE_M * 1.13)) % 1.0,
                       (zd / (SHAPE_DETAIL_SCALE_M * 0.91)) % 1.0)
    comp = np.clip(comp + SHAPE_DETAIL_AMP * (n_mid - 0.5), 0.0, 1.0)

    # Nubis: density = saturate(noise - (1 - dimensional_profile))
    D = np.clip((comp - (1.0 - dim)) * DENSITY_SHARP, 0.0, 1.0)
    D = np.clip(D * (1.0 + DENSITY_DETAIL_AMP * (n_mid - 0.5)), 0.0, 1.0)
    D = np.where(inside, D, 0.0)
    D = np.where(dim > COVER_TH, D, 0.0)

    # 高频细节侵蚀（只在云边缘）
    nhf = sample_vol(vol[..., 1], (X / NOISE_SCALE_2) % 1.0,
                     (Z / NOISE_SCALE_2) % 1.0, (Y / NOISE_SCALE_2) % 1.0)
    whf = sample_vol(vol[..., 3], (X / (NOISE_SCALE_2 * 0.5)) % 1.0,
                     (Z / (NOISE_SCALE_2 * 0.5)) % 1.0, (Y / (NOISE_SCALE_2 * 0.5)) % 1.0)
    detail = 0.5 * nhf + 0.5 * whf
    edge = np.clip(1.0 - D * 2.5, 0.0, 1.0)
    D = np.clip(D - detail * DETAIL_ERODE * edge, 0.0, 1.0)
    return D


# ---------------------------------------------------------------- 体积网格

def build_density_grid(cover, typ, vol, nx=NX, ny=NY, nz=NZ):
    t0 = time.time()
    xs = (np.arange(nx, dtype=np.float32) + 0.5) / nx * PERIOD_M
    zs = (np.arange(nz, dtype=np.float32) + 0.5) / nz * PERIOD_M
    ys = Y_MIN + (np.arange(ny, dtype=np.float32) + 0.5) / ny * (Y_MAX - Y_MIN)
    dens = np.zeros((nx, ny, nz), np.float32)
    XX, ZZ = np.meshgrid(xs, zs, indexing="ij")
    for k in range(ny):
        y = ys[k]
        d = density_field(cover, typ, vol, XX, np.full_like(XX, y), ZZ)
        dens[:, k, :] = d
        if k % 16 == 0:
            print("  dens y", k, "/", ny, flush=True)
    print("density grid %.1fs" % (time.time() - t0))
    return dens, (xs, ys, zs)


def build_sun_grid(dens, xs, ys, zs, sun_dir, res_div=2, nsteps=40, step_m=160.0):
    """沿太阳方向积分，存 transmittance。半分辨率 + 三线性采样。"""
    t0 = time.time()
    nx, ny, nz = dens.shape
    lx, ly, lz = nx // res_div, ny // res_div, nz // res_div
    dxm = PERIOD_M / lx
    dym = (Y_MAX - Y_MIN) / ly
    dzm = PERIOD_M / lz

    step_gx = step_m * sun_dir[0] / dxm
    step_gy = step_m * sun_dir[1] / dym
    step_gz = step_m * sun_dir[2] / dzm

    ix = np.arange(lx, dtype=np.float32)[:, None, None]
    iy = np.arange(ly, dtype=np.float32)[None, :, None]
    iz = np.arange(lz, dtype=np.float32)[None, None, :]

    px = ix + step_gx * 0.5
    py = iy + step_gy * 0.5
    pz = iz + step_gz * 0.5

    acc = np.zeros((lx, ly, lz), np.float32)
    for s in range(nsteps):
        xw = px * dxm
        yw = Y_MIN + py * dym
        zw = pz * dzm
        inside = (py >= 0) & (py < ly) & (yw > MAIN_BASE_M) & (yw < MAIN_TOP_M)
        dv = sample_grid3(dens, xw, yw, zw, None, None, None)
        acc += dv * step_m * inside
        px = px + step_gx
        py = py + step_gy
        pz = pz + step_gz

    trans = np.exp(-SIGMA_EXT * acc)
    print("sun grid %.1fs" % (time.time() - t0))
    return trans.astype(np.float32)


def build_tup_grid(dens):
    """向上（+y）到云顶/天空的透过率：exp(-σ∫_y^{top} D dy')。"""
    ny = dens.shape[1]
    dym = (Y_MAX - Y_MIN) / ny
    col = dens * (SIGMA_EXT * dym)
    integ = np.cumsum(col[:, ::-1, :], axis=1)[:, ::-1, :]
    return np.exp(-integ).astype(np.float32)


def sample_grid3(grid, x, y, z, xs=None, ys=None, zs=None):
    """grid: (nx,ny,nz) 在 (x,y,z) 处三线性采样（周期 xz，y clamp）。"""
    nx, ny, nz = grid.shape
    fx = (x / PERIOD_M) * nx - 0.5
    fy = (y - Y_MIN) / (Y_MAX - Y_MIN) * ny - 0.5
    fz = (z / PERIOD_M) * nz - 0.5
    x0 = np.floor(fx).astype(np.int64); y0 = np.floor(fy).astype(np.int64); z0 = np.floor(fz).astype(np.int64)
    tx = (fx - x0).astype(np.float32); ty = (fy - y0).astype(np.float32); tz = (fz - z0).astype(np.float32)
    x1 = (x0 + 1) % nx; z1 = (z0 + 1) % nz
    x0 %= nx; z0 %= nz
    y1 = np.clip(y0 + 1, 0, ny - 1); y0 = np.clip(y0, 0, ny - 1)

    def g(xi, yi, zi):
        return grid[xi, yi, zi]

    c00 = g(x0, y0, z0) * (1 - tx) + g(x1, y0, z0) * tx
    c10 = g(x0, y1, z0) * (1 - tx) + g(x1, y1, z0) * tx
    c01 = g(x0, y0, z1) * (1 - tx) + g(x1, y0, z1) * tx
    c11 = g(x0, y1, z1) * (1 - tx) + g(x1, y1, z1) * tx
    c0 = c00 * (1 - ty) + c10 * ty
    c1 = c01 * (1 - ty) + c11 * ty
    return c0 * (1 - tz) + c1 * tz


def sky_color(dx, dy, dz):
    sc = SCENE
    t = np.clip(np.sqrt(np.maximum(dy, 0.0)), 0.0, 1.0)[..., None]
    sky = SKY_HORIZON * (1 - t) + SKY_ZENITH * t
    sd = SUN_DIR
    cos_sun = np.clip(dx * sd[0] + dy * sd[1] + dz * sd[2], 0.0, 1.0)
    hi_w, hi_p = sc["glow_hi"]
    lo_w, lo_p = sc["glow_lo"]
    sky = sky + SUN_COLOR * (hi_w * cos_sun ** hi_p + lo_w * cos_sun ** lo_p)[..., None]

    # 天体圆盘
    if sc.get("sun_disk_color") is not None:
        cosang = np.clip(dx * sd[0] + dy * sd[1] + dz * sd[2], -1.0, 1.0)
        ang = np.arccos(cosang)
        R = sc["sun_radius"]
        disk = 1.0 - smoothstep(R * 0.85, R * 1.15, ang)
        sky = sky + sc["sun_disk_color"] * disk[..., None]

    if sc.get("stars"):
        sky = sky + star_field(dx, dy, dz)[..., None] * np.array([0.9, 0.95, 1.0], np.float32)
    return sky


def apply_far_cloud_sea(bg, dx, dy, dz, vol, trans_grid, tup_grid, k, cover=None, typ=None):
    """把「远景云雾」合成到 bg（天空+地面）上：对地平线附近 dy>0 的像素做粗步长积分，
    t 从 FAR_SEA_START 到 FAR_SEA_MAX_DIST（无限远），密度由大周期 3D noise + 软垂直剖面
    给出，不依赖 48km 周期气象图 → 均匀糊成一片的云海，与近云自然衔接。"""
    above = dy > 1e-4
    if not np.any(above):
        return bg
    t0 = np.where(above, (MAIN_BASE_M - 1.7) / np.maximum(dy, 1e-6), 0.0)
    t1 = np.where(above, (MAIN_TOP_M - 1.7) / np.maximum(dy, 1e-6), 0.0)
    t0f = np.maximum(t0, FAR_SEA_START_M)
    t1f = np.minimum(t1, FAR_SEA_MAX_DIST_M)
    ok = above & (t1f > t0f + 100.0)
    idxs = np.nonzero(ok.ravel())[0]
    if idxs.size == 0:
        return bg
    dxF = dx.ravel()[idxs]; dyF = dy.ravel()[idxs]; dzF = dz.ravel()[idxs]
    t0F = t0f.ravel()[idxs].astype(np.float32); t1F = t1f.ravel()[idxs].astype(np.float32)
    bg_flat = bg.reshape(-1, 3)
    out_vals = np.empty((idxs.size, 3), np.float32)
    chunk = 150000
    for ci in range(0, idxs.size, chunk):
        cj = min(ci + chunk, idxs.size)
        t0c = t0F[ci:cj]; t1c = t1F[ci:cj]
        dsc = (t1c - t0c) / FAR_SEA_STEPS
        ax = dxF[ci:cj]; ay = dyF[ci:cj]; az = dzF[ci:cj]
        acc = np.zeros((cj - ci, 3), np.float32)
        T = np.ones(cj - ci, np.float32)
        for i in range(FAR_SEA_STEPS):
            t = t0c + (i + 0.5) * dsc
            x = t * ax; y = 1.7 + t * ay; z = t * az
            h = np.clip((y - MAIN_BASE_M) / (MAIN_TOP_M - MAIN_BASE_M), 0.0, 1.0)
            # 大周期 3D noise（填缝用的均匀云海底噪）
            nf2 = sample_vol(vol[..., 3], (x / 30000.0) % 1.0, (z / 30000.0) % 1.0, (y / 30000.0) % 1.0)
            if cover is not None and typ is not None:
                # 从同一组 2D 气象图取 cover/type → 浓度/云顶高度与近云同源，过渡自然
                Cw = bilinear_wrap(cover, (x / PERIOD_M) % 1.0, (z / PERIOD_M) % 1.0)
                Tw = bilinear_wrap(typ, (x / PERIOD_M) % 1.0, (z / PERIOD_M) % 1.0)
                top_w = 0.24 + 0.66 * Tw
                Pw = (smoothstep(0.0, 0.11 + 0.05 * (1.0 - Tw), h)
                      * (1.0 - smoothstep(np.maximum(top_w - 0.22, 0.14), top_w + 0.02, h)))
                n_sh = sample_vol(vol[..., 2], (x / 12000.0) % 1.0, (z / 12000.0) % 1.0, (y / 12000.0) % 1.0)
                Dmap = Cw * Pw * np.clip(0.35 + 1.3 * n_sh, 0.0, 1.0)
                # 越远越补一层均匀云海填缝（避免地平线只剩零星云和天）
                nf1 = sample_vol(vol[..., 2], (x / 90000.0) % 1.0, (z / 90000.0) % 1.0, (y / 90000.0) % 1.0)
                nsea = 0.65 * nf1 + 0.35 * nf2
                Psea = smoothstep(0.0, 0.10, h) * (1.0 - smoothstep(0.50, 0.92, h))
                Dsea = FAR_SEA_COVER * Psea * (0.25 + 0.75 * smoothstep(0.18, 0.82, nsea))
                fillw = smoothstep(60000.0, 160000.0, t) * FAR_SEA_FILL
                Df = np.clip(Dmap + fillw * Dsea, 0.0, 1.0)
            else:
                P = smoothstep(0.0, 0.10, h) * (1.0 - smoothstep(0.50, 0.92, h))
                nf1 = sample_vol(vol[..., 2], (x / 90000.0) % 1.0, (z / 90000.0) % 1.0, (y / 90000.0) % 1.0)
                nf = 0.65 * nf1 + 0.35 * nf2
                cov = smoothstep(0.18, 0.82, nf)
                Df = FAR_SEA_COVER * P * (0.25 + 0.75 * cov)
            a = (1.0 - np.exp(-SIGMA_EXT * FAR_SEA_SIGMA * k * Df * dsc)) * np.clip(
                (t - FAR_SEA_START_M) / 15000.0, 0.0, 1.0)
            if not np.any(a > 1e-6):
                continue
            Tsun = sample_grid3(trans_grid, x, y, z)
            if tup_grid is not None:
                tupv = sample_grid3(tup_grid, x, y, z)
            else:
                tupv = np.ones_like(Tsun)
            if k != 1.0:
                Tsun = Tsun ** k; tupv = tupv ** k
            cos_sun = np.clip(ax * SUN_DIR[0] + ay * SUN_DIR[1] + az * SUN_DIR[2], -1.0, 1.0)
            ph0 = 0.7 * hg_phase(cos_sun, 0.70) + 0.3 * hg_phase(cos_sun, -0.25)
            ph1 = 0.7 * hg_phase(cos_sun * 0.5, 0.70) + 0.3 * hg_phase(cos_sun * 0.5, -0.25)
            ph2 = 0.7 * hg_phase(cos_sun * 0.25, 0.70) + 0.3 * hg_phase(cos_sun * 0.25, -0.25)
            sun_L = SUN_COLOR[None, :] * (ph0 * Tsun + 0.35 * ph1 * np.sqrt(Tsun)
                                          + 0.15 * ph2 * Tsun ** 0.25)[:, None]
            ambc = SKY_AMB_HOR[None, :] * (1.0 - h)[:, None] + SKY_AMB_TOP[None, :] * h[:, None]
            skyamb = ambc * (0.30 + 0.70 * tupv)[:, None] * SCENE["amb_gain"]
            bounce = SCENE["bounce_color"][None, :] * ((1.0 - 0.6 * tupv) * SCENE["bounce_gain"])[:, None]
            L = FAR_SEA_SUN_SCALE * sun_L + skyamb + bounce
            haze = 1.0 - np.exp(-t / SCENE["haze_scale"])
            L = L * (1.0 - haze[:, None]) + SKY_HORIZON[None, :] * haze[:, None]
            acc += (T * a)[:, None] * L
            T *= (1.0 - a)
        out_vals[ci:cj] = acc + T[:, None] * bg_flat[idxs[ci:cj]]
    bg_flat[idxs] = out_vals
    return bg


def render_view(w, h, yaw, pitch, hfov, dens_grid, trans_grid, grids, ss=1, steps=128,
                time_s=0.0, vol=None, tup_grid=None, factors=None, cover=None, typ=None):
    """factors: 密度缩放列表（每个等价于把 SIGMA_EXT 乘 k）。默认 (1.0,)。多个时一次采样多路合成。"""
    if factors is None:
        factors = (1.0,)
    factors = tuple(float(f) for f in factors)
    NF = len(factors)

    sc = SCENE
    W = w * ss
    H = h * ss
    dx, dy, dz = base.camera_dirs(W, H, yaw, pitch, hfov)
    cam = np.array([0.0, 1.7, 0.0], np.float32)
    out = sky_color(dx, dy, dz)

    # 地面（y=0 平面）
    gmask = dy < -1e-4
    if np.any(gmask):
        tg = np.where(gmask, -cam[1] / np.minimum(dy, -1e-6), 0.0)
        tg = np.clip(tg, 0, 200000.0)
        fog = 1.0 - np.exp(-tg / 30000.0)
        gc = GROUND_NEAR * (1 - fog[..., None]) + SKY_HORIZON * fog[..., None]
        out = np.where(gmask[..., None], gc, out)

    above = dy > 1e-4
    if not np.any(above):
        res = finish(out, w, h, ss)
        return res if NF == 1 else [res] * NF

    bg_list = [out.copy() for _ in range(NF)]
    if vol is not None:
        for f, k in enumerate(factors):
            bg_list[f] = apply_far_cloud_sea(bg_list[f], dx, dy, dz, vol, trans_grid, tup_grid, k, cover, typ)

    t0 = np.where(above, (MAIN_BASE_M - cam[1]) / np.maximum(dy, 1e-6), 0.0)
    t1 = np.where(above, (MAIN_TOP_M - cam[1]) / np.maximum(dy, 1e-6), 0.0)
    ok = above & (t1 > 0.0) & (t0 < MAX_DIST_M)
    t1 = np.minimum(t1, MAX_DIST_M)

    idxs = np.nonzero(ok.ravel())[0]
    dxF = dx.ravel()[idxs]; dyF = dy.ravel()[idxs]; dzF = dz.ravel()[idxs]
    t0F = t0.ravel()[idxs]; t1F = t1.ravel()[idxs]
    Np = idxs.size
    print("  march pixels", Np, "steps", steps, "factors", factors, flush=True)

    accF = [np.zeros((Np, 3), np.float32) for _ in range(NF)]
    TF = [np.ones(Np, np.float32) for _ in range(NF)]

    chunk = 200000
    for ci in range(0, Np, chunk):
        cj = min(ci + chunk, Np)
        t0c = t0F[ci:cj]; t1c = t1F[ci:cj]
        dsc = (t1c - t0c) / steps
        ax = dxF[ci:cj]; ay = dyF[ci:cj]; az = dzF[ci:cj]
        acs = [accF[f][ci:cj] for f in range(NF)]
        Tcs = [TF[f][ci:cj] for f in range(NF)]
        for i in range(steps):
            t = t0c + (i + 0.5) * dsc
            x = cam[0] + t * ax - WIND_X * time_s
            y = cam[1] + t * ay
            z = cam[2] + t * az - WIND_Z * time_s
            D = sample_grid3(dens_grid, x, y, z)
            det1 = sample_vol(vol[..., 1], (x / 2200.0) % 1.0, (z / 2200.0) % 1.0, (y / 2200.0) % 1.0)
            det2 = sample_vol(vol[..., 3], (x / 1100.0) % 1.0, (z / 1100.0) % 1.0, (y / 1100.0) % 1.0)
            det3 = sample_vol(vol[..., 1], (x / 550.0) % 1.0, (z / 550.0) % 1.0, (y / 550.0) % 1.0)
            # 细侵蚀噪声的波长在远处已小于像素，逐像素采样会闪成颗粒；按距离收掉
            dfade = np.clip((28000.0 - t) / 8000.0, 0.0, 1.0)
            D = np.clip(D + dfade * (MARCH_DETAIL_AMP_1 * (det1 - 0.35) * 4.0 * D * (1.0 - D)
                        + MARCH_DETAIL_AMP_2 * (det2 - 0.40) * 4.0 * D * (1.0 - D)
                        + MARCH_DETAIL_AMP_3 * (det3 - 0.40) * 4.0 * D * (1.0 - D)), 0.0, 1.0)

            Tsun = sample_grid3(trans_grid, x, y, z)
            cos_sun = (ax * SUN_DIR[0] + ay * SUN_DIR[1] + az * SUN_DIR[2])
            ph0 = 0.7 * hg_phase(cos_sun, 0.70) + 0.3 * hg_phase(cos_sun, -0.25)
            ph1 = 0.7 * hg_phase(cos_sun * 0.5, 0.70) + 0.3 * hg_phase(cos_sun * 0.5, -0.25)
            ph2 = 0.7 * hg_phase(cos_sun * 0.25, 0.70) + 0.3 * hg_phase(cos_sun * 0.25, -0.25)

            hh = np.clip((y - MAIN_BASE_M) / (MAIN_TOP_M - MAIN_BASE_M), 0.0, 1.0)
            ambc = SKY_AMB_HOR[None, :] * (1.0 - hh)[:, None] + SKY_AMB_TOP[None, :] * hh[:, None]
            if tup_grid is not None:
                tupv = sample_grid3(tup_grid, x, y, z)
            else:
                tupv = np.ones_like(Tsun)

            fade = np.clip((MAX_DIST_M - t) / 12000.0, 0.0, 1.0)
            haze = 1.0 - np.exp(-t / sc["haze_scale"])
            skyh = SKY_HORIZON[None, :]

            for f, k in enumerate(factors):
                if k == 1.0:
                    Tk = Tsun; tupk = tupv
                else:
                    Tk = Tsun ** k; tupk = tupv ** k
                sun_L = SUN_COLOR[None, :] * (ph0 * Tk
                                              + 0.35 * ph1 * np.sqrt(Tk)
                                              + 0.15 * ph2 * Tk ** 0.25)[:, None]
                skyamb = ambc * (0.30 + 0.70 * tupk)[:, None] * sc["amb_gain"]
                bounce = sc["bounce_color"][None, :] * ((1.0 - 0.6 * tupk) * sc["bounce_gain"])[:, None]
                L = sun_L + skyamb + bounce
                a = (1.0 - np.exp(-SIGMA_EXT * k * D * dsc)) * fade
                L = L * (1.0 - haze[:, None]) + skyh * haze[:, None]
                acs[f] += (Tcs[f] * a)[:, None] * L
                Tcs[f] *= (1.0 - a)
        for f in range(NF):
            accF[f][ci:cj] = acs[f]
            TF[f][ci:cj] = Tcs[f]

    results = []
    for f in range(NF):
        acc_flat = np.zeros((H * W, 3), np.float32)
        acc_flat[idxs] = accF[f]
        T_flat = np.ones(H * W, np.float32)
        T_flat[idxs] = TF[f]
        out_f_flat = bg_list[f].reshape(-1, 3)
        o = acc_flat + T_flat[:, None] * out_f_flat
        results.append(finish(o.reshape(H, W, 3), w, h, ss))
    return results[0] if NF == 1 else results


def hg_phase(c, g):
    g2 = g * g
    denom = 1.0 + g2 - 2.0 * g * c
    return (1.0 - g2) / np.maximum(denom, 1e-4) ** 1.5


def tonemap(x, exposure=1.0):
    x = np.maximum(x * exposure, 0.0)
    a = 2.51; b = 0.03; c = 2.43; d = 0.59; e = 0.14
    return np.clip((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0)


def finish(arr, w, h, ss):
    arr = tonemap(arr, EXPOSURE)
    img = Image.fromarray((np.clip(arr, 0, 1) * 255.0 + 0.5).astype(np.uint8), mode="RGB")
    if ss > 1:
        img = img.resize((w, h), Image.LANCZOS)
    return np.asarray(img, np.float32) / 255.0


def save_rgb(path, arr):
    Image.fromarray((np.clip(arr, 0, 1) * 255.0 + 0.5).astype(np.uint8), mode="RGB").save(path)


VIEWS = {
    "hero": (1280, 720, 20.0, 10.0, 100.0),
    "low": (1280, 720, 20.0, 3.0, 100.0),
    "up": (1280, 720, 20.0, 35.0, 85.0),
    "away": (1280, 720, 200.0, 8.0, 100.0),
    # 面向太阳/月亮的窄视场（云遮日、天体特写）
    "sun": (1280, 720, 20.0, 12.0, 60.0),
    "moon": (1280, 720, 20.0, 18.0, 70.0),
}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--preset", default="day")
    ap.add_argument("--out", default=DEFAULT_OUT)
    ap.add_argument("--rebuild", action="store_true")
    ap.add_argument("--rebuild-trans", action="store_true")
    ap.add_argument("--ss", type=int, default=1)
    ap.add_argument("--steps", type=int, default=128)
    ap.add_argument("--views", default="hero,low,up,away")
    ap.add_argument("--slice", action="store_true")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    os.makedirs(CACHE_DIR, exist_ok=True)
    apply_scene(args.preset)

    cover, typ, high, vol = load_textures()

    if args.slice:
        nx, ny = 1024, 256
        xx = (np.arange(nx, dtype=np.float32)[None, :] + 0.5) / nx * PERIOD_M
        yy = MAIN_BASE_M + (np.arange(ny, dtype=np.float32)[:, None] + 0.5) / ny * (MAIN_TOP_M - MAIN_BASE_M)
        zz = np.full_like(xx, PERIOD_M * 0.5)
        D = density_field(cover, typ, vol, xx, yy, zz)
        save_rgb(os.path.join(args.out, "slice_xy_zmid.png"), np.repeat(D[..., None], 3, axis=-1))
        print("saved slice")
        return

    dens_path = os.path.join(CACHE_DIR, "dens.npz")
    trans_path = os.path.join(CACHE_DIR, "trans_%s.npz" % args.preset)

    if args.rebuild or not os.path.exists(dens_path):
        dens, grids = build_density_grid(cover, typ, vol)
        np.savez_compressed(dens_path, dens=dens)
        print("cached", dens_path)
    else:
        dens = np.load(dens_path)["dens"]

    if args.rebuild or args.rebuild_trans or not os.path.exists(trans_path):
        trans = build_sun_grid(dens, None, None, None, SUN_DIR)
        np.savez_compressed(trans_path, trans=trans)
        print("cached", trans_path)
    else:
        trans = np.load(trans_path)["trans"]

    tup = build_tup_grid(dens)

    for name in args.views.split(","):
        if name not in VIEWS:
            continue
        w, h, yaw, pitch, fov = VIEWS[name]
        t0 = time.time()
        arr = render_view(w, h, yaw, pitch, fov, dens, trans, None,
                          ss=args.ss, steps=args.steps, vol=vol, tup_grid=tup)
        path = os.path.join(args.out, "render_%s.png" % name)
        save_rgb(path, arr)
        print("saved", path, "%.1fs" % (time.time() - t0), flush=True)


if __name__ == "__main__":
    main()
