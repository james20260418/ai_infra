// JPOV SkeletonRenderer — 蒙皮带骨物体渲染 + 蒙皮阴影（独立子渲染器，与 Object3DRenderer 平级）
//
// 管理蒙皮带骨渲染的 shader、材质纹理绑定、骨骼 pose atlas 查表、逐实例 draw，
// 以及蒙皮阴影 pass 的光空间深度绘制。作为 Renderer 的内部组件，生命周期与 Renderer
// 相同。
//
// 与 Object3DRenderer 的分工（两者互不依赖）：
//   Object3DRenderer  —— 静态 Object3D 的 PBR + 点光源 tile culling + 拾取/高亮。
//   SkeletonRenderer  —— 蒙皮带骨实例的 PBR（太阳直射 + 环境光，无点光源）+ 蒙皮阴影。
// 蒙皮网格的 PBR 片元与 Object3D 同光照模型，但排版为独立的 kMeshFs3dPBR 常量
// （见头文件顶部「一片 shader 字符串不可单测，就不要分开管理」的约定）。
//
// MeshManager / TextureManager / ShaderManager 由 Renderer 共享传入（不持有所有权）。
//
// 用例：
//   SkeletonRenderer skel;
//   skel.UploadSunData(shader_mgr, prog, shadow_fbos, vp, dvp, cfg, sun);
//   skel.UploadAmbient(shader_mgr, prog, ambient);
//   skel.DrawSkinnedMesh(cmd, cmds, mesh_mgr, texture_mgr, shader_mgr, mvp, prog, gh);
//   skel.DrawSkinnedMeshShadow(cmd, mesh_mgr, shader_mgr, gh, shadow_vp, depth_vp, sp);

#ifndef JPOV_SKELETON_RENDERER_H_
#define JPOV_SKELETON_RENDERER_H_

#include <string>
#include <vector>

#include "tools/jpov/interface/render_command.h"
#include "tools/jpov/interface/camera.h"
#include "tools/jpov/src/env_specular.h"
#include "tools/jpov/src/water/water_underwater_shading.h"
#include "tools/jpov/src/water/water_wave_shader.h"
#include "tools/jpov/src/instance_buffer.h"
#include "tools/jpov/src/mesh_manager.h"
#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/skeleton/skeleton_manager.h"
#include "tools/jpov/src/texture_manager.h"

namespace jpov {

class SkeletonRenderer {
public:
    SkeletonRenderer() = default;
    ~SkeletonRenderer() = default;

    SkeletonRenderer(const SkeletonRenderer&) = delete;
    SkeletonRenderer& operator=(const SkeletonRenderer&) = delete;

    // kShadowFs: 蒙皮阴影 pass 的 fragment shader。把蒙皮 VS 输出的线性深度写入颜色 .r。
    // 用 RGBA32F 颜色纹理存深度（而非 GL 深度缓冲），避开 headless/软渲染下
    // depth 纹理采样精度/格式不一致的问题（见 renderer.cc EnsureShadowFBO）。
    //   ⚠️ 与主 pass 同理分两个 program：不透明变体不含 discard（不降级 early-Z）；
    //      cutout 变体（宏 JPOV_ALPHA_CUTOUT）按 baseColor 贴图 alpha 做 alpha test，
    //      使镂空（alphaMode=MASK）蒙皮资产（如蕾丝裙）投出镂空影子。
    static constexpr const char* kShadowFs = R"glsl(
#version 330 core
in float vShadowDepth;
out vec4 FragColor;
#ifdef JPOV_ALPHA_CUTOUT
in vec2 vTexCoord;
uniform sampler2D uBaseColorTex;
uniform int   uHasBaseColorTex;
uniform float uAlphaCutoff;
#endif
void main() {
#ifdef JPOV_ALPHA_CUTOUT
    // alpha test：与蒙皮主 pass 同判据（baseColor 贴图 alpha < 阈值 → discard）。
    if (uHasBaseColorTex == 1 && texture(uBaseColorTex, vTexCoord).a < uAlphaCutoff) {
        discard;
    }
#endif
    FragColor = vec4(vShadowDepth, 0.0, 0.0, 1.0);
}
)glsl";

