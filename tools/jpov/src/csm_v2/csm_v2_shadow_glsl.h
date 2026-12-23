// CSM V2 阴影采样的共享 GLSL（唯一一份）。
//
// 谁在用：三份 PBR 片元（object3d / instanced / skeleton）走 PCF 版；
//         fog / strip / water 的单级联单次采样走 OneTap 版。与旧 CSM 采样
//         （csm_shadow_glsl.h 的单次采样 + 三份各自内联的 PCF）完全独立。
//
// 布局：每级联一张 resolution² 的 RGBA32F，4 个级联塞进同一张纹理的 R/G/B/A 通道
//       （map0 = 级联 0..3，map1 = 级联 4..7）。采样时按级联号选纹理 + 通道。
// 深度：光空间「相对主视锥中心的线性深度」（米），与 shadow pass 同源。
//
// 分三段拼：
//   kCsmV2CommonGlsl    —— uniform + 通道选择 + 2×2 取数（gather 可用时 1 条指令）
//   kCsmV2PcfGlsl       —— 12 tap 黄金角螺旋 PCF（2×2 compare-then-filter），PBR 用
//                          （依赖 depth_error.h 的 JpovShadowDepthCompareEps 与
//                            uShadowDepthTolGain / uCameraNear，PBR shader 已有）
//   kCsmV2SingleTapGlsl —— 单次采样，fog / strip / water 用（不依赖 depth_error）
//
// ⚠️ 通道选择版 textureGather(sampler2D, vec2, int comp) 只在 **GLSL 4.00+** 提供
//    （GLSL 330 的 ARB_texture_gather 只有 2 参版，只能取 .r 通道）→ 三份 PBR 片元的
//    `#version` 头由 shader_manager.cc 的 PbrShaderVersionDirective() **运行期**决定：
//    GL>=4.0 → 400 core（走下面的 gather 分支）；3.3 驱动 → 330 core（自动回退
//    4×texelFetch，逐位等价）。发版产物自带两条路，不看编译期。fog/strip/water 不需要
//    gather，固定 330。

#ifndef JPOV_SRC_CSM_V2_CSM_V2_SHADOW_GLSL_H_
#define JPOV_SRC_CSM_V2_CSM_V2_SHADOW_GLSL_H_

