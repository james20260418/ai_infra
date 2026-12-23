// JPOV Object3DRenderer — PBR 静态物体渲染 + Tile Forward 光照
//
// 管理 DrawObject3D 的 PBR shader、材质纹理绑定、点光源数据上传、
// 以及 CPU 端 tile culling。作为 Renderer 的内部组件，生命周期与 Renderer
// 相同。
//
// 与 SkeletonRenderer 的分工（两者互不依赖）：
//   本模块  —— 静态 Object3D 的 PBR + 点光源 tile culling + 拾取/高亮。
//   SkeletonRenderer（src/skeleton/）—— 蒙皮带骨实例的 PBR（太阳直射 + 环境光，
//   无点光源）+ 蒙皮阴影。蒙皮带骨渲染**不在本模块**，本模块不引用任何骨架类型。
//
// MeshManager 和 TextureManager 由 Renderer 共享传入（不持有所有权）。
//
// 用例：
//   Object3DRenderer o3d;
//   o3d.EnsureTileLighting(fbo_w, fbo_h, &tile_index_tex, ...);
//   o3d.UploadLightData(cmds, shader_mgr);
//   o3d.BuildTileLightIndices(cmds, fbo_w, fbo_h, tile_index_tex, ..., mvp);
//   o3d.DrawObject3D(cmd, cmds, mesh_mgr, texture_mgr, shader_mgr, mvp,
//                    tile_index_tex);

#ifndef JPOV_OBJECT3D_RENDERER_H_
#define JPOV_OBJECT3D_RENDERER_H_

#include <string>
#include <vector>

#include "tools/jpov/interface/render_command.h"
#include "tools/jpov/interface/camera.h"
#include "tools/jpov/src/env_specular.h"
#include "tools/jpov/interface/csm_v2.h"
#include "tools/jpov/src/csm_v2/csm_v2_shadow_glsl.h"
#include "tools/jpov/src/depth_error.h"
#include "tools/jpov/src/water/water_underwater_shading.h"
#include "tools/jpov/src/mesh_manager.h"
#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/texture_manager.h"

namespace jpov {

class Object3DRenderer {
public:
    Object3DRenderer() = default;
    ~Object3DRenderer() = default;

    Object3DRenderer(const Object3DRenderer&) = delete;
    Object3DRenderer& operator=(const Object3DRenderer&) = delete;

    // ---- PBR 渲染所需的 GLSL shader 源码 ----
    //
    // 调用方用 ShaderManager 编译：
    //   shader_mgr.GetOrCreate("draw_object3d_pbr",
    //       {kMeshVs3dPBR, kMeshFs3dPBR})
    //   shader_mgr.GetOrCreate("draw_object3d_pbr_full",
    //       {kMeshVs3dPBRFull, kMeshFs3dPBR})
    //
    // 三份 VS 的风相关 GLSL **共用同一份**（拼装在 object3d_renderer.cc 顶部，
    // 用 `头部 + 风块 + 尾部`）。以前是三段逐字拷贝、靠注释提醒"改一处同步三处"，
    // 本轮加"吹歪"时同一段代码改了三遍 —— 漏改的症状（某个 pass 少位移、
    // 树动影不动）出图极难发现，所以改成拼装。本文件只留声明。

    // kMeshVs3dPBR: 无 UV 版 vertex shader（mesh 不含 kUV 时使用）
    //   输入: vec3 aPos(loc=0), vec3 aNormal(loc=1)
    //   uniform: mat4 uMVP, mat4 uModel
    //   输出: vWorldPos, vWorldNormal, vTexCoord(0,0), vWorldTangent(0,0,0)
    static const char* const kMeshVs3dPBR;

    // kMeshVs3dPBRFull: 完整版 vertex shader（含 UV + tangent）
    //   输入: vec3 aPos(loc=0), vec3 aNormal(loc=1),
    //         vec2 aTexCoord(loc=2), vec3 aTangent(loc=5)
    static const char* const kMeshVs3dPBRFull;

    // kShadowVs: 阴影 pass 专用 vertex shader。
    //   输入: vec3 aPos(loc=0)；cutout 变体额外用 vec2 aTexCoord(loc=2) 传递 UV。
    //   uShadowMVP      = proj*view*model（光空间裁剪，用于 gl_Position 近远裁剪）
    //   uShadowDepthMVP = DepthProj*view*model。vShadowDepth 输出其 z 分量：
    //                     即"相对主视锥中心的原始线性深度"（DepthProj 保证 w=1，
    //                     经 .z 直接得线深，不经 near/far 归一化，depth 0 点在主视锥中心）。
    //   ⚠️ cutout（alpha test）段由宏 JPOV_ALPHA_CUTOUT 编译：不透明 program 不含
    //      UV 传递，与主 pass 的 opaque/cutout 双变体做法一致（见 kShadowFs）。
    static const char* const kShadowVs;