    // kMeshFs3dPBR: 蒙皮带骨物体的 GGX PBR fragment shader（太阳直射 + 天光 + 自发光）。
    //   仅服务蒙皮 program（kSkinnedVs + 本 FS），故无点光源/tile culling 分支：
    //   光照 = 太阳平行光（含 CSM 阴影）+ 全局环境光，两者均为无衰减的全局量。
    //   uHas*Tex 标志控制各通道走纹理采样还是常值 fallback。
    //   ⚠️ 类型是 std::string：源文由「字面量 + 共享片段 kEnvSpecularGlsl + 字面量」拼成
    //（环境镜面那段三份 PBR 片元共用，各自拷贝必然分叉，见 src/env_specular.h）。
    inline static const std::string kMeshFs3dPBR = std::string(R"glsl(
#version 330 core

in vec3 vWorldPos;
in vec3 vWorldNormal;
in vec2 vTexCoord;
in vec3 vWorldTangent;
// 逐实例 tint（flat）：颜色来自实例 state 的 BaseTint（misc RGB888），id 来自顶点 loc6.z。
flat in vec3 vInstTint0;
flat in vec3 vInstTint1;
flat in int vTintEnabled;
flat in int vTintIndex;
layout(location = 0) out vec4 FragColor;
// MRT #1：场景深度 = gl_FragCoord.z（窗口空间 NDC 深度）。vec4 + alpha=1 保证混合恒等写入。
layout(location = 1) out vec4 FragSceneDepth;
layout(location = 2) out vec4 FragAmbient;   // 间接/ambient 亮度（AO 只乘这一项）

uniform vec3 uCameraPos;
uniform float uCameraNear;   // 相机近平面距离（级联 0 的 near，级联过渡权重用）

uniform vec3  uBaseColor;
uniform sampler2D uBaseColorTex;
uniform int   uHasBaseColorTex;
uniform float uMetallic;
uniform sampler2D uMetallicTex;
uniform int   uHasMetallicTex;
uniform float uRoughness;
uniform sampler2D uRoughnessTex;
uniform int   uHasRoughnessTex;
uniform vec3  uEmissive;
uniform sampler2D uEmissiveTex;
uniform int   uHasEmissiveTex;
uniform float uAO;
uniform sampler2D uAoTex;
uniform int   uHasAoTex;
uniform sampler2D uNormalTex;
uniform int   uHasNormalTex;
uniform float uNormalScale;
// alpha test 阈值（仅 cutout program 使用；不透明 program 未引用 → location = -1）。
uniform float uAlphaCutoff;

// 太阳平行光（DirectionalLight）+ 级联阴影（CSM）。
// uHasSun=1 时施加直射 GGX 光照（diffuse+specular），并按片元距相机距离选级联，
// 采样对应 uShadowMap[c] 做 PCF 阴影；最后按距相机距离淡出影子强度。
uniform int   uHasSun;
uniform vec3  uSunDir;       // 光传播方向（归一化），从光源指向场景
uniform vec3  uSunColor;     // 光颜色
uniform float uSunIntensity;
// 天体**角半径** θ（弧度）：镜面高光的带宽下限，见 object3d_renderer.h 的同名 uniform。
// 半向量只偏 θ/2 ⇒ 并进 a2 的是 (θ/2)²（docs/jpov_specular_bandwidth.md §1.6②）。
uniform float uSunAngularRadius;
uniform int   uCascadeCount;          // 级联段数
uniform float uCascadeRanges[5];      // 各级联 far 距离（严格递增；末项=总阴影距离）
uniform float uCascadeBlendFraction;   // 级联间混合带宽度（占该级联跨度的比例，见 ShadowConfig::cascade_blend_fraction）
uniform sampler2D uShadowMap[5];      // 各级联光空间深度贴图（TEXTURE7+i，.r = 线性深度，相对主视锥中心）
uniform mat4  uShadowVP[5];           // 各级联光空间 ViewProj（用于把 world_pos 投影到 shadow map uv)
uniform mat4  uShadowDepthVP[5];      // 各级联光空间线性深度矩阵（DepthProj*view，.z = 相对主视锥中心的线深）
uniform float uShadowTexel[5];        // 各级联 1.0/shadow map 尺寸（PCF 纹素步长）
uniform int   uShadowBiasOverride;      // 0=自动几何推导（默认）；1=用手工 uShadowBiasCascade
uniform float uShadowTexelWorld[5];     // 每级联单纹素世界边长（米），自动偏置用
uniform float uShadowBiasCascade[5];    // override 的等效单纹素世界边长（米），仅 override=1 时用

// ---- PCF 采样核（每帧经 uPcfMode 选择；见 ShadowPcfConfig）----
// uPcfMode==0：固定规则网格 (2·kGridPcfRadiusT+1)² 点（经典 3×3）。
// uPcfMode==1：黄金角螺旋 uPcfTapCount 点（等面积布点），采样盘半径 uPcfRadiusTexels 纹素。
const int   kGridPcfRadiusT   = 1;                                  // 网格核半径（纹素）：3×3 → 1
const int   kGridPcfTapCountT = (2*kGridPcfRadiusT+1) * (2*kGridPcfRadiusT+1);
const int   kMaxPcfTaps       = 64;   // == ShadowPcfConfig::kMaxPcfTaps（uPcfOffsets 长度）
uniform int   uPcfMode;          // 0=规则网格；1=黄金角螺旋
uniform int   uPcfTapCount;      // 螺旋采样点数 N（仅 mode==1；1..kMaxPcfTaps）
uniform float uPcfRadiusTexels;  // 采样盘半径 R（纹素，仅 mode==1；>0）——亦用于自动偏置
uniform float uPcfInvTapCount;   // 1/N（除法→乘倒数；仅 mode==1 用）
// 黄金角螺旋采点偏移（纹素，已 ×R）：CPU 预算（见 ShadowPcfConfig::GoldenSpiralOffsets）。
// 仅前 uPcfTapCount 项有效。把 per-tap 的 sqrt/除法/cos/sin 移出 shader。
uniform vec2  uPcfOffsets[kMaxPcfTaps];
// ---- 深度偏置与「采样核有效半径」联动（改核半径，偏置自动跟随）----
const float kBiasSafety    = 1.5;                               // 满径安全裕度
const float kMinShadowBias = 0.01;                              // 全局兜底（米）
// 级联权重早退阈值：权重 (wlo·whi) 不大于此值即跳过该级联的 PCF 采样。
// 与 computeSunShadow 末尾的 `wsum > 1e-5` 同量级——远小于该量的权重对
// 最终 shadow 的贡献低于浮点有效精度，跳过不改变可见结果。
const float kShadowWeightEps = 1e-5;
uniform float uShadowFadeStart;       // 影子淡出起点（距相机）
uniform float uShadowFadeEnd;         // 影子淡出终点（此距离后无影子）

// 全局环境光（AmbientLight）：无方向、无影子，照亮背阳面。
uniform vec3  uAmbientColor;      // 环境光色调（RGB）
uniform float uAmbientIntensity;  // 环境光亮度标量（乘 color）
// 三色环境光（可选，增量扩展）：uAmbientTricolorEnabled==1 时按片元法线仰角在
// [天, 天际线, 地] 间插值，**替代** uAmbientColor；==0 时走上面的单色。
uniform int   uAmbientTricolorEnabled;
uniform vec3  uAmbientTricolor[3];

const float PI = 3.14159265;

// 阴影因子：对世界坐标在指定级联里采样深度贴图，返回 [0,1]，1=完全受照，0=完全在影子里。
// shadow map 存的是**相对主视锥中心的原始线性深度**（米，见 kShadowVs）；
// 主 pass 用 uShadowDepthVP[c]（DepthProj*view）把 world_pos 重投到同一线性深度，
// 两端同源一致、不经 near/far 归一化。
// ⚠️ PCF：核由 uPcfMode 选——规则网格 (2·kGridPcfRadiusT+1)²（3×3）或黄金角螺旋
// uPcfTapCount 点；二者皆“二值比较取均值”的软阴影（参数见 ShadowPcfConfig）。
// depth bias（自动推导，见 ShadowConfig::cascade_bias）：
//     bias_c = max(kMinShadowBias, kBiasSafety · 有效半径 · texelW_c · tanθ)
//     texelW_c = uShadowTexelWorld[c]（该级联单纹素世界边长，米；自动）
//             或 uShadowBiasCascade[c]（override：手工等效边长）
//     tanθ = sqrt(1-(N·Ld)²)/max(N·Ld,1e-3)，Ld = 深度轴方向（从 uShadowDepthVP 的 z 行取，
//            即阴影 pass 实际用的光传播方向的反向 —— 与深度比较同源；不能用 uSunDir，
//            因为阴影 pass 会对近平行的光方向做偏置以避开 lookAt 退化）
//   推导：平坦接收面在一个纹素足迹内的光轴深度偏离 = texelWorld·tanθ
//         （足迹被拉长为 t/cosθ，深度梯度 sinθ，相乘 = t·tanθ）；
//         PCF 会采到「有效半径」个纹素外，故再乘有效半径（= pcfEffectiveRadiusTexels()）。
//   ⚠️ 2026-09-17 教训：旧式 bias_base*(1-NdotL) 在垂直光（NdotL→1）下被乘成 0、
//   退化为 minBias=0.01，而远级联单纹素大（C2 13.2cm/C3 46.6cm/C4 72.6cm），
//   平坦地面深度误差 texelWorld·tanθ 超过 0.01 → 地面自阴影 acne
//   （表现为地平线下方一条随级联纹素呈大格子的暗带）。
// ⚠️ GLSL 330 桌面版禁止非编译期常量的 sampler 数组索引，故各级联必须拆成
// 独立函数（或 if/else 全展开），不能 shadowFactorCascade(c, ...) 里动态取
// uShadowMap[c]。这里按 kMaxCascades=5 手写全展开。
// 阴影因子（单级联 C0）：输出 {shadow, covered}。
// covered=1 表示世界坐标落在该级联 shadow map 的 uv 覆盖内（有效采样）；
// covered=0 表示不在（uv 越界）—— 此时不贡献 shadow，由 computeSunShadow
// 用其他覆盖该片元的级联做 blend，避免“shadow map 边缘被硬裁成无影”。
// PCF 采样核的「有效半径」（纹素）：采样最远覆盖多少个纹素。自动深度偏置用它。
// 网格核 = kGridPcfRadiusT；螺旋核 = uPcfRadiusTexels（螺旋最外圈 ≈ R）。
float pcfEffectiveRadiusTexels() {
    return (uPcfMode == 1) ? uPcfRadiusTexels : float(kGridPcfRadiusT);
}
// PCF 阴影采样：在 shadow_map 的 uv 邻域对 cur（已减偏置的线性深度）做
// 「cur <= 深度」二值比较并求平均 → [0,1]（1=受照，0=全影）。
//   uPcfMode==0：固定规则网格 (2R+1)² 点，箱式平均（经典 3×3）。
//   uPcfMode==1：黄金角螺旋 N 点——采点偏移由 CPU 预算于 uPcfOffsets（公式真值来源见
//                ShadowPcfConfig::GoldenSpiralOffsets），此处只剩查表 + 乘加。
float pcfShadow(sampler2D shadow_map, vec2 uv, float cur, float texel_step) {
    float s = 0.0;
    if (uPcfMode == 1) {
        for (int i = 0; i < uPcfTapCount; ++i) {
            s += (cur <= texture(shadow_map, uv + uPcfOffsets[i] * texel_step).r) ? 1.0 : 0.0;
        }
        return s * uPcfInvTapCount;
    }
    for (int dy = -kGridPcfRadiusT; dy <= kGridPcfRadiusT; ++dy) {
        for (int dx = -kGridPcfRadiusT; dx <= kGridPcfRadiusT; ++dx) {
            s += (cur <= texture(shadow_map, uv + vec2(float(dx), float(dy)) * texel_step).r) ? 1.0 : 0.0;
        }
    }
    return s / float(kGridPcfTapCountT);
}
void shadowFactorC0(vec3 world_pos, vec3 N, vec3 L, out float shadow, out float covered) {
    vec4 lsp = uShadowVP[0] * vec4(world_pos, 1.0);
    vec3 ndc = lsp.xyz / lsp.w;
    vec2 uv = ndc.xy * 0.5 + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) { shadow = 0.0; covered = 0.0; return; }
    vec4 dpos = uShadowDepthVP[0] * vec4(world_pos, 1.0);
    float cur = dpos.z / dpos.w;
    // 深度偏置（推导见 ShadowConfig::cascade_bias）：自动=几何推导，override=手工等效边长。
    // 深度轴方向 = uShadowDepthVP 的 z 行（= 阴影 pass 实际用的光传播方向）。
    // 用它算 tanθ 而非 uSunDir：阴影 pass 在光方向近平行世界 up 时会偏置方向以避开
    // lookAt 退化，此时深度轴与 uSunDir 不同（平坦地面仍有真实深度梯度）。
    vec3 dfwd0 = vec3(uShadowDepthVP[0][0][2], uShadowDepthVP[0][1][2], uShadowDepthVP[0][2][2]);
    vec3 Ld0 = -normalize(dfwd0);
    float ndl0 = max(dot(N, Ld0), 1e-3);
    float tanTheta0 = sqrt(max(1.0 - ndl0*ndl0, 0.0)) / ndl0;
    float texelW0 = (uShadowBiasOverride != 0) ? uShadowBiasCascade[0]
                                                 : uShadowTexelWorld[0];
    cur -= max(kMinShadowBias,
               kBiasSafety * pcfEffectiveRadiusTexels() * texelW0 * tanTheta0);
    shadow = pcfShadow(uShadowMap[0], uv, cur, uShadowTexel[0]);
    covered = 1.0;
}
void shadowFactorC1(vec3 world_pos, vec3 N, vec3 L, out float shadow, out float covered) {
    vec4 lsp = uShadowVP[1] * vec4(world_pos, 1.0);
    vec3 ndc = lsp.xyz / lsp.w;
    vec2 uv = ndc.xy * 0.5 + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) { shadow = 0.0; covered = 0.0; return; }
    vec4 dpos = uShadowDepthVP[1] * vec4(world_pos, 1.0);
    float cur = dpos.z / dpos.w;
    // 深度偏置（推导见 ShadowConfig::cascade_bias）：自动=几何推导，override=手工等效边长。
    // 深度轴方向 = uShadowDepthVP 的 z 行（= 阴影 pass 实际用的光传播方向）。
    // 用它算 tanθ 而非 uSunDir：阴影 pass 在光方向近平行世界 up 时会偏置方向以避开
    // lookAt 退化，此时深度轴与 uSunDir 不同（平坦地面仍有真实深度梯度）。
    vec3 dfwd1 = vec3(uShadowDepthVP[1][0][2], uShadowDepthVP[1][1][2], uShadowDepthVP[1][2][2]);
    vec3 Ld1 = -normalize(dfwd1);
    float ndl1 = max(dot(N, Ld1), 1e-3);
    float tanTheta1 = sqrt(max(1.0 - ndl1*ndl1, 0.0)) / ndl1;
    float texelW1 = (uShadowBiasOverride != 0) ? uShadowBiasCascade[1]
                                                 : uShadowTexelWorld[1];
    cur -= max(kMinShadowBias,
               kBiasSafety * pcfEffectiveRadiusTexels() * texelW1 * tanTheta1);
    shadow = pcfShadow(uShadowMap[1], uv, cur, uShadowTexel[1]);
    covered = 1.0;
}
void shadowFactorC2(vec3 world_pos, vec3 N, vec3 L, out float shadow, out float covered) {
    vec4 lsp = uShadowVP[2] * vec4(world_pos, 1.0);
    vec3 ndc = lsp.xyz / lsp.w;
    vec2 uv = ndc.xy * 0.5 + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) { shadow = 0.0; covered = 0.0; return; }
    vec4 dpos = uShadowDepthVP[2] * vec4(world_pos, 1.0);
    float cur = dpos.z / dpos.w;
    // 深度偏置（推导见 ShadowConfig::cascade_bias）：自动=几何推导，override=手工等效边长。
    // 深度轴方向 = uShadowDepthVP 的 z 行（= 阴影 pass 实际用的光传播方向）。
    // 用它算 tanθ 而非 uSunDir：阴影 pass 在光方向近平行世界 up 时会偏置方向以避开
    // lookAt 退化，此时深度轴与 uSunDir 不同（平坦地面仍有真实深度梯度）。
    vec3 dfwd2 = vec3(uShadowDepthVP[2][0][2], uShadowDepthVP[2][1][2], uShadowDepthVP[2][2][2]);
    vec3 Ld2 = -normalize(dfwd2);
    float ndl2 = max(dot(N, Ld2), 1e-3);
    float tanTheta2 = sqrt(max(1.0 - ndl2*ndl2, 0.0)) / ndl2;
    float texelW2 = (uShadowBiasOverride != 0) ? uShadowBiasCascade[2]
                                                 : uShadowTexelWorld[2];
    cur -= max(kMinShadowBias,
               kBiasSafety * pcfEffectiveRadiusTexels() * texelW2 * tanTheta2);
    shadow = pcfShadow(uShadowMap[2], uv, cur, uShadowTexel[2]);
    covered = 1.0;
}
void shadowFactorC3(vec3 world_pos, vec3 N, vec3 L, out float shadow, out float covered) {
    vec4 lsp = uShadowVP[3] * vec4(world_pos, 1.0);
    vec3 ndc = lsp.xyz / lsp.w;
    vec2 uv = ndc.xy * 0.5 + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) { shadow = 0.0; covered = 0.0; return; }
    vec4 dpos = uShadowDepthVP[3] * vec4(world_pos, 1.0);
    float cur = dpos.z / dpos.w;
    // 深度偏置（推导见 ShadowConfig::cascade_bias）：自动=几何推导，override=手工等效边长。
    // 深度轴方向 = uShadowDepthVP 的 z 行（= 阴影 pass 实际用的光传播方向）。
    // 用它算 tanθ 而非 uSunDir：阴影 pass 在光方向近平行世界 up 时会偏置方向以避开
    // lookAt 退化，此时深度轴与 uSunDir 不同（平坦地面仍有真实深度梯度）。
    vec3 dfwd3 = vec3(uShadowDepthVP[3][0][2], uShadowDepthVP[3][1][2], uShadowDepthVP[3][2][2]);
    vec3 Ld3 = -normalize(dfwd3);
    float ndl3 = max(dot(N, Ld3), 1e-3);
    float tanTheta3 = sqrt(max(1.0 - ndl3*ndl3, 0.0)) / ndl3;
    float texelW3 = (uShadowBiasOverride != 0) ? uShadowBiasCascade[3]
                                                 : uShadowTexelWorld[3];
    cur -= max(kMinShadowBias,
               kBiasSafety * pcfEffectiveRadiusTexels() * texelW3 * tanTheta3);
    shadow = pcfShadow(uShadowMap[3], uv, cur, uShadowTexel[3]);
    covered = 1.0;
}
void shadowFactorC4(vec3 world_pos, vec3 N, vec3 L, out float shadow, out float covered) {
    vec4 lsp = uShadowVP[4] * vec4(world_pos, 1.0);
    vec3 ndc = lsp.xyz / lsp.w;
    vec2 uv = ndc.xy * 0.5 + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) { shadow = 0.0; covered = 0.0; return; }
    vec4 dpos = uShadowDepthVP[4] * vec4(world_pos, 1.0);
    float cur = dpos.z / dpos.w;
    // 深度偏置（推导见 ShadowConfig::cascade_bias）：自动=几何推导，override=手工等效边长。
    // 深度轴方向 = uShadowDepthVP 的 z 行（= 阴影 pass 实际用的光传播方向）。
    // 用它算 tanθ 而非 uSunDir：阴影 pass 在光方向近平行世界 up 时会偏置方向以避开
    // lookAt 退化，此时深度轴与 uSunDir 不同（平坦地面仍有真实深度梯度）。
    vec3 dfwd4 = vec3(uShadowDepthVP[4][0][2], uShadowDepthVP[4][1][2], uShadowDepthVP[4][2][2]);
    vec3 Ld4 = -normalize(dfwd4);
    float ndl4 = max(dot(N, Ld4), 1e-3);
    float tanTheta4 = sqrt(max(1.0 - ndl4*ndl4, 0.0)) / ndl4;
    float texelW4 = (uShadowBiasOverride != 0) ? uShadowBiasCascade[4]
                                                 : uShadowTexelWorld[4];
    cur -= max(kMinShadowBias,
               kBiasSafety * pcfEffectiveRadiusTexels() * texelW4 * tanTheta4);
    shadow = pcfShadow(uShadowMap[4], uv, cur, uShadowTexel[4]);
    covered = 1.0;
}

