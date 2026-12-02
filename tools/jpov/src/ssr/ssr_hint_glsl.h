// JPOV SSR hint 细化（"喷雾"）—— GLSL 片段。
//
// 拼装位置：`#version` + 同面数学 + **升采样的 head（uniform + ZView 等辅助）** +
//           **本文件** + 升采样的 main。所以本块可以直接用 head 里的 uFullRes / uSsrRes /
//           uScale / uNear / uFar / uQueryDepth / uDownW / uDownNormal / ZView。
//
// 设计：docs/jpov_ssr_hint_design.md；CPU 参照：src/ssr/ssr_hint_math.h（同式）。
//
// 语义（三句话，别记错）：
//   ① 只覆盖 **L**：`A`（覆盖率）与 `backface` 由调用方原样保留。
//   ② 射线方向用**低分辨率法线**（最近邻）⇒ 只有"起点沿视线错开 Δz"这一种误差。
//   ③ 命中判据 = march 的三行判据，**但不含同面并集柱体**（柱体只存在于 SSR 分辨率；
//      缺它只会让柱子更薄 ⇒ 更少命中 ⇒ 更保守，方向是安全的）。

#ifndef JPOV_SRC_SSR_SSR_HINT_GLSL_H_
#define JPOV_SRC_SSR_SSR_HINT_GLSL_H_