namespace jpov {

inline constexpr const char* kCsmV2CommonGlsl = R"glsl(
// ---- CSM V2 公共段（RGBA32F 通道打包，最多 8 级联）----
uniform int   uUseCsmV2;              // 0 = 走旧 CSM；1 = 走 CSM V2（本段）
uniform int   uCsm2CascadeCount;      // 1..8
uniform int   uCsm2Resolution;        // 每级纹理边长（纹素）
uniform sampler2D uCsm2Map0;          // 级联 0..3（R/G/B/A）
uniform sampler2D uCsm2Map1;          // 级联 4..7（级联数 ≤4 时为未绑定占位）
uniform mat4  uCsm2VP[8];             // 各级联光空间 ViewProj
uniform float uCsm2Ranges[8];         // 各级联 far 距离（米，严格递增）
uniform float uCsm2TexelWorld[8];     // 各级联单纹素世界边长（米）
uniform float uCsm2TexelStep;         // 1 / resolution
uniform mat4  uCsm2DepthVP;           // 线性深度矩阵（各级联共用）
uniform float uCsm2FadeStart;         // 淡出起点（米）
uniform float uCsm2FadeEnd;           // 淡出终点（米，= 末级联 far）

// 级联 c 在同张纹理中的通道选择向量（c%4 → 单位向量）。
vec4 csm2ChannelMask(int c) {
    int k = c - (c / 4) * 4;
    return vec4(k == 0 ? 1.0 : 0.0, k == 1 ? 1.0 : 0.0,
                k == 2 ? 1.0 : 0.0, k == 3 ? 1.0 : 0.0);
}

// 取级联 c 在 uv 处的深度（最近邻；单次采样用）。
float csm2SampleNearest(int c, vec2 uv) {
    vec4 d = (c < 4) ? texture(uCsm2Map0, uv) : texture(uCsm2Map1, uv);
    return dot(d, csm2ChannelMask(c));
}

// 取级联 c 在 uv 处 2×2 四角深度，分量顺序 (d00, d10, d01, d11)
// （对应 (i0,j0)、(i0+1,j0)、(i0,j0+1)、(i0+1,j0+1)；i0 = floor(uv/res - 0.5)）。
// gather 可用：1 条 textureGather；不可用：4 条 texelFetch（逐位等价）。
vec4 csm2Gather4(int c, vec2 uv) {
#if __VERSION__ >= 400
    // GL 的 textureGather 分量顺序是 (T_i0_j1, T_i1_j1, T_i1_j0, T_i0_j0)
    // （GLSL 4.00 规范），wzxy 翻回本函数约定的 (d00, d10, d01, d11)。
    if (c < 4) {
        if (c == 0) { return textureGather(uCsm2Map0, uv, 0).wzxy; }
        if (c == 1) { return textureGather(uCsm2Map0, uv, 1).wzxy; }
        if (c == 2) { return textureGather(uCsm2Map0, uv, 2).wzxy; }
        return textureGather(uCsm2Map0, uv, 3).wzxy;
    }
    if (c == 4) { return textureGather(uCsm2Map1, uv, 0).wzxy; }
    if (c == 5) { return textureGather(uCsm2Map1, uv, 1).wzxy; }
    if (c == 6) { return textureGather(uCsm2Map1, uv, 2).wzxy; }
    return textureGather(uCsm2Map1, uv, 3).wzxy;
#else
    vec2 pos = uv / uCsm2TexelStep;
    ivec2 i0 = ivec2(floor(pos - 0.5));
    ivec2 hi = ivec2(uCsm2Resolution - 1);
    ivec2 c00 = clamp(i0, ivec2(0), hi);
    ivec2 c10 = clamp(i0 + ivec2(1, 0), ivec2(0), hi);
    ivec2 c01 = clamp(i0 + ivec2(0, 1), ivec2(0), hi);
    ivec2 c11 = clamp(i0 + ivec2(1, 1), ivec2(0), hi);
    vec4 m = csm2ChannelMask(c);
    vec4 t00 = (c < 4) ? texelFetch(uCsm2Map0, c00, 0) : texelFetch(uCsm2Map1, c00, 0);
    vec4 t10 = (c < 4) ? texelFetch(uCsm2Map0, c10, 0) : texelFetch(uCsm2Map1, c10, 0);
    vec4 t01 = (c < 4) ? texelFetch(uCsm2Map0, c01, 0) : texelFetch(uCsm2Map1, c01, 0);
    vec4 t11 = (c < 4) ? texelFetch(uCsm2Map0, c11, 0) : texelFetch(uCsm2Map1, c11, 0);
    return vec4(dot(t00, m), dot(t10, m), dot(t01, m), dot(t11, m));
#endif
}

// 接收面在光空间一个纹素上的深度梯度（米 / 纹素，沿 uv.x / uv.y 正方向）。
vec2 csm2ReceiverSlope(vec3 N, float texel_w) {
    vec3 bx = normalize(vec3(uCsm2DepthVP[0][0], uCsm2DepthVP[1][0], uCsm2DepthVP[2][0]));
    vec3 by = normalize(vec3(uCsm2DepthVP[0][1], uCsm2DepthVP[1][1], uCsm2DepthVP[2][1]));
    vec3 bz = normalize(vec3(uCsm2DepthVP[0][2], uCsm2DepthVP[1][2], uCsm2DepthVP[2][2]));
    float nz = dot(N, bz);
    // N·深度轴→0（掠射）时斜率的解析式会病态；clamp 分母（|N·L| 下限 0.05）。
    if (abs(nz) < 0.05) {
        nz = (nz < 0.0) ? -0.05 : 0.05;
    }
    return -texel_w * vec2(dot(N, bx), dot(N, by)) / nz;
}
)glsl";