// 按片元到相机的距离，对**所有级联**加权混合阴影（级联间交叉 fade）。
// 返回最终阴影因子 [0,1]（1=完全受照无影，0=全影）。
// 按片元到相机的距离，对“主分级联 + 相邻级联”加权混合阴影（级联间交叉 fade）。
// 返回最终阴影因子 [0,1]（1=完全受照无影，0=全影）。
//
// 级联间 blend：在级联边界附近，相邻级联的权重互补——前级联在远端平滑降、
// 后级联在近端平滑升（smoothstep 边界重叠区），两者权重和恒≈1，消除不同级联
// 分辨率造成的硬分界/亮度跳变。片元深度在其主级联区间内，故主级联权重不会归零，
// 边界处不会出现“影子消失的细缝”。uv 越界（covered=0）的级联不贡献，由覆盖
// 它的其他级联供影（避免 shadow map 边缘被硬裁成无影）。
float computeSunShadow(vec3 world_pos, vec3 N, vec3 L, float frag_dist) {
    if (uCascadeCount <= 0 || uHasSun == 0) return 1.0;
    if (frag_dist >= uShadowFadeEnd) return 1.0;   // 淡出结束无影子

    float cNear[5]; cNear[0] = uCameraNear;
    for (int i = 1; i < 5; ++i) cNear[i] = (i <= uCascadeCount) ? uCascadeRanges[i-1] : cNear[i-1];

    float s; float cv;
    float wsum = 0.0;
    float wshadow = 0.0;

    // 每个实际声明的级联：近端升 × 远端降的平滑权重（与相邻级联互补）。
    // blend 宽度 = 该级联跨度 × uCascadeBlendFraction。级联0 近端 / 末级联远端无邻居 → 恒 1。
    //
    // ⚠️ 早退（重要）：权重 (wlo·whi) 只依赖 frag_dist，与 shadow map 采样无关。
    // 绝大多数片元只有 1~2 个级联权重非零（其余权重为 0，对 wsum/wshadow 贡献
    // 恒为 0）。因此在**调用 shadowFactorCn 之前**先判权重：为 0 则整段跳过，
    // 省下该级联的 3×3 PCF（9 次纹理采样）。结果与不跳过**完全等价**（跳过的项
    // 贡献 = 0 · s），仅去掉纯浪费的采样。
    // 实测（默认 5 级联配置）：片元平均只 1.24 个级联权重非零，跳过约 75% 采样。
    if (uCascadeCount >= 1) {
        float n = uCameraNear, f = uCascadeRanges[0]; float b = uCascadeBlendFraction*(f-n);
        float wlo = (uCascadeCount>=2) ? smoothstep(n - b, n + b, frag_dist) : 1.0;
        float whi = (uCascadeCount>=2) ? (1.0 - smoothstep(f - b, f + b, frag_dist)) : 1.0;
        float w0 = wlo * whi;
        if (w0 > kShadowWeightEps) {
            shadowFactorC0(world_pos, N, L, s, cv);
            float cw = w0 * cv; wsum += cw; wshadow += cw * s;
        }
    }
    if (uCascadeCount >= 2) {
        float n = uCascadeRanges[0], f = uCascadeRanges[1]; float b = uCascadeBlendFraction*(f-n);
        float wlo = smoothstep(n - b, n + b, frag_dist);
        float whi = (uCascadeCount>=3) ? (1.0 - smoothstep(f - b, f + b, frag_dist)) : 1.0;
        float w1 = wlo * whi;
        if (w1 > kShadowWeightEps) {
            shadowFactorC1(world_pos, N, L, s, cv);
            float cw = w1 * cv; wsum += cw; wshadow += cw * s;
        }
    }
    if (uCascadeCount >= 3) {
        float n = uCascadeRanges[1], f = uCascadeRanges[2]; float b = uCascadeBlendFraction*(f-n);
        float wlo = smoothstep(n - b, n + b, frag_dist);
        float whi = (uCascadeCount>=4) ? (1.0 - smoothstep(f - b, f + b, frag_dist)) : 1.0;
        float w2 = wlo * whi;
        if (w2 > kShadowWeightEps) {
            shadowFactorC2(world_pos, N, L, s, cv);
            float cw = w2 * cv; wsum += cw; wshadow += cw * s;
        }
    }
    if (uCascadeCount >= 4) {
        float n = uCascadeRanges[2], f = uCascadeRanges[3]; float b = uCascadeBlendFraction*(f-n);
        float wlo = smoothstep(n - b, n + b, frag_dist);
        float whi = (uCascadeCount>=5) ? (1.0 - smoothstep(f - b, f + b, frag_dist)) : 1.0;
        float w3 = wlo * whi;
        if (w3 > kShadowWeightEps) {
            shadowFactorC3(world_pos, N, L, s, cv);
            float cw = w3 * cv; wsum += cw; wshadow += cw * s;
        }
    }
    if (uCascadeCount >= 5) {
        float n = uCascadeRanges[3], f = uCascadeRanges[4]; float b = uCascadeBlendFraction*(f-n);
        float wlo = smoothstep(n - b, n + b, frag_dist);
        float whi = 1.0;
        float w4 = wlo * whi;
        if (w4 > kShadowWeightEps) {
            shadowFactorC4(world_pos, N, L, s, cv);
            float cw = w4 * cv; wsum += cw; wshadow += cw * s;
        }
    }

    float shadow = (wsum > 1e-5) ? (wshadow / wsum) : 1.0;
    float fade = 1.0 - clamp((frag_dist - uShadowFadeStart) / max(uShadowFadeEnd - uShadowFadeStart, 1e-5), 0.0, 1.0);
    return mix(1.0, shadow, fade);
}

