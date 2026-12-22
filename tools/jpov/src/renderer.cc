// JPOV Renderer 实现
// FBO 动态调整，坐标以窗口坐标为空间。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/renderer.h"
#include "tools/jpov/src/ssr/ssr_params.h"   // SsrConfig → SsrParams（唯一一份映射）

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "geom/common/common.h"  // EnsurePathForFilename（目录创建）
#include "tools/jpov/interface/geom.h"

#include "tools/jpov/interface/gltf_object.h"
// 3D 文本的像素/米 换算（PixelsPerMeterAt）：纯函数，选字形光栅化精度用。
#include "tools/jpov/interface/text3d_util.h"
#include "tools/jpov/src/gltf_loader.h"
#include "tools/jpov/src/blue_noise.h"
#include "tools/jpov/src/env_specular.h"
#include "tools/jpov/src/lights_texture.h"
#include "tools/jpov/src/fog/fog_renderer.h"
#include "tools/jpov/src/water/water_medium_math.h"
#include "tools/jpov/src/water/water_underwater_shading.h"
#include "tools/jpov/src/water/water_medium_shader.h"
#include "tools/jpov/src/orm_unpack.h"
#include "tools/jpov/src/transparent_layer.h"   // TransparentLayerSet（粒子/条带/水皮三条透明 pass 共用）
#include "tools/jpov/src/plate2d/plate2d_renderer.h"
#include "tools/common/utils.h"

#include <GLFW/glfw3.h>
#include <GL/gl.h>
#include <GL/glext.h>

// Windows/MinGW: windef.h 定义 near/far 宏，与 Camera::near/far 字段冲突。
#ifdef _WIN32
#undef near
#undef far
#endif

#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include <glog/logging.h>

// stb_image_write — 轻量级 PNG 编码
#include "stb_image_write.h"
// stb_image — PNG/JPEG 解码（RenderGltf 拆 ORM 用）
#include "stb_image.h"

// Windows/MinGW: use function pointers loaded at runtime via wglGetProcAddress
// Linux/Mesa: use standard GL symbols (exported directly by libGL)
//
// 注：3D 渲染目标统一为单采样（1×）。历史上 Linux 走 4× MSAA、Windows 关闭；
// 2026-10-14 起完整移除 MSAA（详见 renderer.h 中 Renderer 的说明），两平台走同一单采样路径。
#ifdef _WIN32
#include "third_party/gl_loader-mingw/gl_loader.h"
// glXxx→gl_Xxx 别名宏已集成在 gl_loader.h 中，本文件不再重复定义。

// MinGW 的 GL/gl.h 可能不定义 GL_CLAMP_TO_EDGE
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#endif

namespace {

using jpov::Vec3f;

// 环境镜面（IBL）天空 cubemap 的面边长（像素）。
// 6×128² ≈ 10 万像素，相对于一个全屏天空 pass（~200 万）不到 5%。
// 为什么不再大：天空是极低频渐变，128² 已足够；再大只会多花 Preetham 的逐像素计算。
// 为什么不再小：mip 链要能表达粗糙度上的模糊（128 → 8 级 mip）。
constexpr int kSkyEnvCubeSize = 128;
constexpr int kBlueNoiseSize = 128;   // 与 blue_noise.h 的 kBlueNoise128 一致
static_assert(sizeof(jpov::kBlueNoise128) == kBlueNoiseSize * kBlueNoiseSize * sizeof(uint8_t),
              "kBlueNoiseSize 必须与 kBlueNoise128 的边长一致");

// 窗口坐标 → NDC 标准化设备坐标
// 原点在窗口左上角，x→右，y→下
// 2D 坐标使用窗口尺寸做 NDC 变换（坐标超出 FBO 范围即裁剪）
const char* kVs = R"glsl(
#version 330 core
layout(location = 0) in vec2 aPos;
uniform vec2 uFboSize;

void main() {
    vec2 ndc = (aPos / uFboSize) * 2.0 - 1.0;
    ndc.y = -ndc.y;
    gl_Position = vec4(ndc, 0.0, 1.0);
}
)glsl";

const char* kFs = R"glsl(
#version 330 core
out vec4 FragColor;
uniform vec4 uColor;

void main() {
    FragColor = uColor;
}
)glsl";

// 纹理+颜色混合 Fragment Shader
// 纹理采样（alpha 通道作为透明度）× uniform 颜色
const char* kTexVs = R"glsl(
#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aTexCoord;
uniform vec2 uFboSize;
out vec2 vTexCoord;

void main() {
    vec2 ndc = (aPos / uFboSize) * 2.0 - 1.0;
    ndc.y = -ndc.y;
    gl_Position = vec4(ndc, 0.0, 1.0);
    vTexCoord = aTexCoord;
}
)glsl";

const char* kTexFs = R"glsl(
#version 330 core
in vec2 vTexCoord;
out vec4 FragColor;
uniform sampler2D uTexture;
uniform vec4 uColor;

void main() {
    float alpha = texture(uTexture, vTexCoord).r;
    FragColor = vec4(uColor.rgb, uColor.a * alpha);
}
)glsl";

// RGBA 纹理 Fragment Shader（用于 Image2D 全彩纹理）
const char* kImageFs = R"glsl(
#version 330 core
in vec2 vTexCoord;
out vec4 FragColor;
uniform sampler2D uTexture;
uniform vec4 uTint;

void main() {
    vec4 tex_color = texture(uTexture, vTexCoord);
    FragColor = tex_color * uTint;
}
)glsl";

// 统一后处理 tone map：全屏三角形 vertex shader（覆盖 NDC）。
// 消费 HDR FBO 的浮点纹理，做 ACES filmic tone map 压缩到 LDR。
const char* kTonemapVs = R"glsl(
#version 330 core
out vec2 vTexCoord;
void main() {
    vec2 pos;
    if (gl_VertexID == 0) pos = vec2(-1.0, -1.0);
    else if (gl_VertexID == 1) pos = vec2( 3.0, -1.0);
    else pos = vec2(-1.0,  3.0);
    vTexCoord = pos * 0.5 + 0.5;
    gl_Position = vec4(pos, 0.0, 1.0);
}
)glsl";

// ACES filmic tone map（Narkowicz 拟合）—— luminance-only（色度保持）版本。
//
// 背景：完整版 ACES（含 ACES_IN/ACES_OUT 色彩矩阵）会把颜色往广色域走再映射回来，
// 这一来一回是“有损近似”，会在暗部/低饱和区引入系统性色偏（尤其暗部发绿）。
// JPOV 要的是“只压缩亮度、不偏移色调”的鲁棒 tone map，故采用 luminance-only：
//   1. 先求线性亮度 lum = dot(color, Rec.709 权重)；
//   2. 只对 lum 套 ACES filmic 曲线（RRTAndODTFit）→ 高光柔和滚落；
//   3. 颜色按 (tone/lum) 比例缩回 —— 色向/饱和度 100% 保持，只改明暗。
// 这样 night 的极暗部不会被翻成绿色，sunset 的红霞物体也不会被染色。
const char* kTonemapFs = R"glsl(
#version 330 core
in vec2 vTexCoord;
out vec4 FragColor;
uniform sampler2D uHdrTexture;
// 输出 sRGB 编码开关（uniform，由 uSrgbEncode 传入，避免编译两份 shader）。
// true：tone map 输出的线性 LDR 值先做 sRGB 编码（IEC 61966-2-1）再写屏，
//        预补偿显示器伽马，屏上亮度与线性真值一致；
// false：直接写线性值（仅调试/ before-after 对比）。
uniform bool uSrgbEncode;
// 最终亮度/对比度微调（post-tonemap 观感调整，作用于最终 LDR sRGB 值）：
//   adjusted = (v - 0.5) * contrast + 0.5 + brightness
// contrast 围绕中灰 0.5 缩放；brightness 整体偏移。默认 1.0/0.0 无调整。
uniform float uFinalContrast;
uniform float uFinalBrightness;
// 曝光（fixed EV，作用于 tone map 前的 HDR 值）：exposed = hdr * uExposure。
// uExposure=1.0（默认 EV=0）无曝光；>1 提亮，<1 压暗。
uniform float uExposure;
// 色彩分级（ASC-CDL，作用于 tone map 前的 HDR 值，per-channel）：
//   grade = pow(max(v * slope + offset, 0), power)
// slope≈Gain、offset≈Lift、power≈Gamma。uGradeEnabled=false 时恒等。
uniform bool uGradeEnabled;
uniform vec3 uGradeSlope;
uniform vec3 uGradeOffset;
uniform vec3 uGradePower;
// 场景深度可视化（调试）：uVisualizeSceneDepth != 0 时把 MRT#1 场景深度
// （R32F，值 = gl_FragCoord.z ∈ [0,1]，reversed-Z：0=远平面/背景）先反算线性眼空间深度，
// 再对数归一化后作灰度输出，跳过 tone map。用于目视验收 MRT 深度写入。
uniform sampler2D uSceneDepthTexture;
uniform int uVisualizeSceneDepth;
// hint 调试抽样叠加图（RGBA8，全分辨率；a = 0 = 无叠加）。**在 tonemap/sRGB 之后混合**：
// 这是调试色板的最终显示色，不能被曝光/ACES 改变色相。
uniform sampler2D uOverlayTexture;
uniform bool uOverlayEnabled;
// 输出 dither（2026-12-18）：最终 8-bit 量化前按标准蓝噪声阈值量化（128×128 平铺，R8
// texelFetch），消除平滑渐变的等色带。由 RenderCommandList::dither 控制（默认关）；
// uDitherEnabled=0 时逐字节等于旧行为。
uniform bool uDitherEnabled;
uniform sampler2D uBlueNoise;
uniform float uCameraNear;   // 深度可视化用：相机近平面（米）
uniform float uCameraFar;    // 深度可视化用：相机远平面（米）

// ACES filmic 曲线（Narkowicz / Stephen Hill RRTAndODTFit 拟合）。
// 对标量亮度工作，输出 [0,1] 附近，高光有柔和 S 型肩。
float aces_curve(float x) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

vec3 aces_tonemap(vec3 color) {
    // 线性亮度（Rec.709 绿色权重 > 蓝），用于只压亮度不动色相。
    float lum = dot(color, vec3(0.2126, 0.7152, 0.0722));
    float tone = aces_curve(lum);
    // 按比例缩回：色相/饱和度不变，仅整体明暗被 ACES 曲线压缩。
    // lum≈0 时避免除零（直接返回黑）。
    return color * (tone / max(lum, 1e-5));
}

// sRGB 编码（linear→sRGB，IEC 61966-2-1 分段函数）。
// 输入为 [0,1] 线性值，输出为 sRGB 空间值（预补偿显示器伽马）。
// 边界条件与指数 2.4 是标准定义，跨平台/跨 API 恒定。
float srgb_encode_channel(float c) {
    if (c <= 0.0031308) {
        return 12.92 * c;
    }
    return 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}

vec3 srgb_encode(vec3 color) {
    return vec3(srgb_encode_channel(color.r),
                srgb_encode_channel(color.g),
                srgb_encode_channel(color.b));
}

void main() {
    // 场景深度可视化（调试）：输出对数归一化后的深度灰度，不走后续 tone map。
    if (uVisualizeSceneDepth != 0) {
        float ndc_z = texture(uSceneDepthTexture, vTexCoord).r;  // [0,1]，reversed-Z：0=远/背景
        // reversed-Z 窗口深度 → 线性眼空间深度（米）：z = n*f/(d*(f-n)+n)。
        float lin = (uCameraNear * uCameraFar) /
                    (ndc_z * (uCameraFar - uCameraNear) + uCameraNear);
        // 对数归一化到 [0,1]：以 [near,far] 为参照按 log 展开，避免远平面远大于
        // 场景尺寸时近场被压成一团（线性归一化不可读）。
        float t = log(max(lin, uCameraNear) / uCameraNear) /
                  log(uCameraFar / uCameraNear);
        FragColor = vec4(vec3(clamp(t, 0.0, 1.0)), 1.0);
        return;
    }
    vec3 hdr = texture(uHdrTexture, vTexCoord).rgb;
    // 曝光：tone map 前对 HDR 线性值做固定 EV 缩放（决定映射到 LDR 的起点）。
    // uExposure=1.0（默认 EV=0）时无感，零回归。
    vec3 exposed = hdr * uExposure;
    // 色彩分级（ASC-CDL）：幂曲线塑造明暗/对比（scene-referred）。
    // enabled=false 时恒等（slope乘1 + offset加0 + power的1次幂）。
    if (uGradeEnabled) {
        exposed = pow(max(exposed * uGradeSlope + uGradeOffset, vec3(0.0)),
                     uGradePower);
    }
    vec3 ldr = aces_tonemap(exposed);
    // uSrgbEncode=true 时编码成 sRGB，否则直写线性值。
    vec3 out_color = uSrgbEncode ? srgb_encode(clamp(ldr, 0.0, 1.0)) : ldr;
    // 最终亮度/对比度微调：围绕中灰 0.5 缩放对比 + 整体亮度偏移。
    // 对 [0,1] 的最终值操作，输出再 clamp 回 [0,1]（RGBA8 会截断）。
    vec3 tuned = (out_color - 0.5) * uFinalContrast + 0.5 + uFinalBrightness;
    if (uOverlayEnabled) {
        vec4 ov = texture(uOverlayTexture, vTexCoord);
        tuned = mix(tuned, ov.rgb, ov.a);
    }
    if (uDitherEnabled) {
        ivec2 tsz = textureSize(uBlueNoise, 0);
        ivec2 bp = ivec2(int(gl_FragCoord.x) % tsz.x, int(gl_FragCoord.y) % tsz.y);
        float bn = texelFetch(uBlueNoise, bp, 0).r;
        // 标准蓝噪声量化：ceil(v*255 - noise)/255（Ulichney / Moments in Graphics）。
        tuned = ceil(tuned * 255.0 - bn) / 255.0;
    }
    FragColor = vec4(clamp(tuned, 0.0, 1.0), 1.0);
}
)glsl";

// ============================================================
// Bloom（辉光）shader —— HDR 高亮提取 → 多级半分辨率降采样模糊
// → 上采样叠加 → 加回 HDR 原图。全部确定性（GPU 全屏三角形 + 双线性采样）。
//
// 链路（见 DrawBloomPass）：
//   1) kBloomPrefilterFs：从 HDR 输入提取 max(lum - threshold, 0) 的高亮部分，
//      渲染到第 0 级（半分辨率）。
//   2) kBloomDownsampleFs：从上一级采样减半（1/2, 1/4, 1/8, ...），
//      双线性 9-tap 平均 → 既是缩小又自带一次高斯模糊。
//   3) kBloomUpsampleFs：从更小的一级采样放大回本级分辨率，并和本级
//      原有的高亮内容相加（累加多尺度辉光）。从最小一级逐级放大到全分辨率。
//   4) composite：把最终辉光 × intensity 加回 HDR 原图（在 tone map 前）。
//
// 阈值在 tone map 前对 HDR 线性亮度做，保证只有真正超亮（> threshold）的
// 区域产生光晕，普通漫反射面（亮度 <1）不参与。

// 全屏三角形 vertex（复用 tone map 的 gl_VertexID 覆盖 NDC 模式）。
const char* kBloomVs = kTonemapVs;

// 第一步：高亮提取（prefilter）。从 HDR 输入抠出超过 threshold 的高亮部分，
// 渲染到半分辨率第 0 级。
const char* kBloomPrefilterFs = R"glsl(
#version 330 core
in vec2 vTexCoord;
out vec4 FragColor;
uniform sampler2D uHdrTexture;
uniform float uThreshold;
void main() {
    vec3 hdr = texture(uHdrTexture, vTexCoord).rgb;
    float lum = dot(hdr, vec3(0.2126, 0.7152, 0.0722));
    // 只保留超过阈值的高亮部分（低于阈值 → 0，不参与辉光）。
    // 用 max(lum-uThreshold, 0) 后按 (excess/lum) 缩放 RGB，保持色相。
    float excess = max(lum - uThreshold, 0.0);
    vec3 bright = hdr * (excess / max(lum, 1e-5));
    FragColor = vec4(bright, 1.0);
}
)glsl";

// 降采样 pass：从上一级采样减半。双线性 9-tap 平均采样 —— 既缩小又模糊。
// 采样位置在小数点偏移处，利用 bilinear 自动对 2x2 邻域取平均。
const char* kBloomDownsampleFs = R"glsl(
#version 330 core
in vec2 vTexCoord;
out vec4 FragColor;
uniform sampler2D uSourceTexture;
uniform vec2 uTexelSize;   // 源纹理的单个 texel 尺寸（1/宽, 1/高）
void main() {
    // 9-tap 双线性降采样：中心 ± 半个 texel 的 3x3 采样，权重 1/9。
    // 偏移用 0.5 texel 让 bilinear 在相邻 texel 之间取平均，无方向性伪影。
    vec2 c = vTexCoord;
    vec3 sum = vec3(0.0);
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            vec2 off = vec2(float(dx), float(dy)) * uTexelSize * 0.5;
            sum += texture(uSourceTexture, c + off).rgb;
        }
    }
    FragColor = vec4(sum / 9.0, 1.0);
}
)glsl";

// 上采样累加 pass：把更小一级的辉光双线性放大到本级尺寸。
// 累加**不用 shader 做**，而是靠 `glBlendFunc(GL_ONE, GL_ONE)` 加进目标里已有的本级高亮
// —— 这样每个级别的纹理始终按**它自己的尺寸**整张贴图读写，不需要「在大纹理的某个视口子矩形里
// 画小图」。后者曾是本 pass 的 bug 来源：乒乓 acc 缓冲按半分辨率分配，却在 1/4、1/8 级用
// `glViewport` 写进来 → 只写了左下角一块，再按整张 UV 采样回来 = 整屏拉丝状的脏数据。
const char* kBloomUpsampleFs = R"glsl(
#version 330 core
in vec2 vTexCoord;
out vec4 FragColor;
uniform sampler2D uLowerTexture;   // 更小一级的辉光（被双线性放大）
void main() {
    FragColor = vec4(texture(uLowerTexture, vTexCoord).rgb, 1.0);
}
)glsl";

// 合成 pass：把最终辉光 × intensity 加回 HDR 原图（tone map 前）。
const char* kBloomCompositeFs = R"glsl(
#version 330 core
in vec2 vTexCoord;
out vec4 FragColor;
uniform sampler2D uHdrTexture;      // 原始 HDR（未加辉光）
uniform sampler2D uBloomTexture;    // 最终辉光图（各级累加，**未归一化**）
uniform float uIntensity;           // 整体强度
uniform float uNorm;                // 1/级数：把「n 级各加一遍」归一化成稳定强度
void main() {
    vec3 hdr = texture(uHdrTexture, vTexCoord).rgb;
    vec3 bloom = texture(uBloomTexture, vTexCoord).rgb;
    FragColor = vec4(hdr + bloom * (uIntensity * uNorm), 1.0);
}
)glsl";

// 拾取（color-ID）pass 的 vertex shader：与 Object3D PBR 的顶点语义一致
//（aPos loc=0 + aNormal loc=1），只需把物体摆到正确世界位置（MVP×Model）。
const char* kPickVs = R"glsl(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
uniform mat4 uMVP;
void main() {
    gl_Position = uMVP * vec4(aPos, 1.0);
}
)glsl";

// 拾取（color-ID）pass 的 fragment shader：把 picking_id 编码成 RGB 三字节。
//   r = id & 0xFF；g = (id>>8) & 0xFF；b = (id>>16) & 0xFF
// fragment 写回 RGBA8，由 CPU glReadPixels 解码回整数 id。
// 深度测试在拾取 pass 照常开启，resolve 最前面的物体（前景优先）。
const char* kPickFs = R"glsl(
#version 330 core
out vec4 FragColor;
uniform int uPickingId;
void main() {
    int id = uPickingId;
    int r = id & 0xFF;
    int g = (id >> 8) & 0xFF;
    int b = (id >> 16) & 0xFF;
    FragColor = vec4(float(r) / 255.0, float(g) / 255.0, float(b) / 255.0, 1.0);
}
)glsl";

// 拾取（color-ID）pass 的 fragment shader（间接 id 版）：把顶点着色器算好的
//   render_internal_id（= uPickIdBase + gl_InstanceID，见各 renderer 主 VS 的 JPOV_PICK 段）
//   编码成 RGB 三字节。与 kPickFs 的区别：id 来自 **flat varying**（每实例一致）而非 uniform，
//   故三大 renderer 共用本 FS。写回 RGBA8，深度测试照常开（前景优先）。
//   cutout（JPOV_ALPHA_CUTOUT）：按 baseColor 贴图 alpha 做 alpha test —— **镂空片元 discard，不写 id**，
//   否则拾取会命中裙摆/叶片的镂空处。（与主 pass / 阴影 pass 同判据。）
const char* kPickIdFs = R"glsl(
#version 330 core
flat in uint vPickId;
out vec4 FragColor;
#ifdef JPOV_ALPHA_CUTOUT
in vec2 vTexCoord;
uniform sampler2D uBaseColorTex;
uniform int   uHasBaseColorTex;
uniform float uAlphaCutoff;
#endif
void main() {
#ifdef JPOV_ALPHA_CUTOUT
    if (uHasBaseColorTex == 1 && texture(uBaseColorTex, vTexCoord).a < uAlphaCutoff) {
        discard;
    }
#endif
    uint id = vPickId;
    float r = float(id & 0xFFu) / 255.0;
    float g = float((id >> 8) & 0xFFu) / 255.0;
    float b = float((id >> 16) & 0xFFu) / 255.0;
    FragColor = vec4(r, g, b, 1.0);
}
)glsl";

// 高亮掩膜 fragment shader：写常量 1（实心掩膜）。给三大 renderer 的「整批 highlight」命令
//   共用（VS 复用各 renderer 主 VS，只是不带 JPOV_PICK）。cutout 时先按 baseColor.a 做 alpha test
//   （镂空片元 discard → 不写掩膜）。
const char* kHighlightFs = R"glsl(
#version 330 core
out vec4 FragColor;
#ifdef JPOV_ALPHA_CUTOUT
in vec2 vTexCoord;
uniform sampler2D uBaseColorTex;
uniform int   uHasBaseColorTex;
uniform float uAlphaCutoff;
#endif
void main() {
#ifdef JPOV_ALPHA_CUTOUT
    if (uHasBaseColorTex == 1 && texture(uBaseColorTex, vTexCoord).a < uAlphaCutoff) {
        discard;
    }
#endif
    FragColor = vec4(1.0, 1.0, 1.0, 1.0);
}
)glsl";

// 高亮「膨胀 + 合成」全屏三角形 vertex（复用 tone map 的 gl_VertexID 覆盖 NDC 模式）。
const char* kHighlightCompositeVs = kTonemapVs;

// 高亮「膨胀 + 合成」fragment shader：读高亮掩膜（R8），做 (2·uOutlinePx+1)² 方形膨胀，
//   边缘环 = 「膨胀覆盖 ∧ 本像素不在掩膜内」→ 输出边框色（alpha=1）；否则 alpha=0。
//   外层用 GL_SRC_ALPHA/ONE_MINUS_SRC_ALPHA 混合叠到场景底色上（非边缘像素保持底色）。
//   ⚠️ kMaxR 为编译期上限（GLSL 330 循环边界须常量），与 host 的 kMaxHighlightOutlinePx 同步。
// 高亮描边的**可分离膨胀**（2026-12-10 性能修复）：
//   方形膨胀 = 先水平 (2r+1) 抽、再垂直 (2r+1) 抽。max 滤波可分离，且掩膜是
//   二值的 ⇒ 两趟结果与单趟 (2r+1)² 逐像素等价。原单趟 r=7 时每像素最多 225 次
//   texelFetch，720p 约 2.07 亿次，llvmpipe 上 ~80ms；拆两趟后每趟 15 次（共 30）。
const char* kHighlightDilateHFs = R"glsl(
#version 330 core
out vec4 FragColor;
uniform sampler2D uMask;     // R8 高亮掩膜（1 = 高亮覆盖）
uniform int   uOutlinePx;    // 边框像素宽（>=1，<= kMaxR）
const int kMaxR = 8;
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    ivec2 sz = textureSize(uMask, 0);
    float covered = 0.0;
    for (int dx = -kMaxR; dx <= kMaxR; ++dx) {
        if (dx < -uOutlinePx || dx > uOutlinePx) continue;
        // texelFetch 越界是未定义值（可能读出垃圾 → 屏幕边缘出现假边），显式跳过。
        ivec2 q = p + ivec2(dx, 0);
        if (q.x < 0 || q.x >= sz.x || q.y < 0 || q.y >= sz.y) continue;
        if (texelFetch(uMask, q, 0).r > 0.5) {
            covered = 1.0;
            break;
        }
    }
    FragColor = vec4(covered);
}
)glsl";

// 高亮「垂直膨胀 + 合成」：读水平膨胀结果做垂直 (2r+1) 抽（= 完整方形膨胀），
//   边缘环 = 「膨胀覆盖 ∧ 本像素不在掩膜内」→ 输出边框色（alpha=1）；否则 alpha=0。
//   外层用 GL_SRC_ALPHA/ONE_MINUS_SRC_ALPHA 混合叠到场景底色上（非边缘像素保持底色）。
const char* kHighlightCompositeFs = R"glsl(
#version 330 core
out vec4 FragColor;
uniform sampler2D uDilateH;  // 水平膨胀结果（R8）
uniform sampler2D uMask;     // 原始掩膜（判中心像素是否已被高亮覆盖）
uniform int   uOutlinePx;    // 边框像素宽（>=1，<= kMaxR）
uniform vec3  uColor;        // 边框颜色（线性）
const int kMaxR = 8;
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    ivec2 sz = textureSize(uMask, 0);
    float center = texelFetch(uMask, p, 0).r;
    float covered = 0.0;
    for (int dy = -kMaxR; dy <= kMaxR; ++dy) {
        if (dy < -uOutlinePx || dy > uOutlinePx) continue;
        // 同水平趟：越界 texelFetch 未定义，显式跳过。
        ivec2 q = p + ivec2(0, dy);
        if (q.x < 0 || q.x >= sz.x || q.y < 0 || q.y >= sz.y) continue;
        if (texelFetch(uDilateH, q, 0).r > 0.5) {
            covered = 1.0;
            break;
        }
    }
    float edge = (covered > 0.5 && center <= 0.5) ? 1.0 : 0.0;
    FragColor = vec4(uColor, edge);
}
)glsl";
// 实心光照三色 + CSM 遮蔽的最终合成（代替原 AO composite）：
//   final = other（点光/环境镜面/自发光） + ambient × AO + sun(未乘影) × blurredShadow
// AO 关闭时 uHasAo=0（AO 系数按 1）；shadow 已由 ShadowBlurRenderer 同面双边糊过。
const char* kLightingCompositeFs = R"glsl(
#version 330 core
in vec2 vTexCoord;
uniform sampler2D uOther;    // bgcopy 附件0：点光 + 环境镜面×材质AO + 自发光
uniform sampler2D uAmbient;  // bgcopy 附件1：ambient 项（MRT#2）
uniform sampler2D uSun;      // bgcopy 附件2：未乘阴影的太阳直射项（MRT#3）
uniform sampler2D uShadow;   // CSM 遮蔽标量（MRT#4 原样或同面模糊结果，R16F）
uniform sampler2D uAo;       // 全分辨率 AO（R16F；uHasAo=0 时不采样）
uniform int uHasAo;
out vec4 FragColor;

void main() {
    ivec2 ip = ivec2(gl_FragCoord.xy);
    vec4 other = texelFetch(uOther, ip, 0);
    vec3 ambient = texelFetch(uAmbient, ip, 0).rgb;
    vec3 sun = texelFetch(uSun, ip, 0).rgb;
    float shadow = texelFetch(uShadow, ip, 0).r;
    float ao = (uHasAo != 0) ? clamp(texelFetch(uAo, ip, 0).r, 0.0, 1.0) : 1.0;
    FragColor = vec4(other.rgb + ambient * ao + sun * shadow, other.a);
}
)glsl";

// host 侧边框半径上限（与 kHighlightCompositeFs 的 kMaxR 同步）。
constexpr int kMaxHighlightOutlinePx = 8;

// 创建 GL atlas 纹理并上传 CPU 像素（初始全黑）

// 构建正交投影矩阵（列主序，OpenGL 右手系）。阴影 pass 用：太阳是平行光，视锥是正交盒。
void BuildOrthoProj(float left, float right, float bottom, float top,
                    float near_, float far_, float out[16]) {
    for (int i = 0; i < 16; ++i) out[i] = 0.0f;
    out[0]  = 2.0f / (right - left);
    out[5]  = 2.0f / (top - bottom);
    out[10] = -2.0f / (far_ - near_);
    out[12] = -(right + left) / (right - left);
    out[13] = -(top + bottom) / (top - bottom);
    out[14] = -(far_ + near_) / (far_ - near_);
    out[15] = 1.0f;
}

// 构建 lookAt 视图矩阵。
//
// ⚠️ 必须与 Primitives3DRenderer::BuildMVP 里的 lookAt 布局完全一致：那处是
// 「行主序书写、列主序存储」的转置写法（view[0..3] 装 side/upv/-fwd 的 x 分量），
// 而非教科书 column-major。此处 copy 成同一种转置布局，否则阴影相机的 view 会
// 整体转置 → 影子 x/y 对调、depth 映射到错误轴（2026-08-17 踩坑实录）。
void BuildLookAt(const Vec3f& eye, const Vec3f& center, const Vec3f& up,
                 float out[16]) {
    Vec3f fwd = center - eye;
    float f_len = std::sqrt(fwd.x()*fwd.x() + fwd.y()*fwd.y() + fwd.z()*fwd.z());
    if (f_len < 1e-8f) { fwd = Vec3f(0.0f, 0.0f, -1.0f); }
    else { fwd = Vec3f(fwd.x()/f_len, fwd.y()/f_len, fwd.z()/f_len); }

    Vec3f side = Vec3f(fwd.y()*up.z() - fwd.z()*up.y(),
                       fwd.z()*up.x() - fwd.x()*up.z(),
                       fwd.x()*up.y() - fwd.y()*up.x());
    float s_len = std::sqrt(side.x()*side.x() + side.y()*side.y() + side.z()*side.z());
    if (s_len < 1e-8f) { side = Vec3f(1.0f, 0.0f, 0.0f); }
    else { side = Vec3f(side.x()/s_len, side.y()/s_len, side.z()/s_len); }

    Vec3f upv = Vec3f(side.y()*fwd.z() - side.z()*fwd.y(),
                      side.z()*fwd.x() - side.x()*fwd.z(),
                      side.x()*fwd.y() - side.y()*fwd.x());

    out[0] = side.x(); out[1] = upv.x(); out[2]  = -fwd.x(); out[3] = 0.0f;
    out[4] = side.y(); out[5] = upv.y(); out[6]  = -fwd.y(); out[7] = 0.0f;
    out[8] = side.z(); out[9] = upv.z(); out[10] = -fwd.z(); out[11] = 0.0f;
    out[12] = -(side.x()*eye.x() + side.y()*eye.y() + side.z()*eye.z());
    out[13] = -(upv.x()*eye.x() + upv.y()*eye.y() + upv.z()*eye.z());
    out[14] =  (fwd.x()*eye.x() + fwd.y()*eye.y() + fwd.z()*eye.z());
    out[15] = 1.0f;
}

// 手动矩阵乘（列主序），out = a * b。与 Object3DRenderer 匿名空间的 Mat4Mul 等价。
void RendererMat4Mul(const float a[16], const float b[16], float out[16]) {
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += a[k*4 + r] * b[c*4 + k];
            }
            out[c*4 + r] = sum;
        }
    }
}

