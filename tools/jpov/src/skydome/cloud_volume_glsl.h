// JPOV 云体积密度 —— 云 march 的**单一真相**（GLSL）
//
// 输入全部是显式参数（不依赖 varying/uniform），渲染器与将来的光空间预积分
// 可以各自调用同一份函数。任何密度场改动只改这里。
//
// 密度由四件事乘出来：
//   ① 几何：盒内归一化坐标 + 平底/圆顶剖面；
//   ② 形态：core + halo 双层包络、两级径向扰动、垂直度；
//   ③ 侵蚀：三个尺度的 fbm 只调**覆盖率**（不硬减密度）⇒ 外缘连续；
//   ④ 带限：FbmLod 丢掉超过像素 Nyquist 的 octave（消 grain 的根基）。
//
// 约定：
//   · wp/center/radii 都是世界米；feature_m 是噪声基频（米）；
//   · fp = 每个采样跨过的特征胞元数（带限输入，不是步长）；
//   · verticality ∈ [0.1, 0.9]：0.1 扁盘 … 0.9 塔；
//   · aniso > 1 时把噪声坐标沿 aniso_dir 拉长（卷云丝缕）。

#ifndef JPOV_SRC_SKYDOME_CLOUD_VOLUME_GLSL_H_
#define JPOV_SRC_SKYDOME_CLOUD_VOLUME_GLSL_H_