vec3 fresnelSchlick(float cosTheta, vec3 F0) {
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

float distributionGGX(vec3 N, vec3 H, float a2) {
    float NdotH = max(dot(N, H), 0.0);
    float NdotH2 = NdotH * NdotH;
    float denom = NdotH2 * (a2 - 1.0) + 1.0;
    denom = PI * denom * denom;
    // ⚠️ 护栏 1e-30（不是 1e-7）：NoH→1 时 denom ≈ π·a2²，a2 < 1.8e-4（roughness < 0.115）
    //   时 π·a2² 就小于 1e-7 ⇒ 峰值被钳住，**越光滑反而越暗**且能量不守恒。
    return a2 / max(denom, 1e-30);
}

// α = roughness²，a2 = α² = roughness⁴（JPOV/Filament 口径）。
float ggxAlpha2(float roughness) {
    float a = roughness * roughness;
    return a * a;
}

float geometrySchlickGGX(float NdotX, float roughness) {
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return NdotX / (NdotX * (1.0 - k) + k);
}

float geometrySmith(vec3 N, vec3 V, vec3 L, float roughness) {
    float NdotV = max(dot(N, V), 0.0);
    float NdotL = max(dot(N, L), 0.0);
    return geometrySchlickGGX(NdotV, roughness) * geometrySchlickGGX(NdotL, roughness);
}
)glsl") + kEnvSpecularGlsl + water::kWaterWaveGlsl + water::kUnderwaterAttenGlsl +
          water::kWaterCausticGlsl + R"glsl(