// 校验全局阴影配置（CSM）。在 Renderer::Init 时一次性调用，非法参数直接 LOG(FATAL)
// crash，避免运行期才发现（如级联段重叠/越界导致 FBO 创建崩溃）。
void ValidateShadowConfig(const jpov::ShadowConfig& s) {
    CHECK_GE(s.cascade_count, 1) << "cascade_count 至少 1，当前 " << s.cascade_count;
    CHECK_GT(s.cascade_blend_fraction, 0.0f)
        << "cascade_blend_fraction 必须 > 0（0 会让混合带退化/除零）";
    CHECK_LE(s.cascade_blend_fraction, 0.5f)
        << "cascade_blend_fraction 至多 0.5（再大会让相邻两级重叠过宽/出现三级同混）";
    CHECK_LE(s.cascade_count, jpov::ShadowConfig::kMaxCascades)
        << "cascade_count 至多 " << jpov::ShadowConfig::kMaxCascades
        << "，当前 " << s.cascade_count;
    for (int i = 0; i < s.cascade_count; ++i) {
        CHECK_GT(s.cascade_ranges[i], 0.0f)
            << "cascade_ranges[" << i << "] 必须 > 0";
        CHECK_GT(s.cascade_sizes[i], 0)
            << "cascade_sizes[" << i << "] 必须 > 0";
        CHECK_LE(s.cascade_sizes[i], jpov::Renderer::kMaxFboDim)
            << "shadow map 尺寸超限（kMaxFboDim="
            << jpov::Renderer::kMaxFboDim << "），cascade_sizes[" << i << "]="
            << s.cascade_sizes[i];
        if (i > 0) {
            CHECK_GT(s.cascade_ranges[i], s.cascade_ranges[i-1])
                << "cascade_ranges 必须严格递增（每段 far 单调），"
                << "cascade_ranges[" << i-1 << "]=" << s.cascade_ranges[i-1]
                << " >= cascade_ranges[" << i << "]=" << s.cascade_ranges[i];
        }
    }
    CHECK_GE(s.fade_end, 0.0f) << "fade_end >= 0";
    CHECK_GT(s.fade_end, s.fade_start)
        << "fade_end 必须 > fade_start，当前 fade_start=" << s.fade_start
        << " fade_end=" << s.fade_end;
}

// sRGB→线性 解码（IEC 61966-2-1 逆变换）。
// 输入为 [0,1] 的 sRGB 编码值，输出为线性空间值。
// 用于高亮等“设计时以 sRGB 屏显为语义”的颜色：画进 HDR 线性 buffer 前先
// 解码，经统一 tone map + sRGB 编码后屏上能还原设计者的原色观感；否则
// 编码端会把高亮色错误压暗/变色（见 srgb_encode 配套）。
float SrgbToLinear(float c) {
    if (c <= 0.04045f) {
        return c / 12.92f;
    }
    return std::pow((c + 0.055f) / 1.055f, 2.4f);
}

}  // anonymous namespace

namespace jpov {

// 三处渲染器各自复制了「全局光源上限 255」，而光源数据纹理的宽度由
// jpov::kMaxPointLights 决定 —— 只改一边会让越界索引静默读到上一帧的旧列
//（片元里 uTotalLights 只保证 < 各自的常量，不保证 < 纹理宽度）。
static_assert(Object3DRenderer::kMaxTotalLights == jpov::kMaxPointLights,
              "Object3DRenderer::kMaxTotalLights 必须等于 kMaxPointLights（光源纹理宽度）");
static_assert(InstancedObjectRenderer::kMaxTotalLights == jpov::kMaxPointLights,
              "InstancedObjectRenderer::kMaxTotalLights 必须等于 kMaxPointLights");
static_assert(FogRenderer::kMaxTotalLights == jpov::kMaxPointLights,
              "FogRenderer::kMaxTotalLights 必须等于 kMaxPointLights");

const Color kColorRed         = {1.0f, 0.0f, 0.0f, 1.0f};
const Color kColorGreen       = {0.0f, 1.0f, 0.0f, 1.0f};
const Color kColorBlue        = {0.0f, 0.0f, 1.0f, 1.0f};
const Color kColorWhite       = {1.0f, 1.0f, 1.0f, 1.0f};
const Color kColorBlack       = {0.0f, 0.0f, 0.0f, 1.0f};
const Color kColorTransparent = {0.0f, 0.0f, 0.0f, 0.0f};

// === Renderer ===

Renderer::Renderer() = default;

Renderer::~Renderer() {
    DestroyFBO();
    DestroyOutputFBO();
    Destroy3DFBO();
    DestroyHDRFBO();
    DestroyShadowFBO();
    DestroyHighlightFBO();
    DestroyBloomChain();
    DestroySkyEnvCube();
    if (blue_noise_tex_) { glDeleteTextures(1, &blue_noise_tex_); blue_noise_tex_ = 0; }
    fog_renderer_.Finalize();
    fog_composite_.Finalize();
    water_refraction_warp_mask_.Finalize();
    water_refraction_warp_.Finalize();
    water_skin_renderer_.Finalize();
    water_skin_v2_renderer_.Finalize();
    water_ssr_chain_.Finalize();
    water_ssr_v3_.Finalize();
    particle_renderer_.Finalize();
    strip_renderer_.Finalize();
    smaa_renderer_.Finalize();
    outlier_lut_renderer_.Finalize();
    ao_renderer_.Finalize();
    shadow_blur_renderer_.Finalize();
    debug_overlay_renderer_.Finalize();
    // per-pass 耗时统计的 GPU query 池
    for (GpuTimerPool& pool : gpu_timer_) {
        glDeleteQueries(3, pool.query);
    }
    if (tile_index_tex_) { glDeleteTextures(1, &tile_index_tex_); tile_index_tex_ = 0; }
    if (light_data_tex_) { glDeleteTextures(1, &light_data_tex_); light_data_tex_ = 0; }
    if (pick_fbo_) {
        glDeleteFramebuffers(1, &pick_fbo_);
        glDeleteTextures(1, &pick_tex_);
        glDeleteRenderbuffers(1, &pick_depth_rb_);
        pick_fbo_ = 0; pick_tex_ = 0; pick_depth_rb_ = 0;
    }
    // 注意：shader program 由 ShaderManager::~ShaderManager() 统一释放
    if (stream_vbo_)   glDeleteBuffers(1, &stream_vbo_);
    if (stream_vao_)   glDeleteVertexArrays(1, &stream_vao_);
    if (strip_vbo_)    glDeleteBuffers(1, &strip_vbo_);
    // font atlas 纹理由 FontRenderer 析构管理
}

float Renderer::MeasureTextWidth(const std::string& alias,
                                  const std::string& text,
                                  float font_size) {
    // 委托 FontRenderer：按 alias 查找字体并测量（空别名 → 首个字体）。
    return font_renderer_.MeasureTextWidth(alias, text, font_size);
}

void Renderer::DestroyFBO() {
    if (fbo_) {
        glDeleteFramebuffers(1, &fbo_);
        glDeleteTextures(1, &color_tex_);
        fbo_ = 0;
        color_tex_ = 0;
    }
    fbo_w_ = 0;
    fbo_h_ = 0;
}

void Renderer::DestroyOutputFBO() {
    if (out_fbo_) {
        glDeleteFramebuffers(1, &out_fbo_);
        glDeleteTextures(1, &out_color_tex_);
        out_fbo_ = 0;
        out_color_tex_ = 0;
    }
    out_w_ = 0;
    out_h_ = 0;
}

void Renderer::Destroy3DFBO() {
    if (fbo_3d_) {
        glDeleteFramebuffers(1, &fbo_3d_);
        glDeleteTextures(1, &color_tex_3d_);
        if (depth_tex_3d_) {
            glDeleteTextures(1, &depth_tex_3d_);
        }
        fbo_3d_ = 0;
        color_tex_3d_ = 0;
        depth_tex_3d_ = 0;
    }
    fbo_3d_w_ = 0;
    fbo_3d_h_ = 0;
}

void Renderer::DestroyHDRFBO() {
    DestroyRefrWarpMask();
    DestroyRefrWarp();
    DestroyHdrBgCopy();
    if (fbo_hdr_) {
        glDeleteFramebuffers(1, &fbo_hdr_);
        glDeleteTextures(1, &color_tex_hdr_);
        if (color_ambient_tex_hdr_) {
            glDeleteTextures(1, &color_ambient_tex_hdr_);
        }
        if (color_sun_tex_hdr_) {
            glDeleteTextures(1, &color_sun_tex_hdr_);
        }
        if (color_shadow_tex_hdr_) {
            glDeleteTextures(1, &color_shadow_tex_hdr_);
        }
        if (scene_depth_tex_hdr_) {
            glDeleteTextures(1, &scene_depth_tex_hdr_);
        }
        if (depth_tex_hdr_) {
            glDeleteTextures(1, &depth_tex_hdr_);
        }
        // SSR 属性 FBO 复用这里的深度纹理当附件，必须一起销毁（否则下次重建会挂旧句柄）。
        if (ssr_attr_fbo_ != 0) {
            glDeleteFramebuffers(1, &ssr_attr_fbo_);
            ssr_attr_fbo_ = 0;
        }
        if (ssr_attr_tex_ != 0) {
            glDeleteTextures(1, &ssr_attr_tex_);
            ssr_attr_tex_ = 0;
        }
        if (ssr_attr_mat_tex_ != 0) {
            glDeleteTextures(1, &ssr_attr_mat_tex_);
            ssr_attr_mat_tex_ = 0;
        }
        ssr_attr_w_ = 0;
        ssr_attr_h_ = 0;
        ssr_attr_depth_tex_ = 0;
        fbo_hdr_ = 0;
        color_tex_hdr_ = 0;
        color_ambient_tex_hdr_ = 0;
        color_sun_tex_hdr_ = 0;
        color_shadow_tex_hdr_ = 0;
        scene_depth_tex_hdr_ = 0;
        depth_tex_hdr_ = 0;
    }
    fbo_hdr_w_ = 0;
    fbo_hdr_h_ = 0;
}

void Renderer::EnsureSkyEnvCube(int size) {
    CHECK_GE(size, 1);
    if (sky_env_tex_ != 0 && sky_env_size_ == size) {
        return;
    }
    DestroySkyEnvCube();
    glGenTextures(1, &sky_env_tex_);
    glBindTexture(GL_TEXTURE_CUBE_MAP, sky_env_tex_);
    for (int face = 0; face < 6; ++face) {
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA16F,
                     size, size, 0, GL_RGBA, GL_FLOAT, nullptr);
    }
    // 单级 cubemap（无 mip 链，2026-12-18）：所有消费者按原始方向精确采样。
    // ⚠️ 采样依赖 GL_TEXTURE_CUBE_MAP_SEAMLESS（Renderer::Init 启用），否则面接缝可见。
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    glGenFramebuffers(1, &sky_env_fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, sky_env_fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_CUBE_MAP_POSITIVE_X, sky_env_tex_, 0);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), GL_FRAMEBUFFER_COMPLETE)
        << "Sky env cubemap FBO incomplete";
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    sky_env_size_ = size;
}

void Renderer::DestroySkyEnvCube() {
    if (sky_env_fbo_) {
        glDeleteFramebuffers(1, &sky_env_fbo_);
        sky_env_fbo_ = 0;
    }
    if (sky_env_tex_) {
        glDeleteTextures(1, &sky_env_tex_);
        sky_env_tex_ = 0;
    }
    sky_env_size_ = 0;
}


void Renderer::DestroyShadowFBO() {
    for (auto& c : shadow_fbos_) {
        if (c.fbo) glDeleteFramebuffers(1, &c.fbo);
        if (c.tex) glDeleteTextures(1, &c.tex);
        if (c.rb) glDeleteRenderbuffers(1, &c.rb);
    }
    shadow_fbos_.clear();
}

void Renderer::EnsureShadowFBO(const ShadowConfig& cfg) {
    CHECK_GT(cfg.cascade_count, 0);
    CHECK_LE(cfg.cascade_count, ShadowConfig::kMaxCascades);

    // 若段数/尺寸与现状一致则复用（幂等）；否则整体重建。
    bool need_rebuild = shadow_fbos_.size() != static_cast<size_t>(cfg.cascade_count);
    if (!need_rebuild) {
        for (int i = 0; i < cfg.cascade_count; ++i) {
            if (shadow_fbos_[i].size != cfg.cascade_sizes[i]) {
                need_rebuild = true;
                break;
            }
        }
    }
    if (need_rebuild) DestroyShadowFBO();

    for (int i = static_cast<int>(shadow_fbos_.size()); i < cfg.cascade_count; ++i) {
        const int size = cfg.cascade_sizes[i];
        CHECK_GT(size, 0);
        CHECK_LE(size, kMaxFboDim);

        CascadeFBO c;
        c.size = size;

        // 阴影贴图用 RGBA32F 颜色纹理存光空间 ndc.z（而非 GL 深度缓冲）。
        // 原因（2026-08-17 踩坑）：llvmpipe（headless/Xvfb 软渲染）下 depth 纹理
        // 采样精度/格式不可靠 —— glReadPixels 读 FBO depth 正确，但 shader 里
        // texture(depthTex).r 采样同一张 depth texture 却得到错值。硬件 GPU 无此问题，
        // 但软渲染会。故改用手动写 ndc.z 到浮点颜色纹理的 .r 通道，采样即可靠。
        glGenTextures(1, &c.tex);
        glBindTexture(GL_TEXTURE_2D, c.tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, size, size, 0,
                     GL_RGBA, GL_FLOAT, nullptr);
        // 2026-12-21 P0：阴影深度图必须 NEAREST 采样 —— shader 的 PCF 是「逐 tap
        // 二值比较再平均」；GL_LINEAR 会把相邻 4 个纹素的深度（含无遮挡哨兵）先做
        // 双线性插值再比较，不是 PCF、且哨兵混入邻域 → 亮缝/漏光/边缘偏移。
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glGenFramebuffers(1, &c.fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, c.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, c.tex, 0);

        // 配套 depth renderbuffer：仅遮挡测试用（保证只写最近遮挡物深度），
        // 阴影深度数据本身写入颜色纹理的 .r 通道（见 kShadowFs）。
        glGenRenderbuffers(1, &c.rb);
        glBindRenderbuffer(GL_RENDERBUFFER, c.rb);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, size, size);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                                  GL_RENDERBUFFER, c.rb);
        glBindRenderbuffer(GL_RENDERBUFFER, 0);

        GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        CHECK_EQ(status, GL_FRAMEBUFFER_COMPLETE)
            << "Shadow FBO failed, status=" << status;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);

        shadow_fbos_.push_back(c);
    }
}


