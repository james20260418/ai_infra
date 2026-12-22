// JPOV CSM 遮蔽遮丑 — 屏幕空间同面双边模糊的 GLSL（header-only）
//
// 输入只有全分辨率场景深度（3D pass 的 MRT#1，R32F，gl_FragCoord.z，reversed-Z）与
// 全分辨率 CSM 遮蔽标量（MRT#4，R16F，1=受照、0=全影）。
// 每遍 = 可分离 5-tap 同面双边（H → V），迭代 N 遍（ShadowBlurConfig::iterations）。
// 同面判定与 GTAO 降噪同款（见 src/ao/ao_shader.h 的 kAoBlurFs）：
//   ① w=1/z 屏幕仿射预测残差软权（梯度由深度重建法线解析推导）；
//   ② 法线夹角软权；③ 跨深度壁垒硬拒（rel > kRelHardCut 不参与）。
// 背景（深度 <= kBgDepth）不参与模糊，直接原样写回。

#ifndef JPOV_SRC_SHADOW_BLUR_SHADOW_BLUR_SHADER_H_
#define JPOV_SRC_SHADOW_BLUR_SHADOW_BLUR_SHADER_H_

namespace jpov {

// 全屏三角形 VS（与 AO/SMAA 同款：无 VBO，靠 gl_VertexID 铺满屏幕）。
static const char* kShadowBlurFullscreenVs = R"glsl(
#version 330 core
out vec2 vUV;
void main() {
    vec2 pos;
    if (gl_VertexID == 0) {
        pos = vec2(-1.0, -1.0);
    } else if (gl_VertexID == 1) {
        pos = vec2(3.0, -1.0);
    } else {
        pos = vec2(-1.0, 3.0);
    }
    vUV = pos * 0.5 + 0.5;
    gl_Position = vec4(pos, 0.0, 1.0);
}
)glsl";

static const char* kShadowMaskBlurFs = R"glsl(
#version 330 core
in vec2 vUV;
uniform sampler2D uMask;   // CSM 遮蔽标量（R16F，1=受照）
uniform sampler2D uDepth;  // 全分辨率场景深度（R32F）
uniform float uNear;
uniform float uFar;
uniform float uTanHalf;    // tan(fovY/2)（法线重建用）
uniform float uAspect;     // width/height
uniform vec2  uDir;        // (1,0) 水平遍 / (0,1) 垂直遍
out vec4 FragColor;

const float kBgDepth = 1e-6;
const float kRelTol = 0.002;      // 软权尺度：rel 等于它时权重约减半
const float kRelHardCut = 0.02;   // rel 超过它：跨深度壁垒，硬拒

float LinearDepth(float d) {
    // reversed-Z：d=1→near、d=0→far。z = n*f/(d*(f-n)+n)；分母恒 >= n > 0，无 NaN 风险。
    return (uNear * uFar) / (d * (uFar - uNear) + uNear);
}

vec3 ViewPosAt(ivec2 p, ivec2 ts, out bool ok) {
    ivec2 c = clamp(p, ivec2(0), ts - ivec2(1));
    ok = (texelFetch(uDepth, c, 0).r > kBgDepth);
    float dist = LinearDepth(texelFetch(uDepth, c, 0).r);
    vec2 ndc = (vec2(c) + 0.5) / vec2(ts) * 2.0 - 1.0;
    return vec3(ndc.x * uAspect * uTanHalf * dist,
                ndc.y * uTanHalf * dist,
                -dist);
}

