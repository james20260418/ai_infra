// JPOV SSR hint —— 调试/验收层（不含生产逻辑）。
//
// 拼装位置：核心 hint 块之后、升采样 main 之前。只影响显示，不改任何算法参数。
// 五个视图（由 host 的 uHintDebug 选择）：
//   1 = 命中三色：绿=窗口内命中 / 蓝=有窗口未命中 / 红=无窗口 / 橙=窗口外命中 /
//       亮灰=没有有效 Q（健康）/ 暗灰=早退；
//   2 = 叠加图：白=P、四色=4 个 Q 核、洋红=射线（P 由 uHintDebugPx 指定）；
//   3 = 主 pass 的覆盖率 A 灰度（在 main 里画，本文件不涉及）；
//   4 = 替换率 alpha 灰度（只在命中像素上有意义）；
//   5 = 橙色像素抽样：按 1/N 抽样状态 5（窗口外命中）的像素，把每条射线的
//       [起点 → 实际命中点]、命中点、4 个 Q 核画到一张独立的叠加图上
//       （同一对象共用一种紫色系颜色，见 SsrHintPalette）。这一档**不改反射图**，
//       叠加图由 tone map 之后混合 ⇒ 颜色不受曝光/tonemap 影响。

#ifndef JPOV_SRC_SSR_SSR_HINT_DEBUG_GLSL_H_
#define JPOV_SRC_SSR_SSR_HINT_DEBUG_GLSL_H_

namespace jpov {

// 抽样叠加图的对象上限（与 host 侧 kSsrHintDebugMaxObjects 必须一致）。
inline constexpr int kSsrHintDebugMaxObjects = 32;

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

// ── 抽样叠加图：五种紫色系（同一对象的三个元素共用一种）──
inline constexpr const char* kSsrHintDebugDrawCommon = R"glsl(
const int kDbgMaxObjects = 32;
uniform ivec2 uDbgPx[kDbgMaxObjects];   // 抽样对象的像素下标（GL 坐标）
uniform int   uDbgBf[kDbgMaxObjects];   // bit0 = 该像素的 base 命中是背面
uniform int   uDbgCount;                // 有效对象数（< kDbgMaxObjects）
uniform int   uDbgKind;                 // 0=射线（线段）1=实际命中点 2=Q 核 3=起点 P
uniform int   uDbgKernel;               // Q 核邻域边长 K（2/3/4 ⇒ 4/9/16 个点）
uniform float uDbgPointPx;              // 点的直径（全分辨率像素）

vec3 SsrHintPalette(int i) {
    int k = i - (i / 5) * 5;
    if (k == 0) {
        return vec3(0.62, 0.20, 0.95);      // 紫
    }
    if (k == 1) {
        return vec3(0.80, 0.62, 1.00);      // 浅紫
    }
    if (k == 2) {
        return vec3(0.92, 0.16, 0.58);      // 紫红
    }
    if (k == 3) {
        return vec3(0.32, 0.36, 1.00);      // 蓝紫
    }
    return vec3(0.72, 0.10, 0.88);          // 紫罗兰
}
)glsl";

// 顶点着色器：无属性，靠 gl_InstanceID 找对象、gl_VertexID 找端点。
// 每条射线在 VS 里重算一遍（SsrHintSample 与生产路径同一份实现 ⇒ 画出来的就是
// 算法实际用的射线/命中/Q，不是另一套近似）。
inline constexpr const char* kSsrHintDebugDrawVs = R"glsl(
out vec3 vColor;

void main() {
    int obj = gl_InstanceID;
    int qk = 0;
    if (uDbgKind == 2) {
        int kk = uDbgKernel * uDbgKernel;
        obj = gl_InstanceID / kk;
        qk = gl_InstanceID - obj * kk;
    }
    vec2 pos = vec2(-1.0e4);
    vColor = vec3(0.0);
    gl_PointSize = uDbgPointPx;
    if (obj < uDbgCount) {
        ivec2 ip = uDbgPx[obj];
        vec3 hit_color;
        float hit_alpha;
        SsrHintTrace trace;
        SsrHintSample(vec2(ip) + 0.5, uDbgBf[obj] != 0, hit_color, hit_alpha, trace);
        if (uDbgKind == 0) {
            pos = (gl_VertexID == 0) ? trace.p : trace.ray_end;
        } else if (uDbgKind == 1) {
            pos = trace.hit;
        } else if (uDbgKind == 2) {
            pos = trace.q[qk];
        } else {
            pos = trace.p;                  // 起点（抽样像素本身）= 橙色像素
        }
        vColor = SsrHintPalette(obj);
    }
    if (pos.x < 0.0) {
        pos = vec2(-1.0e4);                 // 无效元素 ⇒ 扔到裁剪外
    }
    gl_Position = vec4(pos / vec2(uFullRes) * 2.0 - 1.0, 0.0, 1.0);
}
)glsl";

// 片段着色器：uDbgRound = 1 时把方点裁成圆点（GL_POINTS 默认是方块）。
inline constexpr const char* kSsrHintDebugDrawFs = R"glsl(
in vec3 vColor;
uniform int uDbgRound;
out vec4 FragColor;

void main() {
    if (uDbgRound != 0 && dot(gl_PointCoord - vec2(0.5), gl_PointCoord - vec2(0.5)) > 0.25) {
        discard;
    }
    FragColor = vec4(vColor, 1.0);
}
)glsl";

}  // namespace jpov

#endif  // JPOV_SRC_SSR_SSR_HINT_DEBUG_GLSL_H_