    // kShadowFs: 阴影 pass fragment shader。把线性深度写入颜色通道 .r。
    // 用 RGBA32F 颜色纹理存深度（而非 GL 深度缓冲），避开 headless/软渲染下
    // depth 纹理采样精度/格式不一致的问题（见 renderer.cc EnsureShadowFBO）。
    //   ⚠️ 与主 pass 同理分两个 program：不透明变体不含 discard（不降级 early-Z 深度快路径）；
    //      cutout 变体（宏 JPOV_ALPHA_CUTOUT）按 baseColor 贴图 alpha 做 alpha test，
    //      使镂空（alphaMode=MASK）物体投出镂空影子，而非实心轮廓。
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
    // alpha test：与主 pass 同判据（baseColor 贴图 alpha < 阈值 → discard）。
    if (uHasBaseColorTex == 1 && texture(uBaseColorTex, vTexCoord).a < uAlphaCutoff) {
        discard;
    }
#endif
    // 深度写进全部四个通道：旧 v1 只读 .r；CSM V2 用 glColorMask 按通道写入
    // （4 个级联打包进 RGBA32F），掩码只放行目标通道时由同一输出 vec4 供值。
    FragColor = vec4(vShadowDepth);
}
)glsl";

    // kMeshFs3dPBR: 统一 GGX PBR fragment shader（Tiled Forward）
    //   两版 vertex shader 共用此 frag。
    //   内置 tile culling（readTileLights → 只算本 tile 命中的光源）。
    //   uHas*Tex 标志控制各通道走纹理采样还是常值 fallback。
    //   需要绑定 uTileLightIndices sampler（TEXTURE0）。
    //
    //   下面的 #define 常量与 Object3DRenderer 的 kTileSize16_/
    //   kMaxLightsPerTile_/kMaxTotalLights_/kLightIndexSentinel_ 一一对应：
    //   改任一处必须同时改另一处，否则 tile 编码/解码错位。
    //
    // ⚠️ 类型是 std::string（而非 const char* 字面量）：源文由「字面量 + 共享片段
    //    kEnvSpecularGlsl + 字面量」拼成 —— 环境镜面那段被三份 PBR 片元共用，
    //    各自拷贝必然分叉（见 src/env_specular.h 顶部说明）。传给 ShaderSource 时取
    //    .c_str()（进程内静态对象，生命周期同 program）。
    // PBR 片元源码：首次调用时按运行期 GL 版本拼装（>=4.0 → #version 400 core 走
    // textureGather；3.3 驱动 → #version 330 core，CSM V2 chunk 自动退回 4×texelFetch）。
    static const std::string& MeshFs3dPBR() {
        static const std::string src = std::string(PbrShaderVersionDirective()) + R"glsl(

#define TILE_SIZE 16
#define MAX_LIGHTS_PER_TILE 16
#define LIGHT_INDEX_SENTINEL 255u

in vec3 vWorldPos;
in vec3 vWorldNormal;
in vec2 vTexCoord;
in vec3 vWorldTangent;
flat in int vTintIndex;
layout(location = 0) out vec4 FragColor;
// MRT #1：场景深度 = gl_FragCoord.z（窗口空间 NDC 深度 ∈ [0,1]，reversed-Z：0=远平面/背景）。
// 不用 varying 传线性深度（llvmpipe 对超大三角形的 varying 插值会退化成 0，实测）；
// gl_FragCoord.z 由光栅器算出，可靠。输出作 vec4 + alpha=1：3D pass 全局开着
// alpha 混合，标量 float 输出的缺失 alpha 被 Mesa 当 0 → 写入被丢弃（Blend 实测）。
layout(location = 1) out vec4 FragSceneDepth;
layout(location = 2) out vec4 FragAmbient;   // 间接/ambient 亮度（AO 只乘这一项）

struct Light {
    vec3 position;
    vec3 color;
    float radius;           // 衰减半径
    float physicalRadius;   // 光源球体物理半径（0 = 点光源）
    float intensity;        // 亮度标量（乘 color，见 LIGHT_INTENSITY.md）
};

// 点光源数据走**纹理**而不是 uniform 数组 —— 原因见 src/lights_texture.h：
// NVIDIA 片元级常量寄存器只有 1024 个 vec4，`Light uLights[255]` 在它的打包下要
// 1020 个，加上阴影/PCF/环境镜面必然 error C6020 链接失败（2026-11-01 Windows 真卡）。
// 纹理不吃常量寄存器；顺便把每帧 255×5 次 glUniform 降成一次 glTexSubImage2D。
// 布局（与 src/lights_texture.cc 一一对应，改行序必须同步改两处）：
//   row 0 = (position.xyz, linear_radius)
//   row 1 = (color.rgb,    intensity)
//   row 2 = (physical_radius, 0, 0, 0)
uniform sampler2D uLightData;

// 取第 li 盏灯（3 次 texelFetch）。Pre-condition: 0 <= li < uTotalLights
Light ReadLight(int li) {
    Light l;
    vec4 row0 = texelFetch(uLightData, ivec2(li, 0), 0);
    vec4 row1 = texelFetch(uLightData, ivec2(li, 1), 0);
    vec4 row2 = texelFetch(uLightData, ivec2(li, 2), 0);
    l.position       = row0.xyz;
    l.radius         = row0.w;
    l.color          = row1.xyz;
    l.intensity      = row1.w;
    l.physicalRadius = row2.x;
    return l;
}

uniform int uTotalLights;
uniform vec3 uCameraPos;
uniform vec3 uCameraFwd;   // 相机前向（世界，单位向量）：级联选级/淡出用**视深**（dot），不是径向距离
uniform float uCameraNear;   // 相机近平面距离（级联 0 的 near，级联过渡权重用）

uniform vec3  uBaseColor;
uniform sampler2D uBaseColorTex;
uniform int   uHasBaseColorTex;
// 顶点 base tint（见 interface/pbr_material.h 的 BaseTint）：
//   uTintEnabled == 0 ⇒ 完全不参与运算（开关保护）；
//   vTintIndex == 0   ⇒ 该片元不换色；1 / 2 → uTintColor0 / uTintColor1。
uniform int  uTintEnabled;
uniform vec3 uTintColor0;
uniform vec3 uTintColor1;
uniform float uAlphaCutoff;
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

uniform sampler2D uTileLightIndices;
// uTileCulling=1（默认）：片元经 tile 索引纹理只算本 tile 命中的光源（16×16 tile culling）。
// uTileCulling=0：关闭 tile culling，片元遍历全部点光源（经典前向光照，无 tile 分界线伪影）。
uniform int uTileCulling;

// 太阳平行光（DirectionalLight）+ 级联阴影（CSM）。
// uHasSun=1 时施加直射 GGX 光照（diffuse+specular），并按片元距相机距离选级联，
// 采样对应 uShadowMap[c] 做 PCF 阴影；最后按距相机距离淡出影子强度。
uniform int   uHasSun;
uniform vec3  uSunDir;       // 光传播方向（归一化），从光源指向场景
uniform vec3  uSunColor;     // 光颜色
uniform float uSunIntensity;
// 天体的**角半径** θ（弧度）：太阳 0.004654 / 月亮 0.004521（DirectionalLight::angular_radius）。
// 它是镜面高光的**带宽下限**，不是装饰：完美镜面（roughness=0）+ 平行光 = 两个 δ 相乘，
// 逐像素采样只能拿到 ∞ 或 0 ⇒ 高光要么爆要么彻底消失（docs/jpov_specular_bandwidth.md）。
// 半向量是入射与视线的**角平分线**，只偏 θ/2 ⇒ 并进 a2 的是 (θ/2)²（写 θ² 会过宽 4 倍）。
uniform float uSunAngularRadius;
uniform int   uCascadeCount;          // 级联段数
uniform float uCascadeRanges[5];      // 各级联 far 距离（严格递增；末项=总阴影距离）
uniform float uCascadeBlendFraction;   // 级联间混合带宽度（占该级联跨度的比例，见 ShadowConfig::cascade_blend_fraction）
uniform sampler2D uShadowMap[5];      // 各级联光空间深度贴图（TEXTURE7+i，.r = 线性深度，相对主视锥中心）
uniform mat4  uShadowVP[5];           // 各级联光空间 ViewProj（用于把 world_pos 投影到 shadow map uv)
uniform mat4  uShadowDepthVP[5];      // 各级联光空间线性深度矩阵（DepthProj*view，.z = 相对主视锥中心的线深）
uniform float uShadowTexel[5];        // 各级联 1.0/shadow map 尺寸（PCF 纹素步长）
uniform float uShadowDepthTolGain;      // depth_error.h eps 的增益（1=默认；调大=更宽松，验收旋钮）
uniform float uShadowTexelWorld[5];     // 每级联单纹素世界边长（米），逐 tap 接收面深度梯度用

// ---- PCF 采样核（每帧经 uPcfMode 选择；见 ShadowPcfConfig）----
// uPcfMode==0：固定规则网格 (2·kGridPcfRadiusT+1)² 点（经典 3×3）。
// uPcfMode==1：黄金角螺旋 uPcfTapCount 点（等面积布点），采样盘半径 uPcfRadiusTexels 纹素。
const int   kGridPcfRadiusT   = 1;                                  // 网格核半径（纹素）：3×3 → 1
const int   kGridPcfTapCountT = (2*kGridPcfRadiusT+1) * (2*kGridPcfRadiusT+1);
const int   kMaxPcfTaps       = 64;   // == ShadowPcfConfig::kMaxPcfTaps（uPcfOffsets 长度）
uniform int   uPcfMode;          // 0=规则网格；1=黄金角螺旋
uniform int   uPcfTapCount;      // 螺旋采样点数 N（仅 mode==1；1..kMaxPcfTaps）
uniform float uPcfRadiusTexels;  // 采样盘半径 R（纹素，仅 mode==1；>0）
uniform float uPcfInvTapCount;   // 1/N（除法→乘倒数；仅 mode==1 用）
// 黄金角螺旋采点偏移（纹素，已 ×R）：CPU 预算（见 ShadowPcfConfig::GoldenSpiralOffsets）。
// 仅前 uPcfTapCount 项有效。把 per-tap 的 sqrt/除法/cos/sin 移出 shader。
uniform vec2  uPcfOffsets[kMaxPcfTaps];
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
// 顺序固定 [0]=天(N.y=+1) [1]=天际线(N.y=0) [2]=地(N.y=−1)。
uniform int   uAmbientTricolorEnabled;
uniform vec3  uAmbientTricolor[3];

const float PI = 3.14159265;

)glsl" + JpovDepthErrorGlsl() + kCsmV2CommonGlsl + kCsmV2PcfGlsl + R"glsl(
// 阴影因子：对世界坐标在指定级联里采样深度贴图，返回 [0,1]，1=完全受照，0=完全在影子里。
// shadow map 存的是**相对主视锥中心的原始线性深度**（米，见 kShadowVs）；
// 主 pass 用 uShadowDepthVP[c]（DepthProj*view）把 world_pos 重投到同一线性深度，
// 两端同源一致、不经 near/far 归一化。
// ⚠️ PCF：核由 uPcfMode 选——规则网格 (2·kGridPcfRadiusT+1)²（3×3）或黄金角螺旋
// uPcfTapCount 点；二者皆“二值比较取均值”的软阴影（参数见 ShadowPcfConfig）。
//
// 深度偏置（2026-12-21 P0 重写；旧式全局 bias = 1.5·PCF半径·texelW·tanθ 已废弃）：
//   旧式把「整个 PCF 足迹的最坏深度斜率」当成一个全局常数从 cur 里抠掉——低太阳
//   仰角（tanθ 爆炸）+ 大级联纹素时（本场景 10° / C2：1.5·2·0.582·5.67 = 9.9m）
//   把影子整体推离柱脚（peter-pan / 底部错位），还把偏置与 PCF 核半径绑死。
//   现式：逐 tap 的接收面深度外推（receiver-plane depth bias）。平面接收面在一个
//   纹素上的深度梯度 g 由几何法线解析求得；对每个 PCF tap，把片元处的线性深度
//   cur 外推到「该 tap 实际命中的纹素中心」再比较。对平面接收面这是精确的（平面
//   方程），只剩常数 eps 兜底浮点/曲率误差——不再需要 tanθ、PCF 半径或安全系数。
//   梯度 g 与 cur 同源：x/y 取 uShadowDepthVP 的 0/1 行（正交盒横轴），
//   z 取 2 行（阴影 pass 实际光传播方向，cur 沿该轴增大）。
// 逐 tap 深度比较容差：统一由 src/depth_error.h 的 JpovShadowDepthCompareEps 定义
// （常数 0.01m + 相对项 2e-4·|cur_tap|；实测依据见该头文件）。

// 接收面在光空间一个纹素上的深度梯度（米 / 纹素，沿 uv.x / uv.y 正方向）。
vec2 receiverDepthSlope(mat4 depth_vp, vec3 N, float texel_w) {
    vec3 bx = normalize(vec3(depth_vp[0][0], depth_vp[1][0], depth_vp[2][0]));
    vec3 by = normalize(vec3(depth_vp[0][1], depth_vp[1][1], depth_vp[2][1]));
    vec3 bz = normalize(vec3(depth_vp[0][2], depth_vp[1][2], depth_vp[2][2]));
    float nz = dot(N, bz);
    // N·深度轴→0（掠射）时斜率的解析式会病态；clamp 分母（|N·L| 下限 0.05）。
    if (abs(nz) < 0.05) {
        nz = (nz < 0.0) ? -0.05 : 0.05;
    }
    return -texel_w * vec2(dot(N, bx), dot(N, by)) / nz;
}

// 单 tap：2×2 compare-then-filter（对**比较结果**做双线性，而不是对深度插值）。
// 取 tap 中心周围 2×2 个 texel 的存储深度，各自用自己的纹素中心把接收面深度 cur
// 外推（receiver-plane）后做二值比较，再按连续坐标的小数权重双线性加权。
// 为什么不能直接对深度做 GL_LINEAR：深度跨遮挡边界不连续 + 无遮挡哨兵会被插进来
// （旧版 §1.1 的亮缝 / 漏光）。对 visibility 双线性 = 硬件 shadow sampler 的语义：
// 把 1 个阴影纹素尺度的大台阶在屏幕上变成跨 1 纹素宽的平滑过渡。
float pcfTapShadow(sampler2D shadow_map, vec2 uv, float cur, vec2 slope,
                   float texel_step, float texel_w, vec2 offset_texels) {
    vec2 pos = uv / texel_step;                     // 片元在 shadow map 上的连续纹素坐标
    int size = int(1.0 / texel_step + 0.5);
    vec2 p = pos + offset_texels;                   // 本 tap 的连续纹素坐标
    vec2 u = p - 0.5;                               // texel 中心位于整数+0.5
    ivec2 i0 = ivec2(floor(u));
    vec2 f = u - vec2(i0);                          // 小数权重 ∈ [0,1)
    // 四角权重：(1-fx)(1-fy), fx(1-fy), (1-fx)fy, fx fy（和为 1）。
    vec4 w = vec4((1.0 - f.x) * (1.0 - f.y),
                  f.x * (1.0 - f.y),
                  (1.0 - f.x) * f.y,
                  f.x * f.y);
    // 四角：i0、i0+(1,0)、i0+(0,1)、i0+(1,1)
    ivec2 c00 = clamp(i0, ivec2(0), ivec2(size - 1));
    ivec2 c10 = clamp(i0 + ivec2(1, 0), ivec2(0), ivec2(size - 1));
    ivec2 c01 = clamp(i0 + ivec2(0, 1), ivec2(0), ivec2(size - 1));
    ivec2 c11 = clamp(i0 + ivec2(1, 1), ivec2(0), ivec2(size - 1));
    vec2 d00 = vec2(c00) + 0.5 - pos;
    vec2 d10 = vec2(c10) + 0.5 - pos;
    vec2 d01 = vec2(c01) + 0.5 - pos;
    vec2 d11 = vec2(c11) + 0.5 - pos;
    float cur00 = cur + dot(d00, slope);
    float cur10 = cur + dot(d10, slope);
    float cur01 = cur + dot(d01, slope);
    float cur11 = cur + dot(d11, slope);
    float eps00 = JpovShadowDepthCompareEps(cur00, texel_w) * uShadowDepthTolGain;
    float eps10 = JpovShadowDepthCompareEps(cur10, texel_w) * uShadowDepthTolGain;
    float eps01 = JpovShadowDepthCompareEps(cur01, texel_w) * uShadowDepthTolGain;
    float eps11 = JpovShadowDepthCompareEps(cur11, texel_w) * uShadowDepthTolGain;
    float s00 = (cur00 <= texelFetch(shadow_map, c00, 0).r + eps00) ? 1.0 : 0.0;
    float s10 = (cur10 <= texelFetch(shadow_map, c10, 0).r + eps10) ? 1.0 : 0.0;
    float s01 = (cur01 <= texelFetch(shadow_map, c01, 0).r + eps01) ? 1.0 : 0.0;
    float s11 = (cur11 <= texelFetch(shadow_map, c11, 0).r + eps11) ? 1.0 : 0.0;
    return w.x * s00 + w.y * s10 + w.z * s01 + w.w * s11;
}

// PCF 阴影采样：每个 tap 做 2×2 compare-then-filter（对 visibility 双线性）再取均值。
//   uPcfMode==0：固定规则网格 (2R+1)² 点（经典 3×3）。
//   uPcfMode==1：黄金角螺旋 N 点（采点偏移见 CPU 预算表 uPcfOffsets）。
float pcfShadow(sampler2D shadow_map, vec2 uv, float cur, vec2 slope, float texel_step,
                float texel_w) {
    float s = 0.0;
    if (uPcfMode == 1) {
        for (int i = 0; i < uPcfTapCount; ++i) {
            s += pcfTapShadow(shadow_map, uv, cur, slope, texel_step, texel_w, uPcfOffsets[i]);
        }
        return s * uPcfInvTapCount;
    }
    for (int dy = -kGridPcfRadiusT; dy <= kGridPcfRadiusT; ++dy) {
        for (int dx = -kGridPcfRadiusT; dx <= kGridPcfRadiusT; ++dx) {
            s += pcfTapShadow(shadow_map, uv, cur, slope, texel_step, texel_w,
                              vec2(float(dx), float(dy)));
        }
    }
    return s / float(kGridPcfTapCountT);
}
// ⚠️ GLSL 330 桌面版禁止非编译期常量的 sampler 数组索引，故各级联必须拆成
// 独立函数（或 if/else 全展开），不能 shadowFactorCascade(c, ...) 里动态取
// uShadowMap[c]。这里按 kMaxCascades=5 手写全展开。
// 阴影因子（单级联 C0）：输出 {shadow, covered}。
// covered=1 表示世界坐标落在该级联 shadow map 的 uv 覆盖内（有效采样）；
// covered=0 表示不在（uv 越界）—— 此时不贡献 shadow，由 computeSunShadow
// 用其他覆盖该片元的级联做 blend，避免“shadow map 边缘被硬裁成无影”。
void shadowFactorC0(vec3 world_pos, vec3 N, vec3 L, out float shadow, out float covered) {
    vec4 lsp = uShadowVP[0] * vec4(world_pos, 1.0);
    vec3 ndc = lsp.xyz / lsp.w;
    vec2 uv = ndc.xy * 0.5 + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) { shadow = 0.0; covered = 0.0; return; }
    vec4 dpos = uShadowDepthVP[0] * vec4(world_pos, 1.0);
    float cur = dpos.z / dpos.w;
    vec2 slope = receiverDepthSlope(uShadowDepthVP[0], N, uShadowTexelWorld[0]);
    shadow = pcfShadow(uShadowMap[0], uv, cur, slope, uShadowTexel[0], uShadowTexelWorld[0]);
    covered = 1.0;
}
void shadowFactorC1(vec3 world_pos, vec3 N, vec3 L, out float shadow, out float covered) {
    vec4 lsp = uShadowVP[1] * vec4(world_pos, 1.0);
    vec3 ndc = lsp.xyz / lsp.w;
    vec2 uv = ndc.xy * 0.5 + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) { shadow = 0.0; covered = 0.0; return; }
    vec4 dpos = uShadowDepthVP[1] * vec4(world_pos, 1.0);
    float cur = dpos.z / dpos.w;
    vec2 slope = receiverDepthSlope(uShadowDepthVP[1], N, uShadowTexelWorld[1]);
    shadow = pcfShadow(uShadowMap[1], uv, cur, slope, uShadowTexel[1], uShadowTexelWorld[1]);
    covered = 1.0;
}
void shadowFactorC2(vec3 world_pos, vec3 N, vec3 L, out float shadow, out float covered) {
    vec4 lsp = uShadowVP[2] * vec4(world_pos, 1.0);
    vec3 ndc = lsp.xyz / lsp.w;
    vec2 uv = ndc.xy * 0.5 + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) { shadow = 0.0; covered = 0.0; return; }
    vec4 dpos = uShadowDepthVP[2] * vec4(world_pos, 1.0);
    float cur = dpos.z / dpos.w;
    vec2 slope = receiverDepthSlope(uShadowDepthVP[2], N, uShadowTexelWorld[2]);
    shadow = pcfShadow(uShadowMap[2], uv, cur, slope, uShadowTexel[2], uShadowTexelWorld[2]);
    covered = 1.0;
}
void shadowFactorC3(vec3 world_pos, vec3 N, vec3 L, out float shadow, out float covered) {
    vec4 lsp = uShadowVP[3] * vec4(world_pos, 1.0);
    vec3 ndc = lsp.xyz / lsp.w;
    vec2 uv = ndc.xy * 0.5 + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) { shadow = 0.0; covered = 0.0; return; }
    vec4 dpos = uShadowDepthVP[3] * vec4(world_pos, 1.0);
    float cur = dpos.z / dpos.w;
    vec2 slope = receiverDepthSlope(uShadowDepthVP[3], N, uShadowTexelWorld[3]);
    shadow = pcfShadow(uShadowMap[3], uv, cur, slope, uShadowTexel[3], uShadowTexelWorld[3]);
    covered = 1.0;
}
void shadowFactorC4(vec3 world_pos, vec3 N, vec3 L, out float shadow, out float covered) {
    vec4 lsp = uShadowVP[4] * vec4(world_pos, 1.0);
    vec3 ndc = lsp.xyz / lsp.w;
    vec2 uv = ndc.xy * 0.5 + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) { shadow = 0.0; covered = 0.0; return; }
    vec4 dpos = uShadowDepthVP[4] * vec4(world_pos, 1.0);
    float cur = dpos.z / dpos.w;
    vec2 slope = receiverDepthSlope(uShadowDepthVP[4], N, uShadowTexelWorld[4]);
    shadow = pcfShadow(uShadowMap[4], uv, cur, slope, uShadowTexel[4], uShadowTexelWorld[4]);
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
    if (uHasSun == 0) return 1.0;
    if (uUseCsmV2 != 0) return Csm2ShadowPcf(world_pos, N, frag_dist);
    if (uCascadeCount <= 0) return 1.0;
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
    // ⚠️ 护栏必须给 1e-30，**不能**用 1e-7：NoH→1 时 denom ≈ π·a2²，a2 < 1.8e-4
    //   （= roughness < 0.115）时 π·a2² 就小于 1e-7 ⇒ 峰值被钳到 a2/1e-7，**越光滑反而越暗**
    //   且能量不守恒（r=0.02 的镜面地板：峰值 2e6 → 1.6，压低 6 个量级）。
    return a2 / max(denom, 1e-30);
}

