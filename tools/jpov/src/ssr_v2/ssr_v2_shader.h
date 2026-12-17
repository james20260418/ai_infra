// JPOV SSR V2 —— Hi-Z 加速的屏幕空间反射（Phase 2）的 GLSL。
//
// 与 V1（src/ssr/ssr_shader.h）**并列**：V1 走「降采样 → 分段并行 DDA → 滤波 → 升采样」；
// V2 不做升降采样，全分辨率 **N=1**，用 Hi-Z 金字塔（min-max）做 stackless 逐层遍历。
//
// 四份 FS（后两份拼在 kSsrCommonGlsl 之后，共用 V1 的射线反构 / 判据 / 朝向判据）：
//   kSsrV2SeedFs          —— level 0：每 texel 的 [front=w_cell, back=min(三源)]（RG32F）
//   kSsrV2DownsampleFs    —— level L：2×2 取 front=max、back=min（**只聚合非空 texel**）
//   kSsrV2TraceFs         —— 每 SSR 像素一条射线：stackless Hi-Z 遍历 + resolve（取色 + A）
//   kSsrV2BudgetFeatherFs —— trace 之后：把 type=4（预算耗尽）布尔掩码做同面黄金角柔边，
//                            乘进 A（替代按迭代数衰减——后者在 Hi-Z 下是块量化，会出格纹）
//
// 判据不变（与 V1 SsrCellHit 同式；level 0 的 [back, front] 就是该 texel 的柱体）：
//   区间 [w_in, w_out] ∩ [back, front] ≠ ∅  ⇒ 可能命中
//   → coarse 层只回答"可能命中"（降层细看）；只有 level 0 才做朝向判据 / 记 s_mid。
//
// ⚠️ 与 ssr_shader.h 的耦合：kSsrCommonGlsl 里的 SsrCellHit / SsrHitFacing / SsrBuildRay
//    等等**逐字复用**，不在这里复制。改判据只改那一份。

#ifndef JPOV_SRC_SSR_V2_SSR_V2_SHADER_H_
#define JPOV_SRC_SSR_V2_SSR_V2_SHADER_H_

namespace jpov {

// Hi-Z 最多几层（level 0 = 全分辨率；每级 ceil(/2)）。13 层覆盖到 4096 像素。
// 必须与 ssr_v2_renderer.cc 的采样器 if 链 / 槽位数一致。
inline constexpr int kSsrV2MaxHiZLevels = 13;

// ── level 0 建塔：front = w_cell，back = min(同面并集, c·T, t_min) ──
//
// 与 ssr_shader.h::SsrCellHit 的三源完全同式（三者都只往远处扩 ⇒ 取 min）：
//   c·T    的 far 端 = w/(1+c)
//   t_min  的 far 端 = w/(1+t·w)
//   同面并集          = texelFetch(uSlabBack).r（0 = 没信息，忽略）
// 这样 level 0 的 [back, front] 就是那一格的柱体 ⇒ 判据逐字等价。
inline constexpr const char* kSsrV2SeedFs = R"glsl(
uniform sampler2D uW;          // 源 w = 1/z（R32F；0 = 天空）
uniform sampler2D uSlabBack;   // 同面并集柱体 back（R32F；0 = 没信息）
uniform float uThicknessC;     // c = N_px · θ_px
uniform float uMinThickness;   // 米
layout(location = 0) out vec2 FragFB;

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    float w = texelFetch(uW, p, 0).r;
    if (!(w > 0.0)) {
        FragFB = vec2(0.0, 0.0);   // 空 texel：front = 0 是唯一的"空"表示
        return;
    }
    float back = w / (1.0 + uThicknessC);
    float back_tmin = w / (1.0 + uMinThickness * w);
    back = min(back, back_tmin);
    float slab = texelFetch(uSlabBack, p, 0).r;
    if (slab > 0.0) {
        back = min(back, slab);
    }
    FragFB = vec2(w, back);
}
)glsl";

