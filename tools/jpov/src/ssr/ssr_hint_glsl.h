// JPOV SSR hint 细化（"喷雾"）—— 核心 GLSL（不含调试）。
//
// 拼装位置：`#version` + 同面数学 + 升采样 head + **本文件** + [调试块] + 升采样 main。
// 因此本块可以直接使用 head 里的 uFullRes / uSsrRes / uScale / uNear / uFar /
// uQueryDepth / uQueryNormal / uDownW / uDownNormal / ZView。
//
// 语义（三句话）：
//   ① 只覆盖 **L**：A（覆盖率）与 backface 由调用方原样保留；
//   ② 射线方向用**低分辨率最近邻法线**（2026-12-03 定案，固定；不分叉）；
//   ③ 命中判据与主 pass 的 SsrCellHit 同式（含同面并集柱体 slab）；
//   ④ 候选窗口 = 4 个 Q 各一个 r·N 盘（r 固定 2.0）的**并集**（排序合并后逐段 DDA）。
//
// 数据结构：一次射线构建（SsrHintRay）→ 2×2 个 P 核的 Q（低分命中位置）→ 每个 Q 一个
// r·N 盘、区间排序合并成并集 → 逐段 DDA（第一段命中即最早正面命中）。并集没命中时再跑
// 一次**整条射线**的 DDA，只用于把"红/蓝/橙"分类清楚（不写回颜色）。

#ifndef JPOV_SRC_SSR_SSR_HINT_GLSL_H_
#define JPOV_SRC_SSR_SSR_HINT_GLSL_H_