// α = roughness²，a2 = α² = roughness⁴（JPOV/Filament 口径）。
// 单独抽出来是为了让「光源带宽」能以同样的量纲加到 a2 上。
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

int readTileLights(int tile_col, int tile_row, out uint out_indices[MAX_LIGHTS_PER_TILE]) {
    int count = 0;
    for (int t = 0; t < MAX_LIGHTS_PER_TILE / 4; t++) {
        vec4 px = texelFetch(uTileLightIndices, ivec2(tile_col * (MAX_LIGHTS_PER_TILE / 4) + t, tile_row), 0);
        uint r = uint(px.r * 255.0 + 0.5) & 0xFFu;
        uint g = uint(px.g * 255.0 + 0.5) & 0xFFu;
        uint b = uint(px.b * 255.0 + 0.5) & 0xFFu;
        uint a = uint(px.a * 255.0 + 0.5) & 0xFFu;
        if (r != LIGHT_INDEX_SENTINEL && r < uint(uTotalLights) && count < MAX_LIGHTS_PER_TILE) {
            out_indices[count] = r; count++;
        }
        if (g != LIGHT_INDEX_SENTINEL && g < uint(uTotalLights) && count < MAX_LIGHTS_PER_TILE) {
            out_indices[count] = g; count++;
        }
        if (b != LIGHT_INDEX_SENTINEL && b < uint(uTotalLights) && count < MAX_LIGHTS_PER_TILE) {
            out_indices[count] = b; count++;
        }
        if (a != LIGHT_INDEX_SENTINEL && a < uint(uTotalLights) && count < MAX_LIGHTS_PER_TILE) {
            out_indices[count] = a; count++;
        }
    }
    return count;
}