// ── level L（2×2 → 1）：front = max(front)，back = min(back) ──
//
// ⚠️ 空 texel（front = 0）**不能**参与 min(back) 聚合：
//   前端为 0 的 texel 若把 back 也当 0 取 min ⇒ 整块 back 变 0 ⇒ 任何射线都"重叠"
//    ⇒ 处处降层、退化成逐像素 DDA（而且看起来像"没加速"）。只聚合 front > 0 的子块。
// 全空块 ⇒ 输出 (0, 0)（= 没有几何）。
inline constexpr const char* kSsrV2DownsampleFs = R"glsl(
uniform sampler2D uHiZPrev;
uniform ivec2 uPrevDim;
layout(location = 0) out vec2 FragFB;

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec2 fb = vec2(0.0, 1.0e30);
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            ivec2 q = min(p * 2 + ivec2(i, j), uPrevDim - 1);
            vec2 child = texelFetch(uHiZPrev, q, 0).rg;
            if (child.x > 0.0) {
                fb.x = max(fb.x, child.x);
                fb.y = min(fb.y, child.y);
            }
        }
    }
    if (!(fb.x > 0.0)) {
        fb = vec2(0.0, 0.0);
    }
    FragFB = fb;
}
)glsl";

// ── trace + resolve：每 SSR 像素一条射线（N=1）──
//
// 遍历状态只有 (sigma, level)。**不是 DFS / 不需要栈**：射线是一条一维路径，
// sigma 单调前进，level 每步只 ±1 —— 这就是 Lumen 所说的 "stackless walk"。
//
//   ① 当前层格子：c = floor(pos / 2^level)，s_out = 离开本格（x/y 边界 + ray.exit）
//   ② 取本格 [back, front]；与射线在本格内的 w 区间求交
//   ③ 无重叠  ⇒ 跳过整格（sigma = s_out），**升层**（level+1）
//      有重叠  ⇒ 降至 level 0 细看（**不前进**；level>0 时 level-1）
//      level 0 有重叠 ⇒ 已是最细粒度 = 命中（再做朝向判据）
//   ④ 迭代次数硬上限 uMaxIterations ⇒ 每像素最坏时间受限（最坏 s_span 远小于逐像素预算）
//
// 跨格防卡死：每次跨格后 sigma 加 SsrV2AdvanceEps（绝对下限 1e-4、并随 sigma 相对放大）。
// 否则 floor 的浮点误差会把射线判回同一格（jpgrenier 的 cell-crossing bug）⇒ s_out 不推进
// ⇒ 迭代全烧在一个格子上（长得像"掠射退化成 DDA"，其实是 bug）。
// ⚠️ 必须有相对项：pos = s0 + dir*sigma 在 sigma≈1e3 时 ulp≈1.5e-4，固定 1e-4 会被舍入吃掉。
inline constexpr const char* kSsrV2TraceFs = R"glsl(
uniform sampler2D uColor;     // 源颜色（命中取色）
uniform sampler2D uHiZ0;
uniform sampler2D uHiZ1;
uniform sampler2D uHiZ2;
uniform sampler2D uHiZ3;
uniform sampler2D uHiZ4;
uniform sampler2D uHiZ5;
uniform sampler2D uHiZ6;
uniform sampler2D uHiZ7;
uniform sampler2D uHiZ8;
uniform sampler2D uHiZ9;
uniform sampler2D uHiZ10;
uniform sampler2D uHiZ11;
uniform sampler2D uHiZ12;
uniform float uGrazingFadeStart;
uniform float uGrazingFadeEnd;
uniform float uFadeBudget;
uniform float uFadeEdge;
uniform float uFadeHitEdge;
uniform int uMaxLevel;        // 允许升到的最高层（0 = 只走 level 0 = 等价逐像素 DDA）
uniform int uMaxIterations;   // 每像素迭代硬上限

layout(location = 0) out vec4 FragRadiance;   // rgb = 命中辐亮度，a = 覆盖率 A
layout(location = 1) out uint FragBackface;   // bit0 = 本次命中是背面命中
layout(location = 2) out float FragHitDist;   // P→Q 世界距离（米；未命中 0）
layout(location = 3) out uint FragType;       // SsrResultType：0=None 1=Hit 2=Sky 3=Offscreen 4=Exhausted

// 跨格时加的推进量（SSR 像素）。取 max(绝对下限, 相对下限)：
//   ⚠️ 只用固定 1e-4 不够 —— pos = s0 + dir*sigma 在 sigma ~ 1e3 时 ulp ≈ 1.5e-4，
//   固定 eps 会被加法舍入吃掉 ⇒ 下一次 floor 仍落在旧格 ⇒ 对负方向射线
//   sx/sy 算出 0 ⇒ s_out == sigma ⇒ 卡死（本次实测：10828 像素因此直接 break → 丢命中）。
float SsrV2AdvanceEps(float sigma) {
    return max(1.0e-4, abs(sigma) * 2.0e-6);
}

