// JPOV FogCompositeV2Renderer —— 合成器 V2：**读背景、写输出**的透明合成趟。
//
// 与 V1（`FogCompositeRenderer`）的关系：
//   · V1 保留不动，作为 A/B 基线；它就地 over 进 HDR（`out = L + dst·T`），
//     从不读背景颜色，因此无法做「在另一个屏幕位置取背景」的折射。
//   · V2 把合成器变成一个真正的 pass：输入 = 不透明背景颜色 + 场景深度 + 雾场 +
//     透明层 + 水皮折射查找；输出 = 最终颜色（写到调用方绑定的目标 FBO）。
//     它**不**就地混合，也不再需要 `uSpectralOutput` 的两次 draw / alpha 技巧。
//
// 背景项的唯一变化（其余多段积分与 V1 逐项相同）：
//   straight:  term = (S_op − S_prev) + exp(−τ_op)·bg(uv)
//   refracted: term = S_b + exp(−τ_b)·bg(uv_hit)     （从 P_s 起的新前缀，不减 S_prev）
//   out = L + W·term
//
// 折射只是「背景取样位置」和「介质积分起点/方向」变了；WBO 层仍沿相机射线积分
// （屏幕空间层没有世界位置，无法与弯折射线重新求交）。froxel 雾只在水上，弯折段
// 全在水下 ⇒ 弯折段只调 MediumAt，**不调 FieldAt**（froxel 是相机射线参数化的）。
//
// 折射输入（`RefractionLookup`）：
//   · tex   : 水皮 WBO 的 att4（RG16F），内容 = 背景像素的归一化 uv；(-1,-1) = 无效；
//   · ior / level_y : 只用于上传 `uWaterIor` / `uWaterLevelY`（合成器本身不需要 IOR，
//     它用的是水皮已经算好的命中 uv + 命中点深度重建）。
//   · enabled : A/B 开关；关掉时与 V1 的 straight 路径逐像素一致。
//
// ⚠️ 调用方必须先绑定目标 FBO（只能有 color0），并保证 `scene_color_tex` 不是该 FBO
// 的附件（否则采样↔写入反馈环）。V2 自己保存/恢复 viewport / blend / depth / cull /
// 纹理单元 / program，不碰 FBO 的 draw buffer。

#ifndef JPOV_SRC_FOG_FOG_COMPOSITE_V2_RENDERER_H_
#define JPOV_SRC_FOG_FOG_COMPOSITE_V2_RENDERER_H_

#include <string>

#include "tools/jpov/interface/camera.h"
#include "tools/jpov/interface/render_command.h"
#include "tools/jpov/src/fog/fog_renderer.h"
#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/transparent_layer.h"
#include "tools/jpov/src/water/water_medium_math.h"   // WaterMediumSample（POD，GL-free）

