#!/usr/bin/env python3
"""JPOV SkyRenderer / SkyCommand 当前公式的 Python 离线复刻（渲染云图实验用）。

严格照 tools/jpov/src/skydome/sky_renderer.h 的 shader + render_command.h
SkyCommand 的推导：Preetham 白天散射、night 双色（van Rhijn 渐变）、daylight 因子、
日月盘/光晕、色温、Beer-Lambert 衰减、SkyCommand 默认参数。
"""
import numpy as np

PI = 3.14159265358979323846
SKY_LUMINANCE_SCALE = 0.04


def clamp(x, lo, hi):
    return np.minimum(np.maximum(x, lo), hi)


def norm(v):
    return v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), 1e-8)


def smoothstep(e0, e1, x):
    t = clamp((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def color_temp_to_linear(kelvin):
    """shader colorTempToLinear（支持标量或数组 kelvin），返回 (...,3)。"""
    k = np.asarray(kelvin, np.float32)
    t = clamp(k, 1000.0, 40000.0) / 100.0
    r = np.where(t <= 66.0, 1.0, clamp(1.29293618606 * np.power(np.maximum(t - 60.0, 1e-3), -0.1332047592), 0.0, 1.0))
    g = np.where(t <= 66.0,
                 clamp(0.3900815787697696 * np.log(np.maximum(t, 1e-3)) - 0.6318414437886277, 0.0, 1.0),
                 clamp(1.1298908608951798 * np.power(np.maximum(t - 60.0, 1e-3), -0.0755148492), 0.0, 1.0))
    b = np.where(t >= 66.0, 1.0,
                 np.where(t <= 19.0, 0.0,
                          clamp(0.543206789110196 * np.log(np.maximum(t - 10.0, 1e-3)) - 1.19625408914, 0.0, 1.0)))
    return np.stack([r, g, b], axis=-1).astype(np.float32)


def preetham_perez(cos_theta, cos_gamma, gamma, A, B, C, D, E):
    term1 = 1.0 + A * np.exp(B / np.maximum(cos_theta, 0.01))
    term2 = 1.0 + C * np.exp(D * gamma) + E * cos_gamma * cos_gamma
    return term1 * term2


def preetham_sky(view_dir, sun_dir, turbidity):
    sun_y = float(clamp(sun_dir[1], 0.0, 1.0))
    vd = view_dir.copy()
    vd[..., 1] = np.maximum(vd[..., 1], 0.0) + 0.01
    vd = norm(vd)
    cos_theta = np.maximum(vd[..., 1], 0.0)
    cos_gamma = clamp(np.sum(vd * sun_dir, axis=-1), -1.0, 1.0)
    gamma = np.arccos(cos_gamma)
    sun_theta = float(np.arccos(sun_y))

    T = max(float(turbidity), 1.0)
    T2 = T * T
    A_Y = 0.1787*T - 1.4630; B_Y = -0.3554*T + 0.4275; C_Y = -0.0227*T + 5.3251; D_Y = 0.1206*T - 2.5771; E_Y = -0.0670*T + 0.3703
    A_x = -0.0193*T - 0.2592; B_x = -0.0665*T + 0.0008; C_x = -0.0004*T + 0.2125; D_x = -0.0641*T - 0.8989; E_x = -0.0033*T + 0.0452
    A_y = -0.0167*T - 0.2608; B_y = -0.0950*T + 0.0092; C_y = -0.0079*T + 0.2102; D_y = -0.0441*T - 1.6537; E_y = -0.0109*T + 0.0529

    ts = sun_theta; ts2 = ts*ts; ts3 = ts2*ts
    x_z = ((0.00166*ts3 - 0.00375*ts2 + 0.00209*ts) * T2 +
           (-0.02903*ts3 + 0.06377*ts2 - 0.03202*ts + 0.00394) * T +
           (0.11693*ts3 - 0.21196*ts2 + 0.06052*ts + 0.25886))
    y_z = ((0.00275*ts3 - 0.00610*ts2 + 0.00317*ts) * T2 +
           (-0.04214*ts3 + 0.08970*ts2 - 0.04153*ts + 0.00516) * T +
           (0.15346*ts3 - 0.26756*ts2 + 0.06670*ts + 0.26688))
    chi = (4.0/9.0 - T/120.0) * (PI - 2.0 * sun_theta)
    Y_z = (4.0453*T - 4.9710) * np.tan(chi) - 0.2155*T + 2.4192

    pY_v = preetham_perez(cos_theta, cos_gamma, gamma, A_Y,B_Y,C_Y,D_Y,E_Y)
    px_v = preetham_perez(cos_theta, cos_gamma, gamma, A_x,B_x,C_x,D_x,E_x)
    py_v = preetham_perez(cos_theta, cos_gamma, gamma, A_y,B_y,C_y,D_y,E_y)
    pY_z = preetham_perez(1.0, sun_y, sun_theta, A_Y,B_Y,C_Y,D_Y,E_Y)
    px_z = preetham_perez(1.0, sun_y, sun_theta, A_x,B_x,C_x,D_x,E_x)
    py_z = preetham_perez(1.0, sun_y, sun_theta, A_y,B_y,C_y,D_y,E_y)

    Y = np.maximum(Y_z * pY_v / max(pY_z, 1e-5), 0.0)
    x = x_z * px_v / max(px_z, 1e-5)
    y = y_z * py_v / max(py_z, 1e-5)
    yy = np.maximum(y, 1e-5)
    X = Y * x / yy
    Z = Y * (1.0 - x - y) / yy
    r = 3.2404542*X - 1.5371385*Y - 0.4985314*Z
    g = -0.9692660*X + 1.8760108*Y + 0.0415560*Z
    b = 0.0556434*X - 0.2040259*Y + 1.0572252*Z
    return np.maximum(np.stack([r, g, b], axis=-1), 0.0).astype(np.float32)


def airglow_van_rhijn(cos_zenith):
    ratio = 6371.0 / (6371.0 + 90.0)
    r2 = ratio * ratio
    return 1.0 / np.sqrt(np.maximum(1.0 - r2 * (1.0 - cos_zenith * cos_zenith), 1e-6))


def night_gradient_t(cos_zenith):
    at_h = airglow_van_rhijn(0.0)
    return (airglow_van_rhijn(cos_zenith) - 1.0) / (at_h - 1.0)


def night_sky_color(cos_zenith, night_zenith, night_horizon):
    t = night_gradient_t(cos_zenith)[..., None]
    return night_zenith * (1.0 - t) + night_horizon * t


def disc_dir_remap(body_dir, body_elev, start_angle_deg=10.0, angle_ratio=1.4):
    elev_deg = np.rad2deg(body_elev)
    elev_deg = np.where(elev_deg < start_angle_deg,
                        start_angle_deg + angle_ratio * (elev_deg - start_angle_deg), elev_deg)
    disc_elev = np.deg2rad(elev_deg)
    sy = np.sin(disc_elev)
    sh = np.sqrt(np.maximum(1.0 - sy * sy, 0.0))
    horiz = np.linalg.norm(body_dir[..., [0, 2]], axis=-1)
    # body_dir is constant direction; handle scalar/array
    if np.ndim(body_dir) == 1:
        if horiz > 1e-6:
            return np.array([body_dir[0]/horiz*sh, sy, body_dir[2]/horiz*sh], np.float32)
        return np.array([0.0, sy, 0.0], np.float32)
    out = np.zeros_like(body_dir)
    safe = np.maximum(horiz, 1e-6)
    out[..., 0] = body_dir[..., 0] / safe * sh
    out[..., 1] = sy
    out[..., 2] = body_dir[..., 2] / safe * sh
    return out


def beer_lambert_attenuation(body_elev, turbidity):
    sin_e = np.maximum(np.sin(body_elev), 0.05)
    AM = 1.0 / sin_e
    tau = 0.1 + 0.1 * turbidity
    return np.exp(-tau * AM)


def disc_mask_and_angle(view_dir, disc_dir, disc_radius):
    cos_ang = np.sum(view_dir * disc_dir, axis=-1)
    ang = np.arccos(clamp(cos_ang, -1.0, 1.0))
    return 1.0 - smoothstep(0.0, disc_radius, ang), ang


def disc_glow(ang, disc_radius, strength, width_scale):
    sigma = disc_radius * width_scale
    d = np.maximum(ang - disc_radius, 0.0)
    return strength * np.exp(-(d * d) / (2.0 * sigma * sigma))


def sky_no_discs(dirs, sun_dir, moon_dir, turbidity=2.0, intensity=1.0,
                 daylight_season=(1,1,1), moon_season=(1,1,1),
                 night_zenith=(0.010,0.013,0.024), night_horizon=(0.055,0.048,0.045),
                 ground_color=(0.05,0.06,0.08)):
    """JPOV sky shader 去掉日月盘/光晕后的背景（HDR 线性 RGB）。dirs: (...,3) unit."""
    sun_dir = norm(np.asarray(sun_dir, np.float32))
    moon_dir = norm(np.asarray(moon_dir, np.float32))
    sun_y = float(clamp(sun_dir[1], -1.0, 1.0))
    daylight = float(clamp((sun_y - 0.03) / 0.10, 0.0, 1.0))
    ds = np.asarray(daylight_season, np.float32)
    ms = np.asarray(moon_season, np.float32)
    nz = np.asarray(night_zenith, np.float32)
    nh = np.asarray(night_horizon, np.float32)
    gc = np.asarray(ground_color, np.float32)

    sky = np.zeros(dirs.shape, np.float32)
    above = dirs[..., 1] >= 0.0
    if np.any(above):
        da = dirs[above]
        solar = preetham_sky(da, sun_dir, turbidity) * SKY_LUMINANCE_SCALE
        solar = solar * daylight
        solar = solar * ds
        lunar = np.zeros_like(solar)
        sky_up = solar + lunar
        sky_up = sky_up * intensity
        sky_up = sky_up + night_sky_color(clamp(da[..., 1], 0.0, 1.0), nz, nh) * intensity * (1.0 - daylight)
        sky[above] = sky_up
    below = ~above
    if np.any(below):
        sky[below] = gc * intensity
    return sky, daylight


def add_discs(dirs, sky, sun_dir, moon_dir, turbidity=2.0, intensity=1.0,
              daylight_season=(1,1,1), moon_season=(1,1,1),
              sun_radius=0.0094, sun_brightness=2.0e5, sun_glow=1.0,
              moon_radius=0.0094, moon_brightness=5.0, moon_glow=0.1,
              sun_set_start=10.0, sun_set_ratio=1.4,
              moon_set_start=10.0, moon_set_ratio=1.4):
    """按 JPOV shader 叠日月盘/光晕（只对 dir.y>=0）；返回新 sky。"""
    sun_dir = norm(np.asarray(sun_dir, np.float32))
    moon_dir = norm(np.asarray(moon_dir, np.float32))
    ds = np.asarray(daylight_season, np.float32)
    ms = np.asarray(moon_season, np.float32)
    out = sky.copy()
    above = dirs[..., 1] >= 0.0
    if np.any(above):
        d = dirs[above]
        s = out[above]
        # sun
        sun_elev = float(np.arcsin(clamp(sun_dir[1], -1.0, 1.0)))
        sun_temp = 2000.0 + (5600.0 - 2000.0) * float(np.clip(sun_elev / 0.3, 0.0, 1.0))
        sun_body = color_temp_to_linear(sun_temp)
        sun_bright = sun_brightness * float(beer_lambert_attenuation(sun_elev, turbidity))
        sun_disc_dir = disc_dir_remap(sun_dir, sun_elev, sun_set_start, sun_set_ratio)
        disk, ang = disc_mask_and_angle(d, sun_disc_dir, sun_radius)
        sun_enable = 1.0 if (sun_brightness > 0 and sun_radius > 0) else 0.0
        sun_contrib = sun_body * (sun_bright * disk * sun_enable)[..., None]
        sun_gl = disc_glow(ang, sun_radius, sun_glow, 2.0) if (sun_glow > 0 and sun_enable > 0) else 0.0
        sun_glow_contrib = sun_body * (sun_gl * sun_enable)[..., None]
        # moon
        moon_elev = float(np.arcsin(clamp(moon_dir[1], -1.0, 1.0)))
        moon_body = color_temp_to_linear(4100.0)
        moon_bright = moon_brightness * float(beer_lambert_attenuation(moon_elev, turbidity))
        moon_disc_dir = disc_dir_remap(moon_dir, moon_elev, moon_set_start, moon_set_ratio)
        moon_disk, moon_ang = disc_mask_and_angle(d, moon_disc_dir, moon_radius)
        moon_enable = 1.0 if (moon_brightness > 0 and moon_radius > 0) else 0.0
        moon_contrib = moon_body * (moon_bright * moon_disk * moon_enable)[..., None]
        moon_glow_w = 2.0 + (4.0 - 2.0) * float(np.clip((turbidity - 2.0) / 6.0, 0.0, 1.0))
        moon_gl = disc_glow(moon_ang, moon_radius, moon_glow, moon_glow_w) if (moon_glow > 0 and moon_enable > 0) else 0.0
        moon_glow_contrib = moon_body * (moon_gl * moon_enable)[..., None]
        # shader: solar gets ds, lunar gets ms, then * intensity
        s = s + (sun_contrib + sun_glow_contrib) * ds + (moon_contrib + moon_glow_contrib) * ms
        s = s * intensity
        out[above] = s
    return out


def pwl(x, xs, ys):
    return np.interp(x, xs, ys)


def dni_factor(elev_deg):
    return pwl(elev_deg, [1,2,5,10,30,45,90], [0,0.23,0.77,0.77,0.91,1.0,1.0])


def turb_sun_loss(turb):
    return pwl(turb, [2,3,4,5,6,8], [1.0,0.8,0.6,0.4,0.3,0.2])


def turb_amb_loss(turb):
    return pwl(turb, [2,3,4,5,6,8], [1.0,1.08,1.05,0.9,0.7,0.5])


def sun_directional(sun_dir, turbidity=2.0, daylight_season=(1,1,1), midday_intensity=2.2):
    d = norm(np.asarray(sun_dir, np.float32))
    elev = float(np.arcsin(clamp(d[1], -1.0, 1.0)))
    kelvin = 2000.0 + (5600.0 - 2000.0) * float(np.clip(elev / 0.3, 0.0, 1.0))
    base = color_temp_to_linear(kelvin)
    ds = np.asarray(daylight_season, np.float32)
    scale = 1.0 / max(float(ds.mean()), 1e-6)
    color = base * ds * scale
    elev_deg = np.rad2deg(elev)
    intensity = midday_intensity * float(dni_factor(elev_deg)) * float(turb_sun_loss(turbidity))
    return color.astype(np.float32), float(intensity)


def moon_directional(moon_dir, sun_dir, turbidity=2.0, moon_season=(1,1,1), moon_base_intensity=0.22):
    md = norm(np.asarray(moon_dir, np.float32))
    sd = norm(np.asarray(sun_dir, np.float32))
    moon_elev_deg = np.rad2deg(np.arcsin(clamp(md[1], -1.0, 1.0)))
    sun_y = float(clamp(sd[1], -1.0, 1.0))
    daylight = float(clamp((sun_y - 0.03) / 0.10, 0.0, 1.0))
    base = color_temp_to_linear(4100.0)
    ms = np.asarray(moon_season, np.float32)
    color = base * ms
    intensity = moon_base_intensity * float(dni_factor(moon_elev_deg)) * float(turb_sun_loss(turbidity)) * (1.0 - daylight)
    return color.astype(np.float32), float(intensity)


def hg_phase(mu, g=0.7, isotropic_norm=True):
    """Henyey-Greenstein；isotropic_norm=True 时各向同性=1（相对值）。"""
    mu = clamp(mu, -1.0, 1.0)
    denom = np.maximum(1.0 + g*g - 2.0*g*mu, 1e-6)
    p = (1.0 - g*g) / (denom ** 1.5)
    if isotropic_norm:
        return p
    return p / (4.0 * PI)