// 12 点黄金角螺旋采点（R = 2 纹素，写死；与旧 ShadowPcfConfig 默认同一组参数）。
// 采点偏移由同一公式在 CPU 算好后抄此处常量（i 顺序一致）：
//   r_i = R·sqrt((i+0.5)/N)，θ_i = i·(2π/φ² ≈ 2.39996323)
inline constexpr const char* kCsmV2PcfGlsl = R"glsl(
// 级联间混合带宽度（占该级跨度比例；写死，与 interface/csm_v2.h 的 kCsmV2BlendFraction 同值）。
const float kCsm2BlendFraction = 0.2;
const vec2 kCsm2PcfOffsets[12] = vec2[12](
    vec2(0.408248, 0.000000),
    vec2(-0.521399, 0.477644),
    vec2(0.079808, -0.909376),
    vec2(0.657189, 0.857187),
    vec2(-1.206023, -0.213328),
    vec2(1.142450, -0.726733),
    vec2(-0.382127, 1.421494),
    vec2(-0.728758, -1.403179),
    vec2(1.581113, 0.577420),
    vec2(-1.644885, 0.678985),
    vec2(0.792943, -1.694474),
    vec2(0.585965, 1.868148)
);

// 单 tap：2×2 compare-then-filter（对 visibility 双线性，不是对深度插值）。
// 四角各自用纹素中心外推接收面深度（receiver-plane bias）+ 各自 eps 后二值比较，
// 再按连续坐标的小数权重加权。与旧 PCF 的 pcfTapShadow 是同一数学。
float csm2TapShadow(int c, vec2 uv, float cur, vec2 slope, float texel_w,
                    vec2 offset_texels) {
    vec2 pos = uv / uCsm2TexelStep;
    vec2 p = pos + offset_texels;
    vec2 u = p - 0.5;
    ivec2 i0 = ivec2(floor(u));
    vec2 f = u - vec2(i0);
    vec4 w = vec4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y),
                  (1.0 - f.x) * f.y, f.x * f.y);
    vec4 d = csm2Gather4(c, p * uCsm2TexelStep);
    // 偏移从片元自身纹素坐标 pos 起算（与旧 pcfTapShadow 同口径；不是从 tap 位移后的 p）。
    vec2 d00 = vec2(i0) + 0.5 - pos;
    vec2 d10 = vec2(i0 + ivec2(1, 0)) + 0.5 - pos;
    vec2 d01 = vec2(i0 + ivec2(0, 1)) + 0.5 - pos;
    vec2 d11 = vec2(i0 + ivec2(1, 1)) + 0.5 - pos;
    float cur00 = cur + dot(d00, slope);
    float cur10 = cur + dot(d10, slope);
    float cur01 = cur + dot(d01, slope);
    float cur11 = cur + dot(d11, slope);
    float eps00 = JpovShadowDepthCompareEps(cur00, texel_w) * uShadowDepthTolGain;
    float eps10 = JpovShadowDepthCompareEps(cur10, texel_w) * uShadowDepthTolGain;
    float eps01 = JpovShadowDepthCompareEps(cur01, texel_w) * uShadowDepthTolGain;
    float eps11 = JpovShadowDepthCompareEps(cur11, texel_w) * uShadowDepthTolGain;
    float s00 = (cur00 <= d.x + eps00) ? 1.0 : 0.0;
    float s10 = (cur10 <= d.y + eps10) ? 1.0 : 0.0;
    float s01 = (cur01 <= d.z + eps01) ? 1.0 : 0.0;
    float s11 = (cur11 <= d.w + eps11) ? 1.0 : 0.0;
    return w.x * s00 + w.y * s10 + w.z * s01 + w.w * s11;
}

// 单级联 PCF：shadow ∈ [0,1]（1 = 受照），covered = 1 表示世界坐标在该级联 uv 覆盖内。
void csm2PcfCascade(int c, vec3 wp, vec3 N, out float shadow, out float covered) {
    vec4 lsp = uCsm2VP[c] * vec4(wp, 1.0);
    vec3 ndc = lsp.xyz / lsp.w;
    vec2 uv = ndc.xy * 0.5 + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        shadow = 0.0;
        covered = 0.0;
        return;
    }
    vec4 dpos = uCsm2DepthVP * vec4(wp, 1.0);
    float cur = dpos.z / dpos.w;
    vec2 slope = csm2ReceiverSlope(N, uCsm2TexelWorld[c]);
    float s = 0.0;
    for (int i = 0; i < 12; ++i) {
        s += csm2TapShadow(c, uv, cur, slope, uCsm2TexelWorld[c], kCsm2PcfOffsets[i]);
    }
    shadow = s / 12.0;
    covered = 1.0;
}

