// JPOV SSR hint —— 调试/验收层（不含生产逻辑）。
//
// 拼装位置：核心 hint 块之后、升采样 main 之前。只影响显示，不改任何算法参数。
// 四个视图（由 host 的 uHintDebug 选择）：
//   1 = 命中三色：绿=窗口内命中 / 蓝=有窗口未命中 / 红=无窗口 / 橙=窗口外命中 /
//       亮灰=没有有效 Q（健康）/ 暗灰=早退；
//   2 = 叠加图：白=P、四色=4 个 Q 核、洋红=射线（P 由 uHintDebugPx 指定）；
//   3 = 主 pass 的覆盖率 A 灰度（在 main 里画，本文件不涉及）；
//   4 = 替换率 alpha 灰度（只在命中像素上有意义）。

#ifndef JPOV_SRC_SSR_SSR_HINT_DEBUG_GLSL_H_
#define JPOV_SRC_SSR_SSR_HINT_DEBUG_GLSL_H_

namespace jpov {

inline constexpr const char* kSsrHintDebugGlsl = R"glsl(
uniform int   uHintDebug;
uniform ivec2 uHintDebugPx;      // GL 坐标（像素下标，左下原点）

// 状态 → 颜色（gHintState 的语义见核心块顶部）。
vec3 SsrHintStateColor() {
    if (gHintState == 3) {
        return vec3(0.0, 1.0, 0.0);
    }
    if (gHintState == 5) {
        return vec3(1.0, 0.5, 0.0);
    }
    if (gHintState == 2) {
        return vec3(0.0, 0.0, 1.0);
    }
    if (gHintState == 1) {
        return vec3(1.0, 0.0, 0.0);
    }
    if (gHintState == 4) {
        return vec3(0.35);
    }
    return vec3(0.15);
}

float SsrHintSegmentDist(vec2 p, vec2 a, vec2 b) {
    vec2 ab = b - a;
    float len2 = dot(ab, ab);
    float t = (len2 > 1.0e-12) ? clamp(dot(p - a, ab) / len2, 0.0, 1.0) : 0.0;
    return distance(p, a + ab * t);
}

// 叠加图：白 = P；四色 = 4 个 Q 核（红/绿/蓝/黄，按 i,j 顺序）；洋红 = hint 射线。
vec4 SsrHintDebugOverlay(vec2 frag) {
    ivec2 px = clamp(uHintDebugPx, ivec2(0), ivec2(uFullRes) - 1);
    vec2 p = vec2(px) + 0.5;
    SsrHintRay ray;
    if (!SsrHintBuildRay(p, ray)) {
        return vec4(0.0);
    }
    ivec2 ssr_max = ivec2(uSsrRes) - 1;
    vec3 palette[4] = vec3[4](vec3(1.0, 0.2, 0.2), vec3(0.2, 1.0, 0.2),
                              vec3(0.2, 0.4, 1.0), vec3(1.0, 1.0, 0.2));
    int k = 0;
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            ivec2 q = clamp(ray.q0 + ivec2(i, j), ivec2(0), ssr_max);
            vec2 uv = texelFetch(uHitUv, q, 0).xy;
            if (uv.x >= 0.0) {
                vec2 c = uv * uSsrRes * float(uScale);
                if (distance(frag, c) < 2.5) {
                    return vec4(palette[k], 1.0);
                }
            }
            ++k;
        }
    }
    if (SsrHintSegmentDist(frag, p, p + ray.dir * ray.s_stop) < 1.0) {
        return vec4(1.0, 0.0, 1.0, 1.0);
    }
    if (distance(frag, p) < 3.0) {
        return vec4(1.0, 1.0, 1.0, 1.0);
    }
    return vec4(0.0);
}
)glsl";

}  // namespace jpov

#endif  // JPOV_SRC_SSR_SSR_HINT_DEBUG_GLSL_H_