namespace jpov {

inline constexpr const char* kSsrHintGlsl = R"glsl(
uniform int   uHintEnabled;      // 0 = 整块跳过（uniform 分支）
// 固定的 Q 盘半径（单位 = SSR texel；全分辨率半径 = r·N）。2026-12-03 定案：r 固定 2.0。
const float kHintRadiusTexels = 2.0;
uniform sampler2D uHitUv;        // SSR 分辨率 RG32F：xy = Q 的 uv；x < 0 = 无命中
uniform sampler2D uSrcColor;     // 全分辨率 RGBA16F（纯辐亮度）
uniform sampler2D uSrcDepth;     // 全分辨率 R32F 窗口深度（1 = 无数据）
uniform sampler2D uSrcNormal;    // 全分辨率 RGBA16F（rgb = 视空间法线，a = 掩码）
uniform sampler2D uSlabBack;     // SSR 分辨率 R32F：同面并集柱体的 back（w 阈值）
uniform float uGrazingStart;     // 替换率的掠射项（与主 pass 的 A 同一套 kappa）
uniform float uGrazingEnd;
uniform float uTanHalfFovY;
uniform float uAspect;
uniform float uMaxDistance;      // 米（与 uFar 取 min 后使用）
uniform float uThicknessC;       // 世界厚度系数：T = max(c·z, uMinThickness)
uniform float uMinThickness;     // 米

// ── 像素状态（调试/分类；生产路径只看"是否命中"）──
//   0 = 早退（没有深度或射线退化）
//   1 = 红：有 Q，但**没有算出候选 s_range**，整条射线也没命中
//   2 = 蓝：算出了 s_range，窗口内没命中，整条射线也没命中
//   3 = 绿：在 Q 窗口内命中（生产路径唯一会上色的状态）
//   4 = 亮灰：4 个邻居没有有效 Q（低分辨率本来就没命中，健康）
//   5 = 橙：Q 窗口内没中，但整条射线在别处命中（Q 核力所不能及）
//   注：整条射线的兜底搜索有 512 步上限；超长射线（屏幕弧长 > ~512 px）在预算外命中时
//       可能被误报为红。生产路径不受影响（只有状态图会看到）。
int   gHintState = 0;
float gHintAlpha = 0.0;          // 命中时的替换率（调试层用）

const int kHintMaxSteps = 512;   // 单次 DDA 的步数上限

// ── 一条 hint 射线的全部几何（构建一次，多处使用）──
struct SsrHintRay {
    vec3  P;          // 视空间起点（已做起点卫生）
    vec3  R;          // 反射方向（单位向量）
    vec2  dir;        // 屏幕射线方向（单位）
    float span;       // 未裁剪的屏幕弧长（w 插值用）
    float s_stop;     // 屏幕裁剪后的终点（只用于截断区间）
    float w0;         // 起点的 w = 1/z
    float w1;         // **未裁剪**端点的 w
    float inv_span;   // 1/span
    float rho;        // 盘半径 = r·N（全分辨率像素）
    ivec2 ip;         // 本像素下标
    ivec2 q0;         // 2×2 个 P 核的基准下标（SSR 网格）
};

// ── 调试：一条 hint 射线可画的三个元素（屏幕像素坐标；x < 0 = 无效）──
// 只有调试抽样趟（uHintDebug == 5）消费它；生产路径每条射线多写 7 个 vec2，无分支。
//   p       本像素中心（射线的起点）
//   ray_end 射线终点：有命中 = 命中点；没命中 = 屏幕裁剪端（"射线到哪停"）
//   hit     实际命中点（窗口内或整条射线兜底，取决于状态）
//   q[4]    2×2 个 P 核给出的 Q（低分辨率命中位置）；x < 0 = 该 texel 没有命中
struct SsrHintTrace {
    vec2 p;
    vec2 ray_end;
    vec2 hit;
    vec2 q[4];
};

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

// 单格判据（与主 pass 的 SsrCellHit 同式）。
//   w_min > w_cell                  ⇒ 整段在柱子前方
//   w_max ≥ back（slab）            ⇒ 被同面并集柱体覆盖
//   w_max·(1+c) ≥ w_cell            ⇒ 被 c·T 柱厚覆盖
//   w_max·(1+t·w_cell) ≥ w_cell     ⇒ 被全局最小厚度覆盖
bool SsrHintCellHit(float w_in, float w_out, float w_cell, ivec2 cell) {
    float w_min = min(w_in, w_out);
    float w_max = max(w_in, w_out);
    if (!(w_min > 0.0) || !(w_cell > 0.0)) {
        return false;
    }
    if (w_min > w_cell) {
        return false;
    }
    // slab 只在 SSR 分辨率有 ⇒ 用所在 2×2 块的最近邻。
    float back = texelFetch(uSlabBack, cell / uScale, 0).r;
    if (back > 0.0 && w_max >= back) {
        return true;
    }
    if (w_max * (1.0 + uThicknessC) >= w_cell) {
        return true;
    }
    return w_max * (1.0 + uMinThickness * w_cell) >= w_cell;
}

// 正面命中（与 march 的 SsrHitFacing 同一语义：.a < 0.25 = 没有法线数据 ⇒ 不判方向）。
bool SsrHintFacing(vec3 ray_dir, ivec2 cell) {
    vec4 attr = texelFetch(uSrcNormal, cell, 0);
    float n2 = dot(attr.xyz, attr.xyz);
    // 没有法线数据（.a < 0.25）或无有效方向（长度为 0 ⇒ normalize 会出 NaN）⇒ 不判方向。
    if (attr.a < 0.25 || !(n2 > 1e-12)) {
        return true;
    }
    return dot(ray_dir, attr.xyz * inversesqrt(n2)) < 0.0;
}

// 反构本像素的 hint 射线。返回 false = 没有深度 / 射线退化（调用方置状态 0）。
// Pre-condition: frag 是像素中心（gl_FragCoord.xy）。
bool SsrHintBuildRay(vec2 frag, out SsrHintRay ray) {
    ray.ip = ivec2(frag);
    float depth = texelFetch(uQueryDepth, ray.ip, 0).r;
    if (!(depth < 1.0)) {
        return false;
    }
    vec2 ndc = frag / vec2(uFullRes) * 2.0 - 1.0;
    vec3 dir3 = vec3(ndc.x * uAspect * uTanHalfFovY, ndc.y * uTanHalfFovY, -1.0);
    float d_surf = ZView(depth);
    vec3 P = dir3 * d_surf;

    // ── hint 用的法线：低分法线按「同面软权」升采样 ──
    // 与主升采样同款权重：空间双线性 × 预测式 1/z 残差 × 高分法线夹角；
    // 高分法线 (uQueryNormal) 只作为同面判定参考，最终方向由同面的低分法线
    // 加权平均后归一化得到（避免最近邻跨表面取错法线，也避免直接换全分辨率法线
    // 后与水皮 Q 核失配）。低分 hint 仍然只提供 Q 核（uHitUv）候选。
    vec2 f_ssr = frag / float(uScale) - 0.5;
    ray.q0 = ivec2(floor(f_ssr));
    vec2 t = f_ssr - vec2(ray.q0);

    vec3 n_hi = NormalOf(texelFetch(uQueryNormal, ray.ip, 0));
    if (!(dot(n_hi, n_hi) > 0.25)) {
        return false;
    }
    float w_hi = 1.0 / max(d_surf, 1.0e-4);
    vec2 gw = WScreenGrad(ray.ip, w_hi);
    ivec2 qmax = ivec2(uSsrRes) - 1;
    vec3 n_acc = vec3(0.0);
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            ivec2 q = clamp(ray.q0 + ivec2(i, j), ivec2(0), qmax);
            float ws = (i == 0 ? 1.0 - t.x : t.x) * (j == 0 ? 1.0 - t.y : t.y);
            float w_lo = texelFetch(uDownW, q, 0).r;
            vec3 n_lo = NormalOf(texelFetch(uDownNormal, q, 0));
            vec2 dpx = (vec2(q) + 0.5) * float(uScale) - (vec2(ray.ip) + 0.5);
            float w_center = w_hi + dot(gw, dpx);
            float w_pred = w_center + 0.5 * float(uScale - 1) * (abs(gw.x) + abs(gw.y));
            float rel = SsrRelResidual(w_pred, w_lo);
            float wr = SsrRangeWeight(rel, uRangeDepthRatio) * SsrNormalWeight(n_hi, n_lo);
            bool hard_reject = (rel > uHardCut);
            float w = ws * wr;
            if (!hard_reject) {
                w = max(w, ws * uWeightFloor);
            } else {
                w = 0.0;
            }
            n_acc += w * n_lo;
        }
    }
    vec3 n_hint = (dot(n_acc, n_acc) > 1e-12) ? normalize(n_acc) : n_hi;
    // 起点卫生：沿法线抬 d_surf·1e-3，避免起点自交（与 march 的 SsrBuildRay 同一条）。
    P += n_hint * (d_surf * 1.0e-3);

    ray.P = P;
    ray.R = reflect(normalize(P), n_hint);

    float ray_len = min(uMaxDistance, uFar);
    if (ray.R.z > 0.0) {
        ray_len = min(ray_len, (-uNear - P.z) / ray.R.z);
    }
    if (!(ray_len > 1.0e-4)) {
        return false;
    }

    // 屏幕参数化：w = 1/z 对屏幕弧长仿射 ⇒ 端点 w 直接由端点视距得到（精确）。
    vec3 end3 = P + ray.R * ray_len;
    float ez = -end3.z;
    if (!(ez > 1.0e-6)) {
        return false;
    }
    vec2 ndc1 = vec2(end3.x / ez / (uAspect * uTanHalfFovY), end3.y / ez / uTanHalfFovY);
    vec2 s1 = (ndc1 * 0.5 + 0.5) * vec2(uFullRes);
    vec2 dpx = s1 - frag;
    float span = length(dpx);
    if (!(span > 1.0e-6)) {
        return false;
    }
    float tau = 1.0;
    if (dpx.x > 1.0e-6) {
        tau = min(tau, (float(uFullRes.x) - frag.x) / dpx.x);
    } else if (dpx.x < -1.0e-6) {
        tau = min(tau, -frag.x / dpx.x);
    }
    if (dpx.y > 1.0e-6) {
        tau = min(tau, (float(uFullRes.y) - frag.y) / dpx.y);
    } else if (dpx.y < -1.0e-6) {
        tau = min(tau, -frag.y / dpx.y);
    }
    tau = clamp(tau, 0.0, 1.0);
    // 两个 span 必须分开：span（未裁剪）用于 w 插值；s_stop（裁剪后）只用于截断区间。
    // 世界参数的比例 ≠ 屏幕弧长的比例（投影是射影的），混用会让 w1 系统性偏小。
    ray.span = span;
    ray.s_stop = span * tau;
    if (!(ray.s_stop > 1.0e-3)) {
        return false;
    }
    ray.dir = dpx / span;
    ray.w0 = 1.0 / max(d_surf, 1.0e-4);
    ray.w1 = 1.0 / max(-end3.z, 1.0e-4);
    ray.inv_span = 1.0 / span;
    ray.rho = kHintRadiusTexels * float(uScale);
    return true;
}