namespace jpov {

inline constexpr const char* kSsrHintGlsl = R"glsl(
uniform int   uHintEnabled;      // 0 = 整块跳过（uniform 分支）
uniform float uHintRadius;       // r，单位 = SSR texel（全分辨率半径 = r·N）
uniform float uHintSpreadFade;   // ≥ 0：spread ≥ 它×ρ ⇒ alpha 0；0 = 关闭（硬覆盖）
uniform sampler2D uHitUv;        // SSR 分辨率 RG32F：xy = Q 的 uv；x < 0 = 无命中
uniform sampler2D uSrcColor;     // 全分辨率 RGBA16F（纯辐亮度，未加雾/未 tonemap）
uniform sampler2D uSrcDepth;     // 全分辨率 R32F 窗口深度（1 = 无数据）
uniform sampler2D uSrcNormal;    // 全分辨率 RGBA16F（rgb = 视空间法线，a = 掩码）
uniform float uTanHalfFovY;
uniform float uAspect;
uniform float uMaxDistance;      // 米（与 uFar 取 min 后使用）
uniform float uThicknessC;       // 世界厚度系数：T = max(c·z, uMinThickness)
uniform float uMinThickness;     // 米

const int kHintMaxSpans = 4;     // P 核最多 4 个 ⇒ 最多 4 条单连通 s 区间
const int kHintMaxSteps = 96;    // 硬上限（r=4、N=4 时上界 4·2ρ = 128，留足）

// 圆盘 ∩ 射线 ⇒ s 区间。与 ssr_hint_math.h::HintDiskSpan 同式。
bool SsrHintDiskSpan(vec2 s0, vec2 dir, float span, vec2 center, float radius,
                     out float lo, out float hi) {
    vec2 d = center - s0;
    float t = dot(d, dir);
    float h2 = dot(d, d) - t * t;
    float r2 = radius * radius;
    if (!(h2 < r2)) {
        return false;
    }
    float h = sqrt(r2 - h2);
    lo = max(t - h, 0.0);
    hi = min(t + h, span);
    return hi > lo;
}

// 插入排序（n ≤ 4，按 lo 升序）。与 HintMergeSpans 的前半段同式。
void SsrHintSortSpans(inout vec2 iv[kHintMaxSpans], int n) {
    for (int i = 1; i < n; ++i) {
        vec2 key = iv[i];
        int j = i - 1;
        while (j >= 0 && iv[j].x > key.x) {
            iv[j + 1] = iv[j];
            --j;
        }
        iv[j + 1] = key;
    }
}

// 排序 + 合并（重叠或间隙 ≤ gap 合成一条）。与 ssr_hint_math.h::HintMergeSpans 同式。
int SsrHintMergeSpans(inout vec2 iv[kHintMaxSpans], int n, float gap,
                      out vec2 out_iv[kHintMaxSpans]) {
    SsrHintSortSpans(iv, n);
    int m = 0;
    for (int i = 0; i < n; ++i) {
        if (m > 0 && iv[i].x <= out_iv[m - 1].y + gap) {
            out_iv[m - 1].y = max(out_iv[m - 1].y, iv[i].y);
        } else {
            out_iv[m] = iv[i];
            ++m;
        }
    }
    return m;
}

// 当前格内的出口 σ（DDA 的最小正交点距离）。分量为 0 的轴不设限。
float SsrHintCellExit(vec2 pos, vec2 dir) {
    vec2 frac = pos - floor(pos);
    float tx = 1.0e30;
    float ty = 1.0e30;
    if (dir.x > 1.0e-6) {
        tx = (1.0 - frac.x) / dir.x;
    } else if (dir.x < -1.0e-6) {
        tx = -frac.x / dir.x;
    }
    if (dir.y > 1.0e-6) {
        ty = (1.0 - frac.y) / dir.y;
    } else if (dir.y < -1.0e-6) {
        ty = -frac.y / dir.y;
    }
    return min(tx, ty);
}

// 单格判据（与 march 的 SsrCellHit 同式，但**没有**同面并集柱体那一条）。
//   w_min > w_cell                  ⇒ 整段在柱子前方
//   w_max·(1+c) ≥ w_cell            ⇒ 被 c·T 柱厚覆盖
//   w_max·(1+t·w_cell) ≥ w_cell     ⇒ 被全局最小厚度覆盖
bool SsrHintCellHit(float w_in, float w_out, float w_cell) {
    float w_min = min(w_in, w_out);
    float w_max = max(w_in, w_out);
    if (!(w_min > 0.0) || !(w_cell > 0.0)) {
        return false;
    }
    if (w_min > w_cell) {
        return false;
    }
    if (w_max * (1.0 + uThicknessC) >= w_cell) {
        return true;
    }
    return w_max * (1.0 + uMinThickness * w_cell) >= w_cell;
}

// 正面命中（与 march 的 SsrHitFacing 同一语义：.a < 0.25 = 没有法线数据 ⇒ 不判方向）。
bool SsrHintFacing(vec3 ray_dir, ivec2 cell) {
    vec4 attr = texelFetch(uSrcNormal, cell, 0);
    if (attr.a < 0.25) {
        return true;
    }
    return dot(ray_dir, normalize(attr.xyz)) < 0.0;
}

// 本像素的 hint 细化。命中 ⇒ true + (颜色, alpha)。
// q0 = P 核基准下标（与升采样的双线性选点同一个，由 main 传进来）。
bool SsrHintSample(vec2 frag, ivec2 q0, out vec3 out_color, out float out_alpha) {
    out_color = vec3(0.0);
    out_alpha = 0.0;

    // ── ① 反构本像素的射线（方向用低分辨率法线）──
    ivec2 ip = ivec2(frag);
    float depth = texelFetch(uQueryDepth, ip, 0).r;
    if (!(depth < 1.0)) {
        return false;
    }
    vec2 ndc = frag / vec2(uFullRes) * 2.0 - 1.0;
    vec3 dir3 = vec3(ndc.x * uAspect * uTanHalfFovY, ndc.y * uTanHalfFovY, -1.0);
    float d_surf = ZView(depth);
    vec3 P = dir3 * d_surf;
    ivec2 mir = clamp(ip / uScale, ivec2(0), ivec2(uSsrRes) - 1);
    vec3 n_low = normalize(texelFetch(uDownNormal, mir, 0).xyz);
    vec3 R = reflect(normalize(P), n_low);

    float ray_len = min(uMaxDistance, uFar);
    if (R.z > 0.0) {
        ray_len = min(ray_len, (-uNear - P.z) / R.z);
    }
    if (!(ray_len > 1.0e-4)) {
        return false;
    }

    // ── ② 屏幕参数化（σ = 全分辨率像素弧长）+ 矩形裁剪 ──
    // w = 1/d 对屏幕位置是仿射的 ⇒ 裁剪后端点上的 w 直接由端点视距得到（精确）。
    vec3 end3 = P + R * ray_len;
    float ez = -end3.z;
    if (!(ez > 1.0e-6)) {
        return false;
    }
    vec2 ndc1 = vec2(end3.x / ez / (uAspect * uTanHalfFovY), end3.y / ez / uTanHalfFovY);
    vec2 s1 = (ndc1 * 0.5 + 0.5) * vec2(uFullRes);
    vec2 dpx = s1 - frag;
    vec2 hi_edge = vec2(uFullRes);
    float tau = 1.0;
    if (dpx.x > 1.0e-6) {
        tau = min(tau, (hi_edge.x - frag.x) / dpx.x);
    } else if (dpx.x < -1.0e-6) {
        tau = min(tau, -frag.x / dpx.x);
    }
    if (dpx.y > 1.0e-6) {
        tau = min(tau, (hi_edge.y - frag.y) / dpx.y);
    } else if (dpx.y < -1.0e-6) {
        tau = min(tau, -frag.y / dpx.y);
    }
    tau = clamp(tau, 0.0, 1.0);
    float span = length(dpx) * tau;
    if (!(span > 1.0e-3)) {
        return false;
    }
    vec2 dir = normalize(dpx);
    vec3 e = P + R * (ray_len * tau);
    float w0 = 1.0 / max(d_surf, 1.0e-4);
    float w1 = 1.0 / max(-e.z, 1.0e-4);
    float inv_span = 1.0 / span;

    // ── ③ 4 个 P 核 ⇒ ≤4 条 s 区间 + 有效 Q 列表（给 spread 用）──
    float rho = uHintRadius * float(uScale);
    ivec2 ssr_max = ivec2(uSsrRes) - 1;
    vec2 spans[kHintMaxSpans];
    vec2 qs[kHintMaxSpans];
    int n_span = 0;
    int n_q = 0;
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            ivec2 q = clamp(q0 + ivec2(i, j), ivec2(0), ssr_max);
            if (!(texelFetch(uDownW, q, 0).r > 0.0)) {
                continue;                       // 该 texel 不是查询像素
            }
            vec2 uv = texelFetch(uHitUv, q, 0).xy;
            if (uv.x < 0.0) {
                continue;                       // 该 texel 没有命中
            }
            // 用 ssr_w·N 还原（**不要**用 full_w：ssr_w = ceil(full_w/N) 时两者不等）。
            vec2 c = uv * uSsrRes * float(uScale);
            if (n_q < kHintMaxSpans) {
                qs[n_q] = c;
                ++n_q;
            }
            float lo = 0.0;
            float hi_s = 0.0;
            if (SsrHintDiskSpan(frag, dir, span, c, rho, lo, hi_s)) {
                if (n_span < kHintMaxSpans) {
                    spans[n_span] = vec2(lo, hi_s);
                    ++n_span;
                }
            }
        }
    }
    if (n_span == 0) {
        return false;
    }

    // ── ④ 求并（重叠或间隙 ≤ 1 px 合并）──
    vec2 merged[kHintMaxSpans];
    int m = SsrHintMergeSpans(spans, n_span, 1.0, merged);

    // ── ⑤ 并集内 1 px DDA：三行判据 + 正面命中，取最早 ──
    ivec2 start_cell = ivec2(floor(frag));
    ivec2 full_max = ivec2(uFullRes) - 1;
    vec3 color = vec3(0.0);
    bool found = false;
    int steps = 0;
    for (int k = 0; k < m; ++k) {
        float s = merged[k].x;
        float s_stop = merged[k].y;
        while (s < s_stop && steps < kHintMaxSteps) {
            ++steps;
            vec2 pos = frag + dir * s;
            ivec2 cell = clamp(ivec2(floor(pos)), ivec2(0), full_max);
            float s_out = min(s + SsrHintCellExit(pos, dir), s_stop);
            if (!(s_out > s)) {
                s_out = min(s + 1.0, s_stop);    // 数值退化（pos 恰在边界上）⇒ 至少走一格
            }
            if (cell == start_cell && s < 1.0) {
                s = s_out;                        // 起点格永不参与判定（与 march 同规则）
                continue;
            }
            float w_in = w0 + (w1 - w0) * (s * inv_span);
            float w_out = w0 + (w1 - w0) * (s_out * inv_span);
            float w_cell = 1.0 / max(ZView(texelFetch(uSrcDepth, cell, 0).r), 1.0e-4);
            if (SsrHintCellHit(w_in, w_out, w_cell) && SsrHintFacing(R, cell)) {
                // 双线性取色：与 march 的 resolve 同一口径（pos 是连续坐标）。
                color = texture(uSrcColor, pos / vec2(uFullRes)).rgb;
                found = true;
                break;
            }
            s = s_out;
        }
        if (found) {
            break;
        }
    }
    if (!found) {
        return false;
    }

    // ── ⑥ 置信度：4 个 Q 的散布 = 局部 dQ/dp 的实测值 ──
    float alpha = 1.0;
    if (uHintSpreadFade > 0.0 && n_q >= 2) {
        float spread = 0.0;
        for (int a = 0; a < kHintMaxSpans; ++a) {
            if (a >= n_q) {
                break;
            }
            for (int b = a + 1; b < kHintMaxSpans; ++b) {
                if (b >= n_q) {
                    break;
                }
                spread = max(spread, distance(qs[a], qs[b]));
            }
        }
        alpha = 1.0 - smoothstep(rho, uHintSpreadFade * rho, spread);
    }
    out_color = color;
    out_alpha = alpha;
    return true;
}
)glsl";

}  // namespace jpov

#endif  // JPOV_SRC_SSR_SSR_HINT_GLSL_H_