namespace jpov {

// 水皮折射查找的输入（合成器 V2 专用）。
struct RefractionLookup {
    bool enabled = false;
    unsigned int tex = 0;        // RG16F：背景 uv；(-1,-1) = 无效
    float ior = 1.333f;          // 只上传给 `uWaterIor`（当前 main 不消费）
    float level_y = 0.0f;        // 水面世界高度（弯折段介质起点用）
    // 命中点距屏幕边的淡出宽度（像素）。0 = 不淡出（测试/极端 A/B 用）。
    float edge_fade_px = 24.0f;
};

class FogCompositeV2Renderer {
public:
    // 趟体：在 jpov::kFogCommonGlsl 之后拼接（公共前置提供 uNz/uBlockSide/uTilePx
    // 与 vTexCoord）。
    static constexpr const char* kFsComposite = R"glsl(

uniform sampler2D uScatter;
uniform int       uHasFog;
uniform sampler2D uSceneDepthTex;
uniform mat4  uInvVP;
uniform vec3  uCamPos;
uniform float uZNear;
uniform float uZFar;
uniform float uZScale;
uniform int   uGridCols;
uniform int   uGridRows;

// 背景（不透明 + 实心 SSR；水不写颜色/深度 ⇒ 整张都是「没有水的背景」）。
uniform sampler2D uSceneColor;
// 水皮折射查找（RG16F）：(u, v)；(-1,-1) = 无效。
uniform sampler2D uRefractionTex;
uniform int       uRefractOn;
// 命中点距屏幕边的淡出宽度（像素）。0 = 不淡出。
uniform float     uRefrEdgeFadePx;

out vec4 oColor;   // 最终颜色（调用方用 replace 写目标；本趟关 blend）

// 读某 tile 的 scatter 列在「位置 ℓ（= Nz·ln(z/near)/ln(far/near)）」处的 (τ, S)。
void SampleColumn(ivec2 tile_xy, float ell, out float tau, out vec3 S) {
    int t_hi = int(floor(ell));
    float fr = ell - float(t_hi);
    t_hi = clamp(t_hi, 0, uNz - 1);
    int t_lo = t_hi - 1;
    vec4 vhi = texelFetch(uScatter, ivec2(tile_xy.x + (t_hi % uBlockSide),
                                          tile_xy.y + (t_hi / uBlockSide)), 0);
    vec4 vlo = (t_lo >= 0)
        ? texelFetch(uScatter, ivec2(tile_xy.x + (t_lo % uBlockSide),
                                     tile_xy.y + (t_lo / uBlockSide)), 0)
        : vec4(0.0);
    tau = mix(vlo.x, vhi.x, fr);
    S   = mix(vlo.yzw, vhi.yzw, fr);
}

void SampleFogBilinear(vec2 px, float ell, out float tau, out vec3 S) {
    float cu = px.x / float(uTilePx) - 0.5;
    float cv = px.y / float(uTilePx) - 0.5;
    int tx0 = int(floor(cu));
    int ty0 = int(floor(cv));
    float fu = cu - float(tx0);
    float fv = cv - float(ty0);
    tau = 0.0;
    S = vec3(0.0);
    for (int dy = 0; dy < 2; ++dy) {
        int ty = clamp(ty0 + dy, 0, uGridRows - 1);
        float wy = (dy == 0) ? (1.0 - fv) : fv;
        for (int dx = 0; dx < 2; ++dx) {
            int tx = clamp(tx0 + dx, 0, uGridCols - 1);
            float wx = (dx == 0) ? (1.0 - fu) : fu;
            float w = wx * wy;
            float ctau;
            vec3  cS;
            SampleColumn(ivec2(tx * uBlockSide, ty * uBlockSide), ell, ctau, cS);
            tau += w * ctau;
            S   += w * cS;
        }
    }
}

float DepthToEll(float z) {
    z = clamp(z, uZNear, uZFar);
    return uZScale * log(z / uZNear);
}

uniform int       uLayerCount;
uniform sampler2D uLayer0Accum;
uniform sampler2D uLayer0Reveal;
uniform sampler2D uLayer0Depth;
uniform sampler2D uLayer0Add;
uniform sampler2D uLayer1Accum;
uniform sampler2D uLayer1Reveal;
uniform sampler2D uLayer1Depth;
uniform sampler2D uLayer1Add;
uniform sampler2D uLayer2Accum;
uniform sampler2D uLayer2Reveal;
uniform sampler2D uLayer2Depth;
uniform sampler2D uLayer2Add;
uniform sampler2D uLayer3Accum;
uniform sampler2D uLayer3Reveal;
uniform sampler2D uLayer3Depth;
uniform sampler2D uLayer3Add;

uniform float uDepthInfinityM;
uniform float uWaterInfiniteZ;
uniform int   uWaterLayerIndex;

const float kAdditiveOnlyDepthM = 1.0e30;
const float kMinAccumAlpha = 1.0e-8;

bool ResolveLayer(int i, vec2 uv, out vec3 c, out float t, out float z) {
    vec4 accum = vec4(0.0);
    float reveal = 1.0;
    float depth_sum = 0.0;
    vec3 add = vec3(0.0);
    if (i == 0) {
        accum = texture(uLayer0Accum, uv);
        reveal = texture(uLayer0Reveal, uv).r;
        depth_sum = texture(uLayer0Depth, uv).r;
        add = texture(uLayer0Add, uv).rgb;
    } else if (i == 1) {
        accum = texture(uLayer1Accum, uv);
        reveal = texture(uLayer1Reveal, uv).r;
        depth_sum = texture(uLayer1Depth, uv).r;
        add = texture(uLayer1Add, uv).rgb;
    } else if (i == 2) {
        accum = texture(uLayer2Accum, uv);
        reveal = texture(uLayer2Reveal, uv).r;
        depth_sum = texture(uLayer2Depth, uv).r;
        add = texture(uLayer2Add, uv).rgb;
    } else {
        accum = texture(uLayer3Accum, uv);
        reveal = texture(uLayer3Reveal, uv).r;
        depth_sum = texture(uLayer3Depth, uv).r;
        add = texture(uLayer3Add, uv).rgb;
    }
    if (!(accum.a > kMinAccumAlpha)) {
        if (!(max(max(add.r, add.g), add.b) > 0.0)) {
            c = vec3(0.0);
            t = 1.0;
            z = 0.0;
            return false;
        }
        c = add;
        t = 1.0;
        z = kAdditiveOnlyDepthM;
        return true;
    }
    float cov = clamp(1.0 - reveal, 0.0, 1.0);
    c = (accum.rgb / accum.a) * cov + add;
    t = clamp(reveal, 0.0, 1.0);
    z = depth_sum / accum.a;
    return true;
}

void FieldAt(vec3 ro, vec3 rd, float z_fog, float z_med, out vec3 tau, out vec3 S) {
    vec3 fog_tau = vec3(0.0);
    vec3 fog_S = vec3(0.0);
    if (uHasFog != 0) {
        float ct;
        vec3 cS;
        SampleFogBilinear(gl_FragCoord.xy, DepthToEll(z_fog), ct, cS);
        fog_tau = vec3(ct);
        fog_S = cS;
    }
    vec3 med_tau;
    vec3 med_S;
    MediumAt(ro, rd, z_med, med_tau, med_S);
    tau = fog_tau + med_tau;
    S = fog_S + med_S;
}

void main() {
    vec2 uv = vTexCoord;
    vec2 ndc = uv * 2.0 - 1.0;
    vec3 ro = uCamPos;

    float dndc = texture(uSceneDepthTex, uv).r;
    vec4 pw = uInvVP * vec4(ndc, dndc * 2.0 - 1.0, 1.0);
    vec3 p_scene = pw.xyz / pw.w;
    float z_op = length(p_scene - ro);
    float z_med = z_op;
    if (dndc >= 0.999999) {
        z_op = uDepthInfinityM;
        z_med = uWaterInfiniteZ;
    }
    vec3 rd = normalize(p_scene - ro);

    // 收集有效层 → 按代表深度升序。水层要记下**原始的** z̄（排序时会被强制 -1，
    // 折射的 P_s 需要它；V1 在这里把原值丢掉了）。
    vec3  layer_c[4];
    float layer_t[4];
    float layer_z[4];
    int n = 0;
    float water_z = 0.0;
    bool water_present = false;
    for (int i = 0; i < 4; ++i) {
        if (i >= uLayerCount) {
            break;
        }
        vec3 c;
        float t;
        float z;
        if (!ResolveLayer(i, uv, c, t, z)) {
            continue;
        }
        if (i == uWaterLayerIndex) {
            water_present = true;
            water_z = z;
            z = -1.0;   // 水面是相机在水上时最外层的界面
        }
        int j = n;
        while (j > 0 && layer_z[j - 1] > z) {
            layer_c[j] = layer_c[j - 1];
            layer_t[j] = layer_t[j - 1];
            layer_z[j] = layer_z[j - 1];
            --j;
        }
        layer_c[j] = c;
        layer_t[j] = t;
        layer_z[j] = z;
        ++n;
    }

    vec3  L = vec3(0.0);
    vec3  W = vec3(1.0);
    vec3  S_prev = vec3(0.0);
    for (int i = 0; i < n; ++i) {
        // 水面被强制 z=-1 ⇒ 必然排在 sorted index 0。不能用 `i == uWaterLayerIndex`：
        // 那个是**输入槽位下标**（水皮是最后 Add 的），不是排序后的下标 —— V1 在这里
        // 有一个潜在错位（水+条带同屏时会把“跳过介质前缀”套到别的层上）。V2 按
        // 「water_present && i == 0」判，避免把这个错误一起搬过来。
        bool is_water = water_present && (i == 0);
        float zi = is_water ? 0.0 : min(layer_z[i], z_op);
        vec3 tau_i;
        vec3 S_i;
        FieldAt(ro, rd, zi, zi, tau_i, S_i);
        L += W * (S_i - S_prev);
        L += W * exp(-tau_i) * layer_c[i];
        W *= vec3(layer_t[i]);
        S_prev = S_i;
    }

    vec3 tau_op;
    vec3 S_op;
    FieldAt(ro, rd, z_op, z_med, tau_op, S_op);

    vec4 bg_straight = texture(uSceneColor, uv);
    vec3 term = (S_op - S_prev) + exp(-tau_op) * bg_straight.rgb;

    // 折射：只在水上是水面最外层、且这一像素**没有别的 WBO 层**时。
    // 为什么要求 n == 1：弯折段用一条新的介质前缀（从 P_s 起），若同时还有别的层
    // 按相机射线积分，两段介质会在空间上重叠 —— 那是近似，不是严格分区。
    // v1 直接在没有其它层时才算折射，避免这个双计；有层的地方退回直线（层本来也不折射）。
    if (uRefractOn != 0 && uWaterLayerIndex >= 0 && water_z > 0.0 && n == 1) {
        vec2 refr = texture(uRefractionTex, uv).rg;
        if (refr.x >= 0.0 && refr.y >= 0.0) {
            vec2 vp = vec2(textureSize(uSceneColor, 0));
            vec2 e = min(refr, vec2(1.0) - refr);
            float edge_px = min(e.x * vp.x, e.y * vp.y);
            float fade = smoothstep(0.0, max(uRefrEdgeFadePx, 1.0e-3), edge_px);
            if (fade > 0.0) {
                float hit_ndc = texture(uSceneDepthTex, refr).r;
                if (hit_ndc < 0.999999) {
                    vec4 hw = uInvVP * vec4(refr * 2.0 - 1.0, hit_ndc * 2.0 - 1.0, 1.0);
                    vec3 P_bg = hw.xyz / hw.w;
                    vec3 P_s = ro + water_z * rd;
                    // 介质起点用 level_y − 1 mm（与水下支路同一条口径；波面高度不算介质）。
                    vec3 P_med = vec3(P_s.x, uWaterLevelY - 1.0e-3, P_s.z);
                    vec3 seg = P_bg - P_med;
                    float L_b = length(seg);
                    if (L_b > 1.0e-3) {
                        vec3 R_b = seg / L_b;
                        vec3 tau_b;
                        vec3 S_b;
                        MediumAt(P_med, R_b, L_b, tau_b, S_b);
                        vec3 term_b = S_b + exp(-tau_b) * texture(uSceneColor, refr).rgb;
                        term = mix(term, term_b, fade);
                    }
                }
            }
        }
    }

    oColor = vec4(L + W * term, bg_straight.a);
}
)glsl";

