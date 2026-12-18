// JPOV SSR V3 —— 精简版「纯 DDA 工程加速」屏幕空间反射的 GLSL。
//
// 定位（与 V1 的 SsrChain、V2 的 Hi-Z 并列的第三条路）：
//
//   V1: 降采样 → 同面并集 → 分段并行 DDA → 粗糙度预滤波 mip 链 → 升采样
//   V2: 不做升降采样；全分辨率 Hi-Z 金字塔 + stackless 遍历（已备份远端、未合入）
//   V3: 不做降采样/升采样；全分辨率、每像素一条射线做**纯 DDA**（不分 lane），
//       工程加速 = **w 用 fp16 量化（R16F）** + 判据内 fetch 重排 / 算术外提。
//
// 与 V1 共享 kSsrCommonGlsl 里**已有**的判据函数（SsrBuildRay / SsrHitFacing /
// SsrVanishingPoint / SsrNormalOf / SsrHasDepth / kSsrBackfaceBias）—— 判据只此一份，
// V3 只换**遍历方式**与**深度存储精度**。
//
// 遮丑/淡出/命中置信度等 feature 算式（SsrV3FadeWeight / SsrV3HitConfidence /
// SsrV3ViewPosAt / 掠射淡出 / SsrV3CellHit）是**从 V1 resolve 复制粘贴**过来的独立副本：
// V1 与 V3 是两条并列链路，隔离优先于复用（2026-12-18 Danis 定）—— V1 改公式不会
// 悄悄改到 V3，反之亦然；只有公共判据留在 kSsrCommonGlsl。
//
// 三份 FS：
//   kSsrV3WPrepFs   —— 窗口深度 → w = 1/z_view，写 R16F（源 + 查询各一，一趟 MRT）
//   kSsrV3TraceFs   —— 每像素一条射线：纯 DDA march + resolve（取色 + A + type + 背面 + 距离）
//   kSsrV3GlossyFs  —— 按逐像素 roughness 采 mip 链 → 全分辨率反射图（RGBA32F）
//
// 为什么 w 要 fp16 量化（V3 相对 V1 的核心卖点，2026-12-17 Danis 定，无开关）：
//   w = 1/z_view 对屏幕坐标仿射 ⇒ 相对误差 = fp16 的 2^-11 ≈ 0.0488% **全距离一致**。
//   R32F 换 R16F 后：带宽减半（cache 命中翻倍）、fetch 走 half。这是纯工程收益，
//   不改变判据形式（判据全在 w 空间，本就零除法）。
//   ⚠️ 切勿把**窗口深度**直接存 half：gl_FragCoord.z 在 far 端挤在 1.0 附近，
//   5 m 处误差 2.2%、200 m+ 直接四舍五入成 1.0（= 天空），判据全乱。

#ifndef JPOV_SRC_SSR_V3_SSR_V3_SHADER_H_
#define JPOV_SRC_SSR_V3_SSR_V3_SHADER_H_

namespace jpov {

// ── 输入准备：窗口深度 → w（R16F）──
// 一趟 MRT 同时写源与查询的 w（实心→实心时两张输入是同一张，输出逐字节相同）。
// 这一步取代 V1 降采样里的"窗口深度 → R32F w"换算：不降采样，只做换算 + 量化。
inline constexpr const char* kSsrV3WPrepFs = R"glsl(
uniform sampler2D uSrcDepth;    // 源窗口深度（R32F，1 = 天空/无几何）
uniform sampler2D uQueryDepth;  // 查询窗口深度（同上）
uniform float uNear;
uniform float uFar;

layout(location = 0) out float FragSrcW;    // R16F：源 w = 1/z_view（0 = 空）
layout(location = 1) out float FragQueryW;  // R16F：查询 w

// 与 ssr_math.h::WFromWindowDepth 同式（代数改写为直接算 1/z；含 NaN 守卫）。
float SsrV3WFromWindowDepth(float depth) {
    if (!(depth < 1.0)) {
        return 0.0;   // 清空值（远平面/天空）⇒ 约定为 0
    }
    float ndc = 2.0 * depth - 1.0;
    float denom = (uFar + uNear) - ndc * (uFar - uNear);
    if (!(abs(denom) > 1.0e-6)) {
        return 1.0 / max(uNear, 1.0e-4);
    }
    return (denom) / (2.0 * uNear * uFar);   // = 1 / z（z = 2·near·far/denom）
}

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    FragSrcW = SsrV3WFromWindowDepth(texelFetch(uSrcDepth, p, 0).r);
    FragQueryW = SsrV3WFromWindowDepth(texelFetch(uQueryDepth, p, 0).r);
}
)glsl";