void Renderer::EnsureFBO(int width, int height) {
    if (fbo_w_ == width && fbo_h_ == height && fbo_) return;

    CHECK_GT(width, 0);
    CHECK_GT(height, 0);
    CHECK_LE(width, kMaxFboDim);
    CHECK_LE(height, kMaxFboDim);

    DestroyFBO();

    glGenTextures(1, &color_tex_);
    glBindTexture(GL_TEXTURE_2D, color_tex_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    glGenFramebuffers(1, &fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, color_tex_, 0);

    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    CHECK_EQ(status, GL_FRAMEBUFFER_COMPLETE)
        << "FBO failed, status=" << status;

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    fbo_w_ = width;
    fbo_h_ = height;
}

void Renderer::Ensure3DFBO(int width, int height) {
    if (fbo_3d_w_ == width && fbo_3d_h_ == height && fbo_3d_) return;

    CHECK_GT(width, 0);
    CHECK_GT(height, 0);
    CHECK_LE(width, kMaxFboDim);
    CHECK_LE(height, kMaxFboDim);

    Destroy3DFBO();
    if (tile_index_tex_) { glDeleteTextures(1, &tile_index_tex_); tile_index_tex_ = 0; }

    // 单采样（1×）3D 目标：普通 2D 颜色纹理 + 普通 2D 深度纹理。
    glGenTextures(1, &color_tex_3d_);
    glBindTexture(GL_TEXTURE_2D, color_tex_3d_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    glGenTextures(1, &depth_tex_3d_);
    glBindTexture(GL_TEXTURE_2D, depth_tex_3d_);
    // D32F（2026-12-19 reversed-Z）：深度缓冲升级为 32 位浮点，配合 reversed-Z 提升
    // 远场深度测试精度（原 24 位定点在近 0.05 / 远 12000 下浪费精度）。
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, width, height, 0,
                 GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    glGenFramebuffers(1, &fbo_3d_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_3d_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, color_tex_3d_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                           GL_TEXTURE_2D, depth_tex_3d_, 0);

    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    CHECK_EQ(status, GL_FRAMEBUFFER_COMPLETE)
        << "3D FBO failed, status=" << status;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    fbo_3d_w_ = width;
    fbo_3d_h_ = height;
}

// HDR 3D FBO（RGBA16F 颜色 + depth）：3D 内容（天空 + object3d + primitives3d）的
// 统一渲染目标。与 RGBA8 LDR FBO 分开 —— RGBA8 阶段不承载 HDR（>1 会 clamp），
// 而 HDR FBO 用 16F 浮点颜色存下 >1 的亮度，交给后处理 tone map pass 压缩。
// 深度在本 FBO 内置（与 LDR FBO 的“共享一张深度”语义预留：后续 primitives3d 转
// LDR 时，可把本 FBO 用完的 depth 直接 attach 给 LDR FBO 复用，见规划）。
void Renderer::EnsureHDRFBO(int width, int height) {
    if (fbo_hdr_w_ == width && fbo_hdr_h_ == height && fbo_hdr_) return;

    CHECK_GT(width, 0);
    CHECK_GT(height, 0);
    CHECK_LE(width, kMaxFboDim);
    CHECK_LE(height, kMaxFboDim);

    DestroyHDRFBO();

    // 单采样（1×）HDR 目标：普通 2D 浮点纹理 + 普通 2D 深度纹理。
    glGenTextures(1, &color_tex_hdr_);
    glBindTexture(GL_TEXTURE_2D, color_tex_hdr_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width, height, 0,
                 GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    // MRT #2：ambient / 间接光项（RGBA16F）。实心 PBR shader 把 ambient 项单独写这里，
    // AO 合成时只乘它（其它项 + ambient×AO），不压直光/高光。
    glGenTextures(1, &color_ambient_tex_hdr_);
    glBindTexture(GL_TEXTURE_2D, color_ambient_tex_hdr_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width, height, 0,
                 GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    // MRT #3：未乘 CSM 遮蔽的太阳直射项（RGBA16F）。后处理把 MRT#4 糊完再乘回来。
    glGenTextures(1, &color_sun_tex_hdr_);
    glBindTexture(GL_TEXTURE_2D, color_sun_tex_hdr_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width, height, 0,
                 GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    // MRT #4：CSM 遮蔽标量（R16F，1=受照）。模糊/合成只做 texelFetch，NEAREST 足够。
    glGenTextures(1, &color_shadow_tex_hdr_);
    glBindTexture(GL_TEXTURE_2D, color_shadow_tex_hdr_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, width, height, 0,
                 GL_RED, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    glGenTextures(1, &depth_tex_hdr_);
    glBindTexture(GL_TEXTURE_2D, depth_tex_hdr_);
    // D32F（2026-12-19 reversed-Z）：同 depth_tex_3d_，升级为 32 位浮点深度。
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, width, height, 0,
                 GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    // MRT #1：场景深度（R32F）。与颜色共享同一渲染 pass，值 = gl_FragCoord.z
    // （窗口空间 NDC 深度 ∈ [0,1]，reversed-Z：0=远平面/背景）；需线性深度时下游用相机
    // near/far 反算（见 tonemap 的可视化代码）。用 R32F（float32）精度充足。
    glGenTextures(1, &scene_depth_tex_hdr_);
    glBindTexture(GL_TEXTURE_2D, scene_depth_tex_hdr_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, width, height, 0,
                 GL_RED, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    glGenFramebuffers(1, &fbo_hdr_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_hdr_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, color_tex_hdr_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1,
                           GL_TEXTURE_2D, scene_depth_tex_hdr_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2,
                           GL_TEXTURE_2D, color_ambient_tex_hdr_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT3,
                           GL_TEXTURE_2D, color_sun_tex_hdr_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT4,
                           GL_TEXTURE_2D, color_shadow_tex_hdr_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                           GL_TEXTURE_2D, depth_tex_hdr_, 0);
    // 开启 MRT：0=other（点光+环境镜面+自发光），1=场景深度，2=ambient 项，
    // 3=未乘影太阳项，4=CSM 遮蔽标量。
    {
        const GLenum bufs[5] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1,
                                GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3,
                                GL_COLOR_ATTACHMENT4};
        glDrawBuffers(5, bufs);
    }

    // 注意：HDR FBO 不再带 stencil。高亮（方法 B）由独立的 DrawHighlightPass
    // 在 color-only 单采样 hl FBO 上统一执行（见 DrawHighlightPass），
    // 因此这里不再为 fbo_hdr_ 附加 stencil renderbuffer。

    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    CHECK_EQ(status, GL_FRAMEBUFFER_COMPLETE)
        << "HDR FBO failed, status=" << status;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    fbo_hdr_w_ = width;
    fbo_hdr_h_ = height;
}

void Renderer::EnsureRefrWarpMask(int width, int height) {
    if (fbo_refr_warp_mask_ != 0 && fbo_refr_warp_mask_w_ == width &&
        fbo_refr_warp_mask_h_ == height) {
        return;
    }
    CHECK_GT(width, 0);
    CHECK_GT(height, 0);
    DestroyRefrWarpMask();

    glGenTextures(1, &refr_warp_mask_tex_);
    glBindTexture(GL_TEXTURE_2D, refr_warp_mask_tex_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, width, height, 0,
                 GL_RED, GL_FLOAT, nullptr);
    // NEAREST：mask 是 0/1 的资格图，warp 趟用 texelFetch 逐纹素读（滤波参数不参与）；
    // 资格必须按纹素判定，插值出「半个资格」没有意义。
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    glGenFramebuffers(1, &fbo_refr_warp_mask_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_refr_warp_mask_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           refr_warp_mask_tex_, 0);
    const GLenum bufs[1] = {GL_COLOR_ATTACHMENT0};
    glDrawBuffers(1, bufs);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), GL_FRAMEBUFFER_COMPLETE)
        << "refraction warp mask FBO incomplete";
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    fbo_refr_warp_mask_w_ = width;
    fbo_refr_warp_mask_h_ = height;
}

void Renderer::DestroyRefrWarpMask() {
    if (fbo_refr_warp_mask_ != 0) {
        glDeleteFramebuffers(1, &fbo_refr_warp_mask_);
        fbo_refr_warp_mask_ = 0;
    }
    if (refr_warp_mask_tex_ != 0) {
        glDeleteTextures(1, &refr_warp_mask_tex_);
        refr_warp_mask_tex_ = 0;
    }
    fbo_refr_warp_mask_w_ = 0;
    fbo_refr_warp_mask_h_ = 0;
}

void Renderer::EnsureHdrBgCopy(int width, int height) {
    if (fbo_hdr_bgcopy_ != 0 && fbo_hdr_bgcopy_w_ == width &&
        fbo_hdr_bgcopy_h_ == height) {
        return;
    }
    CHECK_GT(width, 0);
    CHECK_GT(height, 0);
    DestroyHdrBgCopy();

    glGenTextures(1, &color_tex_hdr_bgcopy_);
    glBindTexture(GL_TEXTURE_2D, color_tex_hdr_bgcopy_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width, height, 0,
                 GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    // 附件1：MRT#2 ambient 项副本（lighting composite 读；只做 color blit 的调用方不碰它）。
    glGenTextures(1, &color_tex_hdr_ambient_bgcopy_);
    glBindTexture(GL_TEXTURE_2D, color_tex_hdr_ambient_bgcopy_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width, height, 0,
                 GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    // 附件2：MRT#3 sun 项副本。
    glGenTextures(1, &color_tex_hdr_sun_bgcopy_);
    glBindTexture(GL_TEXTURE_2D, color_tex_hdr_sun_bgcopy_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width, height, 0,
                 GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    // 附件3：MRT#4 CSM 遮蔽标量副本（背景模糊输入的源）。
    glGenTextures(1, &color_tex_hdr_shadow_bgcopy_);
    glBindTexture(GL_TEXTURE_2D, color_tex_hdr_shadow_bgcopy_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, width, height, 0,
                 GL_RED, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    glGenFramebuffers(1, &fbo_hdr_bgcopy_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_hdr_bgcopy_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           color_tex_hdr_bgcopy_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D,
                           color_tex_hdr_ambient_bgcopy_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D,
                           color_tex_hdr_sun_bgcopy_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT3, GL_TEXTURE_2D,
                           color_tex_hdr_shadow_bgcopy_, 0);
    const GLenum bufs[4] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1,
                            GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3};
    glDrawBuffers(4, bufs);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), GL_FRAMEBUFFER_COMPLETE)
        << "HDR bgcopy FBO incomplete";
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    fbo_hdr_bgcopy_w_ = width;
    fbo_hdr_bgcopy_h_ = height;
}

void Renderer::DestroyHdrBgCopy() {
    if (fbo_hdr_bgcopy_ != 0) {
        glDeleteFramebuffers(1, &fbo_hdr_bgcopy_);
        fbo_hdr_bgcopy_ = 0;
    }
    if (color_tex_hdr_bgcopy_ != 0) {
        glDeleteTextures(1, &color_tex_hdr_bgcopy_);
        color_tex_hdr_bgcopy_ = 0;
    }
    if (color_tex_hdr_ambient_bgcopy_ != 0) {
        glDeleteTextures(1, &color_tex_hdr_ambient_bgcopy_);
        color_tex_hdr_ambient_bgcopy_ = 0;
    }
    if (color_tex_hdr_sun_bgcopy_ != 0) {
        glDeleteTextures(1, &color_tex_hdr_sun_bgcopy_);
        color_tex_hdr_sun_bgcopy_ = 0;
    }
    if (color_tex_hdr_shadow_bgcopy_ != 0) {
        glDeleteTextures(1, &color_tex_hdr_shadow_bgcopy_);
        color_tex_hdr_shadow_bgcopy_ = 0;
    }
    fbo_hdr_bgcopy_w_ = 0;
    fbo_hdr_bgcopy_h_ = 0;
}

void Renderer::EnsureRefrWarp(int width, int height) {
    if (fbo_refr_warp_ != 0 && fbo_refr_warp_w_ == width && fbo_refr_warp_h_ == height) {
        return;
    }
    CHECK_GT(width, 0);
    CHECK_GT(height, 0);
    DestroyRefrWarp();

    // 折射后的场景深度（与颜色同一 uv 采样）。合成器的 T/S 闭合积分要用它。
    glGenTextures(1, &refr_depth_tex_);
    glBindTexture(GL_TEXTURE_2D, refr_depth_tex_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, width, height, 0,
                 GL_RED, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    // 输出颜色就地写回原 HDR 颜色纹理（背景已经被拷到 bgcopy）。
    glGenFramebuffers(1, &fbo_refr_warp_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_refr_warp_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           color_tex_hdr_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D,
                           refr_depth_tex_, 0);
    const GLenum bufs[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glDrawBuffers(2, bufs);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), GL_FRAMEBUFFER_COMPLETE)
        << "refraction warp FBO incomplete";
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    fbo_refr_warp_w_ = width;
    fbo_refr_warp_h_ = height;
}

void Renderer::DestroyRefrWarp() {
    if (fbo_refr_warp_ != 0) {
        glDeleteFramebuffers(1, &fbo_refr_warp_);
        fbo_refr_warp_ = 0;
    }
    if (refr_depth_tex_ != 0) {
        glDeleteTextures(1, &refr_depth_tex_);
        refr_depth_tex_ = 0;
    }
    fbo_refr_warp_w_ = 0;
    fbo_refr_warp_h_ = 0;
}

// ---- Shader program 访问器 ----
// 通过 ShaderManager 按名字获取。GetOrCreate 幂等：首次调用编译+缓存，
// 后续直接返回缓存的 program，因此可在 Init 和每次 draw 时安全调用。

unsigned int Renderer::SolidProg() {
    return shader_mgr_.GetOrCreate("solid", {kVs, kFs});
}

unsigned int Renderer::TextProg() {
    return shader_mgr_.GetOrCreate("text",
        {FontRenderer::kTextVs, FontRenderer::kTextFs});
}

unsigned int Renderer::ImageProg() {
    return shader_mgr_.GetOrCreate("image", {kTexVs, kImageFs});
}

unsigned int Renderer::PlateProg() {
    return shader_mgr_.GetOrCreate("plate2d",
        {Plate2DRenderer::kVs, Plate2DRenderer::kFs});
}

unsigned int Renderer::Solid3DProg() {
    return shader_mgr_.GetOrCreate("solid3d", {Primitives3DRenderer::kVs3d, Primitives3DRenderer::kFs3d});
}

// 3D 文本 program：世界空间 quad 顶点(kTexVs3d) + 无光照纯色片元(kText3dFs)。
// 片元与 2D 文本同构（字形 alpha × 颜色），故单独命名以便按 3D 语义管理。
unsigned int Renderer::Text3DProg() {
    return shader_mgr_.GetOrCreate("text3d",
        {Primitives3DRenderer::kTexVs3d, Primitives3DRenderer::kText3dFs});
}

// DrawObject3D PBR shader — 无 UV 版本（mesh 不含 kUV 时使用）。
// vertex shader 只声明 location 0/1（aPos/aNormal），避免 VAO 中未绑定的
// location 2/5 导致部分 GL 实现异常。所有材质通道走 uHas*Tex=0 常值 fallback。
unsigned int Renderer::DrawObject3DProg() {
    return shader_mgr_.GetOrCreate("draw_object3d_pbr",
        {Object3DRenderer::kMeshVs3dPBR, Object3DRenderer::kMeshFs3dPBR.c_str()});
}

// DrawObject3D PBR shader — 完整版（mesh 含 kUV+kTangent 时使用）。
// vertex shader 声明 location 0/1/2/5（aPos/aNormal/aTexCoord/aTangent），
// 支持纹理采样（baseColor/metallic/roughness/emissive/AO）和 TBN 法线映射。
unsigned int Renderer::DrawObject3DProgFull() {
    return shader_mgr_.GetOrCreate("draw_object3d_pbr_full",
        {Object3DRenderer::kMeshVs3dPBRFull, Object3DRenderer::kMeshFs3dPBR.c_str()});
}

// alpha-test（cutout）变体：与上面两同源，仅多一个 JPOV_ALPHA_CUTOUT 宏（FS 里含 discard）。
// 单独成 program（而非在同一 shader 里加 uniform 分支），以免不透明 program 出现 discard
// 而被编译器保守地降级 early-Z。
unsigned int Renderer::DrawObject3DProgCutout() {
    return shader_mgr_.GetOrCreate(
        "draw_object3d_pbr_cutout",
        {Object3DRenderer::kMeshVs3dPBR, Object3DRenderer::kMeshFs3dPBR.c_str(),
         {"JPOV_ALPHA_CUTOUT"}});
}

unsigned int Renderer::DrawObject3DProgFullCutout() {
    return shader_mgr_.GetOrCreate(
        "draw_object3d_pbr_full_cutout",
        {Object3DRenderer::kMeshVs3dPBRFull, Object3DRenderer::kMeshFs3dPBR.c_str(),
         {"JPOV_ALPHA_CUTOUT"}});
}

// 静态批量实例 program（摆放走 per-instance attribute，见 InstancedObjectRenderer::kMeshVs3dPBR*Instanced）。
unsigned int Renderer::DrawInstancedObjectProg() {
    return shader_mgr_.GetOrCreate("draw_instanced_object_pbr",
        {InstancedObjectRenderer::kMeshVs3dPBRInstanced.c_str(), InstancedObjectRenderer::kMeshFs3dPBR.c_str()});
}

unsigned int Renderer::DrawInstancedObjectProgFull() {
    return shader_mgr_.GetOrCreate("draw_instanced_object_pbr_full",
        {InstancedObjectRenderer::kMeshVs3dPBRFullInstanced.c_str(), InstancedObjectRenderer::kMeshFs3dPBR.c_str()});
}

// alpha-test（cutout）实例变体：同源，仅多一个 JPOV_ALPHA_CUTOUT 宏（含 discard）。
unsigned int Renderer::DrawInstancedObjectProgCutout() {
    return shader_mgr_.GetOrCreate("draw_instanced_object_pbr_cutout",
        {InstancedObjectRenderer::kMeshVs3dPBRInstanced.c_str(), InstancedObjectRenderer::kMeshFs3dPBR.c_str(),
         {"JPOV_ALPHA_CUTOUT"}});
}

unsigned int Renderer::DrawInstancedObjectProgFullCutout() {
    return shader_mgr_.GetOrCreate("draw_instanced_object_pbr_full_cutout",
        {InstancedObjectRenderer::kMeshVs3dPBRFullInstanced.c_str(), InstancedObjectRenderer::kMeshFs3dPBR.c_str(),
         {"JPOV_ALPHA_CUTOUT"}});
}

// 蒙皮渲染 program：蒙皮 VS(kSkinnedVs) + 复用 object3d PBR 片元(kMeshFs3dPBR，同光照)。
unsigned int Renderer::SkinnedMeshProg() {
    return shader_mgr_.GetOrCreate("skinned_mesh",
        {kSkinnedVs, SkeletonRenderer::kMeshFs3dPBR.c_str()});
}

// alpha-test（cutout）蒙皮变体：与 SkinnedMeshProg 同源，仅多一个 JPOV_ALPHA_CUTOUT 宏
//（FS 里含 discard）。与 object3d 同理单独成 program，避免不透明 program 含 discard 而降级 early-Z。
unsigned int Renderer::SkinnedMeshProgCutout() {
    return shader_mgr_.GetOrCreate("skinned_mesh_cutout",
        {kSkinnedVs, SkeletonRenderer::kMeshFs3dPBR.c_str(), {"JPOV_ALPHA_CUTOUT"}});
}

// 蒙皮阴影 program：蒙皮阴影 VS(kSkinnedShadowVs) + 复用对象3D片元(kShadowFs，只写线性深度)。
unsigned int Renderer::SkinnedShadowProg() {
    return shader_mgr_.GetOrCreate("skinned_shadow",
        {kSkinnedShadowVs, SkeletonRenderer::kShadowFs});
}

// alpha-test（cutout）蒙皮阴影变体：与 SkinnedShadowProg 同源，仅多一个 JPOV_ALPHA_CUTOUT
// 宏（FS 里含 discard）。与主 pass 同理单独成 program，避免不透明 program 含 discard 而降级 early-Z。
unsigned int Renderer::SkinnedShadowProgCutout() {
    return shader_mgr_.GetOrCreate("skinned_shadow_cutout",
        {kSkinnedShadowVs, SkeletonRenderer::kShadowFs, {"JPOV_ALPHA_CUTOUT"}});
}

// 注册一种骨架（SkeletonType + 一整包 pose）→ skeleton_id（非 0，= vector 下标 + 1）。
// SkeletonManager 构造即把 pose 烘焙成 pose atlas 上传 GL（需 GL context，Init 后）。
// id 从 1 起：DrawMeshWithSkeleton 要求 skeleton_id > 0（0 = 无效，见 render_command.cc）。
// 槽位复用：优先复用 ReleaseSkeleton 释放出的空槽（否则每注册一次就只增不减、泄漏 GL 资源）。
uint32_t Renderer::RegisterSkeleton(
    const SkeletonType& type, std::vector<SkeletonPose> poses,
    std::array<std::vector<int>, kNumThicknessGroup> thickness_scaling_config,
    std::array<std::string, kNumPartialRotation> partial_rotation_config) {
    auto mgr = std::make_unique<SkeletonManager>(type, std::move(poses),
                                                 std::move(thickness_scaling_config),
                                                 std::move(partial_rotation_config));
    for (size_t i = 0; i < skeleton_managers_.size(); ++i) {
        if (skeleton_managers_[i] == nullptr) {
            skeleton_managers_[i] = std::move(mgr);
            return static_cast<uint32_t>(i) + 1;
        }
    }
    const uint32_t id = static_cast<uint32_t>(skeleton_managers_.size()) + 1;
    skeleton_managers_.push_back(std::move(mgr));
    return id;
}

// 释放一种骨架（析构 SkeletonManager → 回收 pose atlas / 逆绑定等 GL 资源），槽位置空
// 以便后续 RegisterSkeleton 复用。未注册 / id 非法 → 静默忽略（与 ReleaseMesh 同风格）。
void Renderer::ReleaseSkeleton(uint32_t skeleton_id) {
    if (skeleton_id == 0 || skeleton_id > skeleton_managers_.size()) {
        return;
    }
    skeleton_managers_[skeleton_id - 1].reset();
}

SkeletonManager* Renderer::GetSkeleton(uint32_t skeleton_id) {
    if (skeleton_id == 0 || skeleton_id > skeleton_managers_.size()) return nullptr;
    return skeleton_managers_[skeleton_id - 1].get();
}

void Renderer::DrawSkinnedMeshCommand(const SkinnedMeshCommand& cmd,
                                      const RenderCommandList& cmds,
                                      int fbo_w, int fbo_h) {
    // 委托给 SkeletonRenderer::DrawSkinnedMesh（蒙皮着色路径独立于 Object3DRenderer：
    // 光照/tile/材质纹理绑定/Object3d 校验一致，避免 renderer 手写一套导致渲染不对）。
    SkeletonManager* skel = GetSkeleton(cmd.skeleton_id);
    CHECK(skel != nullptr) << "DrawSkinnedMeshCommand: skeleton_id "
                           << cmd.skeleton_id << " 未注册（需先 RegisterSkeleton）";
    SkeletonRenderer::DrawSkinnedMesh(
        cmd, cmds, mesh_mgr_, texture_mgr_, shader_mgr_, mvp_,
        SkinnedMeshProg(), SkinnedMeshProgCutout(),
        skel->gpu_handles(), skel->pose_count(),
        instance_model_buf_, instance_pose_ids_buf_, instance_misc_buf_,
        instance_partial_buf_, instance_partial_lag_buf_, instance_pos_lag_buf_);
}

// 太阳阴影 pass 专用 shader（深度专用，见 kShadowVs/kShadowFs）。
unsigned int Renderer::ShadowProg() {
    return shader_mgr_.GetOrCreate("shadow",
        {Object3DRenderer::kShadowVs, Object3DRenderer::kShadowFs});
}

// alpha-test（cutout）阴影变体：与 ShadowProg 同源，仅多一个 JPOV_ALPHA_CUTOUT 宏
//（FS 里含 discard）。与主 pass 同理单独成 program，避免不透明 program 含 discard 而降级 early-Z。
unsigned int Renderer::ShadowProgCutout() {
    return shader_mgr_.GetOrCreate("shadow_cutout",
        {Object3DRenderer::kShadowVs, Object3DRenderer::kShadowFs,
         {"JPOV_ALPHA_CUTOUT"}});
}

// 实例版阴影 program：InstancedObjectRenderer::kShadowVsInstanced + 同模块 kShadowFs（深度专用）。
unsigned int Renderer::InstancedShadowProg() {
    return shader_mgr_.GetOrCreate("instanced_shadow",
        {InstancedObjectRenderer::kShadowVsInstanced.c_str(), InstancedObjectRenderer::kShadowFs});
}

// alpha-test（cutout）实例阴影变体：同源，仅多一个 JPOV_ALPHA_CUTOUT 宏（含 discard）。
unsigned int Renderer::InstancedShadowProgCutout() {
    return shader_mgr_.GetOrCreate("instanced_shadow_cutout",
        {InstancedObjectRenderer::kShadowVsInstanced.c_str(), InstancedObjectRenderer::kShadowFs,
         {"JPOV_ALPHA_CUTOUT"}});
}

// 拾取 program：各 renderer 主 VS（+ JPOV_PICK → 输出 render_internal_id）与共享 kPickIdFs。
//   object3d：非 full VS（无 UV）配不透明、full VS（含 UV）配 cutout（cutout 需采 baseColor.a）。
unsigned int Renderer::PickObject3DProg() {
    return shader_mgr_.GetOrCreate("pick_object3d",
        {Object3DRenderer::kMeshVs3dPBR, kPickIdFs, {"JPOV_PICK"}});
}
unsigned int Renderer::PickObject3DCutoutProg() {
    return shader_mgr_.GetOrCreate("pick_object3d_cutout",
        {Object3DRenderer::kMeshVs3dPBRFull, kPickIdFs, {"JPOV_PICK", "JPOV_ALPHA_CUTOUT"}});
}
unsigned int Renderer::PickInstancedProg() {
    return shader_mgr_.GetOrCreate("pick_instanced",
        {InstancedObjectRenderer::kMeshVs3dPBRInstanced.c_str(), kPickIdFs, {"JPOV_PICK"}});
}
unsigned int Renderer::PickInstancedCutoutProg() {
    return shader_mgr_.GetOrCreate("pick_instanced_cutout",
        {InstancedObjectRenderer::kMeshVs3dPBRFullInstanced.c_str(), kPickIdFs,
         {"JPOV_PICK", "JPOV_ALPHA_CUTOUT"}});
}
unsigned int Renderer::PickSkinnedProg() {
    return shader_mgr_.GetOrCreate("pick_skinned",
        {kSkinnedVs, kPickIdFs, {"JPOV_PICK"}});
}
unsigned int Renderer::PickSkinnedCutoutProg() {
    return shader_mgr_.GetOrCreate("pick_skinned_cutout",
        {kSkinnedVs, kPickIdFs, {"JPOV_PICK", "JPOV_ALPHA_CUTOUT"}});
}

// 高亮掩膜 program：各 renderer 主 VS（不带 JPOV_PICK）+ 共享 kHighlightFs（写常量 1）。
//   三大 renderer 各一对（opaque / cutout）；cutout 追加 JPOV_ALPHA_CUTOUT（镂空 discard）。
unsigned int Renderer::HighlightObject3DProg() {
    return shader_mgr_.GetOrCreate("highlight_object3d",
        {Object3DRenderer::kMeshVs3dPBR, kHighlightFs});
}
unsigned int Renderer::HighlightObject3DCutoutProg() {
    return shader_mgr_.GetOrCreate("highlight_object3d_cutout",
        {Object3DRenderer::kMeshVs3dPBRFull, kHighlightFs, {"JPOV_ALPHA_CUTOUT"}});
}
unsigned int Renderer::HighlightInstancedProg() {
    return shader_mgr_.GetOrCreate("highlight_instanced",
        {InstancedObjectRenderer::kMeshVs3dPBRInstanced.c_str(), kHighlightFs});
}
unsigned int Renderer::HighlightInstancedCutoutProg() {
    return shader_mgr_.GetOrCreate("highlight_instanced_cutout",
        {InstancedObjectRenderer::kMeshVs3dPBRFullInstanced.c_str(), kHighlightFs,
         {"JPOV_ALPHA_CUTOUT"}});
}
unsigned int Renderer::HighlightSkinnedProg() {
    return shader_mgr_.GetOrCreate("highlight_skinned", {kSkinnedVs, kHighlightFs});
}
unsigned int Renderer::HighlightSkinnedCutoutProg() {
    return shader_mgr_.GetOrCreate("highlight_skinned_cutout",
        {kSkinnedVs, kHighlightFs, {"JPOV_ALPHA_CUTOUT"}});
}
// 高亮膨胀+合成 program。
unsigned int Renderer::HighlightDilateHProg() {
    return shader_mgr_.GetOrCreate("highlight_dilate_h",
        {kHighlightCompositeVs, kHighlightDilateHFs});
}
unsigned int Renderer::HighlightCompositeProg() {
    return shader_mgr_.GetOrCreate("highlight_composite",
        {kHighlightCompositeVs, kHighlightCompositeFs});
}

// 统一后处理 tone map shader（ACES filmic，见 kTonemapVs/kTonemapFs）。
unsigned int Renderer::TonemapProg() {
    return shader_mgr_.GetOrCreate("tonemap", {kTonemapVs, kTonemapFs});
}

// Bloom（辉光）四阶段 shader（见 kBloom*Fs）。全部确定性后处理。
unsigned int Renderer::BloomPrefilterProg() {
    return shader_mgr_.GetOrCreate("bloom_prefilter",
        {kBloomVs, kBloomPrefilterFs});
}
unsigned int Renderer::BloomDownsampleProg() {
    return shader_mgr_.GetOrCreate("bloom_downsample",
        {kBloomVs, kBloomDownsampleFs});
}
unsigned int Renderer::BloomUpsampleProg() {
    return shader_mgr_.GetOrCreate("bloom_upsample",
        {kBloomVs, kBloomUpsampleFs});
}
unsigned int Renderer::BloomCompositeProg() {
    return shader_mgr_.GetOrCreate("bloom_composite",
        {kBloomVs, kBloomCompositeFs});
}

// 实心光照三色 + CSM 遮蔽合成 program（见 kLightingCompositeFs）。
unsigned int Renderer::LightingCompositeProg() {
    return shader_mgr_.GetOrCreate("lighting_composite",
        {kTonemapVs, kLightingCompositeFs});
}

// 拾取（color-ID）pass shader（见 kPickVs/kPickFs）。
unsigned int Renderer::PickProg() {
    return shader_mgr_.GetOrCreate("pick", {kPickVs, kPickFs});
}

// 编译/注册全部 shader program。
// 通过 ShaderManager 统一管理（编译失败 → LOG(FATAL) crash）。
void Renderer::CompileShaders() {
    // 首次调用即触发编译+缓存；重复调用幂等。
    SolidProg();
    TextProg();
    ImageProg();
    PlateProg();
    Solid3DProg();
    Text3DProg();
    DrawObject3DProg();
    DrawObject3DProgFull();
    ShadowProg();
    TonemapProg();
    PickProg();
    BloomPrefilterProg();
    BloomDownsampleProg();
    BloomUpsampleProg();
    BloomCompositeProg();
    LightingCompositeProg();
}

void Renderer::CreateStreamVBO() {
    size_t buf = static_cast<size_t>(kMaxStreamVertices) * 2 * sizeof(float);
    glGenBuffers(1, &stream_vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, stream_vbo_);
    glBufferData(GL_ARRAY_BUFFER, buf, nullptr, GL_DYNAMIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    // 流式绘制 VAO：core profile 下顶点属性需绑定 VAO 才合法
    //（GL_POINTS 高亮回填等用）。
    glGenVertexArrays(1, &stream_vao_);
    glBindVertexArray(stream_vao_);
    glBindBuffer(GL_ARRAY_BUFFER, stream_vbo_);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float),
                          reinterpret_cast<void*>(0));
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    // Strip3D 专用 VBO：3000 顶点 × 3 floats × sizeof(float)
    size_t strip_buf = static_cast<size_t>(3000) * 3 * sizeof(float);  // Strip3D 上限
    glGenBuffers(1, &strip_vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, strip_vbo_);
    glBufferData(GL_ARRAY_BUFFER, strip_buf, nullptr, GL_DYNAMIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

void Renderer::Init(
    const std::vector<std::tuple<const char*, int, const char*>>& font_entries,
    const std::vector<std::tuple<const char*, int, const char*>>& default_fonts,
    const ShadowConfig& shadow_cfg) {
#ifdef _WIN32
    CHECK_EQ(gl_loader_init(), 0) << "Failed to load OpenGL 3.x functions";
#endif
    ValidateShadowConfig(shadow_cfg);
    shadow_cfg_ = shadow_cfg;
    // 立方体环境探针（sky_env_tex_）的采样必须启用**跨面无缝过滤**。
    // 不开的话，cube map 面与面之间的双线性/mip 过滤只看本面，不跨到相邻面 ⇒
    // 反射方向 R 恰好落在面边界上时出现一条硬接缝（2026-12-18 实测：地面
    // roughness 0.9 的 env specular 在 R = (x,y,z) 满足 |y|≈|z| 的像素上出现
    // 1px 3~4 灰阶的斜线；与 CSM 无关，曾被 known_issue §1.6 误记为 CSM acne）。
    glEnable(GL_TEXTURE_CUBE_MAP_SEAMLESS);
    // 输出 dither 蓝噪声纹理（128×128 R8；固定数据，不随帧更新）。
    if (blue_noise_tex_ == 0) {
        glGenTextures(1, &blue_noise_tex_);
        glBindTexture(GL_TEXTURE_2D, blue_noise_tex_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, kBlueNoiseSize, kBlueNoiseSize, 0,
                     GL_RED, GL_UNSIGNED_BYTE, &kBlueNoise128[0][0]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    CompileShaders();
    fog_renderer_.Init(&shader_mgr_);
    fog_composite_.Init(&shader_mgr_, water::kWaterMediumGlsl);
    water_refraction_warp_mask_.Init(&shader_mgr_);
    water_refraction_warp_.Init(&shader_mgr_);
    water_skin_renderer_.Init(&shader_mgr_);
    water_skin_v2_renderer_.Init(&shader_mgr_);
    particle_renderer_.Init(&shader_mgr_);
    strip_renderer_.Init(&shader_mgr_);
    smaa_renderer_.Init(&shader_mgr_);
    outlier_lut_renderer_.Init(&shader_mgr_);
    ao_renderer_.Init(&shader_mgr_);
    shadow_blur_renderer_.Init(&shader_mgr_);
    ssr_opaque_reflection_.Init(&shader_mgr_);
    water_ssr_chain_.Init(&shader_mgr_);
    water_ssr_v3_.Init(&shader_mgr_);
    CreateStreamVBO();
    font_renderer_.Init(font_entries, default_fonts);
    debug_overlay_renderer_.Init();
    // per-pass 耗时统计的 GPU query 池（每 pass 3 槽，读回落后写 2 帧）
    for (GpuTimerPool& pool : gpu_timer_) {
        glGenQueries(3, pool.query);
    }
}

void Renderer::DrawDebugOverlay(std::string_view text, int glyph_scale) {
    CHECK_GT(fbo_w_, 0) << "DrawDebugOverlay: 主 FBO 未建立（Render() 未调用？）";
    debug_overlay_renderer_.Draw(text, stream_vbo_, TextProg(), fbo_w_, fbo_h_,
                                 glyph_scale);
}

// ---- per-pass 耗时统计（见 interface/frame_timing.h + docs/jpov_pass_timing_design.md）----
namespace {
// EMA 平滑系数：α=0.1 → 约 10 帧收敛，既稳定又跟得上变化。
constexpr double kTimingEmaAlpha = 0.1;
}  // namespace

void Renderer::TimePassBegin(PassId id) {
    const int idx = static_cast<int>(id);
    GpuTimerPool& pool = gpu_timer_[idx];
    const int slot = timing_frame_ % 3;
    glBeginQuery(GL_TIME_ELAPSED, pool.query[slot]);
    pool.issued[slot] = true;
    frame_timing_.pass[idx].active = true;
    pass_cpu_start_ = std::chrono::steady_clock::now();
}

void Renderer::TimePassEnd(PassId id) {
    glEndQuery(GL_TIME_ELAPSED);
    const int idx = static_cast<int>(id);
    const double cpu_ms = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - pass_cpu_start_)
                              .count();
    PassTiming& p = frame_timing_.pass[idx];
    if (p.cpu_ms == 0.0) {
        p.cpu_ms = cpu_ms;  // 首个样本直接取，避免 EMA 从 0 爬升前几帧偏低
    } else {
        p.cpu_ms += kTimingEmaAlpha * (cpu_ms - p.cpu_ms);
    }
}

void Renderer::TimingReadback() {
    // 读回 2 帧前的 query 结果（slot = (F-2) mod 3 = (F+1) mod 3）。
    // 未读到（GPU 还没执行到）就跳过，下帧再试 —— 不阻塞、不强制同步。
    const int read_slot = (timing_frame_ + 1) % 3;
    for (int i = 0; i < kNumPasses; ++i) {
        GpuTimerPool& pool = gpu_timer_[i];
        if (!pool.issued[read_slot]) {
            continue;
        }
        unsigned int available = 0;
        glGetQueryObjectuiv(pool.query[read_slot], GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available) {
            continue;
        }
        unsigned int ns = 0;
        glGetQueryObjectuiv(pool.query[read_slot], GL_QUERY_RESULT, &ns);
        pool.issued[read_slot] = false;
        const double gpu_ms = static_cast<double>(ns) / 1e6;
        PassTiming& p = frame_timing_.pass[i];
        if (!p.has_gpu) {
            p.gpu_ms = gpu_ms;
            p.has_gpu = true;
        } else {
            p.gpu_ms += kTimingEmaAlpha * (gpu_ms - p.gpu_ms);
        }
    }
}


void Renderer::BeginFrame(int render_w, int render_h) {
    EnsureFBO(render_w, render_h);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, render_w, render_h);
    glClearColor(0.1f, 0.1f, 0.1f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
}

namespace {

// RAII 守卫：TimePassBegin/End 配对，保证每 pass 的 CPU 计时 + GPU query 一定成对收尾。
// 放在 Render() 每个 pass 块的块首（`ScopedPass t(this, PassId::kXxx);`），退出作用域自动 End。
class ScopedPass {
public:
    ScopedPass(Renderer* r, PassId id) : r_(r), id_(id) { r_->TimePassBegin(id_); }
    ~ScopedPass() { r_->TimePassEnd(id_); }
    ScopedPass(const ScopedPass&) = delete;
    ScopedPass& operator=(const ScopedPass&) = delete;

private:
    Renderer* r_;
    PassId id_;
};

// 四档条带批（4/8/16/32）共用同一套批级字段（StripBatchStyle），但类型不同 ⇒ 没法塞进
// 同一个容器。这里把「本帧有没有需要加法集 / 需要 CSM 的批」的四次扫描收成两个函数，
// 渲染主流程里就只剩一行判断（否则主流程里会出现 8 段几乎逐字相同的循环）。
bool StripBatchesNeedAdditive(const RenderCommandList& cmds) {
    for (const TranslucentStrip4Batch& b : cmds.translucent_strip4s) {
        if (b.blend == StripBlend::kEmissive) {
            return true;
        }
    }
    for (const TranslucentStrip8Batch& b : cmds.translucent_strip8s) {
        if (b.blend == StripBlend::kEmissive) {
            return true;
        }
    }
    for (const TranslucentStrip16Batch& b : cmds.translucent_strips) {
        if (b.blend == StripBlend::kEmissive) {
            return true;
        }
    }
    for (const TranslucentStrip32Batch& b : cmds.translucent_strip32s) {
        if (b.blend == StripBlend::kEmissive) {
            return true;
        }
    }
    return false;
}

// 天光消费（= 要采 CSM）同理：四档任一有 sky_light 就得准备阴影资源。
bool StripBatchesNeedCsm(const RenderCommandList& cmds) {
    for (const TranslucentStrip4Batch& b : cmds.translucent_strip4s) {
        if (b.sky_light.has_value()) {
            return true;
        }
    }
    for (const TranslucentStrip8Batch& b : cmds.translucent_strip8s) {
        if (b.sky_light.has_value()) {
            return true;
        }
    }
    for (const TranslucentStrip16Batch& b : cmds.translucent_strips) {
        if (b.sky_light.has_value()) {
            return true;
        }
    }
    for (const TranslucentStrip32Batch& b : cmds.translucent_strip32s) {
        if (b.sky_light.has_value()) {
            return true;
        }
    }
    return false;
}

}  // namespace

void Renderer::Render(const RenderCommandList& cmds,
                       const WindowInfo& winfo) {
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    // ---- per-pass 耗时统计：读回 2 帧前的 GPU 结果 + 重置本帧 active 标志 ----
    frame_timing_.ClearFlags();
    TimingReadback();

    // ---- 补全 viewport 和 3D FBO 尺寸 ----
    // 如果 viewport 全 0，用窗口尺寸补全为全屏
    Camera cam = cmds.camera;
    // 相机前置条件（interface/camera.h）：near > 0 且 far > near。
    // reversed-Z 的深度线性化公式（z = n·f/(d·(f−n)+n)）分母恒 ≥ n，前提就是 near > 0；
    // 各 shader 已不再放 NaN 守卫，这里用 CHECK 把契约钉住（不静默出 NaN 污染整帧）。
    CHECK_GT(cam.near, 0.0f) << "Camera::near 必须 > 0（reversed-Z 深度口径依赖）";
    CHECK_GT(cam.far, cam.near) << "Camera::far 必须 > near";
    if (cam.viewport_width == 0.0f && cam.viewport_height == 0.0f) {
        cam.viewport_x = 0.0f;
        cam.viewport_y = 0.0f;
        cam.viewport_width = winfo.width;
        cam.viewport_height = winfo.height;
    }
    // 如果 3D FBO 尺寸未设置，用主 FBO 尺寸
    int fbo_3d_w = static_cast<int>(cam.fbo_3d_width_);
    int fbo_3d_h = static_cast<int>(cam.fbo_3d_height_);
    if (fbo_3d_w <= 0 || fbo_3d_h <= 0) {
        fbo_3d_w = fbo_w_;
        fbo_3d_h = fbo_h_;
    }

    // ---- 检查是否有 3D 指令 ----
    // 注：**天空命令也算 3D 内容**（天空是 3D FBO 的背景层）——否则“只画天空、
    // 一个物体都没有”的场景（如天光查看器的纯天空截图）会整块跳过 3D 渲染，
    // 只剩下清屏色，天空永远画不出来。
    // 水体也必须在里面：水皮是 3D 空间里的一层（要 MRT#1 场景深度 + HDR），
    // 漏掉会让「只配了 water、没有 sky/物体/粒子」的帧整块跳过 3D ⇒ 水**静默不画**。
    bool has_3d = cmds.sky.has_value() || cmds.water.has_value() ||
                  !cmds.particles.empty();
    for (const auto& [type, idx] : cmds.order) {
        (void)idx;
        if (type == DrawCommandType::kTriangle3D ||
            type == DrawCommandType::kStrip3D ||
            type == DrawCommandType::kLine3D ||
            type == DrawCommandType::kText3D ||
            type == DrawCommandType::kObject3D ||
            type == DrawCommandType::kInstancedObject ||
            type == DrawCommandType::kSkinnedMesh) {
            has_3d = true;
            break;
        }
    }

    // env_specular 的反射源是天空：没有 sky 就没镜面可反射。宁可 crash 也不静默
    // 退化成“金属块是黑的”——后者要查代码才能回答。
    //
    // 放在 has_3d 之前：本检查是**接口契约**，与“本帧恰好有没有 3D 物体”无关；
    // 放在里面会让“设了 env 却没设 sky 且没有 3D 命令”的帧静默通过。
    CHECK(!cmds.env_specular.has_value() || cmds.sky.has_value())
        << "env_specular 需要 cmds.sky（环境镜面的光源就是天光）";

    if (has_3d) {
        // ---- 保存并设置 3D 所需 GL 状态 ----
        // 用 glPushAttrib 批保存所有受影响的 GL 状态位。
        // GL_ENABLE_BIT:   GL_DEPTH_TEST, GL_CULL_FACE
        // GL_VIEWPORT_BIT:  glViewport
        // GL_SCISSOR_BIT:   视口相关
        // GL_CURRENT_BIT:   glMatrixMode 等（其实 3D 改的是 shader uniform，
        //                   不再改矩阵栈了，但保留 push/pop 习惯）
        glPushAttrib(GL_ENABLE_BIT | GL_VIEWPORT_BIT);

        // ---- 太阳平行光与环境光：直接取用户手配值，不从 SkyCommand 推导 -------
        // （2026-08-19 回归最小可行：SkyCommand 只定义“天色”，不再 Derive 方向光/
        // 环境光。eff_sun=用户配的 cmds.sun（可为空）；eff_ambient=用户配的
        // cmds.ambient，未配则用默认值）
        const std::optional<DirectionalLight> eff_sun = cmds.sun;
        std::optional<AmbientLight> eff_ambient = cmds.ambient;
        // 天体必须有非零角半径：0 意味着「没有带宽」⇒ 镜面上 D 恒为 0（高光静默消失）
        // 或极端值。按 docs/jpov_specular_bandwidth.md 的口径，这是配置错误，不静默容忍。
        if (eff_sun.has_value()) {
            CHECK_GT(eff_sun->angular_radius, 0.0f)
                << "DirectionalLight::angular_radius 必须 > 0（太阳 ≈0.00465 / 月亮 ≈0.00452）";
        }

        // ---- 第 0 步：太阳阴影 pass（有 sun 时）----
        // 先渲染场景深度到阴影纹理，主 pass 的 PBR shader 才能采样做影子。
        // DrawShadowPass 内部会绑定 shadow FBO 并改变 GL 状态，放在 Ensure3DFBO/
        // EnsureHDRFBO 之前：后续 Ensure+FBO + bind + clear 会恢复正常 3D 状态。
        if (eff_sun.has_value()) {
            EnsureShadowFBO(shadow_cfg_);
            ScopedPass shadow_timer(this, PassId::kShadow);
            DrawShadowPass(cmds, *eff_sun);
        }

        // ---- 第一步：选渲染目标 FBO 并绘制所有 3D 指令 ----
        // tone_mapping=false：走原 RGBA8 3D FBO（旧行为，字节兼容，零回归）。
        // tone_mapping=true ：走 HDR FBO（RGBA16F 浮点），存下 >1 的 HDR 亮度，
        //                     后续由统一 tone map pass 压缩到 LDR。
        const bool use_hdr = cmds.tone_mapping;
        // SMAA 在 tone map 之后、输出分辨率下工作（见 SmaaConfig），只有 HDR 路径有 tone map。
        const bool use_smaa = cmds.smaa.has_value() && cmds.smaa->enabled;
        CHECK(!use_smaa || use_hdr)
            << "smaa 需要 tone_mapping=true（SMAA 在 tone map 之后的输出分辨率下工作）；"
               "否则会静默失效";
        // 离群点修复：同样工作在 tone map 之后的 LDR 上（判据是感知亮度），
        // 且在 SMAA **之前**（先修坏点再抗锯齿，见 OutlierLutConfig 头注释）。
        const bool use_outlier_lut = cmds.outlier_lut.has_value() && cmds.outlier_lut->enabled;
        CHECK(!use_outlier_lut || use_hdr)
            << "outlier_lut 需要 tone_mapping=true（它在 tone map 之后的 LDR 上做判据）；"
               "否则会静默失效";
        unsigned int fbo_3d_target = 0;
        if (use_hdr) {
            EnsureHDRFBO(fbo_3d_w, fbo_3d_h);
            fbo_3d_target = fbo_hdr_;
        } else {
            Ensure3DFBO(fbo_3d_w, fbo_3d_h);
            fbo_3d_target = fbo_3d_;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_3d_target);
        glViewport(0, 0, fbo_3d_w, fbo_3d_h);
        if (use_hdr) {
            // 帧尾的雾/合成 pass 会把 fbo_hdr_ 的 draw buffers 收窄（1 或 2）且跨帧保留；
            // 每帧开工前显式恢复完整 MRT，保证天空/实心 pass 的 5 个输出都写进去。
            const GLenum mrt_start[5] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1,
                                         GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3,
                                         GL_COLOR_ATTACHMENT4};
            glDrawBuffers(5, mrt_start);
        }

        glEnable(GL_DEPTH_TEST);
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_GREATER);   // reversed-Z：near=1、far=0，最近者写入
        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        glFrontFace(GL_CCW);

        // Clear 3D FBO（颜色 + 深度 + [MRT] 场景深度）
        // reversed-Z：深度清 0（= 最远/背景）。
        glClearDepth(0.0);
        if (use_hdr) {
            // MRT：分别清五个附件（glClear 用单一 glClearColor，无法给 R32F/R16F 附件单独设值）。
            //   附件0（other）/2（ambient）/3（sun）= 0；附件1（场景深度）= 0（最远/背景）；
            //   附件4（CSM 遮蔽标量）= 1（受照）。
            const GLfloat clear_color[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            glClearBufferfv(GL_COLOR, 0, clear_color);
            const GLfloat clear_scene_depth[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            glClearBufferfv(GL_COLOR, 1, clear_scene_depth);
            glClearBufferfv(GL_COLOR, 2, clear_color);
            glClearBufferfv(GL_COLOR, 3, clear_color);
            // 遮蔽标量清 1（受照）：背景/无物体区域参与模糊时不能带暗。
            const GLfloat clear_shadow[4] = {1.0f, 0.0f, 0.0f, 1.0f};
            glClearBufferfv(GL_COLOR, 4, clear_shadow);
            glClear(GL_DEPTH_BUFFER_BIT);
        } else {
            glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        }

        // 水体：`water` 命令存在 = 世界里有水这份配置；`skin` = 画界面层，`medium.enabled` = 算体积。
        // 两个开关互相独立（2026-11-19 Danis：要把水皮 / 介质 / 天球拆开看对齐）。
        const bool water_present = cmds.water.has_value();
        const bool water_skin_on = water_present && cmds.water->skin;
        const bool water_medium_on = water_present && cmds.water->medium.enabled;
        // 照明侧衰减（与「画不画水体体积」独立）：两个开关各自独立。
        const bool water_atten_ambient = water_present && cmds.water->attenuate_ambient;
        const bool water_atten_sun = water_present && cmds.water->attenuate_sun;
        const bool water_atten_on = water_atten_ambient || water_atten_sun;

        // 体积消费者（雾场 / 水体介质 / 水皮的深海积分）的**照明唯一出处**：
        //   直射 = cmds.sun，环境 = cmds.ambient —— 与 object3d 的 PBR 是同一份数据。
        //
        // 为什么**不从 SkyCommand 推导**（2026-11-17 Danis 定）：sky 只负责「画出来的天」，
        //   把天光换算成 ambient/sun 是**场景的职责**（demo 的 MakeSkyLighting 就是先算好
        //   再填 cmds.sun / cmds.ambient）。渲染侧再推一份，等于同一个物理量有两个来源。
        // 没配 = 没光 = 暗：不给默认亮度兜底（否则“忘了配光”会被静默当成合法场景）。
        // 三色 ambient 没有法线可依（体积不是面）⇒ 按球面权重塌成纯色，
        //   推导见 AmbientLight::IsotropicColor()（天 : 天际线 : 地 = 1 : 2 : 1）。
        Color ambient_color{0.0f, 0.0f, 0.0f, 1.0f};
        float ambient_intensity = 0.0f;
        if (cmds.ambient.has_value()) {
            ambient_color = cmds.ambient->IsotropicColor();
            ambient_intensity = cmds.ambient->intensity;
        }

        // 水体介质样本：视线侧（合成趟）、水皮的「深海积分反射」、镜面环境项共用这一份。
        // 不合法直接 crash（不静默退化）。
        water::WaterMediumSample water_medium;
        const water::WaterMediumSample* water_medium_ptr = nullptr;
        // 衰减也要 σ ⇒ 只开衰减、不开介质时同样要构建这份样本。
        if (water_medium_on || water_atten_on) {
            const WaterMedium& wm = cmds.water->medium;
            CHECK_GE(wm.sigma_a.x(), 0.0f) << "WaterMedium::sigma_a 必须 >= 0";
            CHECK_GE(wm.sigma_a.y(), 0.0f) << "WaterMedium::sigma_a 必须 >= 0";
            CHECK_GE(wm.sigma_a.z(), 0.0f) << "WaterMedium::sigma_a 必须 >= 0";
            CHECK_GE(wm.sigma_s.x(), 0.0f) << "WaterMedium::sigma_s 必须 >= 0";
            CHECK_GE(wm.sigma_s.y(), 0.0f) << "WaterMedium::sigma_s 必须 >= 0";
            CHECK_GE(wm.sigma_s.z(), 0.0f) << "WaterMedium::sigma_s 必须 >= 0";
            CHECK_GE(wm.phase_g, 0.0f) << "WaterMedium::phase_g 必须 >= 0";
            CHECK_LT(wm.phase_g, water::kMaxPhaseG)
                << "WaterMedium::phase_g 必须 < kMaxPhaseG(0.95)：g→1 会让相位函数变成 δ";
            // ior <= 1 在物理上不存在（水必须比空气密）；放行会让 sin²θw ≥ 1 ⇒
            // 没有折射解 ⇒ 增益 1/cosθw = inf 与 (1−R)=0 相乘得 NaN（known_issue §10 已记）。
            CHECK_GE(cmds.water->ior, 1.0f)
                << "WaterCommand::ior 必须 >= 1（水不得比空气疏；纯水 1.333；1.0 = 无界面/调试用）";
            // σ 全 0 = 「忘了填参数」（enabled=false 才是「关」）：静默跑一趟恒等合成很误导。
            const bool sigma_nonzero =
                wm.sigma_a.x() > 0.0f || wm.sigma_a.y() > 0.0f || wm.sigma_a.z() > 0.0f ||
                wm.sigma_s.x() > 0.0f || wm.sigma_s.y() > 0.0f || wm.sigma_s.z() > 0.0f;
            if (!sigma_nonzero) {
                CHECK(!water_medium_on)
                    << "WaterMedium::enabled=true 但 sigma_a/sigma_s 全为 0：要关请用 enabled=false";
                CHECK(!water_atten_on)
                    << "WaterCommand::attenuate_ambient/sun=true 但 medium σ 全为 0："
                       "衰减没有参数（要关请把开关置 false）";
            }
            water_medium.level_y = cmds.water->level_y;
            water_medium.ior = cmds.water->ior;
            water_medium.sigma_a = wm.sigma_a;
            water_medium.sigma_s = wm.sigma_s;
            water_medium.phase_g = wm.phase_g;
            water_medium.ambient = {ambient_color.r * ambient_intensity,
                                    ambient_color.g * ambient_intensity,
                                    ambient_color.b * ambient_intensity};
            if (eff_sun.has_value()) {
                const Vec3f sd = eff_sun->direction;   // 传播方向
                const float sl = std::sqrt(sd.x() * sd.x() + sd.y() * sd.y() +
                                           sd.z() * sd.z());
                if (sl > 1e-8f) {
                    water_medium.has_sun = true;
                    water_medium.sun_toward = {-sd.x() / sl, -sd.y() / sl, -sd.z() / sl};
                    water_medium.sun_color = {eff_sun->color.r * eff_sun->intensity,
                                              eff_sun->color.g * eff_sun->intensity,
                                              eff_sun->color.b * eff_sun->intensity};
                }
            }
            // 介质消费者（合成趟 / 水皮）只认 enabled；衰减单独走下面的指针。
            water_medium_ptr = water_medium_on ? &water_medium : nullptr;
        }
        water::UnderwaterAttenuation water_atten;
        const water::UnderwaterAttenuation* water_atten_ptr = nullptr;
        if (water_atten_on) {
            CHECK(water_medium.has_sun || !water_atten_sun)
                << "attenuate_sun=true 但没有 cmds.sun：水下直射衰减没有太阳方向";
            water_atten = water::BuildUnderwaterAttenuation(
                water_medium, water_atten_ambient, water_atten_sun && water_medium.has_sun);
            water_atten_ptr = &water_atten;
        }

        // ---- 第 0.5 步：天光背景（有 sky 指令时）----
        // 先画程序化天光垫底（不写深度、不参与深度测试），3D 物体随后用深度覆盖。
        // 独立 shader program（sky），一帧一次 draw，与 object3d PBR 完全分开。
        // 纯 Preetham 程序化天空 + 日月圆盘，不依赖 HDRI/纹理。
        if (cmds.sky.has_value()) {
            ScopedPass sky_timer(this, PassId::kSky);
            // 天空垫底：关深度测试（背景永远最远），关面剔除（全屏三角形）
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_CULL_FACE);

            // 天球折射（契约 §3）：由 Renderer 自动填 —— 有水面且相机在水面以下。
            // 探针 cube 用**同一份**命令（它自己不弯，见契约 §3.3）。
            SkyCommand sky_cmd_for_draw = *cmds.sky;
            if (cmds.water.has_value() &&
                cmds.camera.position.y() < cmds.water->level_y) {
                CHECK_GE(cmds.water->ior, 1.0f)
                    << "WaterCommand::ior 必须 >= 1（水不得比空气疏；纯水 1.333；1.0 = 无界面/调试用）";
                sky_cmd_for_draw.water_refract_ior = cmds.water->ior;
                sky_cmd_for_draw.water_refract_level_y = cmds.water->level_y;
            } else {
                sky_cmd_for_draw.water_refract_ior = 0.0f;
            }
            // 「地平线以下是什么」由场景的水面决定（深海渐近色，单一出处）：
            //   · 背景填充：贴地平线的射线可能落在远平面之外（水面交点不可达）⇒ 必须有个色兜底；
            // 地平线以下的填充色**不改写**：用场景给的 ground_color（陆地色）。
            // 不用填色兜底 —— 填色会让陆地场景的色调被水污染（Danis 2026-11-17 定）。
            // 地平线那一行的覆盖由水皮自己的求交保证（2026-11-21 删掉了"多盖 1 px"的钳位：
            // 实测去掉后过渡连续、没有地缝，而那 1 px 本来就是把水画到了地平线以上）。

            // 水下时天球折射要消费水面波浪法线（Snell 窗边缘随波起伏）。
            // 相机在水上 / 没开波浪 ⇒ nullptr ⇒ 平面法线（逐字节零回归）。
            const WaterWaves* sky_waves =
                (cmds.water.has_value() && cmds.water->waves.enabled)
                    ? &cmds.water->waves
                    : nullptr;
            // 水面时钟与平底深度：**单一出处**是 WaterCommand（2026-11-20 从
            // WaterWaves 迁出）。天球折射与水皮必须用同一份，否则窗缘会错位。
            const float water_time_s = cmds.water.has_value()
                                           ? static_cast<float>(cmds.water->time_s)
                                           : 0.0f;
            const float water_depth_m = cmds.water.has_value() ? cmds.water->depth_m
                                                               : 300.0f;
            SkyRenderer::DrawSky(sky_cmd_for_draw, cmds.camera, fbo_3d_w, fbo_3d_h,
                                 shader_mgr_, SkyRenderer::SkyOutput::kFull, sky_waves,
                                 water_time_s, water_depth_m);

            // 环境镜面（IBL）的反射源：把天空渲成一张小 cubemap。
            // 本块内做是因为此处深度测试已关、且已处“画天空”的上下文；
            // 返回后已解绑 FBO（见 DrawSkyEnvCube 的后置条件），所以下面必须重绑主 3D 目标。
            //
            // sky_scale == 0 时不建：视觉上等价关闭，但“等价”不应该偷偷花代价——
            // 用户的 toggle 拨到 0 就应该真是零成本（不渲染探针、不上传、shader 里 return 0）。
            //
            // ⚠️ 区间校验要放在 `> 0` 门**之前**：放到门内的话 `CHECK_GE(...,0)` 恒真，
            //    形同虚设（负值被外层的 `>0` 默默滤掉，用户永远收不到报错）。
            if (cmds.env_specular.has_value()) {
                CHECK_GE(cmds.env_specular->sky_scale, 0.0f)
                    << "EnvSpecular::sky_scale 必须 >= 0";
                CHECK_LE(cmds.env_specular->sky_scale, 1.0f)
                    << "EnvSpecular::sky_scale 必须 <= 1";
                if (cmds.env_specular->sky_scale > 0.0f) {
                    EnsureSkyEnvCube(kSkyEnvCubeSize);
                    // 探针必须与主天空用**同一份**命令：下半球的水面语义在这里生效。
                    SkyRenderer::DrawSkyEnvCube(sky_cmd_for_draw, kSkyEnvCubeSize,
                                                sky_env_tex_, sky_env_fbo_, shader_mgr_);
                }
            }

            glBindFramebuffer(GL_FRAMEBUFFER, fbo_3d_target);
            glViewport(0, 0, fbo_3d_w, fbo_3d_h);

            // 恢复 3D 物体所需的深度状态
            glEnable(GL_DEPTH_TEST);
            glDepthMask(GL_TRUE);
            glDepthFunc(GL_GREATER);
            glEnable(GL_CULL_FACE);
            glCullFace(GL_BACK);
            glFrontFace(GL_CCW);
        }

        // 先用当前 Camera 计算 MVP（Proj * View，不含 Model）。
        // tile culling 投影光源需要它，必须先于 BuildTileLightIndices。
        Primitives3DRenderer::BuildMVP(cmds.camera, fbo_3d_w, fbo_3d_h, mvp_);

        // ---- 点光源数据纹理（每帧只更新一次，PBR 与体积雾共用）----
        // 见 src/lights_texture.h：每盏灯 9 个 float 曾经放在 `uniform Light uLights[255]`
        // 里，NVIDIA 的打包下独占 1020 个**常量寄存器**，而片元级上限只有 1024 ⇒
        // 真卡上 error C6020 直接链接失败。纹理不吃常量寄存器，且上传从
        // 「每盏灯 × 5 次 glUniform × 每帧 × 4~8 个 program」降成一次 glTexSubImage2D。
        //
        // 位置放在这里（而不是各自的分支里）：PBR 与雾两条路径都要用同一份数据，
        // 放外面就只有一次上传；Ensure 幂等，没有光源时 Upload 直接返回。
        EnsureLightDataTexture(&light_data_tex_);
        UploadLightDataTexture(cmds, light_data_tex_);
        const int light_count = ClampedPointLightCount(cmds);

        // ---- Tile Forward 光照准备 ----
        // 若有 Object3D 需光照（!object_use_default_color）：
        //   - 给每个 PBR program 绑一次光源数据纹理 + uTotalLights + uTileCulling
        //   - 仅当 tile_culling=true 才做 CPU 端 tile 索引构建（写入 tile 纹理）；
        //     tile_culling=false 时跳过，shader 走全光源遍历（无分界线）。
        if (!cmds.object_use_default_color &&
            (!cmds.object3d.empty() || !cmds.instanced_object.empty())) {
            const unsigned int lit_programs[] = {
                DrawObject3DProg(),        DrawObject3DProgFull(),
                DrawObject3DProgCutout(),  DrawObject3DProgFullCutout(),
                DrawInstancedObjectProg(), DrawInstancedObjectProgFull(),
                DrawInstancedObjectProgCutout(), DrawInstancedObjectProgFullCutout(),
            };
            for (unsigned int lit_prog : lit_programs) {
                BindLightDataTexture(&shader_mgr_, lit_prog, light_data_tex_,
                                     light_count, cmds.tile_culling);
            }
            if (cmds.tile_culling) {
                Object3DRenderer::EnsureTileLighting(fbo_3d_w, fbo_3d_h,
                    &tile_index_tex_, &tile_grid_w_, &tile_grid_h_,
                    &tile_tex_w_, &tile_tex_h_);
                Object3DRenderer::BuildTileLightIndices(cmds,
                    fbo_3d_w, fbo_3d_h, tile_index_tex_,
                    tile_grid_w_, tile_grid_h_, tile_tex_w_, tile_tex_h_, mvp_);
            }
        }

        // 太阳平行光 + 级联阴影贴图 uniform（总是上传，无 sun 时置 uHasSun=0）。
        // 绑各级联 shadow 深度纹理到 PBR shader，供直射光的 PCF 阴影采样。
        if (!cmds.object3d.empty() || !cmds.instanced_object.empty() ||
            !cmds.skinned_mesh.empty()) {
            Object3DRenderer::UploadSunData(shader_mgr_,
                DrawObject3DProg(), DrawObject3DProgFull(),
                shadow_fbos_, shadow_vp_, shadow_depth_vp_,
                shadow_texel_world_, shadow_cfg_, cmds.shadow_pcf, cmds.shadow_depth_tol_gain, eff_sun);
            // cutout 变体 program 同源，也需 sun/阴影 uniform。
            Object3DRenderer::UploadSunData(shader_mgr_,
                DrawObject3DProgCutout(), DrawObject3DProgFullCutout(),
                shadow_fbos_, shadow_vp_, shadow_depth_vp_,
                shadow_texel_world_, shadow_cfg_, cmds.shadow_pcf, cmds.shadow_depth_tol_gain, eff_sun);
            // 实例 program 同源，也需 sun/阴影 uniform。
            InstancedObjectRenderer::UploadSunData(shader_mgr_,
                DrawInstancedObjectProg(), DrawInstancedObjectProgFull(),
                shadow_fbos_, shadow_vp_, shadow_depth_vp_,
                shadow_texel_world_, shadow_cfg_, cmds.shadow_pcf, cmds.shadow_depth_tol_gain, eff_sun);
            InstancedObjectRenderer::UploadSunData(shader_mgr_,
                DrawInstancedObjectProgCutout(), DrawInstancedObjectProgFullCutout(),
                shadow_fbos_, shadow_vp_, shadow_depth_vp_,
                shadow_texel_world_, shadow_cfg_, cmds.shadow_pcf, cmds.shadow_depth_tol_gain, eff_sun);
            // 蒙皮 program 也要 sun/ambient（若这批里带骨物体）—— 蒙皮走
            // SkeletonRenderer::DrawSkinnedMesh，其本身不上传光照。
            if (!cmds.skinned_mesh.empty()) {
                SkeletonRenderer::UploadSunData(shader_mgr_,
                    SkinnedMeshProg(),
                    shadow_fbos_, shadow_vp_, shadow_depth_vp_,
                    shadow_texel_world_, shadow_cfg_, cmds.shadow_pcf, cmds.shadow_depth_tol_gain, eff_sun);
                // cutout 变体同源，也需 sun/阴影 uniform。
                SkeletonRenderer::UploadSunData(shader_mgr_,
                    SkinnedMeshProgCutout(),
                    shadow_fbos_, shadow_vp_, shadow_depth_vp_,
                    shadow_texel_world_, shadow_cfg_, cmds.shadow_pcf, cmds.shadow_depth_tol_gain, eff_sun);
            }
        }

        // 全局环境光 uniform（总是上传，未设置则用默认值）。
        // 环境光无方向、无影子，与 sun/点光源并列，照亮物体背阳面。
        if (!cmds.object3d.empty() || !cmds.instanced_object.empty()) {
            // 未显式配 ambient 时，用默认值（中性灰白 × 0.4，= 旧的硬编码 AMBIENT）。
            const AmbientLight ambient = eff_ambient.value_or(AmbientLight{});
            Object3DRenderer::UploadAmbient(shader_mgr_,
                DrawObject3DProg(), DrawObject3DProgFull(), ambient);
            Object3DRenderer::UploadAmbient(shader_mgr_,
                DrawObject3DProgCutout(), DrawObject3DProgFullCutout(), ambient);
            // 实例 program 同源，也需 ambient uniform。
            InstancedObjectRenderer::UploadAmbient(shader_mgr_,
                DrawInstancedObjectProg(), DrawInstancedObjectProgFull(), ambient);
            InstancedObjectRenderer::UploadAmbient(shader_mgr_,
                DrawInstancedObjectProgCutout(), DrawInstancedObjectProgFullCutout(), ambient);
        }
        if (!cmds.skinned_mesh.empty()) {
            const AmbientLight ambient = eff_ambient.value_or(AmbientLight{});
            SkeletonRenderer::UploadAmbient(shader_mgr_,
                SkinnedMeshProg(), ambient);
            SkeletonRenderer::UploadAmbient(shader_mgr_,
                SkinnedMeshProgCutout(), ambient);
        }

        // 光照分层开关：HDR 路径=1（FragColor 只写 other，后处理合成三色）；
        // LDR 单附件路径=0（FragColor 一次写出旧公式完整结果）。全部 PBR 变体都要上传。
        if (!cmds.object3d.empty() || !cmds.instanced_object.empty() ||
            !cmds.skinned_mesh.empty()) {
            const unsigned int layered_progs[] = {
                DrawObject3DProg(), DrawObject3DProgFull(),
                DrawObject3DProgCutout(), DrawObject3DProgFullCutout(),
                DrawInstancedObjectProg(), DrawInstancedObjectProgFull(),
                DrawInstancedObjectProgCutout(), DrawInstancedObjectProgFullCutout(),
                SkinnedMeshProg(), SkinnedMeshProgCutout(),
            };
            for (unsigned int p : layered_progs) {
                glUseProgram(p);
                glUniform1i(shader_mgr_.GetUniform(p, "uLayeredLighting"),
                            use_hdr ? 1 : 0);
            }
        }

        // 水下照明衰减 uniform：与 ambient/sun 同样的分组（一个 program 都不能漏 ——
        // 漏掉的 program 会沿用上一帧的开关，A/B 时看起来像"某个 pass 不听话"）。
        if (!cmds.object3d.empty() || !cmds.instanced_object.empty()) {
            const unsigned int atten_progs[] = {
                DrawObject3DProg(),        DrawObject3DProgFull(),
                DrawObject3DProgCutout(),  DrawObject3DProgFullCutout(),
                DrawInstancedObjectProg(), DrawInstancedObjectProgFull(),
                DrawInstancedObjectProgCutout(), DrawInstancedObjectProgFullCutout(),
            };
            for (unsigned int p : atten_progs) {
                water::UploadUnderwaterAttenuation(shader_mgr_, p, water_atten_ptr);
            }
        }
        if (!cmds.skinned_mesh.empty()) {
            water::UploadUnderwaterAttenuation(shader_mgr_, SkinnedMeshProg(), water_atten_ptr);
            water::UploadUnderwaterAttenuation(shader_mgr_, SkinnedMeshProgCutout(),
                                               water_atten_ptr);
        }

        // 环境镜面（IBL specular）uniform。
        //
        // ⚠️ **只要本帧有会用到该 program 的命令就必须上传**（无论开没开）：
        //   uniform 是 program 状态，上一帧开着而本帧不传 → 继续用旧的（可能已销毁的）cubemap。
        //   未开时传 enabled=false，shader 里直接 return 0（零成本）。
        //
        // 分组与上面的 UploadAmbient **逐行对应**（同一批 PBR 变体）。分组不是为了好看：
        // Draw*Prog() 是 GetOrCreate（首次调用即编译），多传一个组会白白把该组的 shader
        // 编出来 —— 没有蒙皮命令的场景不该为了镜面去编译蒙皮 program。
        const float env_scale =
            cmds.env_specular.has_value() ? cmds.env_specular->sky_scale : 0.0f;
        const bool env_on = env_scale > 0.0f;
        // env_on 为真意味着本帧已在上面建过探针（同一份 sky_scale 条件）⇒ cube 非 0。
        CHECK(!env_on || sky_env_tex_ != 0u)
            << "env specular 已开启但没有天空 cubemap（建探针的条件与这里必须一致）";
        const unsigned int env_cube = env_on ? sky_env_tex_ : 0u;
        if (!cmds.object3d.empty() || !cmds.instanced_object.empty()) {
            const unsigned int progs[] = {
                DrawObject3DProg(), DrawObject3DProgFull(),
                DrawObject3DProgCutout(), DrawObject3DProgFullCutout(),
                DrawInstancedObjectProg(), DrawInstancedObjectProgFull(),
                DrawInstancedObjectProgCutout(), DrawInstancedObjectProgFullCutout(),
            };
            for (unsigned int prog : progs) {
                UploadEnvSpecular(shader_mgr_, prog, env_cube, env_scale, env_on);
            }
        }
        if (!cmds.skinned_mesh.empty()) {
            UploadEnvSpecular(shader_mgr_, SkinnedMeshProg(),
                              env_cube, env_scale, env_on);
            UploadEnvSpecular(shader_mgr_, SkinnedMeshProgCutout(),
                              env_cube, env_scale, env_on);
        }

        // 拾取（color-ID）pass：仅在用户发起了 pick 查询时才跑。
        // 会切换到自己 FBO；跑完必须恢复主 3D FBO + 深度/剔除状态供 Draw3DCommands。
        if (cmds.pick.enabled) {
            // 传生效的 viewport（cam 已被 Render() 回退为全窗口）。
            DrawPickingPass(cmds, fbo_3d_w, fbo_3d_h,
                            cam.viewport_x, cam.viewport_y,
                            cam.viewport_width, cam.viewport_height);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo_3d_target);
            glViewport(0, 0, fbo_3d_w, fbo_3d_h);
            glEnable(GL_DEPTH_TEST);
            glDepthMask(GL_TRUE);
            glDepthFunc(GL_GREATER);
            glEnable(GL_CULL_FACE);
            glCullFace(GL_BACK);
            glFrontFace(GL_CCW);
            glEnable(GL_BLEND);
        }

        // 用 3D FBO 尺寸计算 MVP（per-pass 计时在 Draw3DCommands 内部按
        // renderer 分三个桶：instanced / object3d / skeleton，见 frame_timing.h）
        Draw3DCommands(cmds, fbo_3d_w, fbo_3d_h);

        // 本帧属性纹理（视空间法线）是否已经是**本帧**的：实心 SSR 与水皮 SSR 共用它
        // （实心用它当查询+源法线；水皮只用它当**源法线** —— 射线会不会扎进某张面）。
        bool ssr_attr_ready = false;
        // hint 抽样叠加图（调试档 5）。0 = 本帧没有 ⇒ tone map 不做混合（零回归）。
        unsigned int ssr_hint_debug_tex = 0;

        // ---- 光照后处理（CSM 遮蔽遮丑 + AO）：不透明 3D 之后、SSR 之前、透明层/雾之前 ----
        // 实心 pass 把光照分四层写进 MRT：0=other（点光/环境镜面/自发光）、2=ambient、
        // 3=未乘影 sun、4=CSM 遮蔽标量。这里：blit 到 bgcopy →（可选）同面双边模糊遮蔽
        // 标量 →（可选）GTAO → 合成写回附件0：
        //   final = other + ambient × AO + sun × blurredShadow
        // 位置放在 SSR 之前：SSR 反射到的场景颜色自带 AO/阴影；且反射高光不再被接收
        // 像素的 AO 压暗。读本 FBO 附件又写回同纹理会形成反馈环 ⇒ 先把 0/2/3/4 四张
        // 附件 blit 到 bgcopy 副本，合成只读 bgcopy + 外部结果。
        const bool has_3d_opaque = !cmds.object3d.empty() ||
                                   !cmds.skinned_mesh.empty() ||
                                   !cmds.instanced_object.empty();
        if (cmds.ao.enabled && has_3d_opaque && !use_hdr) {
            LOG_FIRST_N(WARNING, 3)
                << "AO: tone_mapping=false（LDR 路径）→ 跳过 AO（AO 需要 HDR；"
                << "不需要 AO 请显式 cmds.ao.enabled=false 消除本提示）";
        }
        if (has_3d_opaque && use_hdr) {
            EnsureHdrBgCopy(fbo_3d_w, fbo_3d_h);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_hdr_);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo_hdr_bgcopy_);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glDrawBuffer(GL_COLOR_ATTACHMENT0);
            glBlitFramebuffer(0, 0, fbo_3d_w, fbo_3d_h, 0, 0, fbo_3d_w, fbo_3d_h,
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glReadBuffer(GL_COLOR_ATTACHMENT2);
            glDrawBuffer(GL_COLOR_ATTACHMENT1);
            glBlitFramebuffer(0, 0, fbo_3d_w, fbo_3d_h, 0, 0, fbo_3d_w, fbo_3d_h,
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glReadBuffer(GL_COLOR_ATTACHMENT3);
            glDrawBuffer(GL_COLOR_ATTACHMENT2);
            glBlitFramebuffer(0, 0, fbo_3d_w, fbo_3d_h, 0, 0, fbo_3d_w, fbo_3d_h,
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glReadBuffer(GL_COLOR_ATTACHMENT4);
            glDrawBuffer(GL_COLOR_ATTACHMENT3);
            glBlitFramebuffer(0, 0, fbo_3d_w, fbo_3d_h, 0, 0, fbo_3d_w, fbo_3d_h,
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);

            const float tan_half_fov_y =
                std::tan(0.5f * cmds.camera.fov * 3.14159265358979323846f / 180.0f);
            const float aspect =
                static_cast<float>(fbo_3d_w) / static_cast<float>(fbo_3d_h);

            // 可选 GTAO（tone_mapping=true 才走到这里）。
            unsigned int ao_tex = 0;
            if (cmds.ao.enabled) {
                ScopedPass ao_timer(this, PassId::kAo);
                AoPassInputs ai;
                ai.depth_tex = scene_depth_tex_hdr_;
                ai.width = fbo_3d_w;
                ai.height = fbo_3d_h;
                ai.near_plane = cmds.camera.near;
                ai.far_plane = cmds.camera.far;
                ai.tan_half_fov_y = tan_half_fov_y;
                ai.aspect = aspect;
                ai.cfg = cmds.ao;
                ao_tex = ao_renderer_.ComputeAo(ai);
            }

            // 可选 CSM 遮蔽标量模糊（enabled=false/iterations=0 时原样返回 bgcopy 副本）。
            ShadowBlurPassInputs sbi;
            sbi.shadow_tex = color_tex_hdr_shadow_bgcopy_;
            sbi.depth_tex = scene_depth_tex_hdr_;
            sbi.width = fbo_3d_w;
            sbi.height = fbo_3d_h;
            sbi.near_plane = cmds.camera.near;
            sbi.far_plane = cmds.camera.far;
            sbi.tan_half_fov_y = tan_half_fov_y;
            sbi.aspect = aspect;
            sbi.cfg = cmds.shadow_blur;
            const unsigned int shadow_tex = shadow_blur_renderer_.Render(sbi);

            // 合成：other + ambient × AO + sun × blurredShadow → 附件0。
            GLint prev_depth_mask = GL_TRUE;
            glGetIntegerv(GL_DEPTH_WRITEMASK, &prev_depth_mask);
            const GLint prev_depth_test = glIsEnabled(GL_DEPTH_TEST);
            const GLint prev_cull_face = glIsEnabled(GL_CULL_FACE);
            const GLint prev_blend = glIsEnabled(GL_BLEND);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_CULL_FACE);
            glDisable(GL_BLEND);
            glDepthMask(GL_FALSE);

            const unsigned int prog = LightingCompositeProg();
            glBindFramebuffer(GL_FRAMEBUFFER, fbo_hdr_);
            glViewport(0, 0, fbo_3d_w, fbo_3d_h);
            const GLenum draw_one[1] = {GL_COLOR_ATTACHMENT0};
            glDrawBuffers(1, draw_one);
            glUseProgram(prog);
            glUniform1i(shader_mgr_.GetUniform(prog, "uOther"), 0);
            glUniform1i(shader_mgr_.GetUniform(prog, "uAmbient"), 1);
            glUniform1i(shader_mgr_.GetUniform(prog, "uSun"), 2);
            glUniform1i(shader_mgr_.GetUniform(prog, "uShadow"), 3);
            glUniform1i(shader_mgr_.GetUniform(prog, "uAo"), 4);
            glUniform1i(shader_mgr_.GetUniform(prog, "uHasAo"),
                        cmds.ao.enabled ? 1 : 0);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, color_tex_hdr_bgcopy_);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, color_tex_hdr_ambient_bgcopy_);
            glActiveTexture(GL_TEXTURE2);
            glBindTexture(GL_TEXTURE_2D, color_tex_hdr_sun_bgcopy_);
            glActiveTexture(GL_TEXTURE3);
            glBindTexture(GL_TEXTURE_2D, shadow_tex);
            glActiveTexture(GL_TEXTURE4);
            glBindTexture(GL_TEXTURE_2D, ao_tex);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glActiveTexture(GL_TEXTURE4);
            glBindTexture(GL_TEXTURE_2D, 0);
            glActiveTexture(GL_TEXTURE3);
            glBindTexture(GL_TEXTURE_2D, 0);
            glActiveTexture(GL_TEXTURE2);
            glBindTexture(GL_TEXTURE_2D, 0);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, 0);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, 0);
            glUseProgram(0);
            glDepthMask(prev_depth_mask == GL_TRUE ? GL_TRUE : GL_FALSE);
            if (prev_depth_test) {
                glEnable(GL_DEPTH_TEST);
            } else {
                glDisable(GL_DEPTH_TEST);
            }
            if (prev_cull_face) {
                glEnable(GL_CULL_FACE);
            } else {
                glDisable(GL_CULL_FACE);
            }
            if (prev_blend) {
                glEnable(GL_BLEND);
            } else {
                glDisable(GL_BLEND);
            }

            // 合成只写了 COLOR_ATTACHMENT0；主 pass 后续假设“3D FBO 已绑 + MRT 五附件”，
            // 这里重新绑定恢复。
            glBindFramebuffer(GL_FRAMEBUFFER, fbo_hdr_);
            glViewport(0, 0, fbo_3d_w, fbo_3d_h);
            const GLenum mrt_post[5] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1,
                                        GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3,
                                        GL_COLOR_ATTACHMENT4};
            glDrawBuffers(5, mrt_post);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
        }

        // SSR：**不透明 3D + AO 之后、半透明之前**，用屏幕数据替换环境镜面项。
        // 放这里而不是更后面，是因为它要"没有雾、没有半透明"的颜色（见 SsrConfig 注释）。
        if (cmds.ssr.has_value() && cmds.ssr->enabled) {
            ScopedPass ssr_opaque_timer(this, PassId::kSsrOpaque);
            if (!env_on) {
                LOG(FATAL) << "开启 SSR 时必须同时开 env_specular：SSR 是替换那一项的估计器，"
                              "没有 env 就没有可替换的对象（也会让金属直接发黑）";
            }
            // 注意用 Render 的**局部** fbo_3d_w/h（成员 fbo_3d_w_ 只在 LDR 路径赋值）。
            // 返回 false = 本帧一个 ssr_reflector 都没有 ⇒ 属性纹理不存在/是旧帧残留，
            // 整条链路（属性 pass / 降采样 / 模块 / 合成）一起跳过（见该函数注释）。
            ssr_attr_ready = DrawSsrAttrPass(cmds, fbo_3d_w, fbo_3d_h,
                                            /*need_for_source=*/false);
            if (ssr_attr_ready) {
                SsrPassInputs ssi;
                ssi.hdr_color_tex = color_tex_hdr_;
                ssi.scene_depth_tex = scene_depth_tex_hdr_;
                ssi.attr_tex = ssr_attr_tex_;
                ssi.attr_mat_tex = ssr_attr_mat_tex_;
                ssi.full_w = fbo_3d_w;
                ssi.full_h = fbo_3d_h;
                // 世界 → 视空间（列主序）：与 DrawSsrAttrPass 上传给属性 pass 的**同一份**。
                // 合成层用它的转置把视空间法线转回世界空间（天球探针是世界方向的），否则
                // env_term 会在错的方位取值 —— 减不掉 3D pass 已加的那一份（2026-11-24）。
                float ssr_view[16];
                BuildLookAt(cmds.camera.position, cmds.camera.target, cmds.camera.up, ssr_view);
                ssi.world_to_view = {ssr_view[0], ssr_view[1], ssr_view[2],
                                     ssr_view[4], ssr_view[5], ssr_view[6],
                                     ssr_view[8], ssr_view[9], ssr_view[10]};
                ssi.near_plane = cmds.camera.near;
                ssi.far_plane = cmds.camera.far;
                ssi.tan_half_fov_y = std::tan(0.5f * cmds.camera.fov * 3.14159265358979323846f / 180.0f);
                ssi.aspect = static_cast<float>(fbo_3d_w) / static_cast<float>(fbo_3d_h);
                ssi.env_cube_tex = env_cube;
                ssi.env_sky_scale = env_scale;
                ssi.env_enabled = env_on;
                ssi.cfg = *cmds.ssr;
                ssr_opaque_reflection_.Render(ssi, fbo_hdr_);
                ssr_hint_debug_tex = ssr_opaque_reflection_.hint_debug_tex();
                // Render 内恢复了调用前的 FBO/viewport，但主 pass 后续假设"3D FBO 已绑"，
                // 这里重新绑定一次（draw buffer 也恢复成 MRT 五附件）。
                glBindFramebuffer(GL_FRAMEBUFFER, fbo_hdr_);
                glViewport(0, 0, fbo_3d_w, fbo_3d_h);
                const GLenum mrt[5] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1,
                                       GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3,
                                       GL_COLOR_ATTACHMENT4};
                glDrawBuffers(5, mrt);
            }
        }

        // ---- 第二步：选后处理输入 + 按 flag 决定 tone map 或直接 blit 到主 FBO ----
        glDisable(GL_CULL_FACE);
        glDisable(GL_DEPTH_TEST);

        if (use_hdr) {
            // ---- HDR 路径：HDR FBO 本身即单采样浮点纹理，直接作为后续后处理
            //      （雾 / highlight / bloom / tone map）的输入。
            // hdr_scene_depth_tex 与 hdr_input_tex 并行传递：MRT#1 场景深度（单采样）。
            // 只此一处判定要不要起雾；下方雾 pass 的先后顺序与它配合。
            // 3D FBO（单采样）本身即浮点纹理，直接作为输入（雾也叠在这张上）。
            unsigned int hdr_input_tex = color_tex_hdr_;
            unsigned int hdr_scene_depth_tex = scene_depth_tex_hdr_;

            // 是否运行体积雾合成：本帧有点状雾体才跑（零雾体时整段不来）。
            const bool run_fog = !cmds.point_fogs.empty();
            const bool has_strip_batches =
                !cmds.translucent_strip4s.empty() || !cmds.translucent_strip8s.empty() ||
                !cmds.translucent_strips.empty() || !cmds.translucent_strip32s.empty();
            // 合成趟的触发条件：有雾场 / 有水体 / **有透明层**（层必须有人消费 ——
            // 否则 WBO 白画，条带/粒子会整块消失）。三条透明 pass（粒子 / 条带 / 水皮）
            // 全部走这一个合成器，口径统一（2026-11-27 Danis 定）。
            const bool run_medium_composite = run_fog || water_skin_on || water_medium_on ||
                                              !cmds.particles.empty() || has_strip_batches;

            // ── 透明层集合：粒子 / 条带 / 水皮三家共用（合成器按代表深度排序）──
            //    为什么不各自 Composite 进 HDR：那样它们会变成「背景」，介质/雾只能按
            //    **不透明几何**的深度衰减它们 —— 开阔水体里 z_op→∞ ⇒ T→0 ⇒ 整条被擦掉。
            TransparentLayerSet layers;

            // ── 广告牌粒子（WBO 分级纹理，1/2 分辨率）—— 与条带/体积火同套 WBO 代数。
            //    只画进 1/2 WBO FBO（accum/reveal/additive/depth），把结果作为一个透明层
            //    交给下面的合成趟 —— 由它按粒子的代表深度与雾/介质交替积分。
            if (!cmds.particles.empty()) {
                ScopedPass particle_timer(this, PassId::kParticle);
                CHECK(use_hdr) << "粒子需要 tone_mapping=true（HDR/MRT 场景深度）";
                particle_renderer_.Begin(fbo_3d_w, fbo_3d_h);
                for (const ParticleRenderCommand& pc : cmds.particles) {
                    particle_renderer_.Draw(pc, texture_mgr_, cmds.camera, mvp_,
                                            hdr_scene_depth_tex, fbo_3d_w, fbo_3d_h);
                }
                layers.Add(particle_renderer_.layer());
            }

            // ── 半透明条带（1× WBO 覆盖集 + 可选加法集）—— 同样只解算、交给合成趟。
            //    与体积火不共 FBO：火权重恒 1、条带用 WeightWbo，混一个 accum 会被权重尺度偏置。
            if (has_strip_batches) {
                ScopedPass strip_timer(this, PassId::kStrip);
                CHECK(use_hdr) << "半透明条带需要 tone_mapping=true（HDR/MRT 场景深度）";
                // 加法集附件按需申请：本帧有 kEmissive 批才建 att2。
                const bool strips_need_additive = StripBatchesNeedAdditive(cmds);
                strip_renderer_.Begin(fbo_3d_w, fbo_3d_h, strips_need_additive);
                // CSM 资源：只有「本帧有开天光的条带批」时才整理这份拷贝（几个 POD + ≤5 个
                // 纹理 id）。条带只是 effect pass，不该反过来持有阴影资源；这里直接喂给
                // StripRenderer::Draw（与 fog 的 FogLighting 同一模式）。
                // 水下照明衰减：条带是 effect pass，参数由主链路逐帧给一次。
                strip_renderer_.SetUnderwaterAttenuation(water_atten_ptr);
                const bool strips_need_csm = StripBatchesNeedCsm(cmds);
                StripCsmShadow strips_csm;
                if (strips_need_csm && cmds.sun.has_value() && !shadow_fbos_.empty()) {
                    strips_csm.sun = cmds.sun;
                    strips_csm.cfg = shadow_cfg_;
                    strips_csm.fbos = shadow_fbos_;
                    for (int c = 0; c < ShadowConfig::kMaxCascades; ++c) {
                        std::memcpy(strips_csm.vp[c], shadow_vp_[c], sizeof(strips_csm.vp[c]));
                        std::memcpy(strips_csm.depth_vp[c], shadow_depth_vp_[c],
                                    sizeof(strips_csm.depth_vp[c]));
                        strips_csm.texel_world[c] = shadow_texel_world_[c];
                    }
                }
                // 四种采样数各走自己的命令；跨队列顺序无意义
                //（覆盖集是 accum 加 / reveal 乘，加法集是纯求和，集合内部与顺序无关）。
                const StripCsmShadow* csm_ptr = strips_csm.IsValid() ? &strips_csm : nullptr;
                for (const TranslucentStrip4Batch& sc : cmds.translucent_strip4s) {
                    strip_renderer_.Draw4(sc, texture_mgr_, cmds.camera, mvp_,
                                          hdr_scene_depth_tex, csm_ptr, fbo_3d_w, fbo_3d_h);
                }
                for (const TranslucentStrip8Batch& sc : cmds.translucent_strip8s) {
                    strip_renderer_.Draw8(sc, texture_mgr_, cmds.camera, mvp_,
                                          hdr_scene_depth_tex, csm_ptr, fbo_3d_w, fbo_3d_h);
                }
                for (const TranslucentStrip16Batch& sc : cmds.translucent_strips) {
                    strip_renderer_.Draw16(sc, texture_mgr_, cmds.camera, mvp_,
                                           hdr_scene_depth_tex, csm_ptr, fbo_3d_w, fbo_3d_h);
                }
                for (const TranslucentStrip32Batch& sc : cmds.translucent_strip32s) {
                    strip_renderer_.Draw32(sc, texture_mgr_, cmds.camera, mvp_,
                                           hdr_scene_depth_tex, csm_ptr, fbo_3d_w, fbo_3d_h);
                }
                layers.Add(strip_renderer_.layer());
            }

            // ── 点状雾火（froxel 体积雾）+ 水体介质 —— 同一次全屏合成趟。──
            //    「其它 3D 渲染之后、HDR 后处理之前」，就地合成到 3D HDR FBO。
            //    只读 MRT#1 场景深度做 z 裁剪；不采样场景颜色。见 docs/jpov_froxel_design.md。
            //    水体介质与雾场是同一趟里的两个「场来源」：前缀 (τ, S) 直接相加。
            // ── 水皮（界面层）—— 只画进自持 WBO，**不合成**。──
            //    合成由下面的介质合成趟做（段 ↔ 层交替）：这样「相机 → 水面」那段水体的注入
            //    不会被层盖掉（环外 α=1 时尤其明显）。
            // 水皮层在集合里的下标（-1 = 没有）。只有**相机在水上**时才把它标成水体层：
            // 约定「水皮一定包住水体」只在水上成立（水下时水皮在相机头顶，前缀不是空的）。
            int water_layer_index = -1;
            // 本帧的扭曲 mask 是否已算好（纹理是成员，跨帧复用）。
            bool refr_mask_ready = false;
            if (water_skin_on) {
                ScopedPass water_skin_timer(this, PassId::kWaterSkin);
                CHECK(use_hdr) << "水皮需要 tone_mapping=true（HDR + MRT#1 场景深度）";
                CHECK(cmds.sky.has_value())
                    << "水皮需要 sky：窗内内容由天空 pass 的折射天球提供";
                const bool cam_underwater = cmds.camera.position.y() < cmds.water->level_y;
                // 水下 + medium 关闭 = **支持的调试组合**（2026-11-27 Danis 要求）：
                // 没有水体就没有"深海环境"可反射，水皮在水下支路把环外（TIR, F==1）
                // 改成不覆盖（露出场景），不会再把画面盖成黑环。见 water_skin*_shader.h。
                // 这里只提示一次，不拦。
                if (cam_underwater && water_medium_ptr == nullptr) {
                    LOG_FIRST_N(INFO, 1)
                        << "相机在水下但 medium 关闭：水皮的 TIR 环不覆盖（露出场景），"
                           "窗内仍有天球折射；这是调试组合。";
                }
                if (!cam_underwater) {
                    CHECK(cmds.env_specular.has_value())
                        << "水上水皮需要 env_specular：水面唯一的反射源是天光探针";
                    CHECK_GT(cmds.env_specular->sky_scale, 0.0f)
                        << "env_specular.sky_scale = 0 时探针不建，水面没有反射源";
                    CHECK_NE(sky_env_tex_, 0u)
                        << "水上水皮需要天光 cubemap（env_specular 开启时应已在天空 pass 建好）";
                }
                WaterSkinRenderer::Inputs wsi;
                wsi.camera = cmds.camera;
                wsi.full_w = fbo_3d_w;
                wsi.full_h = fbo_3d_h;
                wsi.scene_depth_tex = hdr_scene_depth_tex;   // 本帧 MRT#1
                wsi.env_cube_tex = sky_env_tex_;
                wsi.env_scale = cmds.env_specular.has_value()
                                    ? cmds.env_specular->sky_scale : 0.0f;
                wsi.level_y = cmds.water->level_y;
                wsi.ior = cmds.water->ior;
                // 折射强度（0 = 关）。只被水上支路的 RefractionOffsetPx() 消费。
                wsi.refraction_scale =
                    cmds.water->refraction ? cmds.water->refraction_scale : 0.0f;
                if (cmds.water->refraction && !cmds.water->waves.v2) {
                    // 契约：折射只在 V2 水皮（att4 存在）时生效。V1 下静默无效会让人以为
                    // 「开了没变化」，这里给一次警告（不 CHECK：V1 是合法的旧路径）。
                    LOG_FIRST_N(WARNING, 1)
                        << "WaterCommand::refraction 仅在 V2 水皮（waves.v2=true）下生效；"
                           "当前 V1，折射已被忽略";
                }
                CHECK(!cmds.water->refraction ||
                      (cmds.water->refraction_max_path_m > 0.0f &&
                       cmds.water->refraction_max_offset_px > 0.0f))
                    << "WaterCommand::refraction_max_path_m / refraction_max_offset_px"
                       " 开启折射时必须 > 0（推荐 10 m / 32 px）";
                wsi.refraction_max_path_m = cmds.water->refraction
                                                ? cmds.water->refraction_max_path_m
                                                : 0.0f;
                wsi.refraction_max_offset_px = cmds.water->refraction
                                                   ? cmds.water->refraction_max_offset_px
                                                   : 0.0f;
                wsi.medium = water_medium_ptr;
                // 波浪（法线扰动/高度置换）：enabled=false 或 num_waves=0 ⇒ 纯平面（零回归）。
                wsi.waves = cmds.water->waves.enabled ? &cmds.water->waves : nullptr;
                wsi.wave_time_s = static_cast<float>(cmds.water->time_s);
                wsi.wave_depth_m = cmds.water->depth_m;
                wsi.wave_debug = cmds.water->waves.debug;
                if (wsi.waves != nullptr && cmds.water->waves.flow_texture_id != 0) {
                    const unsigned int flow_gl =
                        texture_mgr_.GetGLTexture(cmds.water->waves.flow_texture_id);
                    CHECK_NE(flow_gl, 0u)
                        << "water.waves.flow_texture_id 未注册到 TextureManager";
                    wsi.wave_flow_tex = flow_gl;
                }
                // 太阳的像：与介质分开传（介质可关，水面依然该有日盘像）。
                if (eff_sun.has_value()) {
                    const Vec3f sd = eff_sun->direction;   // 传播方向
                    const float sl = std::sqrt(sd.x() * sd.x() + sd.y() * sd.y() +
                                               sd.z() * sd.z());
                    if (sl > 1e-8f) {
                        wsi.has_sun = true;
                        wsi.sun_toward = {-sd.x() / sl, -sd.y() / sl, -sd.z() / sl};
                        wsi.sun_irradiance = {eff_sun->color.r * eff_sun->intensity,
                                              eff_sun->color.g * eff_sun->intensity,
                                              eff_sun->color.b * eff_sun->intensity};
                        wsi.sun_angular_radius = eff_sun->angular_radius;
                    }
                }

                // 选 V1 / V2 两版水皮：**两份独立的 pass**（各自的 program / WBO），不共用对象。
                // 口径与 CHECK 全在各自的 renderer 里；这里只做二选一。
                // 为什么要分成两份：V2 要删掉 V1 的 9 个补偿口径（谱截断/方差/屏幕导数…），
                // 在同一个着色函数里用 if 切两套逻辑会让 V1 的注释与不变式全部失效。
                if (cmds.water->waves.v2) {
                    // 采样数的范围由 Draw 的 CHECK 拦住（单一执法点）。
                    const int samples = cmds.water->waves.v2_sample_count;
                    // CSM：与 strip 同一套填法（阴影 pass 属于主链路，水皮只是消费者）。
                    WaterCsmShadow water_csm;
                    if (eff_sun.has_value() && !shadow_fbos_.empty()) {
                        water_csm.sun = eff_sun;
                        water_csm.cfg = shadow_cfg_;
                        water_csm.fbos = shadow_fbos_;
                        for (int c = 0; c < ShadowConfig::kMaxCascades; ++c) {
                            std::memcpy(water_csm.vp[c], shadow_vp_[c],
                                        sizeof(water_csm.vp[c]));
                            std::memcpy(water_csm.depth_vp[c], shadow_depth_vp_[c],
                                        sizeof(water_csm.depth_vp[c]));
                            water_csm.texel_world[c] = shadow_texel_world_[c];
                        }
                    }
                    const WaterCsmShadow* water_csm_ptr =
                        water_csm.IsValid() ? &water_csm : nullptr;
                    water_skin_v2_renderer_.Begin(fbo_3d_w, fbo_3d_h,
                                                  /*with_refraction=*/cmds.water->refraction &&
                                                      !cam_underwater);

                    // ── 水皮 SSR（2026-11-27）──
                    // 三步固定顺序（少一步都会静默退化成纯探针）：
                    //   ① query 趟：只有几何（水面窗口深度 + 视空间中心法线 + rough）；
                    //   ② 装置：**源复用上面那三张实心纹理**（颜色/深度/属性法线），Query 换水面的；
                    //   ③ 着色趟：refl = mix(env, L, A)（见 water_skin_v2_shader.h）。
                    // 水上 / 水下都做（2026-12-14）：水上镜面项 = mix(探针, SSR)，
                    // 水下镜面项 = mix(深海积分, SSR)。query 的法线钳位方向由
                    // query_tuning.underwater 区分（水上抬到地平线以上 / 水下压到水面以下）。
                    if (cmds.water->ssr.enabled) {
                        CHECK(cmds.water->ssr.ssr_version == 1 ||
                              cmds.water->ssr.ssr_version == 3)
                            << "WaterCommand::ssr.ssr_version 只支持 1（V1 链）或 3（V3 纯 DDA），得到 "
                            << cmds.water->ssr.ssr_version;
                        // 源法线：属性 pass 可能还没跑（实心 SSR 关，或本帧一个反射体都没有）。
                        if (!ssr_attr_ready) {
                            ssr_attr_ready = DrawSsrAttrPass(cmds, fbo_3d_w, fbo_3d_h,
                                                            /*need_for_source=*/true);
                        }
                        if (!ssr_attr_ready || ssr_attr_tex_ == 0u) {
                            LOG_FIRST_N(WARNING, 1)
                                << "水皮 SSR 跳过：属性纹理不可用（本帧无几何？）——"
                                   "水面退回纯天光探针";
                        } else {
                            WaterSsrQueryTuning query_tuning;
                            query_tuning.normal_truncate_main_px =
                                cmds.water->ssr_normal_truncate_main_px;
                            query_tuning.normal_truncate_detail_px =
                                cmds.water->ssr_normal_truncate_detail_px;
                            query_tuning.clamp_normal_above_horizon =
                                cmds.water->ssr_clamp_normal_above_horizon;
                            query_tuning.underwater = cam_underwater;
                            water_skin_v2_renderer_.DrawQuery(wsi, query_tuning);
                            const WaterSsrQueryTextures q = water_skin_v2_renderer_.query();

                            SsrCamera ssr_cam;
                            ssr_cam.near_plane = cmds.camera.near;
                            ssr_cam.far_plane = cmds.camera.far;
                            ssr_cam.tan_half_fov_y = std::tan(
                                0.5f * cmds.camera.fov * 3.14159265358979323846f / 180.0f);
                            ssr_cam.aspect = static_cast<float>(fbo_3d_w) /
                                             static_cast<float>(fbo_3d_h);

                            SsrSource wsrc;
                            wsrc.color_tex = color_tex_hdr_;
                            wsrc.depth_tex = hdr_scene_depth_tex;
                            wsrc.normal_tex = ssr_attr_tex_;
                            wsrc.width = fbo_3d_w;
                            wsrc.height = fbo_3d_h;

                            SsrQuery wqry;
                            wqry.depth_tex = q.depth_tex;
                            wqry.normal_tex = q.normal_tex;
                            wqry.rough_tex = q.rough_tex;

                            const SsrParams wp = BuildSsrParams(cmds.water->ssr, ssr_cam);
                            const SsrChainResult& ref =
                                (cmds.water->ssr.ssr_version == 3)
                                    ? water_ssr_v3_.Render(wsrc, wqry, wp)
                                    : water_ssr_chain_.Render(wsrc, wqry, wp);
                            wsi.ssr_reflection_tex = ref.reflection_tex;
                            wsi.ssr_hit_dist_tex = ref.hit_dist_tex;
                            // 横向拉丝的依据 = query 的**法线**纹理（着色趟按样本算残差）。
                            // 只在开关打开时挂：关 = 着色趟不采样它 ⇒ 逐字节等于旧行为。
                            // 水下支路没有探针 env、也不做横向拉丝（它的着色趟不采样该纹理）。
                            if (cmds.water->ssr_streak && !cam_underwater) {
                                wsi.ssr_streak_tex = q.normal_tex;
                                wsi.ssr_streak_truncate_main_px =
                                    cmds.water->ssr_normal_truncate_main_px;
                            }

                            // 装置内已存/恢 FBO/viewport/program，但主 pass 后续假设
                            // "3D FBO 已绑 + MRT 五附件"：补齐（用本帧的 3D 目标，
                            // 不写死 fbo_hdr_ —— 虽然水皮已 CHECK use_hdr，少一层隐含假设）。
                            glBindFramebuffer(GL_FRAMEBUFFER, fbo_3d_target);
                            glViewport(0, 0, fbo_3d_w, fbo_3d_h);
                            const GLenum mrt_w2[5] = {GL_COLOR_ATTACHMENT0,
                                                      GL_COLOR_ATTACHMENT1,
                                                      GL_COLOR_ATTACHMENT2,
                                                      GL_COLOR_ATTACHMENT3,
                                                      GL_COLOR_ATTACHMENT4};
                            glDrawBuffers(5, mrt_w2);
                        }
                    }
                    water_skin_v2_renderer_.Draw(wsi, samples, water_csm_ptr);
                    if (!cam_underwater) {
                        water_layer_index = layers.count;
                    }
                    layers.Add(water_skin_v2_renderer_.layer());
                } else {
                    water_skin_renderer_.Begin(fbo_3d_w, fbo_3d_h);
                    water_skin_renderer_.Draw(wsi);
                    // 只有相机在水上时才启用「水皮包住水体」的约定。
                    if (!cam_underwater) {
                        water_layer_index = layers.count;
                    }
                    layers.Add(water_skin_renderer_.layer());
                }

                // Draw 改了 FBO / viewport / 纹理单元：恢复主 3D 目标。
                glBindFramebuffer(GL_FRAMEBUFFER, fbo_hdr_);
                glViewport(0, 0, fbo_3d_w, fbo_3d_h);
                const GLenum mrt_w[5] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1,
                                         GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3,
                                         GL_COLOR_ATTACHMENT4};
                glDrawBuffers(5, mrt_w);

                // ── 折射扭曲 mask ──────────────────────────────────────
                // mask = 水皮覆盖 ∩ 水皮z + 裕度 < 实心背景z（保守）。
                // **必须**在本次水皮 pass 之后算（要读它本帧的 WBO 覆盖/代表深度），
                // 所以它排在合成链路里、warp 之前；供 warp 做源像素/命中像素两道判定。
                if (cmds.water->waves.v2 && !cam_underwater &&
                    cmds.water->refraction && cmds.water->refraction_scale != 0.0f) {
                    const TransparentLayer water_layer =
                        water_skin_v2_renderer_.layer();
                    if (water_layer.valid()) {
                        EnsureRefrWarpMask(fbo_3d_w, fbo_3d_h);
                        glBindFramebuffer(GL_FRAMEBUFFER, fbo_refr_warp_mask_);
                        glViewport(0, 0, fbo_3d_w, fbo_3d_h);
                        const GLenum mask_buf[1] = {GL_COLOR_ATTACHMENT0};
                        glDrawBuffers(1, mask_buf);
                        water_refraction_warp_mask_.Draw(
                            water_layer.reveal_tex, water_layer.depth_tex,
                            hdr_scene_depth_tex, cmds.camera,
                            cmds.water->level_y, fbo_3d_w, fbo_3d_h);
                        refr_mask_ready = true;
                        // mask pass 改了 FBO / viewport / draw buffers ⇒ 再恢复一次。
                        glBindFramebuffer(GL_FRAMEBUFFER, fbo_hdr_);
                        glViewport(0, 0, fbo_3d_w, fbo_3d_h);
                        glDrawBuffers(5, mrt_w);
                    }
                }
            }

            if (run_medium_composite) {
                glBindFramebuffer(GL_FRAMEBUFFER, fbo_hdr_);
                glViewport(0, 0, fbo_3d_w, fbo_3d_h);
                // 只写颜色附件0；不碰场景深度附件。
                const GLenum fog_draw_buf[1] = {GL_COLOR_ATTACHMENT0};
                glDrawBuffers(1, fog_draw_buf);
                // 所采样的场景深度正是本 FBO 的附件1 → 绘制期间临时摘下，
                // 避免「采样已绑定的 FBO 附件」形成（未定义的）反馈环。
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1,
                                       GL_TEXTURE_2D, 0, 0);

                // 环境光已在上方由 cmds.ambient 统一解析（ambient_color / ambient_intensity），
                // 与 object3d、水体介质同一份；不从 sky 推导。
                const FogParams ff_params = cmds.fog.value_or(FogParams{});

                // ── 背景折射 warp ─────────────────────────────────────────────
                // 把背景 HDR（颜色 + 深度）按水皮 att4 的像素偏移重采样一趟，再交给原合成器。
                // 差异只来自「背景采样位置」；mask 当源/命中的两道门。
                const unsigned int refr_tex = water_skin_v2_renderer_.refraction_tex();
                const bool water_refraction_on =
                    cmds.water.has_value() && cmds.water->refraction &&
                    cmds.water->refraction_scale != 0.0f &&   // 强度 0 = 关（省掉整趟 warp）
                    water_layer_index >= 0 && refr_tex != 0u && refr_mask_ready;
                if (water_refraction_on) {
                    EnsureHdrBgCopy(fbo_3d_w, fbo_3d_h);
                    EnsureRefrWarp(fbo_3d_w, fbo_3d_h);
                    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_hdr_);
                    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo_hdr_bgcopy_);
                    glReadBuffer(GL_COLOR_ATTACHMENT0);
                    glDrawBuffer(GL_COLOR_ATTACHMENT0);
                    glBlitFramebuffer(0, 0, fbo_3d_w, fbo_3d_h,
                                      0, 0, fbo_3d_w, fbo_3d_h,
                                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
                    glBindFramebuffer(GL_FRAMEBUFFER, fbo_refr_warp_);
                    glViewport(0, 0, fbo_3d_w, fbo_3d_h);
                    const GLenum warp_buf[2] = {GL_COLOR_ATTACHMENT0,
                                                GL_COLOR_ATTACHMENT1};
                    glDrawBuffers(2, warp_buf);
                    water_refraction_warp_.Draw(
                        color_tex_hdr_bgcopy_, hdr_scene_depth_tex, refr_tex,
                        refr_warp_mask_tex_, fbo_3d_w, fbo_3d_h,
                        cmds.water->refraction_gauss_sigma_px);
                    // warp 改了 FBO / viewport / draw buffers ⇒ 恢复合成器要求的现场。
                    glBindFramebuffer(GL_FRAMEBUFFER, fbo_hdr_);
                    glViewport(0, 0, fbo_3d_w, fbo_3d_h);
                    glDrawBuffers(1, fog_draw_buf);
                    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1,
                                           GL_TEXTURE_2D, 0, 0);
                }

                // 烘场只在真有雾团时跑（无水体的空白场不能拿来当「空场」用）。
                FogField fog_field;
                if (run_fog) {
                    FogLighting ff_light;
                    ff_light.ambient_color = ambient_color;
                    ff_light.ambient_intensity = ambient_intensity;
                    ff_light.sun = eff_sun;
                    ff_light.shadow_cfg = shadow_cfg_;
                    if (eff_sun.has_value()) {
                        ff_light.shadow_fbos = shadow_fbos_;
                        std::memcpy(ff_light.shadow_vp, shadow_vp_, sizeof(shadow_vp_));
                        std::memcpy(ff_light.shadow_depth_vp, shadow_depth_vp_,
                                    sizeof(shadow_depth_vp_));
                        std::memcpy(ff_light.shadow_texel_world, shadow_texel_world_,
                                    sizeof(shadow_texel_world_));
                    }
                    // 雾的内散射也用点光源数据：与本帧的 PBR 共用同一张光源纹理
                    //（本帧已在上面的「点光源数据纹理」处统一上传一次）。
                    // 烘场（inject/reduce/scatter）与合成（场 + 透明层交替积分）是两个类：
                    // 前者产出 FogField，后者按场把所有层一次合成进当前 HDR FBO。
                    ScopedPass fog_build_timer(this, PassId::kFogBuild);
                    fog_renderer_.Build(cmds.point_fogs, cmds.point_lights,
                                        light_data_tex_, cam, mvp_, fbo_3d_w, fbo_3d_h,
                                        ff_params, ff_light, &fog_field);
                }

                {
                    ScopedPass composite_timer(this, PassId::kComposite);
                    // 折射开：背景色已按折射 uv 采样，深度也必须用同一趟 warp 出来的
                    // refr_depth_tex_；否则 T/S 闭合积分还在用折射前的实心深度。
                    const unsigned int composite_depth_tex =
                        (water_refraction_on && refr_depth_tex_ != 0)
                            ? refr_depth_tex_
                            : hdr_scene_depth_tex;
                    fog_composite_.Draw(fog_field, composite_depth_tex, cam, mvp_,
                                        ff_params, layers, water_medium_ptr,
                                        water_layer_index);
                }
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1,
                                       GL_TEXTURE_2D, scene_depth_tex_hdr_, 0);
                const GLenum mrt_bufs_ff[2] = {GL_COLOR_ATTACHMENT0,
                                               GL_COLOR_ATTACHMENT1};
                glDrawBuffers(2, mrt_bufs_ff);
            }

            // ── 高亮 pass —— 3D 内容全部画完后统一叠加。
            // 高亮作为 3D 渲染管线里的一个独立子步骤（与 shadow / tone map 并列）：
            // 从 fbo_hdr_ blit color 到单采样 hl FBO，
            // 在其上用**全屏 GPU pass**做“掩膜膨胀 − 自身 = 边缘环”的恒定像素宽描边
            //（见 DrawHighlightPass），输出叠加了高亮的颜色纹理，作为 tone map 的唯一输入。
            // 有高亮 → 用 hl_color_tex_；无高亮 → 用 color 原始纹理（零开销）。
            if (cmds.highlight_style.has_value()) {
                ScopedPass highlight_timer(this, PassId::kHighlight);
                hdr_input_tex = DrawHighlightPass(cmds,
                                                  fbo_3d_w, fbo_3d_h);
            }

            // ── Bloom pass —— 在 tone map **之前**把 HDR 高亮提取、模糊、加回。
            // 确定性后处理；无 bloom（默认）时返回原 hdr_input_tex（零开销零回归）。
            if (cmds.bloom.has_value() && cmds.bloom->enabled) {
                ScopedPass bloom_timer(this, PassId::kBloom);
                hdr_input_tex = DrawBloomPass(cmds, *cmds.bloom,
                                              hdr_input_tex,
                                              fbo_3d_w, fbo_3d_h);
            }

            // ---- 统一 tone map pass：ACES filmic 把 HDR 压缩到 LDR 主 FBO ----
            ScopedPass tonemap_timer(this, PassId::kToneMap);
            unsigned int prog = TonemapProg();
            glUseProgram(prog);

            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, hdr_input_tex);
            glUniform1i(shader_mgr_.GetUniform(prog, "uHdrTexture"), 0);
            // 场景深度（MRT#1）：供可视化调试（uVisualizeSceneDepth=1 时直接看深度图）。
            // 也作为后续 pass（体积雾深度裁剪/软粒子）的前置产出。
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, hdr_scene_depth_tex);
            glUniform1i(shader_mgr_.GetUniform(prog, "uSceneDepthTexture"), 1);
            glUniform1i(shader_mgr_.GetUniform(prog, "uVisualizeSceneDepth"),
                        cmds.visualize_scene_depth ? 1 : 0);
            glUniform1f(shader_mgr_.GetUniform(prog, "uCameraNear"), cam.near);
            glUniform1f(shader_mgr_.GetUniform(prog, "uCameraFar"), cam.far);
            // hint 抽样叠加图（调试档 5）：tonemap/sRGB 之后混合，色板不被曝光改变。
            glActiveTexture(GL_TEXTURE2);
            glBindTexture(GL_TEXTURE_2D, ssr_hint_debug_tex);
            glUniform1i(shader_mgr_.GetUniform(prog, "uOverlayTexture"), 2);
            glUniform1i(shader_mgr_.GetUniform(prog, "uOverlayEnabled"),
                        ssr_hint_debug_tex != 0u ? 1 : 0);
            // 蓝噪声 dither 纹理（128×128 R8，unit 3；按像素 texelFetch）。
            glActiveTexture(GL_TEXTURE3);
            glBindTexture(GL_TEXTURE_2D, blue_noise_tex_);
            glUniform1i(shader_mgr_.GetUniform(prog, "uBlueNoise"), 3);
            glActiveTexture(GL_TEXTURE0);
            // 输出 sRGB 编码开关：默认开（true），false 时直写线性值供对比。
            glUniform1i(shader_mgr_.GetUniform(prog, "uSrgbEncode"),
                        cmds.srgb_encode ? 1 : 0);
            // 最终亮度/对比度微调：默认 1.0/0.0（无调整）。
            glUniform1f(shader_mgr_.GetUniform(prog, "uFinalContrast"),
                        cmds.final_contrast);
            glUniform1f(shader_mgr_.GetUniform(prog, "uFinalBrightness"),
                        cmds.final_brightness);
            glUniform1i(shader_mgr_.GetUniform(prog, "uDitherEnabled"),
                        cmds.dither ? 1 : 0);
            // 曝光：默认 1.0（EV=0，无曝光，零回归）。
            glUniform1f(shader_mgr_.GetUniform(prog, "uExposure"),
                        cmds.exposure);
            // 色彩分级（ASC-CDL）：默认 disabled（恒等，零回归）。
            const jpov::ColorGrade& g = cmds.grade;
            glUniform1i(shader_mgr_.GetUniform(prog, "uGradeEnabled"),
                        g.enabled ? 1 : 0);
            glUniform3f(shader_mgr_.GetUniform(prog, "uGradeSlope"),
                        g.slope.x(), g.slope.y(), g.slope.z());
            glUniform3f(shader_mgr_.GetUniform(prog, "uGradeOffset"),
                        g.offset.x(), g.offset.y(), g.offset.z());
            glUniform3f(shader_mgr_.GetUniform(prog, "uGradePower"),
                        g.power.x(), g.power.y(), g.power.z());

            const int vp_x = static_cast<int>(cam.viewport_x);
            const int vp_y = static_cast<int>(cam.viewport_y);
            const int vp_w = static_cast<int>(cam.viewport_width);
            const int vp_h = static_cast<int>(cam.viewport_height);
            if ((use_smaa || use_outlier_lut) && (vp_w <= 0 || vp_h <= 0)) {
                LOG(FATAL) << "smaa / outlier_lut 需要非空的 viewport 宽高（实际 "
                           << vp_w << "x" << vp_h << "）";
            }
            glViewport(vp_x, vp_y, vp_w, vp_h);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo_);

            // 全屏三角形（无 VAO/VBO，用 gl_VertexID）
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glUseProgram(0);
            glActiveTexture(GL_TEXTURE3);
            glBindTexture(GL_TEXTURE_2D, 0);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, 0);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, 0);

            // 后处理链（tone map 已把场景写进主 FBO 的 viewport 矩形，输出分辨率）：
            // 每个 pass 都走同一条链路 —— 把主 FBO 拷进自己的 LDR 输入缓冲、在**输出
            // 分辨率**下处理、结果写回主 FBO 同一矩形。之所以“先 tone map 到主 FBO、再 blit”
            // 而非“tone map 直接写后处理输入”：保持 tone map 的输出路径与不开后处理时
            // **字节一致**（零回归），后处理只叠加在其后再消费。
            //
            // 顺序固定：**先修坏点（outlier_lut），再抗锯齿（SMAA）**。反过来的话 SMAA 会把
            // 单点坏点摊成一小片半透明灰斑，9 邻域判据就失效了（见 OutlierLutConfig）。
            if (use_outlier_lut) {
                outlier_lut_renderer_.EnsureSceneFBO(vp_w, vp_h);
                glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_);
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, outlier_lut_renderer_.scene_fbo());
                glBlitFramebuffer(vp_x, vp_y, vp_x + vp_w, vp_y + vp_h,
                                  0, 0, vp_w, vp_h,
                                  GL_COLOR_BUFFER_BIT, GL_LINEAR);
                outlier_lut_renderer_.Apply(/*mad_k=*/cmds.outlier_lut->mad_k,
                                            /*luma_floor=*/cmds.outlier_lut->luma_floor,
                                            /*strength=*/cmds.outlier_lut->strength,
                                            vp_w, vp_h, fbo_, vp_x, vp_y);
            }

            if (use_smaa) {
                smaa_renderer_.EnsureSceneFBO(vp_w, vp_h);
                glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_);
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, smaa_renderer_.scene_fbo());
                glBlitFramebuffer(vp_x, vp_y, vp_x + vp_w, vp_y + vp_h,
                                  0, 0, vp_w, vp_h,
                                  GL_COLOR_BUFFER_BIT, GL_LINEAR);
                smaa_renderer_.Apply(cmds.smaa->threshold, vp_w, vp_h, fbo_, vp_x, vp_y);
            }
        } else {
            // ---- LDR 路径（旧行为，字节兼容） ----
            // 从 3D FBO 直接 blit 到主 FBO
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_3d_);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo_);
            glBlitFramebuffer(
                0, 0, fbo_3d_w, fbo_3d_h,
                static_cast<int>(cam.viewport_x),
                static_cast<int>(cam.viewport_y),
                static_cast<int>(cam.viewport_x + cam.viewport_width),
                static_cast<int>(cam.viewport_y + cam.viewport_height),
                GL_COLOR_BUFFER_BIT, GL_LINEAR);
        }

        // ---- 恢复 GL 状态（回到 2D 绘制前的状态）----
        glPopAttrib();
    }

    // ---- 第四步：绑定主 FBO，绘制所有 2D 指令 ----
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, fbo_w_, fbo_h_);

    {
        ScopedPass two_d_timer(this, PassId::k2d);
        for (const auto& [type, idx] : cmds.order) {
            switch (type) {
            case DrawCommandType::kRect2D: {
                CHECK_GE(idx, 0);
                CHECK_LT(idx, static_cast<int>(cmds.rect2d.size()));
                Primitives2DRenderer::DrawRect2D(cmds.rect2d[idx], stream_vbo_, SolidProg(), fbo_w_, fbo_h_);
                break;
            }
            case DrawCommandType::kPolyline2D: {
                CHECK_GE(idx, 0);
                CHECK_LT(idx, static_cast<int>(cmds.polyline2d.size()));
                Primitives2DRenderer::DrawPolyline2D(cmds.polyline2d[idx], stream_vbo_, SolidProg(), fbo_w_, fbo_h_);
                break;
            }
            case DrawCommandType::kCircle2D: {
                CHECK_GE(idx, 0);
                CHECK_LT(idx, static_cast<int>(cmds.circle2d.size()));
                Primitives2DRenderer::DrawCircle2D(cmds.circle2d[idx], stream_vbo_, SolidProg(), fbo_w_, fbo_h_);
                break;
            }
            case DrawCommandType::kText2D: {
                CHECK_GE(idx, 0);
                CHECK_LT(idx, static_cast<int>(cmds.text2d.size()));
                font_renderer_.DrawText2D(cmds.text2d[idx],
                                          stream_vbo_, fbo_w_, fbo_h_,
                                          TextProg());
                break;
            }
            case DrawCommandType::kStrip2D: {
                CHECK_GE(idx, 0);
                CHECK_LT(idx, static_cast<int>(cmds.strip2d.size()));
                Primitives2DRenderer::DrawStrip2D(cmds.strip2d[idx], stream_vbo_, SolidProg(), fbo_w_, fbo_h_);
                break;
            }
            case DrawCommandType::kRoundRect2D: {
                CHECK_GE(idx, 0);
                CHECK_LT(idx, static_cast<int>(cmds.roundrect2d.size()));
                Primitives2DRenderer::DrawRoundRect2D(cmds.roundrect2d[idx], stream_vbo_, SolidProg(), fbo_w_, fbo_h_);
                break;
            }
            case DrawCommandType::kFillRect2D: {
                CHECK_GE(idx, 0);
                CHECK_LT(idx, static_cast<int>(cmds.fillrect2d.size()));
                Primitives2DRenderer::DrawFillRect2D(cmds.fillrect2d[idx], stream_vbo_, SolidProg(), fbo_w_, fbo_h_);
                break;
            }
            case DrawCommandType::kArc2D: {
                CHECK_GE(idx, 0);
                CHECK_LT(idx, static_cast<int>(cmds.arc2d.size()));
                Primitives2DRenderer::DrawArc2D(cmds.arc2d[idx], stream_vbo_, SolidProg(), fbo_w_, fbo_h_);
                break;
            }
            case DrawCommandType::kImage2D: {
                CHECK_GE(idx, 0);
                CHECK_LT(idx, static_cast<int>(cmds.image2d.size()));
                Primitives2DRenderer::DrawImage2D(cmds.image2d[idx], stream_vbo_, ImageProg(), texture_mgr_, fbo_w_, fbo_h_);
                break;
            }
            case DrawCommandType::kPlate2D: {
                CHECK_GE(idx, 0);
                CHECK_LT(idx, static_cast<int>(cmds.plate2d.size()));
                Plate2DRenderer::DrawPlate2D(cmds.plate2d[idx], stream_vbo_,
                                             PlateProg(), texture_mgr_,
                                             fbo_w_, fbo_h_);
                break;
            }
            default:
                break;
        }
        }
    }

    // ---- 帧计数推进（供 GPU query 环形下标下帧换槽）----
    ++timing_frame_;
}

