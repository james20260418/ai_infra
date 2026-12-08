// JPOV 云体积密度 —— 云渲染与 BSM 生成**共用**的 GLSL（单一真相）。
//
// 任何对密度场的修改必须只改这里：运行时云 march 与 BSM 的太阳方向预积分
// 如果用了两份不同的密度，阴影会和云对不上（这是 BSM 最典型的 bug）。
//
// 输入都是显式参数（不依赖 varying/uniform），方便两个 program 各自调用。
#ifndef JPOV_SRC_SKYDOME_CLOUD_VOLUME_GLSL_H_
#define JPOV_SRC_SKYDOME_CLOUD_VOLUME_GLSL_H_

namespace jpov {

inline constexpr const char* kCloudVolumeGlsl = R"glsl(
float Hash13(vec3 p) {
    p = fract(p * 0.1031);
    p += dot(p, p.yzx + 33.33);
    return fract((p.x + p.y) * p.z);
}
float Noise3(vec3 x) {
    vec3 i = floor(x);
    vec3 f = fract(x);
    f = f * f * (3.0 - 2.0 * f);
    float n000 = Hash13(i + vec3(0.0, 0.0, 0.0));
    float n100 = Hash13(i + vec3(1.0, 0.0, 0.0));
    float n010 = Hash13(i + vec3(0.0, 1.0, 0.0));
    float n110 = Hash13(i + vec3(1.0, 1.0, 0.0));
    float n001 = Hash13(i + vec3(0.0, 0.0, 1.0));
    float n101 = Hash13(i + vec3(1.0, 0.0, 1.0));
    float n011 = Hash13(i + vec3(0.0, 1.0, 1.0));
    float n111 = Hash13(i + vec3(1.0, 1.0, 1.0));
    return mix(mix(mix(n000, n100, f.x), mix(n010, n110, f.x), f.y),
               mix(mix(n001, n101, f.x), mix(n011, n111, f.x), f.y), f.z);
}
// 带限 fbm：fp = 每个采样跨过多少个**基频**胞元；超过 Nyquist 的 octave 直接丢弃
//（不采样，吃均值 0.5）。这是消 grain 的关键（与解析云同一套口径）。
float FbmLod(vec3 p, float fp, int octaves) {
    float sum = 0.0;
    float amp = 0.5;
    float norm = 0.0;
    float freq = 1.0;
    for (int i = 0; i < octaves; ++i) {
        float w = clamp((0.5 - fp * freq) / 0.25, 0.0, 1.0);
        if (w <= 0.0) { break; }
        sum += amp * w * (Noise3(p) - 0.5);
        norm += amp;
        p = p * 2.03 + vec3(13.7, 7.3, 3.1);
        freq *= 2.0;
        amp *= 0.5;
    }
    return (norm > 0.0) ? (0.5 + sum / norm) : 0.5;
}

// u：local 单位球空间；fp：每个采样在 local 单位下跨过的距离（带限用）。
// aniso_dir / aniso：沿 aniso_dir 把**噪声坐标**拉长 aniso 倍（1 = 各向同性）。
//   卷云/丝缕必须靠它：各向同性 fbm 只能给出"白道道"，拉长后才有纤维感。
//   ⚠️ 它作用在噪声坐标（q.xz）上，不改变云的包围盒 —— 盒子仍按 radii 走。
float CloudVolumeDensity(vec3 wp, vec3 center, vec3 radii, float feature_m,
                            float seed, float noise_amp, float fp,
                            vec2 aniso_dir, float aniso) {
    // ⚠️ 形状只占盒子的 78%：域扭曲会把轮廓推出 ~20%；若直接用盒子尺寸，
    // 超出部分会被 `|p|>1` 硬切成平面（画面上一刀切的直边）。
    vec3 p = (wp - center) / max(radii * 0.78, vec3(1.0));
    // 早退界必须包住 halo 的最外缘：旧值 1.12 会把外裙切成一条笔直的平面边
    //（可见外形最远 ~1.76×radii ⇒ |p| ≈ 2.26）。垂直方向 ≤ ~1.05。
    if (abs(p.y) > 1.25 || dot(p.xz, p.xz) > 5.0) { return 0.0; }
    float h = p.y * 0.5 + 0.5;

    // 各向异性：把垂直于 aniso_dir 的分量放大 ⇒ 噪声沿 aniso_dir 被拉长。
    vec2 rel = wp.xz;
    const float kAnisoMin = 0.05;
    if (aniso > 1.0 && dot(aniso_dir, aniso_dir) > kAnisoMin) {
        vec2 d = normalize(aniso_dir);
        vec2 perp = vec2(-d.y, d.x);
        float along = dot(rel, d);
        float across = dot(rel, perp);
        rel = d * along + perp * (across * aniso);
    }
    vec3 q = vec3(rel.x, wp.y, rel.y) / max(feature_m, 1.0) +
             vec3(seed * 13.0, seed * 7.0, seed * 3.0);

    // ① 低频域扭曲：让整体轮廓不是圆柱/椭球（这一条决定"像不像一朵"）。
    float warp = FbmLod(q * 1.1, fp * 1.1, 3) - 0.5;
    vec3 pw = p + vec3(warp * 0.60, 0.0, warp * 0.60);
    // 两级径向扰动：轮廓要在**多个尺度**上不规则，否则永远是一圈均匀模糊边。
    float rn = 1.0 + 0.22 * (FbmLod(q * 2.0 + 11.0, fp * 2.0, 3) - 0.5) * 2.0 +
               0.10 * (FbmLod(q * 6.0 + 23.0, fp * 6.0, 2) - 0.5) * 2.0;

    // ② 水平截面：基底最宽、顶部收窄 ⇒ **平底 + 圆顶**（积云最强的形状线索）。
    float rxz = length(pw.xz) / max(rn, 0.55);
    float seedf = fract(seed * 0.1373);
    float taper = mix(1.0, 0.34 + 0.16 * seedf,
                      smoothstep(0.50 + 0.12 * seedf, 1.0, h));
    // 双层包络：core（实体）+ halo（低密度外裙）。
    // 塑料感来自"alpha 在 1~2 px 内从 0 跳到 1"；halo 提供几十像素宽的
    // 低密度过渡，边缘才会**渐薄成半透明**。
    float core = 1.0 - smoothstep(0.58 * taper, 0.92 * taper, rxz);
    float halo_w = 1.0 + 0.22 * (FbmLod(q * 3.0 + 31.0, fp * 3.0, 2) - 0.5) * 2.0;
    float halo = 1.0 - smoothstep(0.84 * taper * halo_w,
                                  1.12 * taper * halo_w, rxz);

    // ③ 垂直剖面：平底 + 圆顶。
    // 早期版本底部只用 4% 高度做 0→1，在 7 km 外就是一条**刀切般的暗边**；
    // 这里把过渡放宽到 ~10%，并让凝结面随低频噪声起伏（真实云底也不是一块板）。
    float base_wave = (FbmLod(q * 2.5 + 5.0, fp * 2.5, 2) - 0.5);
    float hh = h + 0.060 * base_wave;
    // 顶面也必须**起伏**：平顶大板在掠视时，投影密度梯度由路径长度主导，
    // 轮廓会退化成一条 1 px 的笔直白线（层积云上半部分的硬边）。
    float top_wave = (FbmLod(q * 1.6 + 71.0, fp * 1.6, 2) - 0.5) * 2.0;
    // ⚠️ h_top 必须 < 1：淡出若越过盒顶（|p|=1.12 的早退），
    // 密度会在盒面被**硬切**成一条笔直的轮廓线。
    float h_top = 0.92 + 0.06 * top_wave;
    // ⚠️ smoothstep 的 edge0 > edge1 在 GLSL 里是**未定义行为**；
    // 一律写成 `1.0 - smoothstep(小, 大, h)`。
    float prof = smoothstep(-0.030, 0.100, hh) *
                 (1.0 - smoothstep(h_top - 0.34, h_top, h));

    // ④ 两个尺度的侵蚀：低频掏大洞、高频撕边。**必须能减到 0 以下**才有花椰菜轮廓。
    float n1 = FbmLod(q, fp, 4);
    float n2 = FbmLod(q * 3.0, fp * 3.0, 4);
    float n3 = FbmLod(q * 7.0, fp * 7.0, 3);
    float erode = (1.0 - n1) * 0.42 + (1.0 - n2) * 0.36 + (1.0 - n3) * 0.22;
    // 底部侵蚀更强：真实积云的凝结底是被上升气流撕碎的，不是一块平板。
    // 底部保持"平"（凝结面是最强的形状线索），只保留少量撕裂。
    float erode_gain = mix(0.92, 1.05, smoothstep(0.0, 0.35, h));
    // 侵蚀只调"覆盖率"，**不再从密度里硬减**：外缘必然 d→0（连续），
    // 这样边缘是渐薄的半透明裙边，而不是等密度硬壳。
    float cov = clamp(1.15 - erode * 1.35 * noise_amp * erode_gain, 0.0, 1.0);
    // 裙边也吃同一份噪声 ⇒ 不是"固定半径模糊"，而是有粗细变化的绒毛边。
    float skirt = 0.10 * halo * (1.0 - core) * (0.45 + 0.90 * n2);
    float d = core * cov + skirt;
    // 内部密度起伏：让受光面有"团块"明暗，而不是一整块均匀白。
    d *= 0.80 + 0.40 * n2;
    return d * prof;
}
)glsl";

}  // namespace jpov

#endif  // JPOV_SRC_SKYDOME_CLOUD_VOLUME_GLSL_H_