    FogCompositeV2Renderer() = default;
    ~FogCompositeV2Renderer();
    FogCompositeV2Renderer(const FogCompositeV2Renderer&) = delete;
    FogCompositeV2Renderer& operator=(const FogCompositeV2Renderer&) = delete;

    // 编译合成趟 program + 建 1×1 哑元。要求 GL context 已激活。
    // medium_glsl 的契约与 V1 相同：必须定义 MediumAt(ro,rd,z,...)；
    // nullptr = 用 kDefaultMediumGlsl（无额外介质）。
    void Init(ShaderManager* shader_mgr, const char* medium_glsl = nullptr);

    // 释放 Init 申请的资源（与 Init 对称，可重复调用）。
    void Finalize();

    // 全屏合成：把「背景 + 雾场 + 层 + 介质」写成最终颜色到**当前绑定的** FBO。
    //   scene_color_tex : 不透明背景颜色（opaque + 实心 SSR；水的 pass 不写它）。
    //   scene_depth_tex : MRT#1 场景深度（R32F）。
    // Pre-conditions: Init 已调用；调用方已绑定目标 FBO（color0）；scene_color_tex /
    //                 scene_depth_tex 不是该 FBO 的附件。
    void Draw(const FogField& field,
              unsigned int scene_color_tex,
              unsigned int scene_depth_tex,
              const Camera& cam,
              const float view_proj[16],
              const FogParams& params,
              const TransparentLayerSet& layers,
              const water::WaterMediumSample* medium,
              int water_layer_index,
              const RefractionLookup& refraction);

private:
    ShaderManager* shader_mgr_ = nullptr;
    unsigned int prog_composite_ = 0;
    std::string fs_composite_;
    unsigned int dummy_depth_tex_ = 0;    // 1×1 R32F（1.0）：无雾场/空槽占位
    unsigned int dummy_zero_tex_ = 0;     // 1×1 R32F（0.0）：无加法集
    unsigned int dummy_refr_tex_ = 0;     // 1×1 RG16F（-1,-1）：无折射
};

}  // namespace jpov

#endif  // JPOV_SRC_FOG_FOG_COMPOSITE_V2_RENDERER_H_