void Renderer::Draw3DCommands(const RenderCommandList& cmds, int fbo_w, int fbo_h) {
    // 先用当前 Camera 计算 MVP（View * Proj，不含 Model）
    Primitives3DRenderer::BuildMVP(cmds.camera, fbo_w, fbo_h, mvp_);

    // per-pass 计时按 renderer 分三个桶（instanced / object3d / skeleton），各自一段
    // 循环遍历 order、只画自己的类型。3D 全是不透明 + 深度测试，相对顺序无关
    //（见 RenderCommandList::order 注释「由深度测试自动处理遮挡」），所以可按类型
    // 分组重排。primitives3d（triangle3d/strip3d/line3d/text3d）归入 object3d 桶：
    // 同属「常规不透明 3D」且是 debug 图元、极少用，不单列。

    if (!cmds.instanced_object.empty()) {
        ScopedPass instanced_timer(this, PassId::kInstanced);
        for (const auto& [type, idx] : cmds.order) {
            if (type != DrawCommandType::kInstancedObject) continue;
            CHECK_GE(idx, 0);
            CHECK_LT(idx, static_cast<int>(cmds.instanced_object.size()));
            const InstancedObjectCommand& io = cmds.instanced_object[idx];
            // 摆放走 per-instance attribute，原 mvp_（= proj*view，不含 model）即 uViewProj。
            InstancedObjectRenderer::DrawInstancedObject(io, cmds,
                mesh_mgr_, texture_mgr_, shader_mgr_, mvp_,
                DrawInstancedObjectProg(), DrawInstancedObjectProgFull(),
                DrawInstancedObjectProgCutout(), DrawInstancedObjectProgFullCutout(),
                tile_index_tex_, instanced_object_model_buf_,
                instanced_object_wind_dir_blow_buf_,
                instanced_object_wind_params_buf_, instanced_object_tint0_buf_,
                instanced_object_tint1_buf_, instanced_object_tint_enabled_buf_);
        }
    }

    if (!cmds.object3d.empty() || !cmds.triangle3d.empty() || !cmds.strip3d.empty() ||
        !cmds.line3d.empty() || !cmds.text3d.empty()) {
        ScopedPass object3d_timer(this, PassId::kObject3d);
        for (const auto& [type, idx] : cmds.order) {
            switch (type) {
                case DrawCommandType::kTriangle3D: {
                    CHECK_GE(idx, 0);
                    CHECK_LT(idx, static_cast<int>(cmds.triangle3d.size()));
                    Primitives3DRenderer::DrawTriangle3D(
                        cmds.triangle3d[idx], stream_vbo_, Solid3DProg(), mvp_);
                    break;
                }
                case DrawCommandType::kStrip3D: {
                    CHECK_GE(idx, 0);
                    CHECK_LT(idx, static_cast<int>(cmds.strip3d.size()));
                    Primitives3DRenderer::DrawStrip3D(
                        cmds.strip3d[idx], strip_vbo_, Solid3DProg(), mvp_);
                    break;
                }
                case DrawCommandType::kLine3D: {
                    CHECK_GE(idx, 0);
                    CHECK_LT(idx, static_cast<int>(cmds.line3d.size()));
                    Primitives3DRenderer::DrawLine3D(
                        cmds.line3d[idx], stream_vbo_, Solid3DProg(), mvp_);
                    break;
                }
                case DrawCommandType::kText3D: {
                    CHECK_GE(idx, 0);
                    CHECK_LT(idx, static_cast<int>(cmds.text3d.size()));
                    // 3D 文本：世界空间 quad + 字形 atlas（无光照纯色，参与深度测试）。
                    //
                    // 像素/米 换算：用 anchor 处的换算比（与用户用 PixelsPerMeterAt()
                    // 自行换算时同一个公式），用于**选字形光栅化精度**——字在屏上
                    // 该多大，就按多大的像素高质量光栅化。
                    // 注意：若 anchor 在相机前方不成立（在相机平面/后方），
                    // PixelsPerMeterAt 会 crash；但那种位置根本不可见，crash 是
                    // 正向的信号（不静默猜一个值）。
                    const Text3DCommand& t3 = cmds.text3d[idx];
                    const float ppm = jpov::PixelsPerMeterAt(
                        t3.anchor, cmds.camera, fbo_h);
                    font_renderer_.DrawText3D(t3, ppm, stream_vbo_,
                                              Text3DProg(), mvp_);
                    break;
                }
                case DrawCommandType::kObject3D: {
                    CHECK_GE(idx, 0);
                    CHECK_LT(idx, static_cast<int>(cmds.object3d.size()));
                    const Object3DCommand& obj = cmds.object3d[idx];

                    // 3D 内容绘制保持纯净：高亮由独立的 DrawHighlightPass 在 3D 内容全部
                    // 画完后统一叠加（见 Render()）。此处不掺任何 stencil 状态，DrawObject3D
                    // 只负责本体着色。
                    Object3DRenderer::DrawObject3D(obj, cmds,
                        mesh_mgr_, texture_mgr_, shader_mgr_, mvp_,
                        DrawObject3DProg(), DrawObject3DProgFull(),
                        DrawObject3DProgCutout(), DrawObject3DProgFullCutout(),
                        tile_index_tex_);
                    break;
                }
                default:
                    break;
            }
        }
    }

    if (!cmds.skinned_mesh.empty()) {
        ScopedPass skeleton_timer(this, PassId::kSkeleton);
        for (const auto& [type, idx] : cmds.order) {
            if (type != DrawCommandType::kSkinnedMesh) continue;
            CHECK_GE(idx, 0);
            CHECK_LT(idx, static_cast<int>(cmds.skinned_mesh.size()));
            const SkinnedMeshCommand& sm = cmds.skinned_mesh[idx];
            DrawSkinnedMeshCommand(sm, cmds, fbo_w, fbo_h);
        }
    }
}