namespace jpov {

inline constexpr const char* kCloudVolumeGlsl = R"glsl(
float CloudHash13(vec3 p) {
    p = fract(p * 0.1031);
    p += dot(p, p.yzx + 33.33);
    return fract((p.x + p.y) * p.z);
}

float CloudNoise3(vec3 x) {
    vec3 i = floor(x);
    vec3 f = fract(x);
    f = f * f * (3.0 - 2.0 * f);
    float n000 = CloudHash13(i + vec3(0.0, 0.0, 0.0));
    float n100 = CloudHash13(i + vec3(1.0, 0.0, 0.0));
    float n010 = CloudHash13(i + vec3(0.0, 1.0, 0.0));
    float n110 = CloudHash13(i + vec3(1.0, 1.0, 0.0));
    float n001 = CloudHash13(i + vec3(0.0, 0.0, 1.0));
    float n101 = CloudHash13(i + vec3(1.0, 0.0, 1.0));
    float n011 = CloudHash13(i + vec3(0.0, 1.0, 1.0));
    float n111 = CloudHash13(i + vec3(1.0, 1.0, 1.0));
    return mix(mix(mix(n000, n100, f.x), mix(n010, n110, f.x), f.y),
               mix(mix(n001, n101, f.x), mix(n011, n111, f.x), f.y), f.z);
}

// 带限 fbm：fp = 每个采样跨过多少个**基频**胞元；超过 Nyquist 的 octave
// 直接丢弃（不采样，吃均值 0.5）。这是消 grain 的关键。
float CloudFbmLod(vec3 p, float fp, int octaves) {
    float sum = 0.0;
    float amp = 0.5;
    float norm = 0.0;
    float freq = 1.0;
    for (int i = 0; i < octaves; ++i) {
        float w = clamp((0.5 - fp * freq) / 0.25, 0.0, 1.0);
        if (w <= 0.0) { break; }
        sum += amp * w * (CloudNoise3(p) - 0.5);
        norm += amp;
        p = p * 2.03 + vec3(13.7, 7.3, 3.1);
        freq *= 2.0;
        amp *= 0.5;
    }
    return (norm > 0.0) ? (0.5 + sum / norm) : 0.5;
}

// u：local 单位球空间；fp：每个采样在 local 单位下跨过的距离（带限用）。
// verticality / aniso / aniso_dir / cloud_type 见文件头。
float CloudVolumeDensity(vec3 wp, vec3 center, vec3 radii, float feature_m,
                         float seed, float noise_amp, float fp,
                         float verticality, float aniso, vec2 aniso_dir,
                         int cloud_type) {
    // 形状只占盒子的 78%：域扭曲会把轮廓推出 ~20%；若直接用盒子尺寸，
    // 超出部分会被 |p|>1 硬切成平面（画面上一刀切的直边）。
    vec3 p = (wp - center) / max(radii * 0.78, vec3(1.0));
    // 早退界必须包住 halo 的最外缘（可见外形最远 ~1.76×radii）。
    if (abs(p.y) > 1.25 || dot(p.xz, p.xz) > 5.0) { return 0.0; }
    float h = p.y * 0.5 + 0.5;

    vec3 q = wp / max(feature_m, 1.0) +
             vec3(seed * 13.0, seed * 7.0, seed * 3.0);
    // 各向异性：沿风向压缩噪声坐标 ⇒ 沿风向拉长（卷云丝缕）。
    if (aniso > 1.001) {
        vec2 rel = wp.xz - center.xz;
        vec2 dir = normalize(aniso_dir + vec2(1.0e-6, 0.0));
        vec2 perp = vec2(-dir.y, dir.x);
        float along = dot(rel, dir) / aniso;
        float across = dot(rel, perp);
        q.xz = (dir * along + perp * across) / max(feature_m, 1.0) +
               vec2(seed * 13.0, seed * 3.0);
    }

    // ① 低频域扭曲：让整体轮廓不是圆柱/椭球（决定"像不像一朵"）。
    float warp = CloudFbmLod(q * 1.1, fp * 1.1, 3) - 0.5;
    vec3 pw = p + vec3(warp * 0.60, 0.0, warp * 0.60);
    // 两级径向扰动：轮廓在多个尺度上不规则，否则永远是一圈均匀模糊边。
    float rn = 1.0 + 0.22 * (CloudFbmLod(q * 2.0 + 11.0, fp * 2.0, 3) - 0.5) * 2.0 +
               0.10 * (CloudFbmLod(q * 6.0 + 23.0, fp * 6.0, 2) - 0.5) * 2.0;

    // ② 水平截面：基底最宽、顶部收窄 ⇒ 平底 + 圆顶（积云最强的形状线索）。
    // verticality 控制收窄强度：扁盘（0.1）几乎不收，塔（0.9）收成锥。
    float v = clamp(verticality, 0.05, 1.0);
    float taper_top = mix(0.88, 0.30, smoothstep(0.10, 0.90, v));
    float rxz = length(pw.xz) / max(rn, 0.55);
    float seedf = fract(seed * 0.1373);
    float taper = mix(1.0, taper_top + 0.10 * seedf,
                      smoothstep(0.50 + 0.12 * seedf, 1.0, h));

    // 双层包络：core（实体）+ halo（低密度外裙）——消"塑料边"的关键。
    float core = 1.0 - smoothstep(0.58 * taper, 0.92 * taper, rxz);
    float halo_w = 1.0 + 0.22 * (CloudFbmLod(q * 3.0 + 31.0, fp * 3.0, 2) - 0.5) * 2.0;
    float halo = 1.0 - smoothstep(0.84 * taper * halo_w,
                                  1.12 * taper * halo_w, rxz);

    // ③ 垂直剖面：平底 + 圆顶。底/顶过渡都要有宽度，否则远处是刀切硬边。
    float base_wave = (CloudFbmLod(q * 2.5 + 5.0, fp * 2.5, 2) - 0.5);
    float hh = h + 0.060 * base_wave;
    float top_wave = (CloudFbmLod(q * 1.6 + 71.0, fp * 1.6, 2) - 0.5) * 2.0;
    // 卷云没有"平底"；积云平底最锐利。
    float bottom0 = (cloud_type == 3) ? -0.55 : -0.03;
    float bottom1 = (cloud_type == 3) ? 0.20 : 0.10;
    if (cloud_type == 1) {
        bottom1 = 0.16;
    }
    float h_top = mix(0.80, 0.94, smoothstep(0.10, 0.90, v)) + 0.04 * top_wave;
    float prof = smoothstep(bottom0, bottom1, hh) *
                 (1.0 - smoothstep(h_top - 0.34, h_top, h));

    // ④ 三个尺度的侵蚀：低频掏大洞、中频撕边、高频颗粒。
    // 只调**覆盖率**（不硬减密度）⇒ 外缘连续，不会出现等密度硬壳。
    float n1 = CloudFbmLod(q, fp, 4);
    float n2 = CloudFbmLod(q * 3.0, fp * 3.0, 4);
    float n3 = CloudFbmLod(q * 7.0, fp * 7.0, 3);
    float erode = (1.0 - n1) * 0.42 + (1.0 - n2) * 0.36 + (1.0 - n3) * 0.22;
    float erode_gain = mix(0.92, 1.05, smoothstep(0.0, 0.35, h));
    float cov = clamp(1.15 - erode * 1.35 * noise_amp * erode_gain, 0.0, 1.0);
    float skirt = 0.10 * halo * (1.0 - core) * (0.45 + 0.90 * n2);
    float d = core * cov + skirt;
    d *= 0.80 + 0.40 * n2;
    return max(d * prof, 0.0);
}
)glsl";

}  // namespace jpov

#endif  // JPOV_SRC_SKYDOME_CLOUD_VOLUME_GLSL_H_