// ── trace + resolve：每像素一条射线，纯 DDA march ──
//
// 与 V2 的 kSsrV2TraceFs 同构，但把 Hi-Z 遍历换成**单射线逐格 DDA**（V1 的
// SsrMarchLane 去掉了 lane 分段）。判据（SsrV3CellHit）与 V1 的 SsrCellHit 数学等价，
// 只把 slab fetch 挪到最后（多数命中/穿透走纯算术，省一次纹理读取）。
//
// 输出（四样）：
//   location 0  FragRadiance  RGBA16F  rgb = 命中颜色, a = A（置信度）
//   location 1  FragType      R8UI     0=None 1=Hit 2=Sky 3=Offscreen 4=Exhausted
//   location 2  FragBackface  R8UI     bit0 = 本次命中是背面命中
//   location 3  FragHitDist   R32F     命中点 Q → P 世界距离（米；未命中 0）
inline constexpr const char* kSsrV3TraceFs = R"glsl(
uniform sampler2D uColor;            // 源颜色（命中取色，双线性）
uniform float uGrazingFadeStart;
uniform float uGrazingFadeEnd;
uniform float uFadeBudget;           // ① 命中点离 march 预算多远（SSR 像素；0 = 关）
uniform float uFadeEdge;             // ② 反射体像素 P 贴边
uniform float uFadeHitEdge;          // ③ 命中点 Q 贴边
uniform int uMaxSteps;               // DDA 步数硬上限（= ceil(1.414·max_ray_pixels)+3）

layout(location = 0) out vec4 FragRadiance;
layout(location = 1) out uint FragType;
layout(location = 2) out uint FragBackface;
layout(location = 3) out float FragHitDist;

// FragType 取值（与 ssr_renderer.h::SsrResult 对应；V3 独立定义，不依赖 V1 的 common）。
const uint kSsrV3TypeNone = 0u;
const uint kSsrV3TypeHit = 1u;
const uint kSsrV3TypeSky = 2u;
const uint kSsrV3TypeOffscreen = 3u;
const uint kSsrV3TypeExhausted = 4u;

// 跨格推进量（借 Hi-Z V2 的 SsrV2AdvanceEps）：只用固定下限不够 —— pos = s0 + dir·sigma
// 在 sigma ~ 1e3 时 ulp ≈ 1.5e-4，固定 eps 会被加法舍入吃掉 ⇒ 射线判回旧格。
float SsrV3AdvanceEps(float sigma) {
    return max(1.0e-4, abs(sigma) * 2.0e-6);
}

// 每格判据（与 ssr_shader.h::SsrCellHit 数学等价；只把 slab fetch 挪到最后）。
// 重排顺序：整段在前方 → 纯算术（c·T / t_min）命中 → 只剩同面并集才 fetch slab。
bool SsrV3CellHit(float w_in, float w_out, float w_cell, ivec2 cell) {
    float w_min = min(w_in, w_out);
    float w_max = max(w_in, w_out);
    if (!(w_min > 0.0) || !(w_cell > 0.0)) {
        return false;
    }
    if (w_min > w_cell) {
        return false;                    // 整段在柱子前方
    }
    if (w_max * (1.0 + uThicknessC) >= w_cell) {
        return true;                     // c·T 的 far 端（纯算术，无 fetch）
    }
    if (w_max * (1.0 + uMinThickness * w_cell) >= w_cell) {
        return true;                     // t_min 的 far 端（纯算术）
    }
    float back = texelFetch(uSlabBack, cell, 0).r;
    return back > 0.0 && w_max >= back;  // 同面并集（最后才 fetch）
}