// 级联间混合权重（与旧 CSM 同一口径：边界附近 ±b 的 smoothstep 互补权重，
// b = kCsm2BlendFraction × 该级跨度；区间内的权重和为 1）。
float csm2CascadeWeight(int i, float dist) {
    float n = (i == 0) ? uCameraNear : uCsm2Ranges[i - 1];
    float f = uCsm2Ranges[i];
    float b = kCsm2BlendFraction * (f - n);
    float wlo = (i > 0) ? smoothstep(n - b, n + b, dist) : 1.0;
    float whi = (i < uCsm2CascadeCount - 1)
        ? (1.0 - smoothstep(f - b, f + b, dist)) : 1.0;
    return wlo * whi;
}

// PBR 消费入口：按片元视深选级 + 混合 + 末尾 fade。返回 1 = 完全受照。
float Csm2ShadowPcf(vec3 world_pos, vec3 N, float frag_dist) {
    if (uCsm2CascadeCount <= 0) {
        return 1.0;
    }
    if (frag_dist >= uCsm2FadeEnd) {
        return 1.0;
    }
    float wsum = 0.0;
    float wshadow = 0.0;
    for (int i = 0; i < 8; ++i) {
        if (i >= uCsm2CascadeCount) {
            break;
        }
        float w = csm2CascadeWeight(i, frag_dist);
        if (w <= 1e-5) {
            continue;
        }
        float s;
        float cv;
        csm2PcfCascade(i, world_pos, N, s, cv);
        float cw = w * cv;
        wsum += cw;
        wshadow += cw * s;
    }
    float shadow = (wsum > 1e-5) ? (wshadow / wsum) : 1.0;
    float fade = 1.0 - clamp((frag_dist - uCsm2FadeStart)
                             / max(uCsm2FadeEnd - uCsm2FadeStart, 1e-5), 0.0, 1.0);
    return mix(1.0, shadow, fade);
}
)glsl";

inline constexpr const char* kCsmV2SingleTapGlsl = R"glsl(
// 单级联单次采样（fog / strip / water；无 PCF，固定 1.5·texel 偏置与旧 CsmTap 同口径）。
float Csm2ShadowOneTap(vec3 wp, float dist) {
    if (uCsm2CascadeCount <= 0) {
        return 1.0;
    }
    if (dist >= uCsm2FadeEnd) {
        return 1.0;
    }
    int c = uCsm2CascadeCount - 1;
    for (int i = 0; i < 8; ++i) {
        if (i < uCsm2CascadeCount && dist <= uCsm2Ranges[i]) {
            c = i;
            break;
        }
    }
    vec4 lsp = uCsm2VP[c] * vec4(wp, 1.0);
    vec3 ndc = lsp.xyz / lsp.w;
    vec2 uv = ndc.xy * 0.5 + 0.5;
    float s = 1.0;
    if (uv.x >= 0.0 && uv.x <= 1.0 && uv.y >= 0.0 && uv.y <= 1.0) {
        vec4 dpos = uCsm2DepthVP * vec4(wp, 1.0);
        float cur = dpos.z / dpos.w;
        cur -= max(0.01, 1.5 * uCsm2TexelWorld[c]);
        s = (cur <= csm2SampleNearest(c, uv)) ? 1.0 : 0.0;
    }
    float fade = 1.0 - clamp((dist - uCsm2FadeStart)
                             / max(uCsm2FadeEnd - uCsm2FadeStart, 1e-5), 0.0, 1.0);
    return mix(1.0, s, fade);
}
)glsl";

}  // namespace jpov

#endif  // JPOV_SRC_CSM_V2_CSM_V2_SHADOW_GLSL_H_