// ---- DrawShadowPass ----
// 太阳阴影 pass（CSM）：当 cmds.sun 有值时，把场景里所有 Object3D 从太阳正交视角
// 按级联渲染进各段阴影纹理（只写光空间 ndc.z），供主 pass 的 PBR shader 采样做 PCF。
//
// 每段：取相机在该级联 near~far 之间的视锥切片，求其**包围球**（球心在相机轴上），
// 再把球心在光源 right/up 轴上的**世界投影量化到纹素整数倍**（texel snapping）后，
// 用「snap 后的球心 ± 半径」定该段正交投影范围。这样每段 shadow map 只覆盖 "这一段
// 视锥的近邻"，而非全场景 —— 近段高分辨率、远段低分辨率（CSM 核心）。
//
// 为什么用包围球 + snap（而不是光空间 AABB）：球半径只由切片 near/far/fov/aspect
// 决定、**不随相机旋转变化** ⟹ 单纹素世界尺寸恒定 ⟹ 量化球心后纹素网格才真正 world
// 对齐、影缘不抖。AABB 的 span 会随相机旋转连续变化，纹素尺寸跟着漂，snap 也压不住
// shimmer（见下方 x/y 计算的详细注释）。
//
// world_up 固定为 y 轴正向 (0,1,0)；若光方向与它平行（太阳正顶），lookAt 的
// cross(fwd,up) 退化 —— 只补一个极小水平 epsilon 保持基连续，**不偏置光方向本身**
//（偏置会让影子方向偏离真实光照方向，见函数内的详细说明）。
void Renderer::DrawShadowPass(const RenderCommandList& cmds, const DirectionalLight& sun) {
    if (cmds.object3d.empty() && cmds.instanced_object.empty()) return;

    const int cascade_count = shadow_cfg_.cascade_count;
    CHECK_GT(cascade_count, 0);
    CHECK_EQ(shadow_fbos_.size(), static_cast<size_t>(cascade_count));

    // 光传播方向归一化。
    //
    // ⚠️ 光的 view 用 BuildLookAt(eye, cam, world_up=(0,1,0))；当光方向与 world_up
    // 平行（太阳正顶）时 cross(fwd, up)→0，BuildLookAt 的兜底 side=(1,0,0) 会让
    // 光的基在穿过垂直时 **90° 跳变**（不连续 → 正交盒朝向/纹素网格跟着跳）。
    // 解法：保证方向**永不与 world_up 平行** —— 仅在水平分量过小时补一个极小
    // epsilon（≈0.0057°，**不改变实际光照方向**），保持基连续。
    //
    // 2026-09-17 修（原实现的 hack）：旧代码用 `if (|dir.y|>0.98) dir=(0.1,±1,z)`，
    //   即 11.5° 阈值 + 5.7° 大偏置，三宗罪：
    //     ① 影子投射方向偏离真实光照方向达 5.7°（2m 高物体 ≈20cm 偏移）；
    //     ② 给平坦地面引入虚假深度梯度 → 自阴影 acne 的根源；
    //     ③ 阈值处（仰角 78.5°）本身还有一次跳变。
    constexpr float kEpsNorm = 1e-8f;              // 零长度向量兜底
    constexpr float kMinLightHorizontal = 1e-4f;   // ≈0.0057°，仅维持基可逆/连续
    Vec3f dir(sun.direction.x(), sun.direction.y(), sun.direction.z());
    float dlen = std::sqrt(dir.x()*dir.x() + dir.y()*dir.y() + dir.z()*dir.z());
    if (dlen < kEpsNorm) { dir = Vec3f(0.0f, -1.0f, 0.0f); dlen = 1.0f; }
    dir = Vec3f(dir.x()/dlen, dir.y()/dlen, dir.z()/dlen);
    {
        const float hlen = std::sqrt(dir.x()*dir.x() + dir.z()*dir.z());
        if (hlen < kMinLightHorizontal) {
            float hx = dir.x();
            float hz = dir.z();
            if (hlen > kEpsNorm) {
                const float s = kMinLightHorizontal / hlen;   // 保持原水平方位
                hx *= s;
                hz *= s;
            } else {
                hx = kMinLightHorizontal;                     // 完全垂直：任选方位
                hz = 0.0f;
            }
            const float nd = std::sqrt(hx*hx + dir.y()*dir.y() + hz*hz);
            dir = Vec3f(hx/nd, dir.y()/nd, hz/nd);
        }
    }

    const Vec3f world_up(0.0f, 1.0f, 0.0f);  // y-up 世界

    // 光源 view 矩阵：正交投影下成像只由方向决定，眼睛沿光反向退 kLightDist。
    // kLightDist 由「阴影总距离」推导，不用魔数：阴影关心的区域都在相机
    // shadow_dist 以内，眼退到 2×该距离即可保证全部落在眼前方（不被 near 裁掉）。
    // （原来写死 200：场景比 200m 更高/更大时，靠光侧的物体会落到眼后方被裁 → 丢影。）
    const float shadow_dist = shadow_cfg_.cascade_ranges[cascade_count - 1];
    const float kLightDist = 2.0f * shadow_dist;
    const Vec3f camera_pos = {
        cmds.camera.position.x(), cmds.camera.position.y(), cmds.camera.position.z()
    };
    Vec3f eye = camera_pos - Vec3f(dir.x(), dir.y(), dir.z()) * kLightDist;
    float view[16];
    BuildLookAt(eye, camera_pos, world_up, view);

    // 线性深度矩阵：DepthProj * view。DepthProj 使 (DepthProj*view*pos).z = fwd·(pos-target)
    //   = 沿光轴、以主视锥中心为 0 的线性深度（米），“越大=越深（远离光）”。
    // 推导：view.z = fwd·(eye-pos)（光空间 view 的 z），d_center = view.z(target)；
    //   DepthProj = diag(1,1,-1,1) + z 平移 +d_center ⇒ 输出 z = -(view.z)+d_center = fwd·(pos-target)。
    // depth 0 点=相机 target；两端（depth pass 存、主 pass 比）同一矩阵、不经 near/far 归一化。
    // 所有级联共用（view 与 d_center 相同）。
    const Vec3f focus = { cmds.camera.target.x(), cmds.camera.target.y(), cmds.camera.target.z() };
    const float d_center = view[2]*focus.x() + view[6]*focus.y()
                         + view[10]*focus.z() + view[14];
    {   // DepthProj（列主序）：z 取反(-1) + 平移(+d_center) → 输出 z = d_center - view.z
        float depth_proj[16] = {1,0,0,0, 0,1,0,0, 0,0,-1,0, 0,0,d_center,1};
        float dvp[16];
        RendererMat4Mul(depth_proj, view, dvp);
        for (int cc = 0; cc < ShadowConfig::kMaxCascades; ++cc) {
            for (int k = 0; k < 16; ++k) shadow_depth_vp_[cc][k] = dvp[k];
        }
    }

    const unsigned int shadow_prog = ShadowProg();
    const unsigned int shadow_prog_cutout = ShadowProgCutout();

    // 相机透视投影参数：fov + aspect（用于展开视锥角点）、near（首段）、
    // 各级联 far（cascade_ranges）。
    const float aspect = static_cast<float>(cmds.camera.fbo_3d_width_ > 0
            ? cmds.camera.fbo_3d_width_
            : 1280.0f)
        / static_cast<float>(cmds.camera.fbo_3d_height_ > 0
            ? cmds.camera.fbo_3d_height_
            : 720.0f);
    const float fov_rad = cmds.camera.fov * 3.14159265358979323846f / 180.0f;

    float prev_far = cmds.camera.near;

    for (int c = 0; c < cascade_count; ++c) {
        const float near_i = prev_far;
        const float far_i = shadow_cfg_.cascade_ranges[c];

        // 该级联相机视锥切片：相机朝向 +fwd，切片从 near 平面延伸到 far 平面。
        // 切片关于相机轴对称 ⟹ 包围球球心在轴上，故只需轴向量 fwd 与近/远面半宽高。
        //   fwd = normalize(target - position)
        Vec3f fwd = {
            cmds.camera.target.x() - cmds.camera.position.x(),
            cmds.camera.target.y() - cmds.camera.position.y(),
            cmds.camera.target.z() - cmds.camera.position.z()
        };
        float fl = std::sqrt(fwd.x()*fwd.x() + fwd.y()*fwd.y() + fwd.z()*fwd.z());
        if (fl < 1e-8f) fwd = Vec3f(0.0f, 0.0f, -1.0f); else fwd = Vec3f(fwd.x()/fl, fwd.y()/fl, fwd.z()/fl);
        // 半高度 h = tan(fov/2) * dist；半宽 w = h * aspect（切片在近/远面处）。
        const float tan_half = std::tan(fov_rad * 0.5f);
        const float h_near = tan_half * near_i;
        const float h_far  = tan_half * far_i;
        const float w_near = h_near * aspect;
        const float w_far  = h_far * aspect;

        // 正交盒 x/y = 仅该级联相机视锥**切片的包围球**（与场景内容无关）。
        // 依据：正交投影下，caster 能对切片内片元投影 ⟺ 其光空间横向位置落在切片
        // 横向投影范围内。横向不在范围内的物体，其影子横向也不可能落在切片内，
        // 故无需（也不应）并入任何物体 AABB —— 那会让单个大物体（如 300m 地面）
        // 把整级联正交盒撑爆，近密远疏失效（2026-09-17 修正）。
        //
        // 切片（截锥）关于相机轴对称 ⟹ 包围球球心在轴上。令近/远面半对角为
        // d_near / d_far，切片沿轴长 L = far_i - near_i；球心距近面 z 处，球半径平方 = 
        // max(d_near²+z², d_far²+(L−z)²)。令两者相等解得最优 z（夹到 [0,L]，切片在
        // 近端收敛为锥尖时最优 z 会落到远面）。
        const float d_near = std::sqrt(w_near*w_near + h_near*h_near);  // 近面半对角
        const float d_far  = std::sqrt(w_far *w_far  + h_far *h_far);   // 远面半对角
        const float slice_len = far_i - near_i;
        float z_center = 0.0f;
        if (slice_len > 1e-6f) {
            z_center = (d_far*d_far - d_near*d_near + slice_len*slice_len)
                       / (2.0f * slice_len);
        }
        z_center = std::max(0.0f, std::min(slice_len, z_center));
        const Vec3f sphere_c = camera_pos + fwd * (near_i + z_center);
        // 半径取近/远角点到球心的**较大者**：z 被夹到 [0,L] 边界时两式不再相等
        // （例如首段 near≈0、切片在远端张得最开 ⇒ 球心夹到远面，半径应由远角点定，
        // 否则球装不下切片 → 切角跑到盒外被裁掉）。
        const float r_near = std::sqrt(d_near*d_near + z_center*z_center);
        const float r_far  = std::sqrt(d_far*d_far
                             + (slice_len - z_center)*(slice_len - z_center));
        const float sphere_r = std::max(r_near, r_far);

        if (sphere_r < 1e-5f || slice_len < 1e-5f) {
            // 退化的级联（如首段 near 极近导致切片近似一点），给最小范围。
            float vp[16]; BuildOrthoProj(-1.0f, 1.0f, -1.0f, 1.0f, 0.1f, 2.0f, vp);
            RendererMat4Mul(vp, view, shadow_vp_[c]);
            shadow_texel_world_[c] = 0.0f;
            continue;
        }

        // ── texel snapping ──
        // 量化「盒 min 角 = 球心 − 盒半径」在光源 right/up 轴上的**世界投影**到纹素整数
        // 倍（floor），盒再向 + 方向延伸 2·盒半径。量化用**世界投影**（而非光空间坐标）
        // 是为了抵消光 view 的平移项 view[12/13]：眼位随相机移动，只有量化世界投影才能
        // 让纹素网格锚定世界、不逐帧滑。
        //   world_proj(p) = right·p（right = view 第 0 行 = (view[0],view[4],view[8])）
        //   光空间 lx = world_proj(p) + view[12]（view 第 0 行的平移分量）
        //
        // ⚠️ 盒半径用**放大后的半径** R = r·N/(N−2)（N = map 尺寸，r = 切片包围球半径）。
        //   为什么：min 角的 floor 会把盒往 − 推最多 1 个纹素，若盒边长仍取 2r，则 + 侧
        //   最多会短 1 个纹素 ⇒ 切片最外缘一条窄带可能越出盒被丢影。取口径：
        //     left_wp = floor((c−R)/t)·t，t = 2R/N；需 left_wp + 2R ≥ c + r。
        //     由 left_wp > c−R−t 得 left_wp + 2R > c + R(1 − 2/N)，令其 ≥ c + r
        //     ⟺ R ≥ r·N/(N−2)。取等号即可（严格覆盖）。N 很大时盒只多出 ~1 个纹素，
        //     纹素尺寸随之 +O(1/N)，可忽略。
        const float map_size = static_cast<float>(shadow_fbos_[c].size);
        const float box_r = (map_size > 2.0f)
            ? sphere_r * (map_size / (map_size - 2.0f)) : sphere_r;
        const float texel_w = 2.0f * box_r / map_size;      // 单纹素世界边长（米）
        const float c_wp_x = view[0]*sphere_c.x() + view[4]*sphere_c.y() + view[8]*sphere_c.z();
        const float c_wp_y = view[1]*sphere_c.x() + view[5]*sphere_c.y() + view[9]*sphere_c.z();
        const float left_wp   = std::floor((c_wp_x - box_r) / texel_w) * texel_w;
        const float bottom_wp = std::floor((c_wp_y - box_r) / texel_w) * texel_w;
        // snap 后的世界投影 → 光空间坐标（+ view 平移项），供 BuildOrthoProj。
        const float left   = left_wp            + view[12];
        const float right  = left_wp + 2.0f*box_r + view[12];
        const float bottom = bottom_wp          + view[13];
        const float top    = bottom_wp + 2.0f*box_r + view[13];
        // 正交 near/far：只需覆盖「眼→整个阴影纵深」。被比较的深度来自
        // uShadowDepthVP（线性米，与这里无关），故 near/far 只影响裁剪 —— 取宽裕值
        // 即可，无需魔数。（原为 0.1 / 10000 两个写死的数。）
        const float near_dist = 0.0f;
        const float far_dist  = 2.0f * kLightDist;   // 覆盖眼前 4×shadow_dist

        float proj[16];
        BuildOrthoProj(left, right, bottom, top, near_dist, far_dist, proj);
        RendererMat4Mul(proj, view, shadow_vp_[c]);

        // 该级联单纹素的世界覆盖边长（米）：盒跨度 = 2·盒半径，故 = 2·box_r/map 尺寸。
        // 供 shader 自动推导深度偏置，见 ShadowConfig::cascade_bias。
        shadow_texel_world_[c] = texel_w;

        // 渲第 c 段：绑定对应 FBO + viewport，清屏，画所有投射物体。
        const CascadeFBO& fb = shadow_fbos_[c];
        glBindFramebuffer(GL_FRAMEBUFFER, fb.fbo);
        glViewport(0, 0, fb.size, fb.size);

        glEnable(GL_DEPTH_TEST);
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_LESS);   // 阴影是正交投影，不受相机 reversed-Z 影响
        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        glFrontFace(GL_CCW);

        // 清颜色为“最深”哨兵：线性深度越大=越深（远离光）。无遮挡格清新深，
        // 使任何可见 cur<=clear → 判受照。用有限远哨兵 1e5 m（>> 阴影纵深：
        // far_dist = 4*shadow_dist ≤ 11200m），不再用 1e16（float32 下与真实深度
        // 相差过大，曾配合 GL_LINEAR 时把哨兵混进邻域造成漏光）。
        constexpr float kShadowDepthClear = 1.0e5f;
        glClearColor(kShadowDepthClear, kShadowDepthClear, kShadowDepthClear, 1.0f);
        glClearDepth(1.0);   // 阴影深度缓冲仍是标准近小远大，清 1.0（最远）
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        for (const auto& o : cmds.object3d) {
            if (!o.casts_shadow) {
                continue;   // 只当接收面（如地面）：不写 shadow map，避免脚边 PCF 采到它
            }
            Object3DRenderer::DrawObject3DShadow(o, mesh_mgr_, texture_mgr_, shader_mgr_,
                                                 shadow_vp_[c], shadow_depth_vp_[c],
                                                 shadow_prog, shadow_prog_cutout);
        }
        // 静态实例同样从光空间画深度（instanced shadow program）。
        for (const auto& io : cmds.instanced_object) {
            InstancedObjectRenderer::DrawInstancedObjectShadow(
                io, mesh_mgr_, texture_mgr_, shader_mgr_,
                shadow_vp_[c], shadow_depth_vp_[c], InstancedShadowProg(),
                InstancedShadowProgCutout(), instanced_object_model_buf_,
                instanced_object_wind_dir_blow_buf_, instanced_object_wind_params_buf_);
        }
        // 蒙皮实例同样从光空间画深度（skinned shadow program）。
        for (const auto& s : cmds.skinned_mesh) {
            SkeletonManager* skel = GetSkeleton(s.skeleton_id);
            CHECK(skel != nullptr) << "阴影 pass: skeleton_id " << s.skeleton_id
                                   << " 未注册";
            SkeletonRenderer::DrawSkinnedMeshShadow(
                s, mesh_mgr_, texture_mgr_, shader_mgr_, skel->gpu_handles(),
                skel->pose_count(),
                shadow_vp_[c], shadow_depth_vp_[c], SkinnedShadowProg(),
                SkinnedShadowProgCutout(),
                instance_model_buf_, instance_pose_ids_buf_, instance_misc_buf_,
                instance_partial_buf_, instance_partial_lag_buf_, instance_pos_lag_buf_);
        }

        prev_far = far_i;
    }

    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
}