// 剩余可用距离 → 权重（与 ssr_shader.h::SsrFadeWeight 逐字同式）。
float SsrV3FadeWeight(float remain_px, float width_px) {
    if (!(width_px > 0.0)) {
        return 1.0;
    }
    float t = clamp(remain_px / width_px, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

float SsrV3DistToEdge(vec2 p) {
    return min(min(p.x, uRes.x - p.x), min(p.y, uRes.y - p.y));
}

float SsrV3HitConfidence(SsrRay ray, float s) {
    float a = SsrV3FadeWeight(uMaxRayPixels - s, uFadeBudget);
    if (uFadeEdge > 0.0) {
        a *= SsrV3FadeWeight(SsrV3DistToEdge(ray.s0), uFadeEdge);
    }
    if (uFadeHitEdge > 0.0) {
        a *= SsrV3FadeWeight(SsrV3DistToEdge(ray.s0 + ray.dir * s), uFadeHitEdge);
    }
    return a;
}

vec3 SsrV3ViewPosAt(vec2 px_pos, float w) {
    vec2 ndc = (px_pos / uRes) * 2.0 - 1.0;
    return vec3(ndc.x * uAspect * uTanHalf, ndc.y * uTanHalf, -1.0) * (1.0 / w);
}

// 查询像素 roughness：V3 直接读输入查询纹理的 .a（= 逐像素材质 roughness），
// 不再像 V1 那样先降到一张 R16F .r 图（无降采样，也就不需要那份拷贝）。
float SsrV3RoughnessAt(ivec2 px) {
    return texelFetch(uQueryRough, px, 0).a;
}

void main() {
    ivec2 px = ivec2(gl_FragCoord.xy);
    uint type = kSsrV3TypeNone;
    vec3 rgb = vec3(0.0);
    float a_out = 0.0;
    float hit_dist_out = 0.0;
    bool is_backface = false;

    float w_q = texelFetch(uQueryW, px, 0).r;
    bool query_ok = SsrHasDepth(w_q) && !(SsrV3RoughnessAt(px) > uRoughnessCutoff);
    if (query_ok) {
        SsrRay ray;
        if (!SsrBuildRay(px, ray)) {
            type = kSsrV3TypeOffscreen;   // 整条射线在屏幕外
        } else {
            // ── 纯 DDA（单射线，不分 lane）──
            float front_s = uSentinel;   // 最早正面命中；uSentinel = 无
            float back_s = -1.0;         // 最早背面命中候选（<0 = 无）
            float sigma = ray.enter;
            vec2 start_pos = ray.s0 + ray.dir * sigma;
            ivec2 cell = ivec2(floor(start_pos));
            // 循环不变量外提：分辨率 int 化 + 每轴步进方向（每格不再做三目/转换）。
            ivec2 ires = ivec2(uRes);
            int step_x = (ray.dir.x > 0.0) ? 1 : -1;
            int step_y = (ray.dir.y > 0.0) ? 1 : -1;

            // tmax/tdelta：div 外提（V1 同款增量式；不逐格重算起点位置与除法）。
            float tmx = 1.0e30;
            float tdx = 1.0e30;
            float tmy = 1.0e30;
            float tdy = 1.0e30;
            if (ray.dir.x > 1.0e-9) {
                tdx = 1.0 / ray.dir.x;
                tmx = sigma + (float(cell.x + 1) - start_pos.x) * tdx;
            } else if (ray.dir.x < -1.0e-9) {
                tdx = -1.0 / ray.dir.x;
                tmx = sigma + (start_pos.x - float(cell.x)) * tdx;
            }
            if (ray.dir.y > 1.0e-9) {
                tdy = 1.0 / ray.dir.y;
                tmy = sigma + (float(cell.y + 1) - start_pos.y) * tdy;
            } else if (ray.dir.y < -1.0e-9) {
                tdy = -1.0 / ray.dir.y;
                tmy = sigma + (start_pos.y - float(cell.y)) * tdy;
            }

            // 起点格跳过（同 V1/V2）：σ=0 时起点落在反射体自己的柱子里，不判。
            // 借 Hi-Z 的 eps 推进，避免边界舍入把射线判回旧格。
            if (sigma <= 0.0) {
                if (tmx < tmy) {
                    sigma = tmx;
                    cell.x += step_x;
                    tmx += tdx;
                } else {
                    sigma = tmy;
                    cell.y += step_y;
                    tmy += tdy;
                }
                sigma += SsrV3AdvanceEps(sigma);
            }

            // dw 预计算：w(σ) = w0 + dw·σ（1 fma，替代 SsrWAt 的乘法链）。
            float dw = (ray.w1 - ray.w0) * ray.inv_span;
            float w_in = ray.w0 + dw * sigma;
            for (int i = 0; i < uMaxSteps; ++i) {
                if (cell.x < 0 || cell.y < 0 || cell.x >= ires.x || cell.y >= ires.y) {
                    break;
                }
                float sigma_out = min(min(tmx, tmy), ray.exit);
                if (!(sigma_out > sigma)) {
                    break;   // 退化（浮点抖动）—— 不在这里死循环
                }
                float w_out = ray.w0 + dw * sigma_out;
                // 空格子（w_cell = 0）在 SsrV3CellHit 里判 false ⇒ 自然穿过去，不判。
                float w_cell = texelFetch(uSrcW, cell, 0).r;
                if (SsrV3CellHit(w_in, w_out, w_cell, cell)) {
                    float s_mid = 0.5 * (sigma + sigma_out);
                    if (SsrHitFacing(ray.d3, cell)) {
                        front_s = s_mid;            // 正面命中：立刻结束（优先级最高）
                        break;
                    }
                    if (back_s < 0.0) {
                        back_s = s_mid;             // 记最早的背面命中，继续找正面
                    }
                }
                if (sigma_out >= ray.exit) {
                    break;
                }
                sigma = sigma_out;
                w_in = w_out;                      // 复用上一格的 w_out，省一次 WAt
                if (tmx < tmy) {
                    cell.x += step_x;
                    tmx += tdx;
                } else {
                    cell.y += step_y;
                    tmy += tdy;
                }
            }

            // 正面命中优先；否则最早背面命中（与 V1 同一编码）。
            if (!(front_s < uSentinel * 0.5) && back_s >= 0.0) {
                front_s = back_s + kSsrBackfaceBias;
            }

            // ── resolve（与 ssr_shader.h::kSsrResolveFs 同式，去掉 T² min）──
            bool have_hit = front_s < uSentinel * 0.5;
            is_backface = have_hit && front_s >= kSsrBackfaceBias;
            if (!have_hit) {
                vec2 vp;
                if (!SsrVanishingPoint(ray.d3, vp) ||
                    vp.x < 0.0 || vp.y < 0.0 || vp.x >= uRes.x || vp.y >= uRes.y) {
                    type = kSsrV3TypeOffscreen;
                } else {
                    ivec2 vpi = clamp(ivec2(vp), ivec2(0), ires - 1);
                    type = SsrHasDepth(texelFetch(uSrcW, vpi, 0).r) ? kSsrV3TypeExhausted
                                                                     : kSsrV3TypeSky;
                }
            } else {
                float s = clamp(is_backface ? (front_s - kSsrBackfaceBias) : front_s,
                                ray.enter, ray.exit);
                vec2 hit_pos = ray.s0 + ray.dir * s;
                rgb = texture(uColor, hit_pos / uRes).rgb;
                type = kSsrV3TypeHit;
                a_out = SsrV3HitConfidence(ray, s);

                float w_hit = ray.w0 + dw * s;
                vec3 Pv = vec3(0.0);
                vec3 Qv = vec3(0.0);
                if (w_hit > 0.0) {   // w_q 已由 query_ok 保证 > 0
                    Pv = SsrV3ViewPosAt(vec2(px) + 0.5, w_q);
                    Qv = SsrV3ViewPosAt(hit_pos, w_hit);
                    hit_dist_out = length(Qv - Pv);
                }

                // 掠射淡出（与 V1 同式）：kappa = cos(θ_mirror)/cos(θ_primary)
                if (uGrazingFadeEnd > uGrazingFadeStart) {
                    ivec2 hcell = clamp(ivec2(hit_pos), ivec2(0), ires - 1);
                    vec3 nq = SsrNormalOf(texelFetch(uSrcNormal, hcell, 0));
                    if (w_hit > 0.0 && dot(nq, nq) > 0.5) {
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
    FragType = type;
    FragBackface = (type == kSsrV3TypeHit && is_backface) ? 1u : 0u;
    FragHitDist = hit_dist_out;
}
)glsl";

// ── 粗糙度预滤波的消费端：mip 链 → 全分辨率反射图（RGBA32F）──
// 取代 V1 升采样里"粗糙度 → LOD"的那一段。全分辨率下没有空间重采样，只剩
// 逐像素按 roughness 选 mip 级采样（覆盖率加权平均在 mip 链里已经做好了）。
inline constexpr const char* kSsrV3GlossyFs = R"glsl(
uniform sampler2D uMip;         // 覆盖率加权 mip 链（RGBA16F：rgb = A 加权平均色, a = 覆盖率）
uniform float uMipMaxLod;        // = 级数 − 1
uniform float uRoughToLod;       // roughness → LOD 斜率
uniform sampler2D uQueryRough;   // 全分辨率 RGBA16F，只读 .a = roughness
uniform vec2 uInvRes;            // 1 / uRes（host 预算，省每像素除法）

layout(location = 0) out vec4 FragReflection;   // RGBA32F：rgb = L, a = A

void main() {
    ivec2 ip = ivec2(gl_FragCoord.xy);
    float rough = clamp(texelFetch(uQueryRough, ip, 0).a, 0.0, 1.0);
    // 线性映射（与 V1 升采样同口径：不是 r²）。
    float lod = clamp(rough * uRoughToLod, 0.0, uMipMaxLod);
    vec2 uv = gl_FragCoord.xy * uInvRes;   // = (ip + 0.5) / uRes
    vec4 s = textureLod(uMip, uv, lod);
    FragReflection = vec4(s.rgb, s.a);
}
)glsl";

}  // namespace jpov

#endif  // JPOV_SRC_SSR_V3_SSR_V3_SHADER_H_