// 在一个 s 区间里做 1 px DDA；命中返回 true（颜色写在 out_color）。
// 与主 pass 的 SsrCellHit / SsrHitFacing 同式；want_backface 决定取正面还是背面命中。
bool SsrHintDdaSegment(SsrHintRay ray, bool want_backface, vec2 seg,
                       inout int steps, out vec3 out_color, out float out_s) {
    out_s = -1.0;
    ivec2 start_cell = ray.ip;
    ivec2 full_max = ivec2(uFullRes) - 1;
    float s = seg.x;
    while (s < seg.y && steps < kHintMaxSteps) {
        ++steps;
        vec2 pos = vec2(ray.ip) + vec2(0.5) + ray.dir * s;   // 像素中心 + 弧长
        ivec2 cell = clamp(ivec2(floor(pos)), ivec2(0), full_max);
        float s_out = min(s + SsrHintCellExit(pos, ray.dir), seg.y);
        if (!(s_out > s)) {
            s_out = min(s + 1.0, seg.y);       // 数值退化 ⇒ 至少走一格
        }
        if (cell == start_cell && s < 1.0) {
            s = s_out;                         // 起点格永不参与判定（与 march 同规则）
            continue;
        }
        float w_in = ray.w0 + (ray.w1 - ray.w0) * (s * ray.inv_span);
        float w_out = ray.w0 + (ray.w1 - ray.w0) * (s_out * ray.inv_span);
        // 空格子（天空 / 无深度数据）没有柱子：穿过去，**不要**当成 far 处的墙。
        // 与主 march 的 SsrHasDepth 守卫同一语义（那里 w = 0 表示空；这里是窗口深度
        // 1 = 空）。缺这一条时，指向天空的长射线会在大约 far 处"命中"天空格：
        //   w_min ≈ 1/far = w_cell ⇒ 第一条判据不成立，而厚度判据
        //   w_max·(1+c) ≥ w_cell 用的是近端的 w（很大）⇒ 假命中。
        // 症状：状态 5 的"实际命中点"飞到屏幕边缘/天上（2026-12-03 Danis 实机发现）。
        float depth_cell = texelFetch(uSrcDepth, cell, 0).r;
        if (!(depth_cell < 1.0)) {
            s = s_out;
            continue;
        }
        float w_cell = 1.0 / max(ZView(depth_cell), 1.0e-4);
        bool front = SsrHintFacing(ray.R, cell);
        if (SsrHintCellHit(w_in, w_out, w_cell, cell) && (front != want_backface)) {
            // 取命中格自己的颜色（最近邻）：命中格通常贴剪影，双线性会把天空混进来。
            out_color = texelFetch(uSrcColor, cell, 0).rgb;
            out_s = s;
            return true;
        }
        s = s_out;
    }
    return false;
}