// 拾取（color-ID）pass。cmds.pick.enabled 时调用：把所有 picking_id>0 的物体
// 用纯色 ID shader 画进一个自管理的小 RGBA8 FBO（带 depth，resolve 前景），
void Renderer::EnsureSsrAttrFBO(int w, int h) {
    if (ssr_attr_fbo_ != 0 && ssr_attr_w_ == w && ssr_attr_h_ == h &&
        ssr_attr_depth_tex_ == depth_tex_hdr_) {
        return;
    }
    if (ssr_attr_fbo_ != 0) {
        glDeleteFramebuffers(1, &ssr_attr_fbo_);
        ssr_attr_fbo_ = 0;
    }
    if (ssr_attr_tex_ != 0) {
        glDeleteTextures(1, &ssr_attr_tex_);
        ssr_attr_tex_ = 0;
    }
    if (ssr_attr_mat_tex_ != 0) {
        glDeleteTextures(1, &ssr_attr_mat_tex_);
        ssr_attr_mat_tex_ = 0;
    }
    CHECK_NE(depth_tex_hdr_, 0u) << "SSR 属性 pass 复用 HDR FBO 的深度纹理，它还没建";

    auto make_attr_tex = [&](unsigned int* tex) {
        glGenTextures(1, tex);
        glBindTexture(GL_TEXTURE_2D, *tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, 0);
    };
    make_attr_tex(&ssr_attr_tex_);          // 附件0：视空间法线 + 掩码
    make_attr_tex(&ssr_attr_mat_tex_);      // 附件1：F0 + roughness（逐像素材质）

    glGenFramebuffers(1, &ssr_attr_fbo_);
    GLint prev_fbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, ssr_attr_fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ssr_attr_tex_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D,
                           ssr_attr_mat_tex_, 0);
    // 深度附件**复用** HDR FBO 的那张深度纹理：只读它做 LEQUAL 测试（glDepthMask(GL_FALSE)），
    // 所以属性 pass 只会写"真正可见的那一层表面"，不会把被挡住的背面也写进去。
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth_tex_hdr_, 0);
    const GLenum bufs[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glDrawBuffers(2, bufs);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE))
        << "SSR 属性 FBO 不完整（" << w << "×" << h << "）";
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));

    ssr_attr_w_ = w;
    ssr_attr_h_ = h;
    ssr_attr_depth_tex_ = depth_tex_hdr_;
}