// 累积单盏点光源的 diffuse + specular（含 Representative Point 球面光源）。
// li: 光源在光源数据纹理中的下标（见 src/lights_texture.h）。共用于 tile culling 路径与非 cull 路径。
// 需传入 base_color / metallic / roughness（片元已解析的材质参数）；
// 通过 inout total_diffuse / total_specular 累加。
void accumulateOneLight(int li, vec3 N, vec3 V, vec3 world_pos,
                         vec3 base_color, float metallic, float roughness,
                         inout vec3 total_diffuse, inout vec3 total_specular) {
    Light light = ReadLight(li);
    vec3 L = light.position - world_pos;
    float dist = length(L);
    if (dist >= light.radius) return;

    vec3 light_dir = L / max(dist, 1e-6);   // dist=0（片元与灯重合）时不留 0/0 → NaN
    float attenuation = 1.0 - (dist / light.radius);

    // ── Representative Point (Karis 2013) ──
    // 把点光源当作球面光源，用反射方向上离球最近的点作为 specular
    // 的有效入射方向（**只改方向**）。它的作用只是让金属面在点光下别全黑；
    // “灯越大、高光越柔/越宽”是下面 θ 那一项（带宽）的事，两者不能互相代替。
    // 注意：CPU 侧已把 physicalRadius 钳到 kMinPointLightAngularRadiusRad（见
    // src/lights_texture.cc），所以这里实际拿到的最小是 1.5 mm；下面的 `> 0` 判断
    // 只是防御（shader 单元自洽，不依赖 CPU 一定钳过）。
    float sourceRadius = light.physicalRadius;
    vec3 spec_dir = light_dir;  // default: same as point light
    if (sourceRadius > 0.0) {
        vec3 Rf = reflect(-V, N);
        vec3 centerToRay = dot(L, Rf) * Rf - L;
        vec3 closestPt = L + centerToRay *
            clamp(sourceRadius / max(length(centerToRay), 1e-4), 0.0, 1.0);
        spec_dir = normalize(closestPt);
    }

    // ── diffuse：原始 light_dir ──
    float NdotL = max(dot(N, light_dir), 0.0);
    if (NdotL > 0.0) {
        vec3 Hd = normalize(light_dir + V);
        vec3 Fd = fresnelSchlick(max(dot(Hd, V), 0.0),
                     mix(vec3(0.04), base_color, metallic));
        vec3 kD = (vec3(1.0) - Fd) * (1.0 - metallic);
        vec3 diffuse = kD * base_color / PI;
        total_diffuse += light.color * light.intensity * diffuse * NdotL * attenuation;
    }

    // ── specular：representative point 方向 ──
    float NdotL_s = max(dot(N, spec_dir), 0.0);
    if (NdotL_s > 0.0) {
        vec3 H = normalize(spec_dir + V);
        float NdotV = max(dot(N, V), 0.0);
        vec3 F0 = mix(vec3(0.04), base_color, metallic);
        vec3 F = fresnelSchlick(max(dot(H, V), 0.0), F0);
        // 光源角半径 θ（**逐像素**）：球在 P 处张的角 = asin(R/dist)，同平行光那条公式
        // `a2_eff = roughness⁴ + (θ/2)²`（半向量只偏 θ/2；写 θ² 会过宽 4 倍）。
        // R 已由 CPU 侧钳到 `kMinPointLightAngularRadiusRad`（lights_texture.cc）⇒ 永不会退化成 δ。
        // 性能：asin 是逐灯逐像素一次超越函数；x = R/max(dist,R) 很小时（远处小灯，最常见）
        //   asin(x) 与 x 的差 ≤ x³/6：x<0.1 时 (θ/2)² 的相对误差 <0.35%，直接省掉这次 asin。
        // 数值：clamp 到 [0,1] 盖住 asin 定义域；dist→0（片元与灯重合）时 x→1，
        //   再由下面「带宽项上限 0.25」兜底。
        float x = clamp(sourceRadius / max(dist, sourceRadius), 0.0, 1.0);
        float theta = (x < 0.1) ? x : asin(x);
        // ⚠️ 上限只能钳**带宽那一项**：GGX 的 a2 = roughness⁴ 本来就可以到 1（r=1 的漫反射面），
        //   把整个 a2 钳到 0.25 会改掉粗糙面的高光（实测 D 峰值 0.318 → 1.27、变窄变亮）。
        float a2 = ggxAlpha2(roughness) + min(0.25 * theta * theta, 0.25);
        float D = distributionGGX(N, H, a2);
        float G = geometrySmith(N, V, spec_dir, roughness);
        vec3 spec = (F * D * G) / max(4.0 * NdotL_s * NdotV, 1e-5);
        total_specular += light.color * light.intensity * spec * NdotL_s * attenuation;
    }
}
)glsl" + kEnvSpecularGlsl + water::kUnderwaterAttenGlsl + R"glsl(
void main() {
    vec3 N = normalize(vWorldNormal);
    vec3 Ng = N;   // 未受法线贴图扰动的几何法线（阴影接收面平面用）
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
    // 与渲染端 glDisable(GL_CULL_FACE) 配套（默认双面）。
    if (!gl_FrontFacing) {
        N = -N;
    }

    vec4 base_texel = (uHasBaseColorTex == 1)
        ? texture(uBaseColorTex, vTexCoord)
        : vec4(uBaseColor, 1.0);
    vec3 base_color = base_texel.rgb;

    // 顶点 base tint：只乘 baseColor（金属度/粗糙度/法线/AO 不受影响）。
    //   · uTintEnabled==0 时整段跳过（不乘、不算）；
    //   · id 0 = 不换色；1/2 = 两个用户调色板通道（>2 按最后一档兜底，MeshData::Validate
    //     与 glTF loader 已保证不会出现）。
    if (uTintEnabled == 1) {
        if (vTintIndex == 1) {
            base_color *= uTintColor0;
        } else if (vTintIndex >= 2) {
            base_color *= uTintColor1;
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

    // uTileCulling=0：跳过 tile 查询，直接遍历全部点光源（经典前向光照）。
    // uTileCulling=1：16×16 tile culling，只结算本 tile 命中的光源，
    // 高效但有 tile 边界分界线伪影（相邻 tile 光源取舍不同 → 亮暗跳变）。
    uint light_indices[MAX_LIGHTS_PER_TILE];
    int num_lights = 0;
    bool use_tile = (uTileCulling == 1);
    if (use_tile) {
        ivec2 grid = ivec2(textureSize(uTileLightIndices, 0));
        int grid_cols = grid.x / (MAX_LIGHTS_PER_TILE / 4);
        int grid_rows = grid.y;
        int tile_col = clamp(int(gl_FragCoord.x) / TILE_SIZE, 0, grid_cols - 1);
        int tile_row = clamp(int(gl_FragCoord.y) / TILE_SIZE, 0, grid_rows - 1);
        num_lights = readTileLights(tile_col, tile_row, light_indices);
    }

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
    ambient *= w_amb_atten;

    vec3 total_diffuse = vec3(0.0);
    vec3 total_specular = vec3(0.0);

    // ── 太阳平行光（直射 GGX diffuse + specular，× 级联阴影因子）──
    // 平行光无衰减、方向全局，独立于 tile culling 的点光源循环。
    if (uHasSun == 1) {
        vec3 L = normalize(-uSunDir);       // 从片元指向光源
        float NdotL = max(dot(N, L), 0.0);
        if (NdotL > 0.0) {
            float frag_dist = dot(vWorldPos - uCameraPos, uCameraFwd);   // 视深（与 cascade_ranges 的切片口径一致；径向距离会在画幅边缘错级）
            float shadow = computeSunShadow(vWorldPos, Ng, L, frag_dist);
            vec3 light_col = uSunColor * uSunIntensity * shadow * w_sun_atten;

            // diffuse（Lambert + 菲涅尔去金属部分）
            vec3 Hd = normalize(L + V);
            vec3 Fd = fresnelSchlick(max(dot(Hd, V), 0.0),
                         mix(vec3(0.04), base_color, metallic));
            vec3 kD = (vec3(1.0) - Fd) * (1.0 - metallic);
            total_diffuse += light_col * (kD * base_color / PI) * NdotL;

            // specular（GGX Cook-Torrance）
            // 带宽 = 粗糙度项 + 光源角半径项：a2_eff = roughness⁴ + (θ/2)²。
            // 这一行就是「完美镜面 + 平行光」能从"高光彻底消失"变成"看得见太阳的像"的原因：
            // r=0 ⇒ a2=0 ⇒ 没有带宽时 D 恒为 0；接上 (θ/2)²=5.4e-6 后 D 有有限峰值
            // （GGX 的 D 归一化 ⇒ 总能量仍是 F·E⊥，只是峰值降、覆盖变宽）。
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

    // 点光源：按 tile_culling 开关分流。
    //   uTileCulling=1：只结算本 tile 命中的光源（num_lights 已由 readTileLights 填充）。
    //   uTileCulling=0：遍历全部 uTotalLights（经典前向光照，无分界线）。
    if (use_tile) {
        for (int i = 0; i < num_lights; i++) {
            accumulateOneLight(int(light_indices[i]), N, V, vWorldPos,
                               base_color, metallic, roughness,
                               total_diffuse, total_specular);
        }
    } else {
        for (int i = 0; i < uTotalLights; i++) {
            accumulateOneLight(i, N, V, vWorldPos,
                               base_color, metallic, roughness,
                               total_diffuse, total_specular);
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
        return src;
    }

    // ---- Tile culling 常量 ----
    // 与上面 kMeshFs3dPBR 的 GLSL #define 一一对应，改任一处必须同时改另一处。
    static constexpr int kTileSize16 = 16;
    static constexpr int kMaxLightsPerTile = 16;
    static constexpr int kTexelsPerTile = kMaxLightsPerTile / 4;
    static constexpr int kMaxTotalLights = 255;
    static constexpr uint8_t kLightIndexSentinel = 255;

    // ---- EnsureTileLighting ----
    //
    // 分配/重建 tile index 纹理（GL_RGBA8），分辨率 = grid_cols×4 × grid_rows。
    // tile 网格与 3D FBO 同尺寸，随 fbo_w/fbo_h 变化时重建。
    //
    // 参数：
    //   fbo_w, fbo_h:   3D FBO 像素尺寸（≥ 1）。
    //   tile_index_tex: tile 纹理 GLuint，分配/重建到此（output，调用方持有所有权）。
    //   grid_w, grid_h: tile 网格列/行数（output）。
    //   tex_w, tex_h:   tile 纹理像素尺寸（output，grid_w×4 × grid_h）。
    //
    // Pre-condition: GL context 已激活
    static void EnsureTileLighting(int fbo_w, int fbo_h,
                                   unsigned int* tile_index_tex /*output*/,
                                   int* grid_w /*output*/, int* grid_h /*output*/,
                                   int* tex_w /*output*/, int* tex_h /*output*/);

    // ---- BuildTileLightIndices ----
    //
    // CPU 端 tile culling：遍历 point_lights，把每个光源投影到屏幕空间 → 覆盖
    // tile 范围 → 向每个覆盖 tile 写入光源 index（先到先得，每 tile ≤16 个）。
    // 覆盖是保守近似（6 轴向边界点投影取 min/max）；光源跨越相机时全屏覆盖。
    //
    // 参数：
    //   cmds:            RenderCommandList，取其 point_lights。
    //   fbo_w, fbo_h:    3D FBO 像素尺寸。
    //   tile_index_tex:  EnsureTileLighting 分配的 tile 纹理。
    //   grid_w, grid_h:  EnsureTileLighting 输出的网格尺寸。
    //   tex_w, tex_h:    EnsureTileLighting 输出的纹理像素尺寸。
    //   mvp:             MVP 矩阵（Proj×View），16 floats 列主序。
    //
    // Pre-condition: EnsureTileLighting 已调用，tile_index_tex ≠ 0
    // Pre-condition: mvp 是当前相机参数下的合法投影矩阵
    static void BuildTileLightIndices(const RenderCommandList& cmds,
                                      int fbo_w, int fbo_h,
                                      unsigned int tile_index_tex,
                                      int grid_w, int grid_h,
                                      int tex_w, int tex_h,
                                      const float mvp[16]);

    // ---- DrawObject3D ----
    //
    // 渲染单个 Object3DCommand：构建 Model 矩阵，选择 shader，绑定材质纹理，
    // 绑定 tile index 纹理，发起 draw call。
    //
    // 参数：
    //   cmd:            Object3DCommand（mesh_id + center/up/front + material）。
    //   cmds:           RenderCommandList（取 camera.position）。
    //   mesh_mgr:       MeshManager，取 GPU mesh（vao/vbo/ebo）。
    //   texture_mgr:    TextureManager，取材质纹理 GL 对象。
    //   shader_mgr:     ShaderManager，取 program（prog/prog_full）。
    //   mvp:            MVP 矩阵（Proj×View），16 floats 列主序。
    //   prog:           DrawObject3DProg()（无 UV 版本）。
    //   prog_full:      DrawObject3DProgFull()（完整版，含 UV+tangent）。
    //   prog_cutout / prog_full_cutout：alpha-test（cutout）变体，含 discard；
    //                   当 cmd.material.alpha_mode==kMask 时选它们（与 prog/prog_full 同构，
    //                   只是 FS 多一个 JPOV_ALPHA_CUTOUT 宏）。
    //   tile_index_tex: tile culling 纹理（绑定到 TEXTURE0）。
    //
    // GL 状态前置要求（调用方负责）：
    //   - 3D FBO 已绑定，viewport 已设置
    //   - glEnable(GL_DEPTH_TEST) + GL_CULL_FACE 已设置
    //   - 若有光照：UploadLightData + BuildTileLightIndex 已调用
    //     （需对 opaque 与 cutout 两套 program 都上传）
    //
    // 内部通过 glPushAttrib/glPopAttrib 恢复修改的 GL 状态。
    static void DrawObject3D(const Object3DCommand& cmd,
                             const RenderCommandList& cmds,
                             MeshManager& mesh_mgr,
                             TextureManager& texture_mgr,
                             ShaderManager& shader_mgr,
                             const float mvp[16],
                             unsigned int prog,
                             unsigned int prog_full,
                             unsigned int prog_cutout,
                             unsigned int prog_full_cutout,
                             unsigned int tile_index_tex);

    // ---- DrawObject3DShadow ----
    // 阴影 pass：用深度专用 shader（kShadowVs + kShadowFs）把一个 Object3D
    // 从太阳正交光空间视角画进阴影纹理（只写相对主视锥中心的线性深度到颜色 .r，不光照）。
    // shadow_vp: uShadowMVP = proj*view*model（裁剪）；
    // depth_vp:  uShadowDepthMVP = DepthProj*view*model（输出线性深度）。
    // 按材质选 program：alpha_mode==kMask 用 cutout 变体（含 discard）并绑 baseColor 贴图；
    //   否则用不透明 program。double_sided 时关背面剔除（薄片资产两面都投影）。
    // texture_mgr: cutout 变体采样 baseColor 贴图取 alpha 用。
    static void DrawObject3DShadow(const Object3DCommand& cmd,
                                   MeshManager& mesh_mgr,
                                   TextureManager& texture_mgr,
                                   ShaderManager& shader_mgr,
                                   const float shadow_vp[16],
                                   const float depth_vp[16],
                                   unsigned int shadow_prog,
                                   unsigned int shadow_prog_cutout);

    // ---- DrawObject3DSelected ----
    // 拾取/高亮共享的「选中物体栅格化」：把一条 Object3DCommand 用**选中 program**（主 VS +
    //   kPickIdFs 或 kHighlightFs）画进一张离屏 buffer。
    // pick 模式（pick_id_map != nullptr）：写 render_internal_id（= kPickIdBaseObject3D + 序号），
    //   并把 cmd.picking_id 追加进 pick_id_map；非实例，序号固定 0。
    // highlight 模式（pick_id_map == nullptr）：只画实心掩膜（program 的 FS 自行处理），不填表。
    // cutout（alpha_mode==kMask）：绑 baseColor 贴图 + 上传 uAlphaCutoff → 镂空 discard 不写。
    // Pre-condition: pick 模式下 cmd.picking_id > 0（调用方已过滤）；
    //   highlight 模式无此要求（整批高亮，与 picking_id 无关）。
    static void DrawObject3DSelected(const Object3DCommand& cmd,
                                    MeshManager& mesh_mgr,
                                    TextureManager& texture_mgr,
                                    const float mvp[16],
                                    unsigned int prog,
                                    unsigned int prog_cutout,
                                    std::vector<uint32_t>* pick_id_map /*nullable*/);

    // ---- UploadSunData ----
    // 把 cmds.sun（DirectionalLight）与级联阴影贴图参数上传到 PBR shader。
    // 无 sun 时仅把 uHasSun 置 0。两个 shader program 都上传。
    // shadow_fbos: 各级联 shadow FBO（取 .tex 绑到 TEXTURE7+i），
    //              长度须 == cfg.cascade_count。
    // shadow_vp:   各级联光空间 ViewProj，[kMaxCascades][16]。
    // shadow_depth_vp: 各级联光空间线性深度矩阵（DepthProj*view），[kMaxCascades][16]。
    // shadow_texel_world: 各级联单纹素世界边长（米），长度 kMaxCascades；自动深度偏置用
    //                     （逐 tap 接收面深度梯度用）。
    // pcf: PCF 采样核（每帧可切；见 ShadowPcfConfig）——上传 uPcfMode/
    //      uPcfTapCount/uPcfRadiusTexels。
    static void UploadSunData(
        ShaderManager& shader_mgr,
        unsigned int prog,
        unsigned int prog_full,
        const std::vector<CascadeFBO>& shadow_fbos,
        const float shadow_vp[][16],
        const float shadow_depth_vp[][16],
        const float shadow_texel_world[],
        const ShadowConfig& cfg,
        const ShadowPcfConfig& pcf,
        float depth_tol_gain,
        const std::optional<DirectionalLight>& sun,
        const CsmV2ShadowData* csm_v2);

    // ---- UploadAmbient ----
    // 把入参 ambient（AmbientLight）上传到 PBR shader 的 uAmbientColor /
    // uAmbientIntensity。每帧在 Draw3DCommands 前调用一次（与 sun/点光源并列），
    // 两个 shader program 都上传。
    static void UploadAmbient(ShaderManager& shader_mgr,
                              unsigned int prog,
                              unsigned int prog_full,
                              const AmbientLight& ambient);
};

}  // namespace jpov

#endif  // JPOV_OBJECT3D_RENDERER_H_