// 本像素的 hint 细化。命中 ⇒ true + (颜色, 替换率)。
// want_backface = base 那次命中的类型（true = 背面），保证"只改 L、不改 hit 类型"。
bool SsrHintSample(vec2 frag, bool want_backface, out vec3 out_color, out float out_alpha,
                   out SsrHintTrace trace) {
    out_color = vec3(0.0);
    out_alpha = 0.0;
    gHintAlpha = 0.0;
    trace.p = frag;
    trace.ray_end = frag;
    trace.hit = vec2(-1.0);
    for (int k = 0; k < 4; ++k) {
        trace.q[k] = vec2(-1.0);
    }

    SsrHintRay ray;
    if (!SsrHintBuildRay(frag, ray)) {
        gHintState = 0;
        return false;
    }

    // ── ① 2×2 个 P 核的 Q（低分辨率命中位置）──
    // Q 是"命中位置场"；这 4 个 Q 的**并集**（每个 Q 各开一个 r·N 的盘）就是候选窗口。
    // 2026-12-03 定案：不用加权平均预测点——并集原理简单，且实测更好（橙 1899→846）。
    ivec2 ssr_max = ivec2(uSsrRes) - 1;
    int q_valid = 0;
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            ivec2 q = clamp(ray.q0 + ivec2(i, j), ivec2(0), ssr_max);
            // 用 ssr_w·N 还原（不要用 full_w：ssr_w = ceil(full_w/N) 时两者不等）。
            vec2 uv = texelFetch(uHitUv, q, 0).xy;
            if (uv.x < 0.0 || !(texelFetch(uDownW, q, 0).r > 0.0)) {
                continue;                       // 该 texel 不是查询像素 / 没有命中
            }
            trace.q[j * 2 + i] = uv * uSsrRes * float(uScale);
            ++q_valid;
        }
    }
    if (q_valid == 0) {
        gHintState = 4;                         // 4 个邻居都没有 Q：低分辨率本来就没命中
        return false;
    }

    // ── ② 每个 Q 一个 r·N 盘 → 区间按左端点插入排序（文档 §5.4–5.5）──
    //    最多 4 条；空的盘直接丢弃。
    float seg_lo[4];
    float seg_hi[4];
    int seg_n = 0;
    for (int k = 0; k < 4; ++k) {
        vec2 c = trace.q[k];
        if (c.x < 0.0) {
            continue;
        }
        float a = 0.0;
        float b = 0.0;
        if (!SsrHintDiskSpan(frag, ray.dir, ray.s_stop, c, ray.rho, a, b)) {
            continue;
        }
        int pos = seg_n;
        while (pos > 0 && seg_lo[pos - 1] > a) {
            seg_lo[pos] = seg_lo[pos - 1];
            seg_hi[pos] = seg_hi[pos - 1];
            --pos;
        }
        seg_lo[pos] = a;
        seg_hi[pos] = b;
        ++seg_n;
    }

    // ── ③ 并集内 1 px DDA：段已升序 ⇒ 第一段命中就是"最早的正面命中" ──
    //    预算（kHintMaxSteps）在所有段之间共享，超预算就停。
    vec3 color = vec3(0.0);
    float hit_s = -1.0;
    int steps = 0;
    bool found = false;
    bool have_window = seg_n > 0;
    float cur_lo = -1.0;
    float cur_hi = -1.0;
    for (int t = 0; t < seg_n; ++t) {
        if (cur_lo < 0.0) {
            cur_lo = seg_lo[t];
            cur_hi = seg_hi[t];
            continue;
        }
        if (seg_lo[t] <= cur_hi + 1.0) {            // 合并（+1 px 容差，避免反复进出）
            cur_hi = max(cur_hi, seg_hi[t]);
            continue;
        }
        found = SsrHintDdaSegment(ray, want_backface, vec2(cur_lo, cur_hi), steps, color, hit_s);
        if (found || steps >= kHintMaxSteps) {
            break;
        }
        cur_lo = seg_lo[t];
        cur_hi = seg_hi[t];
    }
    if (!found && cur_lo >= 0.0 && steps < kHintMaxSteps) {
        found = SsrHintDdaSegment(ray, want_backface, vec2(cur_lo, cur_hi), steps, color, hit_s);
    }

    // ── ④ 并集没命中：再搜整条射线（只用于分类，不写回颜色）──
    if (!found) {
        // 整条射线的兜底搜索单独给步数预算，避免窗口搜索把预算吃光导致误分类。
        int fallback_steps = 0;
        float dummy_s = -1.0;
        bool elsewhere = SsrHintDdaSegment(ray, want_backface, vec2(0.0, ray.s_stop),
                                           fallback_steps, color, dummy_s);
        gHintState = elsewhere ? 5 : (have_window ? 2 : 1);
        trace.ray_end = frag + ray.dir * (elsewhere ? dummy_s : ray.s_stop);
        if (elsewhere) {
            trace.hit = trace.ray_end;
        }
        return false;
    }
    gHintState = 3;
    trace.hit = frag + ray.dir * hit_s;
    trace.ray_end = trace.hit;

    // ── ⑤ 替换率：照搬主 pass 的掠射信息放大项 kappa ──
    //   kappa = cosθ_m / cosθ_p（镜像视图前缩 / 主视图前缩）
    //   ratio = 1 - smoothstep(start, end, kappa)
    // 语义是"高分辨率结果替换低分辨率颜色的比例"；无命中在上面已早退（= 0%）。
    float ratio = 1.0;
    ivec2 hit_cell = clamp(ivec2(floor(frag + ray.dir * hit_s)),
                           ivec2(0), ivec2(uFullRes) - 1);
    float w_hit = ray.w0 + (ray.w1 - ray.w0) * (hit_s * ray.inv_span);
    vec4 nq_attr = texelFetch(uSrcNormal, hit_cell, 0);
    vec4 np_attr = texelFetch(uQueryNormal, ray.ip, 0);
    float nq2 = dot(nq_attr.xyz, nq_attr.xyz);
    float np2 = dot(np_attr.xyz, np_attr.xyz);
    if (uGrazingEnd > uGrazingStart && w_hit > 0.0 &&
        nq_attr.a >= 0.25 && np_attr.a >= 0.25 &&
        nq2 > 1e-12 && np2 > 1e-12) {
        vec3 nq = nq_attr.xyz * inversesqrt(nq2);
        vec3 np = np_attr.xyz * inversesqrt(np2);
        float d_hit = 1.0 / w_hit;
        vec2 ndc_h = (frag + ray.dir * hit_s) / vec2(uFullRes) * 2.0 - 1.0;
        vec3 Qv = vec3(ndc_h.x * uAspect * uTanHalfFovY, ndc_h.y * uTanHalfFovY, -1.0) * d_hit;
        vec3 eye_m = 2.0 * dot(np, ray.P) * np;          // 眼睛对反射平面的镜像位置
        vec3 Vp = normalize(Qv);
        vec3 to_m = Qv - eye_m;
        if (dot(to_m, to_m) > 1.0e-12) {
            vec3 Vm = normalize(to_m);
            float cp = abs(dot(nq, Vp));
            float cm = abs(dot(nq, Vm));
            float kappa = cm / max(cp, 1.0e-3);
            ratio = 1.0 - smoothstep(uGrazingStart, uGrazingEnd, kappa);
        }
    }
    gHintAlpha = clamp(ratio, 0.0, 1.0);
    out_color = color;
    out_alpha = gHintAlpha;
    return true;
}
)glsl";

}  // namespace jpov

#endif  // JPOV_SRC_SSR_SSR_HINT_GLSL_H_