// ── A 的淡出 ──
// 贴边 P/Q 与掠射 kappa 与 ssr_shader.h::kSsrResolveFs 逐字同式；
// **不带 s_span 预算淡出**（uFadeBudget 由宿主固定为 0）。
// Phase 2 的预算衰减不在 resolve：改由后置一趟「预算耗尽掩码的同面黄金角柔边」
// 完成（见文件末尾的 kSsrV2BudgetFeatherFs）——按迭代数做逐像素衰减会在 Hi-Z 下
// 被粗块粒度量化成格子纹（2026-12-17 Danis 实测）。
float SsrV2FadeWeight(float remain_px, float width_px) {
    if (!(width_px > 0.0)) {
        return 1.0;
    }
    float t = clamp(remain_px / width_px, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

float SsrV2DistToEdge(vec2 p) {
    return min(min(p.x, uRes.x - p.x), min(p.y, uRes.y - p.y));
}

float SsrV2HitConfidence(SsrRay ray, float s) {
    float a = SsrV2FadeWeight(uMaxRayPixels - s, uFadeBudget);
    if (uFadeEdge > 0.0) {
        a *= SsrV2FadeWeight(SsrV2DistToEdge(ray.s0), uFadeEdge);
    }
    if (uFadeHitEdge > 0.0) {
        a *= SsrV2FadeWeight(SsrV2DistToEdge(ray.s0 + ray.dir * s), uFadeHitEdge);
    }
    return a;
}

vec3 SsrV2ViewPosAt(vec2 px_pos, float w) {
    vec2 ndc = (px_pos / uRes) * 2.0 - 1.0;
    return vec3(ndc.x * uAspect * uTanHalf, ndc.y * uTanHalf, -1.0) * (1.0 / w);
}

// 取第 level 层的 [front, back]。GLSL 330 不能动态索引 sampler 数组 ⇒ if 链。
vec2 SsrV2HiZAt(int level, ivec2 c) {
    if (level == 1) {
        return texelFetch(uHiZ1, c, 0).rg;
    }
    if (level == 2) {
        return texelFetch(uHiZ2, c, 0).rg;
    }
    if (level == 3) {
        return texelFetch(uHiZ3, c, 0).rg;
    }
    if (level == 4) {
        return texelFetch(uHiZ4, c, 0).rg;
    }
    if (level == 5) {
        return texelFetch(uHiZ5, c, 0).rg;
    }
    if (level == 6) {
        return texelFetch(uHiZ6, c, 0).rg;
    }
    if (level == 7) {
        return texelFetch(uHiZ7, c, 0).rg;
    }
    if (level == 8) {
        return texelFetch(uHiZ8, c, 0).rg;
    }
    if (level == 9) {
        return texelFetch(uHiZ9, c, 0).rg;
    }
    if (level == 10) {
        return texelFetch(uHiZ10, c, 0).rg;
    }
    if (level == 11) {
        return texelFetch(uHiZ11, c, 0).rg;
    }
    if (level == 12) {
        return texelFetch(uHiZ12, c, 0).rg;
    }
    return texelFetch(uHiZ0, c, 0).rg;
}

// 块判据：射线在块内的 w 区间与块的 [back, front] 有交集。
// level 0 时 block == 该 texel 的柱体 ⇒ 与 SsrCellHit 逐字等价（见 ssr_v2_shader.h 顶部）。
bool SsrV2BlockHit(float w_in, float w_out, vec2 fb) {
    float w_min = min(w_in, w_out);
    float w_max = max(w_in, w_out);
    if (!(w_min > 0.0) || !(fb.x > 0.0)) {
        return false;
    }
    if (w_min > fb.x) {
        return false;   // 整段在块的前方
    }
    return w_max >= fb.y;   // 与 [back, front] 重叠
}

void main() {
    ivec2 px = ivec2(gl_FragCoord.xy);
    uint type = 0u;            // 0 = 不发射线 / 无候选；1 = 命中；2 = 天空；3 = 出屏；4 = 预算耗尽
    vec3 rgb = vec3(0.0);
    float a_out = 0.0;
    float hit_dist_out = 0.0;
    bool is_backface = false;

    float w_q = texelFetch(uQueryW, px, 0).r;
    bool query_ok = SsrHasDepth(w_q) && !(SsrRoughnessAt(px) > uRoughnessCutoff);
    if (query_ok) {
        SsrRay ray;
        if (!SsrBuildRay(px, ray)) {
            type = 3u;   // 整条射线在屏幕外
        } else {
            // ── stackless Hi-Z 遍历 ──
            float best = uSentinel;
            float backface = -1.0;   // 最早的背面命中候选（<0 = 没有）
            float sigma = ray.enter;
            int level = 0;

            // 起点格跳过（同 V1）：σ=0 时射线起点落在反射体自己的柱子里，否则立刻命中自己。
            // 只前进一格，不判定。
            if (sigma <= 0.0) {
                vec2 pos0 = ray.s0;
                ivec2 c0 = ivec2(floor(pos0));
                float sx0 = 1.0e30;
                float sy0 = 1.0e30;
                if (ray.dir.x > 1.0e-9) {
                    sx0 = (float(c0.x + 1) - pos0.x) / ray.dir.x;
                } else if (ray.dir.x < -1.0e-9) {
                    sx0 = (float(c0.x) - pos0.x) / ray.dir.x;
                }
                if (ray.dir.y > 1.0e-9) {
                    sy0 = (float(c0.y + 1) - pos0.y) / ray.dir.y;
                } else if (ray.dir.y < -1.0e-9) {
                    sy0 = (float(c0.y) - pos0.y) / ray.dir.y;
                }
                float s_out0 = min(sigma + min(sx0, sy0), ray.exit);
                if (s_out0 > sigma) {
                    sigma = s_out0 + SsrV2AdvanceEps(s_out0);
                }
            }

            for (int iter = 0; iter < uMaxIterations; ++iter) {
                if (!(sigma < ray.exit)) {
                    break;
                }
                int size = 1 << level;
                vec2 pos = ray.s0 + ray.dir * sigma;
                ivec2 c = ivec2(floor(pos / float(size)));
                ivec2 dim = ivec2((int(uRes.x) + size - 1) / size,
                                  (int(uRes.y) + size - 1) / size);
                if (c.x < 0 || c.y < 0 || c.x >= dim.x || c.y >= dim.y) {
                    break;
                }
                float sx = 1.0e30;
                float sy = 1.0e30;
                if (ray.dir.x > 1.0e-9) {
                    sx = (float(c.x + 1) * float(size) - pos.x) / ray.dir.x;
                } else if (ray.dir.x < -1.0e-9) {
                    sx = (float(c.x) * float(size) - pos.x) / ray.dir.x;
                }
                if (ray.dir.y > 1.0e-9) {
                    sy = (float(c.y + 1) * float(size) - pos.y) / ray.dir.y;
                } else if (ray.dir.y < -1.0e-9) {
                    sy = (float(c.y) * float(size) - pos.y) / ray.dir.y;
                }
                float s_out = min(min(sigma + sx, sigma + sy), ray.exit);
                if (!(s_out > sigma)) {
                    // 数值兜底：强制推进一点点再继续（不应进入；迭代上限兜底）
                    sigma += SsrV2AdvanceEps(sigma);
                    continue;
                }

                vec2 fb = SsrV2HiZAt(level, c);
                float w_in = SsrWAt(ray, sigma);
                float w_out = SsrWAt(ray, s_out);
                bool hit_possible = SsrV2BlockHit(w_in, w_out, fb);

                if (!hit_possible) {
                    sigma = s_out + SsrV2AdvanceEps(s_out);
                    level = min(level + 1, uMaxLevel);
                    continue;
                }
                if (level > 0) {
                    level -= 1;   // 降层细看（不前进）
                    continue;
                }
                // level 0 且区间重叠 ⇒ 该 texel 命中。s 取格内中点（同 V1）。
                float s_mid = 0.5 * (sigma + s_out);
                if (SsrHitFacing(ray.d3, c)) {
                    best = s_mid;
                    break;
                }
                if (backface < 0.0) {
                    backface = s_mid;
                }
                sigma = s_out + SsrV2AdvanceEps(s_out);
            }

            // 正面命中优先；整段都没有正面命中时，报最早的背面命中（与 V1 同一编码）。
            if (!(best < uSentinel * 0.5) && backface >= 0.0) {
                best = backface + kSsrBackfaceBias;
            }

            // ── resolve（与 ssr_shader.h::kSsrResolveFs 同式）──
            bool have_hit = best < uSentinel * 0.5;
            is_backface = have_hit && best >= kSsrBackfaceBias;
            if (!have_hit) {
                vec2 vp;
                if (!SsrVanishingPoint(ray.d3, vp) ||
                    vp.x < 0.0 || vp.y < 0.0 || vp.x >= uRes.x || vp.y >= uRes.y) {
                    type = 3u;   // kOffscreen
                } else {
                    ivec2 vpi = clamp(ivec2(vp), ivec2(0), ivec2(uRes) - 1);
                    // 灭点处没有深度数据 = 反射方向真的指向天空；有几何 = 没撞到（预算不足）。
                    type = SsrHasDepth(texelFetch(uSrcW, vpi, 0).r) ? 4u : 2u;
                }
            } else {
                float s = clamp(is_backface ? (best - kSsrBackfaceBias) : best,
                                ray.enter, ray.exit);
                vec2 pos = ray.s0 + ray.dir * s;
                rgb = texture(uColor, pos / uRes).rgb;
                type = 1u;
                // A：不含 s_span 预算淡出；预算衰减由后置的「预算耗尽掩码柔边」做
                a_out = SsrV2HitConfidence(ray, s);

                float w_hit = SsrWAt(ray, s);
                vec3 Pv = vec3(0.0);
                vec3 Qv = vec3(0.0);
                if (w_hit > 0.0 && w_q > 0.0) {
                    Pv = SsrV2ViewPosAt(vec2(px) + 0.5, w_q);
                    Qv = SsrV2ViewPosAt(pos, w_hit);
                    hit_dist_out = length(Qv - Pv);
                }

                // 掠射淡出（与 V1 同式）：kappa = cos(θ_mirror)/cos(θ_primary)
                if (uGrazingFadeEnd > uGrazingFadeStart) {
                    ivec2 hcell = clamp(ivec2(pos), ivec2(0), ivec2(uRes) - 1);
                    vec3 nq = SsrNormalOf(texelFetch(uSrcNormal, hcell, 0));
                    if (w_hit > 0.0 && w_q > 0.0 && dot(nq, nq) > 0.5) {
                        vec3 np = SsrNormalOf(texelFetch(uQueryNormal, px, 0));
                        vec3 eye_m = 2.0 * dot(np, Pv) * np;
                        vec3 Vp = normalize(Qv);
                        vec3 Vm = normalize(Qv - eye_m);
                        float cp = abs(dot(nq, Vp));
                        float cm = abs(dot(nq, Vm));
                        float kappa = cm / max(cp, 1.0e-3);
                        a_out *= 1.0 - smoothstep(uGrazingFadeStart, uGrazingFadeEnd, kappa);
                    }
                }
            }
        }
    }

    FragRadiance = vec4(rgb, a_out);
    FragBackface = (type == 1u && is_backface) ? 1u : 0u;
    FragHitDist = hit_dist_out;
    FragType = type;
}
)glsl";

// ── 预算耗尽掩码的同面黄金角柔边（Phase 2 的 A 预算衰减）──
//
// 为什么不用「迭代次数淡出」：Hi-Z 的迭代数被粗块粒度量化（相邻像素成块阶梯），
// 拿它当 A 的乘子会在画面上织出格子纹（2026-12-17 Danis 实测）。
// 改用它：trace 已经输出 type=4（Exhausted：没命中、且灭点落在几何上 = 预算/搜索失败）。
// 这个布尔掩码是像素级的（“喷雾状”但不呈块）。用一圈同面（引导深度+法线）的
// 黄金角（Vogel）螺旋采样把它柔化：得到 M = 局部邻居里耗尽的加权比例；
// 命中像素的 A *= 1 − M。于是「预算边界」被抹成一条连续渐变带，
// 不再有格子，也不需要 TAA（纯空间、确定性）。
//
// 每像素把螺旋按 interleaved gradient noise 旋转一下，避免所有像素用同一朝向
// 的核导致规则斑驳。采样数固定 64（16 实测 M 的估计噪声偏大 → A 出细噪点）；
// 引导阈值与 SsrFilter 相同（深度 0.15 / 法线 0.85）。
// 这些不进旋钮——旋钮只有半径（宿主传 uRadiusPx）。
inline constexpr const char* kSsrV2BudgetFeatherFs = R"glsl(
uniform sampler2D uRefl;      // trace 输出 RGBA32F
uniform usampler2D uType;     // R8UI：1 = 命中，4 = 预算耗尽
uniform int uRadiusPx;        // 柔边半径（SSR 像素）；≤ 0 等价于关（宿主不跑这趟）
uniform float uGuideDepthTol; // 同面软权尺度（相对残差，同 SsrFilter）
uniform float uGuideCosMin;   // 同面硬门限（法线 cos）

layout(location = 0) out vec4 FragColor;

// 每像素的 1/z 梯度（与 ssr_filter.cc 的 SsrWGrad 同式；uQueryW = 查询面深度）
vec2 SsrV2FeatherGrad(ivec2 p, float w_c) {
    ivec2 hi = ivec2(uRes) - 1;
    vec2 g;
    float wx1 = texelFetch(uQueryW, clamp(p + ivec2(1, 0), ivec2(0), hi), 0).r;
    if (wx1 > 0.0) {
        g.x = wx1 - w_c;
    } else {
        float wx0 = texelFetch(uQueryW, clamp(p - ivec2(1, 0), ivec2(0), hi), 0).r;
        g.x = (wx0 > 0.0) ? (w_c - wx0) : 0.0;
    }
    float wy1 = texelFetch(uQueryW, clamp(p + ivec2(0, 1), ivec2(0), hi), 0).r;
    if (wy1 > 0.0) {
        g.y = wy1 - w_c;
    } else {
        float wy0 = texelFetch(uQueryW, clamp(p - ivec2(0, 1), ivec2(0), hi), 0).r;
        g.y = (wy0 > 0.0) ? (w_c - wy0) : 0.0;
    }
    return g;
}

// 邻居 q 的同面权重（与 ssr_filter.cc 的 SsrGuideWeight 同式；0 = 跨面）
float SsrV2FeatherWeight(ivec2 p, ivec2 q, float w_c, vec2 gw, vec3 n_c) {
    float w_n = texelFetch(uQueryW, q, 0).r;
    if (!(w_n > 0.0)) {
        return 0.0;
    }
    float nw = 1.0;
    vec3 n_raw = texelFetch(uQueryNormal, q, 0).xyz;
    if (dot(n_raw, n_raw) > 0.25) {
        float c = dot(n_c, normalize(n_raw));
        if (c < uGuideCosMin) {
            return 0.0;
        }
        nw = c;
    }
    float pred = w_c + dot(gw, vec2(q - p));
    float rel = SsrRelResidual(pred, w_n);
    if (rel > 4.0 * uGuideDepthTol) {
        return 0.0;
    }
    return SsrRangeWeight(rel, uGuideDepthTol) * nw;
}

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec4 refl = texelFetch(uRefl, p, 0);
    if (!(uRadiusPx > 0)) {
        FragColor = refl;
        return;
    }
    float w_c = texelFetch(uQueryW, p, 0).r;
    vec3 n_c = SsrNormalOf(texelFetch(uQueryNormal, p, 0));
    vec2 gw = SsrV2FeatherGrad(p, w_c);

    // 中心也计入（权重 1）；i = 0..N−1 走一圈 Vogel 螺旋。
    float sum_w = 1.0;
    float sum_m = (texelFetch(uType, p, 0).r == 4u) ? 1.0 : 0.0;

    // 逐像素旋转：interleaved gradient noise（Jimenez），去规则性斑驳。
    float rot = 6.28318530718 *
                fract(52.9829189 * fract(0.06711056 * float(p.x) + 0.00583715 * float(p.y)));
    const int kN = 64;
    for (int i = 0; i < kN; ++i) {
        float fi = (float(i) + 0.5) / float(kN);
        float r = sqrt(fi) * float(uRadiusPx);
        float th = float(i) * 2.399963229728653 + rot;   // 黄金角
        vec2 off = vec2(cos(th), sin(th)) * r;
        ivec2 q = clamp(ivec2(floor(vec2(p) + 0.5 + off)), ivec2(0), ivec2(uRes) - 1);
        float wq = SsrV2FeatherWeight(p, q, w_c, gw, n_c);
        if (!(wq > 0.0)) {
            continue;
        }
        float m = (texelFetch(uType, q, 0).r == 4u) ? 1.0 : 0.0;
        sum_w += wq;
        sum_m += wq * m;
    }
    float m_soft = (sum_w > 0.0) ? clamp(sum_m / sum_w, 0.0, 1.0) : 0.0;
    FragColor = vec4(refl.rgb, clamp(refl.a, 0.0, 1.0) * (1.0 - m_soft));
}
)glsl";

}  // namespace jpov

#endif  // JPOV_SRC_SSR_V2_SSR_V2_SHADER_H_