void main() {
    vec3 N = normalize(vWorldNormal);
    vec3 V = normalize(uCameraPos - vWorldPos);

    if (uHasNormalTex == 1) {
        vec3 tex_normal = texture(uNormalTex, vTexCoord).rgb * 2.0 - 1.0;
        tex_normal = normalize(tex_normal);
        tex_normal.xy *= uNormalScale;
        tex_normal = normalize(tex_normal);
        vec3 T = normalize(vWorldTangent - dot(vWorldTangent, N) * N);
        vec3 B = normalize(cross(N, T));
        mat3 TBN = mat3(T, B, N);
        N = normalize(TBN * tex_normal);
    }

    // 双面渲染：背面（gl_FrontFacing==false）法线翻转，否则朝内的背面光照错误。
    // 与渲染端按材质 glDisable(GL_CULL_FACE) 配套（见 DrawSkinnedMesh）。
    if (!gl_FrontFacing) {
        N = -N;
    }

    vec4 base_texel = (uHasBaseColorTex == 1)
        ? texture(uBaseColorTex, vTexCoord)
        : vec4(uBaseColor, 1.0);
    vec3 base_color = base_texel.rgb;

    // 逐实例 base tint：只乘 baseColor；id 0 不换色，1/2 用本实例自己的调色板。
    if (vTintEnabled == 1) {
        if (vTintIndex == 1) {
            base_color *= vInstTint0;
        } else if (vTintIndex >= 2) {
            base_color *= vInstTint1;
        }
    }

#ifdef JPOV_ALPHA_CUTOUT
    // alpha test（cutout）：baseColor 贴图 alpha < 阈值的片元丢弃。
    // 本段由独立 program（宏 JPOV_ALPHA_CUTOUT）编译，使不透明 program 不含 discard
    //（否则编译器保守地把 early-Z 的 depth-write 快路径降级）。
    if (uHasBaseColorTex == 1 && base_texel.a < uAlphaCutoff) {
        discard;
    }
#endif

    float metallic = (uHasMetallicTex == 1)
        ? texture(uMetallicTex, vTexCoord).r
        : uMetallic;
    float roughness = (uHasRoughnessTex == 1)
        ? texture(uRoughnessTex, vTexCoord).r
        : uRoughness;
    vec3 emissive = (uHasEmissiveTex == 1)
        ? texture(uEmissiveTex, vTexCoord).rgb
        : uEmissive;
    float ao = (uHasAoTex == 1)
        ? texture(uAoTex, vTexCoord).r
        : uAO;
    ao = clamp(ao, 0.0, 1.0);

    // 环境光：三色梯度（开关开）或单色（关）。intensity 对两者同样生效。
    // 环境光：三色梯度（开关开）或单色（关）。intensity 对两者同样生效。
    vec3 ambient;
    if (uAmbientTricolorEnabled == 1) {
        float ambient_up = clamp(N.y, -1.0, 1.0);
        vec3 amb3 = (ambient_up >= 0.0)
            ? mix(uAmbientTricolor[1], uAmbientTricolor[0], ambient_up)    // 天际线→天
            : mix(uAmbientTricolor[1], uAmbientTricolor[2], -ambient_up);  // 天际线→地
        ambient = amb3 * uAmbientIntensity;
    } else {
        ambient = uAmbientColor * uAmbientIntensity;
    }
    // 水下照明衰减（照明侧）：逐片元按深度乘增益，水上/开关关 = 1。
    vec3 w_amb_atten;
    vec3 w_sun_atten;
    WaterAttenuation(vWorldPos, w_amb_atten, w_sun_atten);
    w_sun_atten *= WaterCausticGain(vWorldPos);
    ambient *= w_amb_atten;

    vec3 total_diffuse = vec3(0.0);
    vec3 total_specular = vec3(0.0);

    // ── 太阳平行光（直射 GGX diffuse + specular，× 级联阴影因子）──
    // 平行光无衰减、方向全局，独立于 tile culling 的点光源循环。
    if (uHasSun == 1) {
        vec3 L = normalize(-uSunDir);       // 从片元指向光源
        float NdotL = max(dot(N, L), 0.0);
        if (NdotL > 0.0) {
            float frag_dist = length(uCameraPos - vWorldPos);
            float shadow = computeSunShadow(vWorldPos, N, L, frag_dist);
            vec3 light_col = uSunColor * uSunIntensity * shadow * w_sun_atten;

            // diffuse（Lambert + 菲涅尔去金属部分）
            vec3 Hd = normalize(L + V);
            vec3 Fd = fresnelSchlick(max(dot(Hd, V), 0.0),
                         mix(vec3(0.04), base_color, metallic));
            vec3 kD = (vec3(1.0) - Fd) * (1.0 - metallic);
            total_diffuse += light_col * (kD * base_color / PI) * NdotL;

            // specular（GGX Cook-Torrance）
            // a2_eff = roughness⁴ + (θ/2)²：光源角半径给 δ BRDF 一个带宽下限。
            // r=0 时没有这一项 D 恒为 0（太阳的像彻底消失）—— 见 docs/jpov_specular_bandwidth.md。
            vec3 H = normalize(L + V);
            float NdotV = max(dot(N, V), 0.0);
            vec3 F0 = mix(vec3(0.04), base_color, metallic);
            vec3 F = fresnelSchlick(max(dot(H, V), 0.0), F0);
            float sun_a2 = ggxAlpha2(roughness) +
                           0.25 * uSunAngularRadius * uSunAngularRadius;
            float D = distributionGGX(N, H, sun_a2);
            float G = geometrySmith(N, V, L, roughness);
            vec3 spec = (F * D * G) / max(4.0 * NdotL * NdotV, 1e-5);
            total_specular += light_col * spec * NdotL;
        }
    }

    // 光照分层：颜色写完整结果（AO 关闭时零回归），ambient 项另写 MRT#2 供 AO 只乘它。
    vec3 indirect = ambient * base_color * ao / PI;
    vec3 result = indirect + total_diffuse + total_specular
                + EnvSpecularTerm(N, V, roughness, metallic, base_color) * ao + emissive;
    FragColor = vec4(result, 1.0);
    FragAmbient = vec4(indirect, 1.0);
    FragSceneDepth = vec4(gl_FragCoord.z, 0.0, 0.0, 1.0);
}
)glsl";

    // ---- DrawSkinnedMesh ----
    // 渲染一批带骨实例（蒙皮主体渲染入口）：
    //   0) 用【蒙皮 program】(kSkinnedVs + kMeshFs3dPBR, 含骨槽)。与 object3d 一致：
    //      材质 alpha_mode==kMask 时选含 discard 的 cutout 变体（skinned_prog_cutout），
    //      否则用不透明 program（skinned_prog）。两者同源，仅差一个 JPOV_ALPHA_CUTOUT 宏。
    //      材质 double_sided 时关背面剔除（配合 FS 的 gl_FrontFacing 法线翻转）。
    //   1) take SkeletonManager.gpu_handles() → 把【骨纹理 pose atlas】绑到空闲槽(TEXTURE12)
    //      + uBoneCount, 并设 per-instance 的 uPoseRow/uPoseCol（pose 从 cmd.instances[k] 取）;
    //   2) 绑材质纹理 + mesh VAO + 逐实例 draw（光照由调用方在 Render() 主流程经
    //      UploadSunData / UploadAmbient 预置好，此处不上传光照）。
    // 参数：
    //   skinned_prog: 蒙皮 program（调用方经 ShaderManager 建 {kSkinnedVs, kMeshFs3dPBR} 传入）。
    //   skinned_prog_cutout: 同源 cutout 变体（多一个 JPOV_ALPHA_CUTOUT 宏，含 discard）；
    //                        材质 alpha_mode==kMask 时选它。
    //   gh: SkeletonManager::GpuHandles（pose_atlas_tex/bone_count/pose_per_row）。
    //   pose_count: 该骨架已烘焙的 pose 总数（SkeletonManager::pose_count()）—— 用于校验
    //               instances 的 pose_a/pose_b 不越界（GpuHandles 是纯 GL 句柄、不含此值）。
    //   cmd: SkinnedMeshCommand（mesh_id + material + instances[center/up/front/scale/pose_a]）。
    //   骨骼级"部位粗细"（可选）：gh.thickness_bind_tex != 0 时上传开关 + 绑定表纹理 +
    //   per-instance 系数（loc11/12）；否则 uThicknessEnabled=0，蒙皮 VS 整段跳过（零开销）。
    static void DrawSkinnedMesh(
        const SkinnedMeshCommand& cmd,
        const RenderCommandList& cmds,
        MeshManager& mesh_mgr,
        TextureManager& texture_mgr,
        ShaderManager& shader_mgr,
        const float mvp[16],
        unsigned int skinned_prog,
        unsigned int skinned_prog_cutout,
        const SkeletonManager::GpuHandles& gh,
        int pose_count,
        InstanceBuffer& instance_model_buf,
        InstanceBuffer& instance_pose_ids_buf,
        InstanceBuffer& instance_misc_buf,
        InstanceBuffer& instance_partial_buf,
        InstanceBuffer& instance_partial_lag_buf,
        InstanceBuffer& instance_pos_lag_buf);

    // ---- DrawSkinnedMeshShadow ----
    // 阴影 pass：把一批带骨实例从太阳正交光空间画进阴影纹理（只写相对主视锥中心的
    // 线性深度到颜色 .r，不光照）。蒙皮在 mesh 局部空间做，再乘光空间 VP*model。
    // shadow_vp:  uShadowMVP = proj*view*model（裁剪）；
    // depth_vp:   uShadowDepthMVP = DepthProj*view*model（输出线性深度）。
    // 按材质选 program：alpha_mode==kMask 用 cutout 变体（含 discard）并绑 baseColor 贴图；
    //   否则用不透明 program。double_sided 时关背面剔除（薄片资产两面都投影）。
    // texture_mgr: cutout 变体采样 baseColor 贴图取 alpha 用。
    static void DrawSkinnedMeshShadow(
        const SkinnedMeshCommand& cmd,
        MeshManager& mesh_mgr,
        TextureManager& texture_mgr,
        ShaderManager& shader_mgr,
        const SkeletonManager::GpuHandles& gh,
        int pose_count,
        const float shadow_vp[16],
        const float depth_vp[16],
        unsigned int shadow_prog,
        unsigned int shadow_prog_cutout,
        InstanceBuffer& instance_model_buf,
        InstanceBuffer& instance_pose_ids_buf,
        InstanceBuffer& instance_misc_buf,
        InstanceBuffer& instance_partial_buf,
        InstanceBuffer& instance_partial_lag_buf,
        InstanceBuffer& instance_pos_lag_buf);

    // ---- DrawSkinnedMeshSelected ----
    // 拾取（color-ID）pass：把一批带骨实例用拾取 program（kSkinnedVs+JPOV_PICK + kPickIdFs）
    //   画进 pick FBO，只写 render_internal_id（= kPickIdBaseSkinned + 本命令 base + gl_InstanceID）。
    //   蒙皮在本 pass 同样要做（否则镂空/姿态的剪影不对），故上传与主 pass 同一套 per-instance
    //   属性（model / pose_ids / misc / partial）+ pose atlas。
    // 本函数负责 CPU 侧 id 映射：把逐实例 picking_id 依次追加进 pick_id_map，并上传 uPickIdBase。
    // cutout（alpha_mode==kMask）：绑 baseColor 贴图 + 上传 uAlphaCutoff → 镂空片元 discard 不写 id。
    // Pre-condition: pick_id_map != nullptr；cmd.instances 非空。
    static void DrawSkinnedMeshSelected(
        const SkinnedMeshCommand& cmd,
        MeshManager& mesh_mgr,
        TextureManager& texture_mgr,
        const float view_proj[16],
        unsigned int prog,
        unsigned int prog_cutout,
        const SkeletonManager::GpuHandles& gh,
        int pose_count,
        std::vector<uint32_t>* pick_id_map /*nullable: null ⇒ 高亮掩膜模式，不填表*/,
        InstanceBuffer& instance_model_buf,
        InstanceBuffer& instance_pose_ids_buf,
        InstanceBuffer& instance_misc_buf,
        InstanceBuffer& instance_partial_buf,
        InstanceBuffer& instance_partial_lag_buf,
        InstanceBuffer& instance_pos_lag_buf);

    // ---- UploadSunData ----
    // 把 cmds.sun（DirectionalLight）与级联阴影贴图参数上传到蒙皮 PBR shader。
    // 无 sun 时仅把 uHasSun 置 0（防止上一帧残留直射光）。
    // shadow_fbos: 各级联 shadow FBO（取 .tex 绑到 TEXTURE7+i），
    //              长度须 == cfg.cascade_count。
    // shadow_vp:   各级联光空间 ViewProj，[kMaxCascades][16]。
    // shadow_depth_vp: 各级联光空间线性深度矩阵（DepthProj*view），[kMaxCascades][16]。
    // pcf: PCF 采样核（每帧可切；见 ShadowPcfConfig）——上传 uPcfMode/
    //      uPcfTapCount/uPcfRadiusTexels。
    static void UploadSunData(
        ShaderManager& shader_mgr,
        unsigned int prog,
        const std::vector<CascadeFBO>& shadow_fbos,
        const float shadow_vp[][16],
        const float shadow_depth_vp[][16],
        const float shadow_texel_world[],
        const ShadowConfig& cfg,
        const ShadowPcfConfig& pcf,
        const std::optional<DirectionalLight>& sun);

    // ---- UploadAmbient ----
    // 把入参 ambient（AmbientLight）上传到蒙皮 PBR shader 的 uAmbientColor /
    // uAmbientIntensity。每帧在 Draw3DCommands 前调用一次。
    static void UploadAmbient(ShaderManager& shader_mgr,
                              unsigned int prog,
                              const AmbientLight& ambient);

    // ---- UploadSkinningInstanceAttributes ----
    // 把一批蒙皮实例的**逐实例数据**上传到**入参的实例缓冲**（主 pass / shadow pass 共用）。
    //
    // ⚠️ 数据写进的是「调用方（渲染器）持有的可复用缓冲」，**不是** mesh 资源 ——
    //   实例数据属于「这次 draw」而不属于几何（见 instance_buffer.h 顶部说明）。
    //
    // 传六样（按实例布局 loc7..15 的顺序）：
    //   1) 摆放矩阵：每实例 build 一个 model（BuildModelMatrix，列主序）
    //      → instance_model_buf（loc7..10 = mat4）。
    //   2) pose 选择：每实例 {pose_a, pose_b} 的平坦起点
    //      → instance_pose_ids_buf（loc11 = vec2 float）。
    //   3) 杂项：ratio / （保留字节） / thickness×8 / color×2 → instance_misc_buf
    //      （loc12 = uvec4 的 uint8 视图，编码见 instance_buffer.h 的 codec）。
    //   4) 部位额外旋转（pose）：2 个模型系四元数 → 8 half 打包进
    //      instance_partial_buf（loc13 = uvec4）。
    //   5) 部位额外旋转（lag）：同构 → instance_partial_lag_buf（loc14 = uvec4）。
    //   6) lag 相对坐标：3 个 half (dx,dy,dz) → instance_pos_lag_buf（loc15 = uvec4）。
    //
    // include_lag（门控，§7.1）：false 时**跳过 5)、6)**（不打包、不上传 loc14/15）。
    //   理由：LAG 尚未在 VS 内消费，非松弛网格（无 kRelax）用不到这两条 —— 省 CPU 打包 +
    //   每次 draw 的 glBufferData + Attach/Detach。**不加编译期宏**，纯 host 运行时判断。
    //
    // pose_w = gh.bone_count * 2 = 一个 pose 在 atlas 里的**平坦** texel 宽度
    //   （每骨 2 texel：实部 q + 对偶部 t）；
    //   本函数把 pose 下标乘成平坦起点（shader 内按 atlas 宽回绕，与 CPU 烘焙逐 texel 对齐）。
    //
    // Pre-condition: cmd.instances 非空且各 pose 下标已校验不越界（调用方先验，
    //   因为逐实例上传后一次 draw 里无法中途报错）。
    static void UploadSkinningInstanceAttributes(
        const SkinnedMeshCommand& cmd,
        int pose_w,
        bool include_lag,
        InstanceBuffer& instance_model_buf,
        InstanceBuffer& instance_pose_ids_buf,
        InstanceBuffer& instance_misc_buf,
        InstanceBuffer& instance_partial_buf,
        InstanceBuffer& instance_partial_lag_buf,
        InstanceBuffer& instance_pos_lag_buf);
};

}  // namespace jpov

#endif  // JPOV_SKELETON_RENDERER_H_