bool Renderer::DrawSsrAttrPass(const RenderCommandList& cmds, int w, int h,
                              bool need_for_source) {
    bool any_reflector = false;
    for (const Object3DCommand& o : cmds.object3d) {
        if (o.ssr_reflector) {
            any_reflector = true;
            break;
        }
    }
    // 蒙皮反射体（曲面镜面：镜面皮肤的人）也算 —— 2026-10-31 起属性 pass 覆盖蒙皮。
    if (!any_reflector) {
        for (const SkinnedMeshCommand& sm : cmds.skinned_mesh) {
            if (sm.ssr_reflector) {
                any_reflector = true;
                break;
            }
        }
    }
    if (!any_reflector && !need_for_source) {
        // 本帧没有反射体（场景 0/2，或用户刚把镜面地板关掉）：**整条 SSR 链路必须一起
        // 跳过**，不能只跳过这一趟。否则：
        //   · 首帧：ssr_attr_tex_ 还是 0 ⇒ SsrOpaqueReflection::Render 的
        //     CHECK_NE(in.attr_tex, 0u) 直接 FATAL（开 SSR 切场景就崩）；
        //   · 非首帧：属性纹理是上一帧的残留 ⇒ 合成层按旧的反射体 mask 叠 SSR，
        //     把上一帧的倒影贴在别的地方。
        return false;
    }
    EnsureSsrAttrFBO(w, h);

    GLint prev_fbo = 0;
    GLint prev_viewport[4] = {0, 0, 0, 0};
    GLint prev_program = 0;
    GLint prev_depth_mask = GL_TRUE;
    GLint prev_depth_func = GL_LESS;
    const GLint prev_depth_test = glIsEnabled(GL_DEPTH_TEST);
    const GLint prev_blend = glIsEnabled(GL_BLEND);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_VIEWPORT, prev_viewport);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_program);
    glGetIntegerv(GL_DEPTH_WRITEMASK, &prev_depth_mask);
    glGetIntegerv(GL_DEPTH_FUNC, &prev_depth_func);

    glBindFramebuffer(GL_FRAMEBUFFER, ssr_attr_fbo_);
    glViewport(0, 0, w, h);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);   // 两个颜色附件一起清（清屏作用于所有 draw buffer）
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);   // reversed-Z：near=1、far=0，nearest-or-equal 通过（原 GL_LEQUAL）
    glDepthMask(GL_FALSE);   // 只测不写：HDR 的深度缓冲必须保持原样给后面的 pass 用

    // 世界 → 视空间（mat3）：属性纹理里存的是**视空间**法线（SSR 的约定，见 ssr_renderer.h）。
    float view[16];
    BuildLookAt(cmds.camera.position, cmds.camera.target, cmds.camera.up, view);
    const float world_to_view[9] = {view[0], view[1], view[2], view[4], view[5],
                                    view[6], view[8], view[9], view[10]};

    const unsigned int prog = ssr_opaque_reflection_.attr_program();
    glUseProgram(prog);
    glUniformMatrix3fv(glGetUniformLocation(prog, "uWorldToView"), 1, GL_FALSE, world_to_view);
    // 2026-10-30 起本 pass 画**所有** object3d（不只反射体）：SSR 的命中面朝向判据需要
    // **遮挡物**的视空间法线（桌子/柱子不是反射体，但射线会撞到它们），而 .a 只用来告诉
    // 合成层"这一格要不要叠 SSR"。
    //
    // 镂空材质（alpha_mode == kMask）走**带 discard 的变体**：否则属性 pass 会在被主 pass
    // 丢掉的透明区域也写一遍法线（深度 LEQUAL 会放行更近的片元），把那片不存在的几何
    // 写进朝向判据的输入里（2026-11-01）。
    const unsigned int prog_cutout = ssr_opaque_reflection_.attr_cutout_program();
    // uniform location 只在 Init 后查一次就够（每帧每物体查一次 glGetUniformLocation
    // 是驱动里的字符串查找，物体多时很贵）。uWorldToView 每帧只变一次 ⇒ 两个 program 各传一次。
    const unsigned int attr_progs[2] = {prog, prog_cutout};
    GLint loc_world_to_view[2] = {0, 0};
    GLint loc_is_reflector[2] = {0, 0};
    // 逐像素材质（附件 1）：F0 的来源。base_color 走常量（镂空变体另外用纹理色覆盖）。
    GLint loc_base_color[2] = {0, 0};
    GLint loc_metallic[2] = {0, 0};
    GLint loc_roughness[2] = {0, 0};
    for (int i = 0; i < 2; ++i) {
        loc_world_to_view[i] = glGetUniformLocation(attr_progs[i], "uWorldToView");
        loc_is_reflector[i] = glGetUniformLocation(attr_progs[i], "uAttrIsReflector");
        loc_base_color[i] = glGetUniformLocation(attr_progs[i], "uAttrBaseColor");
        loc_metallic[i] = glGetUniformLocation(attr_progs[i], "uAttrMetallic");
        loc_roughness[i] = glGetUniformLocation(attr_progs[i], "uAttrRoughness");
        glUseProgram(attr_progs[i]);
        glUniformMatrix3fv(loc_world_to_view[i], 1, GL_FALSE, world_to_view);
    }
    int cur_prog = -1;
    float last_is_reflector[2] = {-1.0f, -1.0f};   // 无效值：保证第一件物体一定上传一次
    for (const Object3DCommand& o : cmds.object3d) {
        const bool cutout = (o.material.alpha_mode == AlphaMode::kMask);
        const int which = cutout ? 1 : 0;
        if (which != cur_prog) {
            glUseProgram(attr_progs[which]);
            cur_prog = which;
        }
        const float is_reflector = o.ssr_reflector ? 1.0f : 0.0f;
        if (is_reflector != last_is_reflector[which]) {
            glUniform1f(loc_is_reflector[which], is_reflector);
            last_is_reflector[which] = is_reflector;
        }
        // 材质三项逐物体上传（与主 pass 同一份 PBRMaterial）。
        // 为什么不在属性 pass 里只画反射体：合成层的 env 项要按**该像素自己的** F0 重算，
        // 而反射体旁边的非反射体虽然 mask=0 不会被合成层用到，成本也只多 3 次 uniform。
        glUniform3f(loc_base_color[which], o.material.base_color.r, o.material.base_color.g,
                    o.material.base_color.b);
        glUniform1f(loc_metallic[which], o.material.metallic);
        glUniform1f(loc_roughness[which], o.material.roughness);
        // 与主 pass 用同一个 mvp（含 model），只换 FS：写法线 + 掩码。
        Object3DRenderer::DrawObject3DSelected(o, mesh_mgr_, texture_mgr_, mvp_,
                                               attr_progs[which], attr_progs[which],
                                               /*pick_id_map=*/nullptr);
    }

    // ── 蒙皮反射体（曲面）──
    // VS 复用蒙皮主 pass 的 kSkinnedVs（已输出 vWorldNormal），只换 FS ⇒ 法线来自**真实
    // 的曲面**，不再是"每件一套平面"。仍然只测不写深度 ⇒ 只写可见的那一层。
    if (!cmds.skinned_mesh.empty()) {
        const unsigned int prog_sk = ssr_opaque_reflection_.attr_skinned_program();
        glUseProgram(prog_sk);
        glUniformMatrix3fv(glGetUniformLocation(prog_sk, "uWorldToView"), 1, GL_FALSE,
                           world_to_view);
        const GLint loc_sk_reflector = glGetUniformLocation(prog_sk, "uAttrIsReflector");
        const GLint loc_sk_base_color = glGetUniformLocation(prog_sk, "uAttrBaseColor");
        const GLint loc_sk_metallic = glGetUniformLocation(prog_sk, "uAttrMetallic");
        const GLint loc_sk_roughness = glGetUniformLocation(prog_sk, "uAttrRoughness");
        for (const SkinnedMeshCommand& sm : cmds.skinned_mesh) {
            if (!sm.ssr_reflector) {
                continue;
            }
            SkeletonManager* skel = GetSkeleton(sm.skeleton_id);
            CHECK(skel != nullptr) << "SSR 属性 pass: skeleton_id " << sm.skeleton_id
                                   << " 未注册";
            glUniform1f(loc_sk_reflector, 1.0f);
            glUniform3f(loc_sk_base_color, sm.material.base_color.r, sm.material.base_color.g,
                        sm.material.base_color.b);
            glUniform1f(loc_sk_metallic, sm.material.metallic);
            glUniform1f(loc_sk_roughness, sm.material.roughness);
            SkeletonRenderer::DrawSkinnedMesh(
                sm, cmds, mesh_mgr_, texture_mgr_, shader_mgr_, mvp_, prog_sk, prog_sk,
                skel->gpu_handles(), skel->pose_count(), instance_model_buf_,
                instance_pose_ids_buf_, instance_misc_buf_, instance_partial_buf_,
                instance_partial_lag_buf_, instance_pos_lag_buf_);
        }
    }

    glDepthMask(static_cast<GLboolean>(prev_depth_mask));
    glDepthFunc(static_cast<GLenum>(prev_depth_func));
    if (prev_depth_test == 0) {
        glDisable(GL_DEPTH_TEST);
    }
    if (prev_blend != 0) {
        glEnable(GL_BLEND);
    }
    glUseProgram(static_cast<GLuint>(prev_program));
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
    glViewport(prev_viewport[0], prev_viewport[1], prev_viewport[2], prev_viewport[3]);
    return true;
}

// 读回光标像素解码成 picking_id → last_pick_。
void Renderer::DrawPickingPass(const RenderCommandList& cmds, int fbo_w, int fbo_h,
                               float vp_x, float vp_y, float vp_w, float vp_h) {
    // 有任何可拾取物体才跑：三大 renderer 里任一有 picking_id>0 即可。
    //   object3d 看命令级；蒙皮 / 静态实例看逐实例。都没有 → 判未命中，不建 FBO 不画（零成本）。
    bool has_pickable = false;
    for (const auto& o : cmds.object3d) {
        if (o.picking_id > 0) { has_pickable = true; break; }
    }
    if (!has_pickable) {
        for (const auto& s : cmds.skinned_mesh) {
            for (const auto& inst : s.instances) {
                if (inst.picking_id > 0) { has_pickable = true; break; }
            }
            if (has_pickable) break;
        }
    }
    if (!has_pickable) {
        for (const auto& io : cmds.instanced_object) {
            for (const auto& inst : io.instances) {
                if (inst.picking_id > 0) { has_pickable = true; break; }
            }
            if (has_pickable) break;
        }
    }
    if (!has_pickable) {
        last_pick_.hit = false;
        last_pick_.picking_id = 0;
        return;
    }

    // ---- 自管理 pick FBO（RGBA8 颜色 + depth renderbuffer），尺寸 = 3D FBO ----
    // 单采样 1×：拾取写的是整数 id，不能被过滤/平均（会串味），故独立单采样 FBO。
    if (pick_fbo_w_ != fbo_w || pick_fbo_h_ != fbo_h || pick_fbo_ == 0) {
        if (pick_fbo_) {
            glDeleteFramebuffers(1, &pick_fbo_);
            glDeleteTextures(1, &pick_tex_);
            glDeleteRenderbuffers(1, &pick_depth_rb_);
        }
        glGenTextures(1, &pick_tex_);
        glBindTexture(GL_TEXTURE_2D, pick_tex_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, fbo_w, fbo_h, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glBindTexture(GL_TEXTURE_2D, 0);

        glGenRenderbuffers(1, &pick_depth_rb_);
        glBindRenderbuffer(GL_RENDERBUFFER, pick_depth_rb_);
        // D32F（2026-12-20 reversed-Z）：pick pass 已走 reversed-Z + GL_GREATER，
        // 深度附件同步升级为 32 位浮点（与 3D/HDR 深度一致）。
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, fbo_w, fbo_h);
        glBindRenderbuffer(GL_RENDERBUFFER, 0);

        glGenFramebuffers(1, &pick_fbo_);
        glBindFramebuffer(GL_FRAMEBUFFER, pick_fbo_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, pick_tex_, 0);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                                  GL_RENDERBUFFER, pick_depth_rb_);
        GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        CHECK_EQ(status, GL_FRAMEBUFFER_COMPLETE) << "pick FBO failed, status=" << status;
        pick_fbo_w_ = fbo_w;
        pick_fbo_h_ = fbo_h;
    }

    // ---- 画 color-ID pass ----
    glBindFramebuffer(GL_FRAMEBUFFER, pick_fbo_);
    glViewport(0, 0, fbo_w, fbo_h);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_GREATER);   // reversed-Z
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);
    glDisable(GL_BLEND);

    // 背景 = 白（0xFFFFFF ≥ kPickIdMax，解码后必判「未命中」）。用白而非黑：internal id 从 0 起，
    // 黑(0) 是**合法 id**（object3d 段第一个可拾取物体），不能当背景。
    glClearColor(1.0f, 1.0f, 1.0f, 1.0f);
    glClearDepth(0.0);   // reversed-Z：深度清 0（= 最远）
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    float mvp[16];
    Primitives3DRenderer::BuildMVP(cmds.camera, fbo_w, fbo_h, mvp);

    // 每帧重建三张 internal id → 用户 picking_id 映射表（分区见 render_command.h 的 kPickIdBase*）。
    pick_table_object3d_.clear();
    pick_table_skinned_.clear();
    pick_table_instanced_.clear();

    // ---- 三大 renderer 各画各的（各写自己的 id 段），共享同一张 pick FBO ----
    for (const auto& o : cmds.object3d) {
        if (o.picking_id == 0) continue;   // 不可拾取物体不参与
        Object3DRenderer::DrawObject3DSelected(o, mesh_mgr_, texture_mgr_, mvp,
                                              PickObject3DProg(), PickObject3DCutoutProg(),
                                              &pick_table_object3d_);
    }
    for (const auto& s : cmds.skinned_mesh) {
        bool any_pickable = false;
        for (const auto& inst : s.instances) {
            if (inst.picking_id > 0) { any_pickable = true; break; }
        }
        if (!any_pickable) continue;
        SkeletonManager* skel = GetSkeleton(s.skeleton_id);
        CHECK(skel != nullptr) << "DrawPickingPass: skeleton_id " << s.skeleton_id
                               << " 未注册（需先 RegisterSkeleton）";
        SkeletonRenderer::DrawSkinnedMeshSelected(
            s, mesh_mgr_, texture_mgr_, mvp,
            PickSkinnedProg(), PickSkinnedCutoutProg(),
            skel->gpu_handles(), skel->pose_count(),
            &pick_table_skinned_,
            instance_model_buf_, instance_pose_ids_buf_, instance_misc_buf_,
            instance_partial_buf_, instance_partial_lag_buf_, instance_pos_lag_buf_);
    }
    for (const auto& io : cmds.instanced_object) {
        bool any_pickable = false;
        for (const auto& inst : io.instances) {
            if (inst.picking_id > 0) { any_pickable = true; break; }
        }
        if (!any_pickable) continue;
        InstancedObjectRenderer::DrawInstancedObjectSelected(
            io, mesh_mgr_, texture_mgr_, mvp,
            PickInstancedProg(), PickInstancedCutoutProg(),
            &pick_table_instanced_, instanced_object_model_buf_,
            instanced_object_wind_dir_blow_buf_, instanced_object_wind_params_buf_);
    }

    // ---- 窗口像素坐标 → 3D FBO 像素（GL 左下原点）----
    // 语义：screen_x/y 是窗口像素（左上原点，与 InputSnapshot 一致，由调用方
    // 传入生效的 viewport（vp_x/y/w/h，含“viewport 全 0 时默认全窗口”的回退）。
    // 先把窗口坐标投影到 viewport，再映射到 3D FBO 分辨率。
    const float u = (vp_w > 0.0f) ? (cmds.pick.screen_x - vp_x) / vp_w : 0.0f;
    const float v = (vp_h > 0.0f) ? (cmds.pick.screen_y - vp_y) / vp_h : 0.0f;
    // clamp 到 [0,1]，越界命中背景
    int px = static_cast<int>(std::clamp(u, 0.0f, 1.0f) * static_cast<float>(fbo_w));
    int py_top = static_cast<int>(std::clamp(v, 0.0f, 1.0f) * static_cast<float>(fbo_h));
    px = std::clamp(px, 0, fbo_w - 1);
    py_top = std::clamp(py_top, 0, fbo_h - 1);
    const int py = fbo_h - 1 - py_top;   // 翻转到 GL 左下原点

    unsigned char pix[4] = {255, 255, 255, 255};
    glReadPixels(px, py, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pix);

    const uint32_t internal =
        static_cast<uint32_t>(pix[0]) |
        (static_cast<uint32_t>(pix[1]) << 8) |
        (static_cast<uint32_t>(pix[2]) << 16);

    // 背景白 / 越界（internal >= kPickIdMax）→ 未命中；否则按分区选表，查回用户 picking_id。
    //   注意：internal id 是**致密递增**的编号，不是用户 id；hit 取决于表项是否非 0。
    last_pick_.hit = false;
    last_pick_.picking_id = 0;
    if (internal < kPickIdMax) {
        const uint32_t seg = internal >> kPickIdSegmentBits;
        const uint32_t local = internal & (kPickIdSegmentSize - 1u);
        const std::vector<uint32_t>* table =
            (seg == 0) ? &pick_table_object3d_
                       : ((seg == 1) ? &pick_table_skinned_ : &pick_table_instanced_);
        const uint32_t user = (local < table->size()) ? (*table)[local] : 0u;
        last_pick_.hit = (user != 0);
        last_pick_.picking_id = user;
    }

    // 恢复 GL 状态
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
}

void Renderer::DestroyHighlightFBO() {
    if (hl_fbo_) {
        glDeleteFramebuffers(1, &hl_fbo_);
        glDeleteTextures(1, &hl_color_tex_);
        hl_fbo_ = 0; hl_color_tex_ = 0;
    }
    hl_fbo_w_ = 0; hl_fbo_h_ = 0;
    DestroyHighlightMaskFBO();
}

// 高亮剪影 mask FBO：单色（R8）纹理 + 独立 FBO，尺寸与 3D FBO 一致。
// 存被高亮物体的不扩张剪影（白=物体，黑=背景），供随后的 GPU 膨胀 pass 采样。
// 仅含 color attachment（画剪影时深度测试已关闭、不写深度，无需 depth）。
void Renderer::DestroyHighlightMaskFBO() {
    if (hl_mask_fbo_) {
        glDeleteFramebuffers(1, &hl_mask_fbo_);
        glDeleteTextures(1, &hl_mask_tex_);
        hl_mask_fbo_ = 0; hl_mask_tex_ = 0;
    }
    hl_mask_w_ = 0; hl_mask_h_ = 0;
    DestroyHighlightDilateFBO();
}

// 水平膨胀中间结果（R8）。尺寸跟随 mask；单独的 FBO 让两趟之间不产生反馈环。
void Renderer::DestroyHighlightDilateFBO() {
    if (hl_dilate_fbo_) {
        glDeleteFramebuffers(1, &hl_dilate_fbo_);
        glDeleteTextures(1, &hl_dilate_tex_);
        hl_dilate_fbo_ = 0; hl_dilate_tex_ = 0;
    }
    hl_dilate_w_ = 0; hl_dilate_h_ = 0;
}

void Renderer::EnsureHighlightDilateFBO(int w, int h) {
    if (hl_dilate_w_ == w && hl_dilate_h_ == h && hl_dilate_fbo_) return;
    if (w <= 0 || h <= 0 || w > kMaxFboDim || h > kMaxFboDim) return;
    DestroyHighlightDilateFBO();

    glGenTextures(1, &hl_dilate_tex_);
    glBindTexture(GL_TEXTURE_2D, hl_dilate_tex_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, w, h, 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);

    glGenFramebuffers(1, &hl_dilate_fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, hl_dilate_fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, hl_dilate_tex_, 0);
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    CHECK_EQ(status, GL_FRAMEBUFFER_COMPLETE)
        << "highlight dilate FBO failed, status=" << status;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    hl_dilate_w_ = w; hl_dilate_h_ = h;
}

void Renderer::EnsureHighlightMaskFBO(int w, int h) {
    if (hl_mask_w_ == w && hl_mask_h_ == h && hl_mask_fbo_) return;
    if (w <= 0 || h <= 0 || w > kMaxFboDim || h > kMaxFboDim) return;
    DestroyHighlightMaskFBO();

    glGenTextures(1, &hl_mask_tex_);
    glBindTexture(GL_TEXTURE_2D, hl_mask_tex_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, w, h, 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);

    glGenFramebuffers(1, &hl_mask_fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, hl_mask_fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, hl_mask_tex_, 0);
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    CHECK_EQ(status, GL_FRAMEBUFFER_COMPLETE) << "highlight mask FBO failed, status=" << status;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    hl_mask_w_ = w; hl_mask_h_ = h;

    // 同时确保水平膨胀中间 FBO 尺寸匹配（两趟可分离膨胀需要它）。
    EnsureHighlightDilateFBO(w, h);
}

// 高亮叠加 FBO：RGBA16F 颜色（color-only，无 depth/stencil）。新链路高亮
// 不参与深度（剪影关深度测试、画框无视深度），只需一个存叠加结果的颜色纹理。
void Renderer::EnsureHighlightFBO(int w, int h) {
    if (hl_fbo_w_ == w && hl_fbo_h_ == h && hl_fbo_) return;
    if (w <= 0 || h <= 0 || w > kMaxFboDim || h > kMaxFboDim) return;
    DestroyHighlightFBO();

    glGenTextures(1, &hl_color_tex_);
    glBindTexture(GL_TEXTURE_2D, hl_color_tex_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, 0);

    glGenFramebuffers(1, &hl_fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, hl_fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, hl_color_tex_, 0);
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    CHECK_EQ(status, GL_FRAMEBUFFER_COMPLETE) << "highlight FBO failed, status=" << status;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    hl_fbo_w_ = w; hl_fbo_h_ = h;

    // 同时确保剪影 mask FBO 尺寸匹配（GPU 膨胀 pass 需要它）。
    EnsureHighlightMaskFBO(w, h);
}