// 视空间法线：邻域取深度差更小的那一侧（同面差分）+ 叉乘；退化（屏幕边界）回退朝相机向量。
vec3 NormalAt(ivec2 p, ivec2 ts) {
    bool okc;
    vec3 P = ViewPosAt(p, ts, okc);
    if (!okc) {
        return vec3(0.0, 0.0, 1.0);
    }
    bool okl, okr, oku, okd;
    vec3 Pl = ViewPosAt(p - ivec2(1, 0), ts, okl);
    vec3 Pr = ViewPosAt(p + ivec2(1, 0), ts, okr);
    vec3 Pu = ViewPosAt(p + ivec2(0, 1), ts, oku);
    vec3 Pd = ViewPosAt(p - ivec2(0, 1), ts, okd);
    vec3 dx = (okr && (!okl || length(Pr - P) < length(Pl - P))) ? (Pr - P) : (P - Pl);
    vec3 dy = (oku && (!okd || length(Pu - P) < length(Pd - P))) ? (Pu - P) : (P - Pd);
    vec3 n = cross(dx, dy);
    float len = length(n);
    vec3 V = normalize(-P);
    if (len < 1.0e-12) {
        return V;
    }
    n /= len;
    if (dot(n, V) < 0.0) {
        n = -n;
    }
    return n;
}

// w = 1/z；背景/越界返回 ok=false。
float WAt(ivec2 p, ivec2 ts, out bool ok) {
    ivec2 c = clamp(p, ivec2(0), ts - ivec2(1));
    float d = texelFetch(uDepth, c, 0).r;
    ok = d > kBgDepth;
    return ok ? 1.0 / max(LinearDepth(d), 1.0e-4) : 0.0;
}

void main() {
    ivec2 ip = ivec2(gl_FragCoord.xy);
    ivec2 ts = textureSize(uMask, 0);
    float maskC = texelFetch(uMask, ip, 0).r;
    float dC = texelFetch(uDepth, ip, 0).r;
    if (dC <= kBgDepth) {
        FragColor = vec4(maskC, 0.0, 0.0, 1.0);   // 背景不参与模糊
        return;
    }
    float wC = 1.0 / max(LinearDepth(dC), 1.0e-4);

    vec3 nC = NormalAt(ip, ts);
    // w 屏幕梯度：由法线解析推导（同 ao_shader.h 的 kAoBlurFs，别改成邻居差分）。
    vec2 ndc = (vec2(ip) + 0.5) / vec2(ts) * 2.0 - 1.0;
    vec3 dirv = vec3(ndc.x * uAspect * uTanHalf, ndc.y * uTanHalf, -1.0);
    float nd = dot(nC, dirv);
    nd = (nd >= 0.0 ? 1.0 : -1.0) * max(abs(nd), 1.0e-4);
    float gx = (uAspect * uTanHalf * nC.x) * wC / nd * (2.0 / float(ts.x));
    float gy = (uTanHalf * nC.y) * wC / nd * (2.0 / float(ts.y));

    // 5-tap 高斯（σ ≈ 1.4）：k = -2..2
    const float kW[5] = float[5](0.3679, 0.7788, 1.0, 0.7788, 0.3679);
    float sum = maskC * kW[2];
    float wsum = kW[2];

    ivec2 step = ivec2(uDir);
    for (int k = -2; k <= 2; ++k) {
        if (k == 0) {
            continue;
        }
        ivec2 q = ip + step * k;
        if (q.x < 0 || q.y < 0 || q.x >= ts.x || q.y >= ts.y) {
            continue;
        }
        bool vq;
        float wq = WAt(q, ts, vq);
        if (!vq) {
            continue;
        }
        float dx = uDir.x * float(k);
        float dy = uDir.y * float(k);
        float wPred = wC + gx * dx + gy * dy;
        float rel = abs(wq - wPred) / max(abs(wPred), 1.0e-9);
        if (rel > kRelHardCut) {
            continue;   // ③ 跨深度壁垒：不参与
        }
        float wr = 1.0 / (rel + kRelTol);           // ① 深度软权
        float wn = clamp(dot(nC, NormalAt(q, ts)), 0.0, 1.0);   // ② 法线软权
        float w = kW[2 + k] * wr * wn;
        if (w <= 0.0) {
            continue;
        }
        sum += texelFetch(uMask, q, 0).r * w;
        wsum += w;
    }
    FragColor = vec4(sum / wsum, 0.0, 0.0, 1.0);
}
)glsl";

}  // namespace jpov

#endif  // JPOV_SRC_SHADOW_BLUR_SHADOW_BLUR_SHADER_H_