// 高亮 pass：3D 内容全部画完后执行的一个独立子步骤（与 shadow / tone map 并列）。
// 入参 fbo_w/fbo_h 为 3D FBO 尺寸。流程：
//   1) 三大 renderer 的「highlight」命令（per-command 整批高亮）画进独立单采样 R8 mask
//      （hl_mask_tex_），值=1。mask = 所有高亮物体的总并集：关深度测试与背面裁剪，
//      被遮挡/背面部分也写 1 → 后续膨胀得**整体外包络**，轮廓透过遮挡。
//   2) blit 场景 color 从 fbo_hdr_ 到单采样 hl FBO，得含 PBR 本色的底色；
//   3) **一个全屏 GPU pass**：对 mask 做 (2·outline_px+1)² 方形膨胀 ⊖ 自身 = 边缘环，
//      以边框色混合叠回 hl FBO；
//   4) 返回叠加了高亮的 hl_color_tex_，供 tone map pass 作输入。
// 取代旧的“模型空间放大副本 + stencil”方案（旧式边框相对缩放、近大远小），
// 也取代先前“CPU glReadPixels 读回 + 十字膨胀 + GL_POINTS 回填”的实现（改为纯 GPU）。
unsigned int Renderer::DrawHighlightPass(const RenderCommandList& cmds,
                                         int fbo_w, int fbo_h) {
    if (!cmds.highlight_style.has_value()) return 0;
    CHECK_GT(cmds.highlight_style->outline_px, 0) << "outline_px 必须 > 0";
    CHECK_LE(cmds.highlight_style->outline_px, kMaxHighlightOutlinePx)
        << "outline_px 超过实现上限 " << kMaxHighlightOutlinePx;
    EnsureHighlightFBO(fbo_w, fbo_h);   // 同时确保了 hl_mask_fbo_（见实现）

    // 1) 画「高亮掩膜」：三大 renderer 的「整批 highlight」命令 → 单采样 R8 mask（实心 1）。
    //    语义（与旧实现一致）：关深度测试 → 取「含遮挡的总外包络」（被挡部分也进掩膜）；
    //    关背面剔除 → 开放网格/背面朝向也覆盖，保证包络完整。
    //    复用「选中物体栅格化」= DrawXxxSelected 的 highlight 模式（pick_id_map=nullptr，
    //    不填 pick 表），只是 program 换成写常量掩膜的 kHighlightFs。
    glBindFramebuffer(GL_FRAMEBUFFER, hl_mask_fbo_);
    glViewport(0, 0, fbo_w, fbo_h);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    float mvp[16];
    Primitives3DRenderer::BuildMVP(cmds.camera, fbo_w, fbo_h, mvp);
    for (const auto& o : cmds.object3d) {
        if (!o.highlight) continue;
        Object3DRenderer::DrawObject3DSelected(o, mesh_mgr_, texture_mgr_, mvp,
            HighlightObject3DProg(), HighlightObject3DCutoutProg(), nullptr);
    }
    for (const auto& s : cmds.skinned_mesh) {
        if (!s.highlight) continue;
        SkeletonManager* skel = GetSkeleton(s.skeleton_id);
        CHECK(skel != nullptr) << "DrawHighlightPass: skeleton_id " << s.skeleton_id
                               << " 未注册（需先 RegisterSkeleton）";
        SkeletonRenderer::DrawSkinnedMeshSelected(
            s, mesh_mgr_, texture_mgr_, mvp,
            HighlightSkinnedProg(), HighlightSkinnedCutoutProg(),
            skel->gpu_handles(), skel->pose_count(), nullptr,
            instance_model_buf_, instance_pose_ids_buf_, instance_misc_buf_,
            instance_partial_buf_, instance_partial_lag_buf_, instance_pos_lag_buf_);
    }
    for (const auto& io : cmds.instanced_object) {
        if (!io.highlight) continue;
        InstancedObjectRenderer::DrawInstancedObjectSelected(
            io, mesh_mgr_, texture_mgr_, mvp,
            HighlightInstancedProg(), HighlightInstancedCutoutProg(),
            nullptr, instanced_object_model_buf_,
            instanced_object_wind_dir_blow_buf_, instanced_object_wind_params_buf_);
    }
    glActiveTexture(GL_TEXTURE0);

    // 3a) 水平膨胀：mask → hl_dilate_tex_（R8，无混合、最近邻）。
    //   可分离膨胀的第一趟；第二趟（垂直）在下面的 composite 里做。
    glBindFramebuffer(GL_FRAMEBUFFER, hl_dilate_fbo_);
    glViewport(0, 0, fbo_w, fbo_h);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDepthMask(GL_FALSE);
    {
        const unsigned int dilate_prog = HighlightDilateHProg();
        glUseProgram(dilate_prog);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, hl_mask_tex_);
        glUniform1i(glGetUniformLocation(dilate_prog, "uMask"), 0);
        glUniform1i(glGetUniformLocation(dilate_prog, "uOutlinePx"),
                    cmds.highlight_style->outline_px);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    glBindTexture(GL_TEXTURE_2D, 0);

    // 2) 场景 color 从 HDR FBO blit 到 hl FBO（得到含 PBR 本色的底色）。
    //    ⚠️ 必须显式指定 read buffer = COLOR_ATTACHMENT0：glReadBuffer 是 FBO 状态，
    //    AO 的 bgcopy 读 ambient 时把它留在 ATTACHMENT2 上了 —— 不设就读到 ambient
    //    纹理（画面变成「只有环境光」的暗图）。
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_hdr_);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, hl_fbo_);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBlitFramebuffer(
        0, 0, fbo_w, fbo_h,
        0, 0, hl_fbo_w_, hl_fbo_h_,
        GL_COLOR_BUFFER_BIT, GL_NEAREST);

    // 3) GPU 膨胀 + 合成：全屏三角形读掩膜 → 方形膨胀 ⊖ 自身 = 边缘环 → 边框色叠进 hl FBO。
    //    （取代旧的「CPU glReadPixels + 十字膨胀 + 成千上万 GL_POINTS 回填」。）
    glBindFramebuffer(GL_FRAMEBUFFER, hl_fbo_);
    glViewport(0, 0, fbo_w, fbo_h);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDepthMask(GL_FALSE);

    const unsigned int prog = HighlightCompositeProg();
    glUseProgram(prog);
    // uDilateH = 水平膨胀结果（单元 0，最近邻）
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, hl_dilate_tex_);
    glUniform1i(glGetUniformLocation(prog, "uDilateH"), 0);
    // uMask = 原始掩膜（单元 1，判中心像素）
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, hl_mask_tex_);
    glUniform1i(glGetUniformLocation(prog, "uMask"), 1);
    glActiveTexture(GL_TEXTURE0);
    glUniform1i(glGetUniformLocation(prog, "uOutlinePx"), cmds.highlight_style->outline_px);
    const jpov::Color& c = cmds.highlight_style->color;
    // 高亮色以「sRGB 屏显目标」为语义（设计者在屏幕上看到的金色）。画进 HDR 线性 buffer 前，
    // 若输出端开了 sRGB 编码（srgb_encode），需先解码为线性值，否则经编码后颜色会被错误压暗/变色。
    float cr = c.r, cg = c.g, cb = c.b;
    if (cmds.srgb_encode) {
        cr = SrgbToLinear(c.r);
        cg = SrgbToLinear(c.g);
        cb = SrgbToLinear(c.b);
    }
    glUniform3f(glGetUniformLocation(prog, "uColor"), cr, cg, cb);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDrawArrays(GL_TRIANGLES, 0, 3);   // 全屏三角形（gl_VertexID，无 VAO/VBO）
    glDisable(GL_BLEND);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);

    // 恢复 GL 状态
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);

    // 返回叠加了高亮的颜色纹理，作为 tone map 的输入。
    return hl_color_tex_;
}

// 销毁全部 bloom 链 FBO/纹理（析构或尺寸变化时调用）。
void Renderer::DestroyBloomChain() {
    if (!bloom_texs_.empty()) {
        glDeleteTextures(static_cast<GLsizei>(bloom_texs_.size()),
                         bloom_texs_.data());
        bloom_texs_.clear();
    }
    if (!bloom_fbos_.empty()) {
        glDeleteFramebuffers(static_cast<GLsizei>(bloom_fbos_.size()),
                             bloom_fbos_.data());
        bloom_fbos_.clear();
    }
    bloom_level_w_.clear();
    bloom_level_h_.clear();
    bloom_final_tex_ = 0;   // 指向 bloom_texs_[0]，重建后必须失效
    if (bloom_work_fbo_) { glDeleteFramebuffers(1, &bloom_work_fbo_); bloom_work_fbo_ = 0; }
    if (bloom_work_tex_) { glDeleteTextures(1, &bloom_work_tex_); bloom_work_tex_ = 0; }
    bloom_work_w_ = 0;
    bloom_work_h_ = 0;
}

// 按需构建 bloom 链：levels 级半分辨率 FBO（1/2, 1/4, 1/8, ...）+ 一个
// 与 HDR 同尺寸的 work FBO（放加回辉光后的结果）。尺寸或级数变化才重建。
void Renderer::EnsureBloomChain(int full_w, int full_h, int levels) {
    CHECK_GT(levels, 0);
    CHECK_GT(full_w, 0);
    CHECK_GT(full_h, 0);

    // 尺寸/级数一致则复用（幂等）。
    if (static_cast<int>(bloom_texs_.size()) == levels &&
        !bloom_level_w_.empty() &&
        bloom_work_w_ == full_w && bloom_work_h_ == full_h) {
        return;
    }

    DestroyBloomChain();

    // 第 0 级：半分辨率。后续逐级减半，直到 >=1x1 或 levels 用尽。
    int w = std::max(1, full_w / 2);
    int h = std::max(1, full_h / 2);
    bloom_level_w_.reserve(levels);
    bloom_level_h_.reserve(levels);
    for (int i = 0; i < levels; ++i) {
        bloom_level_w_.push_back(w);
        bloom_level_h_.push_back(h);

        GLuint tex = 0;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0,
                     GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, 0);

        GLuint fbo = 0;
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, tex, 0);
        GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        CHECK_EQ(status, GL_FRAMEBUFFER_COMPLETE)
            << "bloom level FBO failed, status=" << status
            << " (w=" << w << ", h=" << h << ")";
        glBindFramebuffer(GL_FRAMEBUFFER, 0);

        bloom_texs_.push_back(tex);
        bloom_fbos_.push_back(fbo);

        w = std::max(1, w / 2);
        h = std::max(1, h / 2);
    }

    // HDR 同尺寸 work FBO：存放加回辉光后的结果，作为 tone map 输入。
    glGenTextures(1, &bloom_work_tex_);
    glBindTexture(GL_TEXTURE_2D, bloom_work_tex_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, full_w, full_h, 0,
                 GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    glGenFramebuffers(1, &bloom_work_fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, bloom_work_fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, bloom_work_tex_, 0);
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    CHECK_EQ(status, GL_FRAMEBUFFER_COMPLETE)
        << "bloom work FBO failed, status=" << status;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    bloom_work_w_ = full_w;
    bloom_work_h_ = full_h;
}

// 完整 Bloom pass：HDR 高亮提取 → 多级半分辨率降采样模糊 → 上采样叠加
// → 加回 HDR 原图。全部 GPU 全屏三角形 + 双线性采样，确定性。
//
// 返回加回辉光后的 HDR 纹理（bloom_work_tex_，与 hdr_input_tex 同尺寸），
// 供 tone map pass 作为输入采样纹理。
//
// 各级分工：
//   L0（半分辨率） = prefilter 高亮提取的输出 + 上采样累加的终点。
//   L1..L_{levels-1} = 逐级减半的降采样模糊（每级 9-tap 双线性平均）。
//   上采样自最小一级往回：L_{k} = L_{k+1}(放大) + L_k(原高亮)，加到 L0。
//   composite：L0(辉光) × intensity 加回 HDR 原图 → bloom_work_tex_。
unsigned int Renderer::DrawBloomPass(const RenderCommandList& cmds,
                                     const BloomConfig& cfg,
                                     unsigned int hdr_input_tex,
                                     int hdr_w, int hdr_h) {
    (void)cmds;

    // 强度 <= 0 = 无辉光：整条链（含各级 FBO 分配）都不用跑，直接透传。
    if (cfg.intensity <= 0.0f) {
        return hdr_input_tex;
    }

    // 需要完整 HDR 尺寸来建 work FBO；但 bloom 链从半分辨率开始。
    // 预过滤阶段直接从 HDR 采样、渲到半分辨率 L0（天然缩小）。
    EnsureBloomChain(hdr_w, hdr_h, cfg.levels);
    const int n = static_cast<int>(bloom_texs_.size());
    CHECK_GT(n, 0);

    // ⚠️ 本 pass 会改 enable / depth-mask / blend 状态，**必须整段保存并还原**。
    // 曾经的 bug：函数开头 `glDisable(GL_BLEND)` 之后就再没恢复，而它后面的 tone map、
    // SMAA、以及**所有 2D/UI 绘制**都依赖 `GL_BLEND` 已开（文字/半透明面板靠 alpha 混合）。
    // 后果不是"UI 被辉光处理"，而是**UI 文字的 alpha 被忽略** → 每个字形四边形整块写成
    // 不透明纯白 → 面板看起来糊成一坨白块（"UI 也被辉光了"）。
    glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDepthMask(GL_FALSE);

    // ---- Step 1: prefilter —— 高亮提取，渲到 L0（半分辨率）----
    {
        unsigned int prog = BloomPrefilterProg();
        glUseProgram(prog);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, hdr_input_tex);
        glUniform1i(shader_mgr_.GetUniform(prog, "uHdrTexture"), 0);
        glUniform1f(shader_mgr_.GetUniform(prog, "uThreshold"), cfg.threshold);
        glBindFramebuffer(GL_FRAMEBUFFER, bloom_fbos_[0]);
        glViewport(0, 0, bloom_level_w_[0], bloom_level_h_[0]);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    // ---- Step 2: 降采样链 —— L1..L_{n-1}，每级减半 9-tap 双线性平均 ----
    for (int i = 1; i < n; ++i) {
        unsigned int prog = BloomDownsampleProg();
        glUseProgram(prog);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, bloom_texs_[i - 1]);
        glUniform1i(shader_mgr_.GetUniform(prog, "uSourceTexture"), 0);
        const float src_w = static_cast<float>(bloom_level_w_[i - 1]);
        const float src_h = static_cast<float>(bloom_level_h_[i - 1]);
        glUniform2f(shader_mgr_.GetUniform(prog, "uTexelSize"),
                    1.0f / src_w, 1.0f / src_h);
        glBindFramebuffer(GL_FRAMEBUFFER, bloom_fbos_[i]);
        glViewport(0, 0, bloom_level_w_[i], bloom_level_h_[i]);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    // ---- Step 3: 上采样累加 —— 自最小一级往回，把每级放大后用 (ONE,ONE) 加进上一级 ----
    // 关键：**每级都在自己的纹理/视口上整幅读写**，不做「大纹理里画小图」的视口技巧。
    // 循环结束后 L0 里就是全链路多尺度辉光（L0 自有高亮 + 各级放大累加）。
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    for (int i = n - 2; i >= 0; --i) {
        unsigned int prog = BloomUpsampleProg();
        glUseProgram(prog);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, bloom_texs_[i + 1]);
        glUniform1i(shader_mgr_.GetUniform(prog, "uLowerTexture"), 0);
        glBindFramebuffer(GL_FRAMEBUFFER, bloom_fbos_[i]);
        glViewport(0, 0, bloom_level_w_[i], bloom_level_h_[i]);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    glDisable(GL_BLEND);
    bloom_final_tex_ = bloom_texs_[0];

    // ---- Step 4: composite —— 辉光(L0 分辨率) × intensity 加回 HDR 原图 ----
    {
        unsigned int prog = BloomCompositeProg();
        glUseProgram(prog);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, hdr_input_tex);
        glUniform1i(shader_mgr_.GetUniform(prog, "uHdrTexture"), 0);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, bloom_final_tex_);
        glUniform1i(shader_mgr_.GetUniform(prog, "uBloomTexture"), 1);
        glUniform1f(shader_mgr_.GetUniform(prog, "uIntensity"), cfg.intensity);
        // 上采样是**纯相加**：L0..L_{n-1} 每级各贡献一次 ⇒ 总能量 ∝ 级数。
        // 归一化后 intensity 才是"与级数无关"的旋钮（否则改 levels 就等于改亮度，
        // 调参时两件事耦合在一起）。
        glUniform1f(shader_mgr_.GetUniform(prog, "uNorm"),
                    1.0f / static_cast<float>(n));
        glBindFramebuffer(GL_FRAMEBUFFER, bloom_work_fbo_);
        glViewport(0, 0, hdr_w, hdr_h);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glUseProgram(0);
    glPopAttrib();   // 还原 enable / blend / depth-mask（见函数开头的说明）

    // 返回加回辉光后的 HDR 纹理，作为 tone map 输入。
    return bloom_work_tex_;
}

void Renderer::Present(GLFWwindow* window, int window_width, int window_height) {
    int fb_w, fb_h;
    glfwGetFramebufferSize(window, &fb_w, &fb_h);
    int src_w = std::min(window_width, fbo_w_);
    int src_h = std::min(window_height, fbo_h_);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glBlitFramebuffer(0, 0, src_w, src_h,
                      0, 0, fb_w, fb_h,
                      GL_COLOR_BUFFER_BIT, GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void Renderer::EnsureOutputFBO(int win_w, int win_h) {
    if (out_w_ == win_w && out_h_ == win_h && out_fbo_) return;

    CHECK_GT(win_w, 0);
    CHECK_GT(win_h, 0);

    DestroyOutputFBO();

    glGenTextures(1, &out_color_tex_);
    glBindTexture(GL_TEXTURE_2D, out_color_tex_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, win_w, win_h, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    glGenFramebuffers(1, &out_fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, out_fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, out_color_tex_, 0);

    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    CHECK_EQ(status, GL_FRAMEBUFFER_COMPLETE)
        << "Output FBO failed, status=" << status;

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    out_w_ = win_w;
    out_h_ = win_h;
}

void Renderer::SaveScreenshot(int win_w, int win_h, const char* path) {
    geom::EnsurePathForFilename(path);

    std::vector<uint8_t> pixels;
    SaveScreenshotToBuffer(win_w, win_h, &pixels);

    // stb_image_write takes RGBA pixels with stride = 4*width
    // stbi_flip_vertically_on_write handles OpenGL's bottom-left origin
    stbi_flip_vertically_on_write(1);
    int ok = stbi_write_png(path, win_w, win_h, 4, pixels.data(), win_w * 4);
    CHECK_NE(ok, 0) << "Failed to write PNG: " << path;
    LOG(INFO) << "Screenshot saved: " << path
              << " (" << win_w << "x" << win_h << ")";
}

void Renderer::SaveScreenshotToBuffer(int win_w, int win_h,
                                        std::vector<uint8_t>* out_pixels) {
    CHECK_GT(win_w, 0);
    CHECK_GT(win_h, 0);
    CHECK_NE(fbo_, 0u);
    CHECK_NOTNULL(out_pixels);

    // 1. 拉伸到 output FBO 模拟 Present 到窗口的效果
    EnsureOutputFBO(win_w, win_h);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, out_fbo_);
    glViewport(0, 0, win_w, win_h);
    glClearColor(0.1f, 0.1f, 0.1f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    int src_w = std::min(win_w, fbo_w_);
    int src_h = std::min(win_h, fbo_h_);
    glBlitFramebuffer(0, 0, src_w, src_h,
                      0, 0, win_w, win_h,
                      GL_COLOR_BUFFER_BIT, GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    // 2. 从 output FBO 读回像素
    out_pixels->resize(static_cast<size_t>(win_w) * win_h * 4);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, out_fbo_);
    glReadPixels(0, 0, win_w, win_h, GL_RGBA, GL_UNSIGNED_BYTE, out_pixels->data());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);

    // 3. RGBA → BGRA（stb_image_write 期望 RGBA，不需要转换）
    // stb_image_write 接受 RGBA 数据，和 OpenGL 读出的 RGBA 一致。
    // Y 翻转由 stbi_flip_vertically_on_write(1) 在 SaveScreenshot 中处理。
    // 这里不做翻转，让调用者决定。
}

// ==================== glTF 模型加载 ====================

namespace {

// 一张 glTF 贴图来源（GltfTextureRef）→ GPU 纹理 id。
//   内嵌（内存字节）→ FromMemory（**不经文件**）；外部（uri）→ LoadFromFile。
//   返回 0 表示无贴图。
uint32_t ResolveTextureRef(const GltfTextureRef& ref, TextureManager& tex_mgr,
                           const TextureOptions& opts = {}) {
    if (ref.is_embedded()) {
        return tex_mgr.FromMemory(ref.bytes, ref.key, opts);
    }
    if (!ref.uri.empty()) {
        return tex_mgr.LoadFromFile(ref.uri, opts);
    }
    return 0;
}

// 把 RGBA 像素缓冲的**单通道**展开为 RGBA 像素（R=G=B=该通道, A=255）。
// 供 TextureManager::FromPixels 直接上传（**跳过 PNG 编/解码**）。
std::vector<unsigned char> ExtractChannelToRgba(const unsigned char* pixels,
                                                int width, int height, int channel) {
    CHECK(pixels != nullptr);
    CHECK_GT(width, 0);
    CHECK_GT(height, 0);
    CHECK_GE(channel, 0);
    CHECK_LT(channel, 4);
    std::vector<unsigned char> out(static_cast<size_t>(width) * height * 4);
    const int npix = width * height;
    for (int i = 0; i < npix; ++i) {
        const unsigned char v = pixels[i * 4 + channel];
        out[i * 4 + 0] = v;
        out[i * 4 + 1] = v;
        out[i * 4 + 2] = v;
        out[i * 4 + 3] = 255;
    }
    return out;
}

// 把 ORM（metallicRoughnessTexture，R=Occlusion/G=Roughness/B=Metallic）拆成
// roughness / metallic 两张独立灰度图，**直接在内存里上传 GPU**（不再写临时文件）。
//
// 返回 {roughness_id, metallic_id}。任何一步失败返回全 0。
// 去重身份：以源 ORM 的 ref.key + "/rough" / "/metal" 为键（同一 ORM 只拆/传一次）。
//
// 注意：ORM 的 R（Occlusion）在本 loader 中不作为 AO —— 按 glTF 规范，
// occlusion 仅在 occlusionTexture 显式引用时有效（见 LoadGltfOcclusion）。
struct OrmTextureIds {
    uint32_t roughness = 0;
    uint32_t metallic = 0;
    bool ok = false;
};

OrmTextureIds LoadOrmTextures(TextureManager& tex_mgr, const GltfTextureRef& ref) {
    OrmTextureIds out;

    // 取 ORM 原始像素：内嵌走内存解码，外部走文件。
    int ow = 0, oh = 0, oc = 0;
    unsigned char* orm_pixels = nullptr;
    if (ref.is_embedded()) {
        orm_pixels = stbi_load_from_memory(ref.bytes.data(),
                                           static_cast<int>(ref.bytes.size()),
                                           &ow, &oh, &oc, 4);
    } else if (!ref.uri.empty()) {
        orm_pixels = stbi_load(ref.uri.c_str(), &ow, &oh, &oc, 4);
    }
    if (!orm_pixels) {
        LOG(ERROR) << "LoadGltf: 无法读取 ORM 贴图 (" << ref.key << ") ("
                   << stbi_failure_reason() << ")";
        return out;
    }

    // 只拆 roughness(G)/metallic(B) 两通道；ORM 的 R(Occlusion) 不作为 AO
    // （见 OrmTextureIds 注释）。直接上传像素（FromPixels），不落盘。
    const struct {
        int channel;
        const char* suffix;
    } kChannels[] = {
        {1, "/rough"},  // G = Roughness
        {2, "/metal"},  // B = Metallic
    };
    uint32_t ids[2] = {0, 0};
    for (int i = 0; i < 2; ++i) {
        std::vector<unsigned char> rgba =
            ExtractChannelToRgba(orm_pixels, ow, oh, kChannels[i].channel);
        jpov::TextureOptions oo;
        oo.repeat = ref.wrap_repeat;   // 树皮沿周长平铺：UV 超 1 必须 wrap
        ids[i] = tex_mgr.FromPixels(rgba.data(), ow, oh,
                                    ref.key + kChannels[i].suffix, oo);
    }
    stbi_image_free(orm_pixels);

    out.roughness = ids[0];  // kChannels[0] = G = roughness
    out.metallic = ids[1];   // kChannels[1] = B = metallic
    out.ok = true;
    return out;
}

// 从独立的 occlusionTexture 提取 AO（R 通道），并按 occlusionStrength 烘焙：
// ao' = mix(1, R, S) = 1-S + R*S。返回 TextureManager 的贴图 id（0=失败）。
// 内嵌/外部均支持；结果**直接在内存里上传**（FromPixels），不写临时文件。
uint32_t LoadGltfOcclusion(TextureManager& tex_mgr, const GltfTextureRef& ref,
                           float ao_strength) {
    int ow = 0, oh = 0, oc = 0;
    unsigned char* px = nullptr;
    if (ref.is_embedded()) {
        px = stbi_load_from_memory(ref.bytes.data(),
                                   static_cast<int>(ref.bytes.size()), &ow, &oh, &oc, 4);
    } else if (!ref.uri.empty()) {
        px = stbi_load(ref.uri.c_str(), &ow, &oh, &oc, 4);
    }
    if (!px) {
        LOG(ERROR) << "LoadGltf: 无法读取 occlusion 贴图 (" << ref.key << ") ("
                   << stbi_failure_reason() << ")";
        return 0;
    }

    // 按 strength 重算 R 通道：mix(1, R, S)。S=0→全 255(无遮蔽)，S=1→原 R。
    // 展开为 RGBA（R=G=B=AO 值，A=255），直接 FromPixels 上传。
    std::vector<unsigned char> rgba(static_cast<size_t>(ow) * oh * 4);
    const int npix = ow * oh;
    for (int p = 0; p < npix; ++p) {
        const unsigned char r = px[p * 4 + 0];
        const float aom = (1.0f - ao_strength) + (r / 255.0f) * ao_strength;
        const unsigned char v = static_cast<unsigned char>(aom * 255.0f + 0.5f);
        rgba[p * 4 + 0] = v;
        rgba[p * 4 + 1] = v;
        rgba[p * 4 + 2] = v;
        rgba[p * 4 + 3] = 255;
    }
    stbi_image_free(px);

    jpov::TextureOptions ao_opts;
    ao_opts.repeat = ref.wrap_repeat;
    return tex_mgr.FromPixels(rgba.data(), ow, oh, ref.key + "/ao", ao_opts);
}

}  // namespace

GltfObject Renderer::LoadGltf(const std::string& path,
                              const GltfLoadOptions& options) {
    GltfObject obj;

    // 路径解析：允许相对路径（分发态 = exe 旁 resources）。查找顺序 exe 旁 → cwd
    // → TEST_SRCDIR，详见 ResolveResourcePath。先把**已解析**的路径固定下来，
    // 后续所有子资源（贴图 / ORM）都从它的目录出发，避免二次解析不一致。
    const std::string resolved_path = ResolveResourcePath(path);

    // ORM 贴图按源路径去重缓存（多 primitive 共享同一 arm 图时只拆一次）
    std::unordered_map<std::string, OrmTextureIds> orm_cache;

    // 逐 primitive 交付：注册 mesh/贴图，填充 GltfObject。
    struct CollectCtx {
        Renderer* self;
        GltfObject* obj;
        std::unordered_map<std::string, OrmTextureIds>* orm_cache;
    };

    auto collect = [](const GltfMeshEntry* entry, void* data) {
        CollectCtx* ctx = static_cast<CollectCtx*>(data);
        Renderer* self = ctx->self;
        GltfObject* obj = ctx->obj;
        std::unordered_map<std::string, OrmTextureIds>* orm_cache =
            ctx->orm_cache;

        const GltfMaterialInfo& mi = entry->material;
        GltfPrimitive prim;
        prim.mesh_id = self->mesh_mgr_.RegisterMesh(entry->mesh);

        // 合并本 primitive 顶点到位包围盒（loader 输出坐标 = 渲染时模型局部坐标）。
        // 注意：RegisterMesh 把几何上传 GPU 后 CPU positions 不再保留，
        // 因此必须在收集阶段（entry->mesh 还在）顺手算好 bbox。
        for (const Vec3f& p : entry->mesh.positions) {
            if (!obj->bounds_valid) {
                obj->bounds_min[0] = obj->bounds_max[0] = p.x();
                obj->bounds_min[1] = obj->bounds_max[1] = p.y();
                obj->bounds_min[2] = obj->bounds_max[2] = p.z();
                obj->bounds_valid = true;
            } else {
                obj->bounds_min[0] = std::min(obj->bounds_min[0], p.x());
                obj->bounds_min[1] = std::min(obj->bounds_min[1], p.y());
                obj->bounds_min[2] = std::min(obj->bounds_min[2], p.z());
                obj->bounds_max[0] = std::max(obj->bounds_max[0], p.x());
                obj->bounds_max[1] = std::max(obj->bounds_max[1], p.y());
                obj->bounds_max[2] = std::max(obj->bounds_max[2], p.z());
            }
        }

        PBRMaterial& mat = prim.material;

        // baseColor: 有纹理用纹理（白 fallback），否则用常值 baseColorFactor
        if (!mi.base_color_tex.empty()) {
            // cutout（MASK）材质的 baseColor 贴图走「覆盖率保持的 alpha mip」：
            // 否则 glGenerateMipmap 的线性平均会把透明背景的 alpha 压到 cutoff 以下 ⇒
            // 远景镂空资产（叶卡 / 蕾丝）覆盖率缩水、变稀甚至消失。cutoff 用材质自己的。
            // 非 MASK（OPAQUE/BLEND）保持原样（不加 mipmap）。
            jpov::TextureOptions base_opts;
            // UV 会超出 [0,1] 的资产（树皮沿周长平铺）必须 repeat，否则 v 被 clamp
            // 成一条纹理 ⇒ 竖条纹。wrap 从 glTF sampler 读，规范默认 REPEAT。
            base_opts.repeat = mi.base_color_tex.wrap_repeat;
            if (mi.alpha_mode == AlphaMode::kMask && mi.alpha_cutoff > 0.0f &&
                mi.alpha_cutoff < 1.0f) {
                base_opts.mipmap = true;
                base_opts.alpha_coverage = {/*enabled=*/true,
                                            /*cutoff=*/mi.alpha_cutoff};
            }
            mat.base_color_tex =
                ResolveTextureRef(mi.base_color_tex, self->texture_mgr_, base_opts);
            mat.base_color = {1.0f, 1.0f, 1.0f, 1.0f};
        } else {
            mat.base_color = {mi.base_color[0], mi.base_color[1],
                              mi.base_color[2], mi.base_color[3]};
        }

        // emissive: 常值自发光色；有 emissiveTexture 时加载贴图（shader 用贴图，
        // 避免本应暗的 emissive 因常值 factor 过高而把模型冲到发白）。
        mat.emissive = {mi.emissive_factor[0], mi.emissive_factor[1],
                        mi.emissive_factor[2], 1.0f};
        if (!mi.emissive_tex.empty()) {
            jpov::TextureOptions eo;
            eo.repeat = mi.emissive_tex.wrap_repeat;
            mat.emissive_tex =
                ResolveTextureRef(mi.emissive_tex, self->texture_mgr_, eo);
        }
        // normal
        if (!mi.normal_tex.empty()) {
            jpov::TextureOptions no;
            no.repeat = mi.normal_tex.wrap_repeat;
            mat.normal_tex = ResolveTextureRef(mi.normal_tex, self->texture_mgr_, no);
            mat.normal_scale = mi.normal_scale;
        }
        // 透明模式（alpha test / cutout）：从 loader 的 alphaMode 透传到 PBRMaterial。
        mat.alpha_mode = mi.alpha_mode;
        mat.alpha_cutoff = mi.alpha_cutoff;
        mat.double_sided = mi.double_sided;
        // ORM → metallic / roughness / ao
        if (!mi.metallic_roughness_tex.empty()) {
            const std::string& orm_key = mi.metallic_roughness_tex.key;
            OrmTextureIds oid;
            auto it = orm_cache->find(orm_key);
            if (it != orm_cache->end()) {
                oid = it->second;
            } else {
                oid = LoadOrmTextures(self->texture_mgr_, mi.metallic_roughness_tex);
                (*orm_cache)[orm_key] = oid;
            }
            if (oid.ok) {
                mat.metallic = mi.metallic_factor;
                mat.has_metallic_tex = true;
                mat.metallic_tex = oid.metallic;
                mat.roughness = mi.roughness_factor;
                mat.has_roughness_tex = true;
                mat.roughness_tex = oid.roughness;
                // 注意：AO 不从这里取（ORM.R 在规范里不是 AO）。
                // 独立 occlusionTexture 单独处理，见下方。
            } else {
                LOG(ERROR) << "LoadGltf: ORM 拆包失败，退回常值材质";
                mat.metallic = mi.metallic_factor;
                mat.roughness = mi.roughness_factor;
            }
        } else {
            mat.metallic = mi.metallic_factor;
            mat.roughness = mi.roughness_factor;
        }

        // AO：仅当有独立 occlusionTexture 时加载（glTF 规范：occlusion 只在
        // occlusionTexture 显式引用时有意义；无独立 occlusion 则 ao=1 无遮蔽）。
        // ao_tex 保持 0（默认 → shader 用常值 ao=1）即无遮蔽。
        if (!mi.occlusion_tex.empty()) {
            mat.ao_tex = LoadGltfOcclusion(
                self->texture_mgr_, mi.occlusion_tex,
                mi.occlusion_strength);
        }

        obj->primitives.push_back(std::move(prim));
    };

    CollectCtx ctx{this, &obj, &orm_cache};
    if (!jpov::LoadGltfScene(resolved_path, collect, &ctx, options) || obj.primitives.empty()) {
        // 失败或空：释放已注册的资源
        ReleaseGltf(obj);
        LOG(ERROR) << "Renderer::LoadGltf: 加载失败 " << path;
        return {};
    }

    LOG(INFO) << "Renderer::LoadGltf: " << resolved_path << " → "
              << obj.primitives.size() << " primitives";
    return obj;
}

void Renderer::ReleaseGltf(const GltfObject& gltf) {
    // 收集本 gltf 的所有 mesh / texture id，去重后释放。
    std::vector<uint32_t> mesh_ids;
    std::vector<uint32_t> tex_ids;

    auto push_tex = [&tex_ids](uint32_t id) {
        if (id == 0) return;
        if (std::find(tex_ids.begin(), tex_ids.end(), id) == tex_ids.end()) {
            tex_ids.push_back(id);
        }
    };

    for (const GltfPrimitive& prim : gltf.primitives) {
        if (prim.mesh_id != 0) {
            mesh_ids.push_back(prim.mesh_id);
        }
        const PBRMaterial& m = prim.material;
        push_tex(m.base_color_tex);
        push_tex(m.normal_tex);
        push_tex(m.metallic_tex);
        push_tex(m.roughness_tex);
        push_tex(m.ao_tex);
        push_tex(m.emissive_tex);
    }

    // mesh_id 去重释放（一个 mesh 只属于一个 primitive）
    for (uint32_t id : mesh_ids) {
        mesh_mgr_.ReleaseMesh(id);
    }
    for (uint32_t id : tex_ids) {
        texture_mgr_.Release(id);
    }
}

}  // namespace jpov
