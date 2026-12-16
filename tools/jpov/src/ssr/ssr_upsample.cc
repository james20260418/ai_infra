// JPOV SSR — 升采样实现。设计与三条细节见 ssr_upsample.h 顶部。
//
// 这段数学原来长在 ssr_fusion.cc（"融合"）里，2026-11-27 拆出来：那次拆分的唯一目的是
// 让 SSR 装置（ssr_chain.h）能把"低分辨率结果 → 全分辨率反射图"这一整段封装进去，
// 不再与"用 env 项替换"（那是**消费端**的位置知识）焊在一起。
// 拆的时候公式一行没改 ⇒ 相同输入下输出逐字节相同。

#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/ssr/ssr_upsample.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <GL/gl.h>
#include <GL/glext.h>

#ifdef _WIN32
#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include "third_party/gl_loader-mingw/gl_loader.h"
#endif

#include <glog/logging.h>

#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/ssr/ssr_hint_debug_glsl.h"
#include "tools/jpov/src/ssr/ssr_hint_glsl.h"
#include "tools/jpov/src/ssr/ssr_shader.h"

namespace jpov {
namespace {

constexpr int kTexUnitMip = 0;
constexpr int kTexUnitDownW = 1;
constexpr int kTexUnitDownNormal = 2;
constexpr int kTexUnitQueryDepth = 3;
constexpr int kTexUnitQueryNormal = 4;
constexpr int kTexUnitQueryRough = 5;
constexpr int kTexUnitBackface = 6;
// ---- hint（喷雾）：只在开关打开时绑定；关闭时这四个单元也照样被保存/恢复 ----
constexpr int kTexUnitHintUv = 7;
constexpr int kTexUnitSrcColor = 8;
constexpr int kTexUnitSrcDepth = 9;
constexpr int kTexUnitSrcNormal = 10;
constexpr int kTexUnitSlabBack = 11;
// 调试读回专用单元（状态图）：**不要**借用 0..11 —— hint 核心的 sampler 还绑在上面，
// 借用会把它们覆盖掉（2026-12-03 的 bug：借用 11 号把 uSlabBack 打成 0，抽样 VS 的
// 命中判据与 FS 不一致 ⇒ 画出来的射线没有命中点）。
constexpr int kTexUnitDebugState = 12;
constexpr int kTexUnitHitDist = 13;
constexpr int kTexUnitCount = 14;

// 抽样叠加：每帧最多画多少个对象（颜色只有 5 种，循环使用；上限 = 着色器数组长度）。
constexpr int kDebugMaxObjects = kSsrHintDebugMaxObjects;

// 抽样用的像素哈希（CPU 端独占：着色器不参与抽样，只负责算状态）。
// 取模不是均匀性最好的做法，但对"1/N 抽样"足够，且**完全确定**（同机位同对象，
// 不闪烁、不随帧漂移）。
uint32_t HashPixel(int x, int y) {
    uint32_t h = static_cast<uint32_t>(x) * 0x8da6b343u ^ static_cast<uint32_t>(y) * 0xd8163841u;
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;
    return h;
}

// 升采样 = **common head（uniform + 辅助）** + **FS 输出声明** + **hint 块** + **main**。
// common head 同时被抽样叠加的顶点着色器复用（它也要 SsrHintSample / ZView / uFullRes），
// 所以这里不能出现任何 fragment 专属的声明。
constexpr const char* kSsrUpsampleCommonHead = R"glsl(
uniform sampler2D uSsrMip;      // 覆盖率预乘 mip 链：rgb = A 加权平均辐亮度，a = 该级覆盖率
uniform float uMipMaxLod;       // 最大可用 LOD（= 级数 − 1）
uniform float uRoughToLod;      // roughness → LOD 的斜率（面板可调）
uniform sampler2D uDownW;       // **查询**的 SSR 分辨率 R32F：w = 1/z（0 = 空）
uniform sampler2D uDownNormal;  // 查询的 SSR 分辨率 RGBA16F
uniform sampler2D uQueryDepth;  // 全分辨率 R32F 窗口深度（1 = 无数据）
uniform sampler2D uQueryNormal; // 全分辨率 RGBA16F（rgb = 三维视空间法线）
uniform sampler2D uQueryRough;  // 全分辨率 RGBA16F，**只读 .a** = roughness
uniform usampler2D uBackface;   // SSR 分辨率 R8UI：bit0 = 背面命中
uniform ivec2 uFullRes;
uniform vec2  uSsrRes;
uniform int   uScale;
uniform float uNear;
uniform float uFar;
uniform float uRangeDepthRatio;    // **软权尺度**：rel 等于它时权重约减半
uniform float uHardCut;            // rel 超过它 ⇒ 硬拒（数量级不同 = 真跨表面/剪影）
uniform float uWeightFloor;        // 权重下限（相对空间权）⇒ Σw 永不为 0，不出孔洞

// 窗口深度 → 视距（米）。与 ssr_math.h::DepthFromWindowDepth 同一份公式（含 NaN 守卫）。
float ZView(float depth) {
    float ndc = 2.0 * depth - 1.0;
    float denom = (uFar + uNear) - ndc * (uFar - uNear);
    if (!(abs(denom) > 1.0e-6)) {
        return max(uNear, 1.0e-4);
    }
    return (2.0 * uNear * uFar) / denom;
}

// 属性纹理语义（2026-10-31 起）：rgb = **完整三维视空间法线**，a = 掩码编码。
// 不再用 sqrt(1−x²−y²) 重建 z —— 该式在极点（法线≈视轴）附近病态。
//
// ⚠️ 数值安全：属性 pass 没覆盖到的几何（instanced 物体等）在降采样图里是 (0,0,0,0)。
// `normalize(0)` = NaN；NaN 进软权后行为依赖驱动的 max/min 对 NaN 的处理
//（Mesa 的 fmax 会返回非 NaN，但 GLSL 规范允许传播）。这里显式返回 0 向量 ⇒
// `SsrNormalWeight` = 0（该 tap 退化成 weight floor），不依赖驱动行为。
vec3 NormalOf(vec4 attr) {
    float n2 = dot(attr.xyz, attr.xyz);
    return (n2 > 1e-12) ? attr.xyz * inversesqrt(n2) : vec3(0.0);
}

// 一次取值同时给出「有没有数据」和 w。
// 原来 HasDepthAt + WAtPx 对**同一格**各取一次纹理（梯度最多 4 次取 → 8 次）；
// 两条都是纯函数、同一个 texel，合并后结果逐位相同。
float WOf(ivec2 p, out bool has) {
    float depth = texelFetch(uQueryDepth, p, 0).r;
    has = depth < 1.0;
    return 1.0 / max(ZView(depth), 1.0e-4);
}

// 全分辨率 w = 1/z 在屏幕上的**每像素梯度**（差分，边界 clamp）。
//
// 为什么必须用它（2026-10-31 根因）：`1/z_view` 在**任何平面**上对屏幕坐标是仿射的
// （射影几何：平面 n·X = c ⇒ 1/z 是 (x_ndc, y_ndc) 的线性函数）⇒ 用「本像素 w + 梯度·偏移」
// 可以**精确预测**低分辨率格子里应有的 w，残差在平面上恒 ≈ 0。
// 而直接拿"低分格子的 w"与"本像素的 w"比固定百分比（uRangeDepthRatio）在**掠射**下必然误判：
// 地平线附近同一平面相邻两行的深度比可以有 1.2～2 倍（远大于 5%），于是 2×2 里除了
// "贡献了最小深度"的那一行，其余行全部被判成"不同表面" ⇒ **周期 = 降采样倍率的横向条纹**
// （实测 1:2 → period 2、1:4 → period 4、1:1 无条纹；条纹带下边界正好落在深度比跌破 5% 的行）。
//
// ⚠️ 单侧差分必须有**回退**：紧贴地平线的那几行，上邻居是天空（窗口深度 1.0），
//    直接用它会算出 w_sky − w_hi ≈ −w_hi（远平面），预测值被拉到 0 ⇒ 整条带全拒
//    （实测 1:2 黑 8 行、1:4 黑 27 行，宽度 ∝ 偏移像素数）。平面仿射 ⇒ 换另一侧差分
//    得到的是**同一个斜率**，所以回退是无损的。两侧都没有数据才归零（退回旧的固定阈值）。
vec2 WScreenGrad(ivec2 ip, float w_hi) {
    ivec2 hi = uFullRes - 1;
    bool has_x = false;
    bool has_y = false;
    float wx = 0.0;
    float wy = 0.0;
    float w_px = WOf(clamp(ip + ivec2(1, 0), ivec2(0), hi), has_x);
    if (has_x) {
        wx = w_px - w_hi;
    } else {
        bool has_mx = false;
        float w_mx = WOf(clamp(ip - ivec2(1, 0), ivec2(0), hi), has_mx);
        wx = has_mx ? (w_hi - w_mx) : 0.0;   // 单侧退回另一侧
    }
    float w_py = WOf(clamp(ip + ivec2(0, 1), ivec2(0), hi), has_y);
    if (has_y) {
        wy = w_py - w_hi;
    } else {
        bool has_my = false;
        float w_my = WOf(clamp(ip - ivec2(0, 1), ivec2(0), hi), has_my);
        wy = has_my ? (w_hi - w_my) : 0.0;
    }
    return vec2(wx, wy);
}
)glsl";

constexpr const char* kSsrUpsampleFsOut = R"glsl(
layout(location = 0) out vec4 FragReflection;  // rgb = 平均辐亮度, a = 覆盖率 A
layout(location = 1) out uint FragBackface;    // bit0 = 背面命中
// 抽样叠加（调试档 5）要按像素状态挑对象：bit0-3 = gHintState，bit4 = 背面命中，
// bit5 = 该像素是**真反射体**（attr.a > 0.75，与 SsrComposite 的 mask 同一判据）。
// ⚠️ bit5 必须参与抽样：`A > 0` 的像素里有一批"有法线但不是反射体"（attr.a = 0.5），
// 合成端对它们返回原 hdr ⇒ 状态色/SSR 颜色根本不可见，抽到它们就会画出"起点不在
// 橙色像素上"的射线。
// 不是调试档时写 0（一次 R8 写入，成本可忽略）。
layout(location = 2) out uint FragDebugState;
layout(location = 3) out float FragHitDist;    // P→Q 世界距离（米；0=无覆盖）
)glsl";

constexpr const char* kSsrUpsampleFsMain = R"glsl(
uniform sampler2D uHitDist;   // SSR 分辨率 R32F：P→Q 世界距离（米）
uniform int uHitDistOn;       // 0 = 不输出距离（保持独立测试/旧调用零改动）
void main() {
    ivec2 ip = ivec2(gl_FragCoord.xy);
    vec4 attr = texelFetch(uQueryNormal, ip, 0);

    // ── A 预乘双边上采样 ──
    // 空间：2×2 双线性权（低分辨率像素为单位）；值域：1/z 相对差 + 法线夹角。
    // **预乘**（w·A·rgb 与 w·A 分别累加）是必须的：否则 A=0 的邻居（rgb=0）会把结果
    // 拉暗，在 A 的边界形成一圈黑边（alpha bleeding）。
    vec2 lo = (vec2(ip) + 0.5) / (vec2(uSsrRes) * float(uScale));  // 低分辨率 uv
    vec2 f = lo * uSsrRes - 0.5;
    ivec2 q0 = ivec2(floor(f));
    vec2 t = f - vec2(q0);

    // 逐像素 roughness（查询那一侧）⇒ roughness → LOD。
    // **线性**映射（不是 α = r²）：r² 会让 0.2~0.4 这一段几乎不糊，而那正是金属/石砖
    // 最常出现的粗糙度。业界对"反射探针按 roughness 选 mip"普遍用近似线性
    // （UE 的 ComputeReflectionCaptureMipFromRoughness 就是线性），这里同口径。
    float rough = clamp(texelFetch(uQueryRough, ip, 0).a, 0.0, 1.0);
    float lod = clamp(rough * uRoughToLod, 0.0, uMipMaxLod);

    float z_hi = ZView(texelFetch(uQueryDepth, ip, 0).r);
    vec3 n_hi = NormalOf(attr);
    float w_hi = 1.0 / max(z_hi, 1.0e-4);
    // w 的屏幕梯度：把「低分格子的 w」换成本像素位置上的**预测值**再比残差，
    // 这样掠射（同一平面相邻行深度差几十个百分点）不会被误判成“跨表面”。
    vec2 gw = WScreenGrad(ip, w_hi);

    vec3 num = vec3(0.0);
    float num_d = 0.0;   // A 加权距离和（与 L 同一个 tap 权重；与 mip 无关，当前只服务水皮）
    float den = 0.0;
    float wsum = 0.0;
    // 背面 flag 的判定：取**实际贡献颜色最多**的那个 tap（w × a_lo 最大）的硬 flag。
    // 用 w·a_lo 而不是 w：A=0 的相邻 tap 虽然权重大，但对颜色零贡献，让它的 flag 说话
    // 等于用一格"没有答案"的分类去决定整块像素的处置。
    // 为什么是硬判定而不是按权平均：flag 是"这块像素属于哪一类"的语义，平均出来的分数
    // 会让"关着两个 flag 时应当逐字节等于旧行为"这条不变量破掉。
    float wbest_bf = -1.0;
    bool is_backface = false;
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            ivec2 q = clamp(q0 + ivec2(i, j), ivec2(0), ivec2(uSsrRes) - 1);
            float ws = (i == 0 ? 1.0 - t.x : t.x) * (j == 0 ? 1.0 - t.y : t.y);

            // 低分深度已经是 w = 1/z（降采样时换算过）⇒ 这里的值域比较**不需要除法**。
            float w_lo = texelFetch(uDownW, q, 0).r;
            // ⚠️ 必须读**完整三维**法线：以前这里只取 .xy 并把 z 补 0（当时的约定是
            //    "z 由 sqrt 重建"），改存三分量后那段没跟着改 ⇒ 斜面上 dot(n_hi,n_lo)
            //    系统性偏小 ⇒ 边缘权重被压、倒影边缘变暗/出洞。
            vec3 n_lo = NormalOf(texelFetch(uDownNormal, q, 0));

            // ── 值域项：深度 + 法线的**联合软权** ──
            //
            // 深度：拿**预测到本像素位置**的低分 w 比残差（不是拿相邻格子的原始 w 比）。
            // dpx = 本像素中心 → 低分 texel 中心的偏移（全分辨率像素）；scale=1 时恒为 0。
            vec2 dpx = (vec2(q) + 0.5) * float(uScale) - (vec2(ip) + 0.5);
            // 低分深度是**格内最近**（降采样取 min 窗口深度 = max w），所以期望值取
            // 本像素平面上「该格范围内」的**最大 w**：仿射函数在方形格上的极值在角上
            // = 中心值 + 半格·(|gx|+|gy|)。注意是 (uScale−1)：1:1 时格就是一个 texel
            // ⇒ 扩展量必须为 0（否则 1:1 变回归）。
            float w_center = w_hi + dot(gw, dpx);
            float w_pred = w_center + 0.5 * float(uScale - 1) * (abs(gw.x) + abs(gw.y));
            // 共享判据（2026-11-13）：残差与值域权重只有一份实现。
            float rel = SsrRelResidual(w_pred, w_lo);
            float wr = SsrRangeWeight(rel, uRangeDepthRatio);
            bool hard_reject = (rel > uHardCut);   // 数量级不同 ⇒ 真跨表面，硬拒（挡剪影串色）
            // 法线：连续权。0 = 正交（地面 vs 墙），1 = 同向。
            wr *= SsrNormalWeight(n_hi, n_lo);

            // 空间权 × 值域权；**非硬拒**的再抬一个下限，保证 Σw > 0（不出孔洞）。
            float w = ws * wr;
            if (!hard_reject) {
                w = max(w, ws * uWeightFloor);
            } else {
                w = 0.0;
            }
            // 按 roughness 选 mip 级采样（同一级内是覆盖率加权的平均）。
            // uv 用 **texel 中心**：(q + 0.5) / uSsrRes。
            vec2 uv_lo = (vec2(q) + 0.5) / uSsrRes;
            vec4 s = textureLod(uSsrMip, uv_lo, lod);
            float a_lo = s.a;
            num += w * a_lo * s.rgb;
            den += w * a_lo;
            if (uHitDistOn != 0) {
                num_d += w * a_lo * texelFetch(uHitDist, q, 0).r;
            }
            wsum += w;
            float w_color = w * a_lo;
            if (w_color > wbest_bf) {
                wbest_bf = w_color;
                is_backface = ((texelFetch(uBackface, q, 0).r & 1u) != 0u);
            }
        }
    }
    float A = (wsum > 0.0) ? (den / wsum) : 0.0;
    vec3 ssr_L = (den > 1.0e-6) ? (num / den) : vec3(0.0);
    float hit_dist = (uHitDistOn != 0 && den > 1.0e-6) ? (num_d / den) : 0.0;

    // ── hint 细化（"喷雾"）：只覆盖 L；A 与 backface 保持 base 的值 ──
    // `A == 0` 直接跳过：喷雾不增加覆盖（A 为 0 的像素它天然看不见）。
    // 调试档（1 三色 / 5 抽样叠加）时即使 hint 关着也跑一遍求交，只为拿到状态。
    SsrHintTrace dbg_trace;
    if ((uHintEnabled != 0 || uHintDebug == 1 || uHintDebug == 5) && A > 0.0) {
        vec3 hint_color;
        float hint_alpha;
        if (SsrHintSample(gl_FragCoord.xy, is_backface, hint_color, hint_alpha, dbg_trace)) {
            if (uHintEnabled != 0) {
                ssr_L = mix(ssr_L, hint_color, hint_alpha);
            }
        }
    }
    // 调试层（只影响显示）
    if (uHintDebug == 1 && A > 0.0) {
        ssr_L = SsrHintStateColor();
    }
    if (uHintDebug == 2) {
        vec4 ov = SsrHintDebugOverlay(gl_FragCoord.xy);
        if (ov.a > 0.0) {
            ssr_L = ov.rgb;
        }
    }
    if (uHintDebug == 3) {
        ssr_L = vec3(A);   // 覆盖率 A 灰度（主 SSR 的）
    }
    if (uHintDebug == 4) {
        // hint 自己的置信度 alpha（只对命中像素有意义；未命中画黑）
        ssr_L = (gHintState == 3) ? vec3(gHintAlpha) : vec3(0.0);
    }

    FragReflection = vec4(ssr_L, A);
    FragBackface = is_backface ? 1u : 0u;
    FragHitDist = hit_dist;
    // 抽样叠加用：状态（bit0-3）+ 背面（bit4）+ 真反射体（bit5）。
    // 反射体判据与 SsrComposite::MaskFromAttr 逐字一致（attr.a > 0.75）。
    FragDebugState = uint(gHintState) | (is_backface ? 16u : 0u) |
                     ((attr.a > 0.75) ? 32u : 0u);
}
)glsl";

}  // namespace

SsrUpsample::SsrUpsample() = default;
SsrUpsample::~SsrUpsample() { Finalize(); }

void SsrUpsample::Init(ShaderManager* shader_mgr) {
    CHECK(shader_mgr != nullptr);
    if (prog_ != 0) {
        Finalize();
    }
    shader_mgr_ = shader_mgr;
    // 值域项的三个函数（RelResidual / RangeWeight / NormalWeight）来自共享块，
    // 与柱体 pass、融合层同一份 —— 阈值形式漂移是这一族算法最常见的事故。
    const std::string src = std::string(kSsrGlslVersion) + kSsrSameSurfaceGlsl +
                            kSsrUpsampleCommonHead + kSsrUpsampleFsOut + kSsrHintGlsl +
                            kSsrHintDebugGlsl + kSsrUpsampleFsMain;
    prog_ = shader_mgr_->GetOrCreate("ssr_upsample", {kSsrFullscreenVs, src.c_str(), {}});
    CHECK_NE(prog_, 0u);
}

void SsrUpsample::Finalize() {
    DestroyTargets();
    prog_ = 0;
    prog_debug_draw_ = 0;
    shader_mgr_ = nullptr;
}

void SsrUpsample::DestroyTargets() {
    if (fbo_ != 0) {
        glDeleteFramebuffers(1, &fbo_);
        fbo_ = 0;
    }
    if (outputs_.reflection_tex != 0) {
        glDeleteTextures(1, &outputs_.reflection_tex);
        outputs_.reflection_tex = 0;
    }
    if (outputs_.backface_tex != 0) {
        glDeleteTextures(1, &outputs_.backface_tex);
        outputs_.backface_tex = 0;
    }
    if (outputs_.hit_dist_tex != 0) {
        glDeleteTextures(1, &outputs_.hit_dist_tex);
        outputs_.hit_dist_tex = 0;
    }
    if (debug_state_tex_ != 0) {
        glDeleteTextures(1, &debug_state_tex_);
        debug_state_tex_ = 0;
    }
    DestroyOverlayTarget();
    outputs_.debug_overlay_tex = 0;
    outputs_.width = 0;
    outputs_.height = 0;
    width_ = 0;
    height_ = 0;
}

void SsrUpsample::EnsureTargets(int w, int h) {
    if (w == width_ && h == height_ && fbo_ != 0) {
        return;
    }
    DestroyTargets();
    width_ = w;
    height_ = h;

    GLint prev_fbo = 0;
    GLint prev_active = 0;
    GLint prev_bind = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    // 建纹理必须绑一个单元：用**专用单元**并在退出时把原来的绑定还回去。
    // （以前直接用"当前活动单元"、最后绑 0 ⇒ 调用方在该单元上的绑定被 0 覆盖，
    //  而 Run 的保存/恢复是在这之后才做的，坏状态会被当成"原状态"保存。）
    glActiveTexture(GL_TEXTURE0 + kTexUnitDebugState);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind);

    // ⚠️ 反射图用 **RGBA32F**，不是 RGBA16F：消费端会拿 (rgb, a) 直接做合成
    //    （hdr − A·env + A·L·weight），16F 的量化会在 8-bit 输出的取整边界上翻像素。
    //    这一张是唯一常驻的全分辨率缓冲（1280×720 ≈ 14 MB），换"合成算式可复现"值得。
    glGenTextures(1, &outputs_.reflection_tex);
    glBindTexture(GL_TEXTURE_2D, outputs_.reflection_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    glGenTextures(1, &outputs_.backface_tex);
    glBindTexture(GL_TEXTURE_2D, outputs_.backface_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8UI, w, h, 0, GL_RED_INTEGER, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    glGenTextures(1, &outputs_.hit_dist_tex);
    glBindTexture(GL_TEXTURE_2D, outputs_.hit_dist_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, w, h, 0, GL_RED, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    // 抽样叠加的状态图：R8UI，bit0-3 状态 / bit4 背面。只给调试档 5 读回用。
    glGenTextures(1, &debug_state_tex_);
    glBindTexture(GL_TEXTURE_2D, debug_state_tex_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8UI, w, h, 0, GL_RED_INTEGER, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    glGenFramebuffers(1, &fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           outputs_.reflection_tex, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D,
                           outputs_.backface_tex, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D,
                           debug_state_tex_, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT3, GL_TEXTURE_2D,
                           outputs_.hit_dist_tex, 0);
    const GLenum bufs[4] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2,
                            GL_COLOR_ATTACHMENT3};
    glDrawBuffers(4, bufs);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE))
        << "SSR 升采样 FBO 不完整（" << w << "×" << h << "）";
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind));
    glActiveTexture(static_cast<GLenum>(prev_active));

    outputs_.width = w;
    outputs_.height = h;
}


void SsrUpsample::EnsureOverlayTarget(int w, int h) {
    if (w == overlay_w_ && h == overlay_h_ && overlay_fbo_ != 0) {
        return;
    }
    DestroyOverlayTarget();
    overlay_w_ = w;
    overlay_h_ = h;

    GLint prev_fbo = 0;
    GLint prev_active = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glActiveTexture(GL_TEXTURE0 + kTexUnitDebugState);
    GLint prev_bind = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind);
    glGenTextures(1, &overlay_tex_);
    glBindTexture(GL_TEXTURE_2D, overlay_tex_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffers(1, &overlay_fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, overlay_fbo_);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind));
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, overlay_tex_, 0);
    const GLenum buf = GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1, &buf);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE))
        << "SSR hint 调试叠加 FBO 不完整（" << w << "×" << h << "）";
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
    glActiveTexture(static_cast<GLenum>(prev_active));
}

void SsrUpsample::DestroyOverlayTarget() {
    if (overlay_fbo_ != 0) {
        glDeleteFramebuffers(1, &overlay_fbo_);
        overlay_fbo_ = 0;
    }
    if (overlay_tex_ != 0) {
        glDeleteTextures(1, &overlay_tex_);
        overlay_tex_ = 0;
    }
    overlay_w_ = 0;
    overlay_h_ = 0;
}

void SsrUpsample::SetHintUniforms(unsigned int prog, const Inputs& in) {
    // hint 核心用到的**全部** sampler（sampler 是 per-program 状态：抽样叠加 program
    // 如果不重设，会默认停在 0 号单元，读到完全错误的纹理 ⇒ 个别射线"看起来对"）。
    glUniform1i(shader_mgr_->GetUniform(prog, "uDownW"), kTexUnitDownW);
    glUniform1i(shader_mgr_->GetUniform(prog, "uDownNormal"), kTexUnitDownNormal);
    glUniform1i(shader_mgr_->GetUniform(prog, "uQueryDepth"), kTexUnitQueryDepth);
    glUniform1i(shader_mgr_->GetUniform(prog, "uQueryNormal"), kTexUnitQueryNormal);
    glUniform1i(shader_mgr_->GetUniform(prog, "uHitUv"), kTexUnitHintUv);
    glUniform1i(shader_mgr_->GetUniform(prog, "uSrcColor"), kTexUnitSrcColor);
    glUniform1i(shader_mgr_->GetUniform(prog, "uSrcDepth"), kTexUnitSrcDepth);
    glUniform1i(shader_mgr_->GetUniform(prog, "uSrcNormal"), kTexUnitSrcNormal);
    glUniform1i(shader_mgr_->GetUniform(prog, "uSlabBack"), kTexUnitSlabBack);
    glUniform1i(shader_mgr_->GetUniform(prog, "uHintEnabled"), in.hint_enabled ? 1 : 0);
    glUniform1f(shader_mgr_->GetUniform(prog, "uTanHalfFovY"), in.tan_half_fov_y);
    glUniform1f(shader_mgr_->GetUniform(prog, "uAspect"), in.aspect);
    glUniform1f(shader_mgr_->GetUniform(prog, "uMaxDistance"), in.max_distance_m);
    glUniform1f(shader_mgr_->GetUniform(prog, "uMinThickness"), in.min_thickness_m);
    glUniform1f(shader_mgr_->GetUniform(prog, "uGrazingStart"), in.grazing_start);
    glUniform1f(shader_mgr_->GetUniform(prog, "uGrazingEnd"), in.grazing_end);
    // 屏幕参数化（hint 核心 + 抽样顶点着色器共用）。
    glUniform2i(shader_mgr_->GetUniform(prog, "uFullRes"), in.full_w, in.full_h);
    glUniform2f(shader_mgr_->GetUniform(prog, "uSsrRes"), static_cast<float>(in.ssr_w),
                static_cast<float>(in.ssr_h));
    glUniform1i(shader_mgr_->GetUniform(prog, "uScale"), in.scale);
    glUniform1f(shader_mgr_->GetUniform(prog, "uNear"), in.near_plane);
    glUniform1f(shader_mgr_->GetUniform(prog, "uFar"), in.far_plane);
    // 世界厚度：θ_px 必须用 **SSR 分辨率**的高度（= N·θ_px_full）—— 与 march 同口径。
    const float fov_y = 2.0f * std::atan(in.tan_half_fov_y);
    const float theta_px_ssr = fov_y / static_cast<float>(std::max(1, in.ssr_h));
    glUniform1f(shader_mgr_->GetUniform(prog, "uThicknessC"), in.thickness_pixels * theta_px_ssr);
}

void SsrUpsample::BuildDebugOverlay(const Inputs& in, int ratio, int state) {
    // 调试绘制 program **懒编译**：只有真的用调试档才链接（也避免某些驱动上
    // 顶点纹理单元不足导致链接失败时把正常渲染一起拖死）。
    if (prog_debug_draw_ == 0) {
        const std::string draw_vs = std::string(kSsrGlslVersion) + kSsrSameSurfaceGlsl +
                                    kSsrUpsampleCommonHead +
                                    kSsrHintGlsl + kSsrHintDebugDrawCommon + kSsrHintDebugDrawVs;
        const std::string draw_fs = std::string(kSsrGlslVersion) + kSsrHintDebugDrawFs;
        prog_debug_draw_ = shader_mgr_->GetOrCreate("ssr_hint_debug_draw",
                                                   {draw_vs.c_str(), draw_fs.c_str(), {}});
        CHECK_NE(prog_debug_draw_, 0u);
    }
    EnsureOverlayTarget(in.full_w, in.full_h);
    const int w = in.full_w;
    const int h = in.full_h;

    // ① 读回状态图（R8UI，1 字节/像素）。这是本档唯一的 CPU⇄GPU 往返，
    //    只在调试档发生；读回的是**本帧**刚画完的结果。
    state_readback_.assign(static_cast<size_t>(w) * h, 0);
    // ⚠️ 必须把 PACK_ALIGNMENT 设成 1：glGetTexImage 默认按 4 字节对齐补行。
    //    宽不是 4 的倍数时（交互窗口常见，如 1294），它会按 ceil(w/4)*4 写行 ⇒
    //    **写越过我们按 w*h 分配的缓冲区**（堆破坏），而且行数据会错位。
    GLint prev_pack = 4;
    glGetIntegerv(GL_PACK_ALIGNMENT, &prev_pack);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glActiveTexture(GL_TEXTURE0 + kTexUnitDebugState);
    glBindTexture(GL_TEXTURE_2D, debug_state_tex_);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED_INTEGER, GL_UNSIGNED_BYTE, state_readback_.data());
    glPixelStorei(GL_PACK_ALIGNMENT, prev_pack);

    // 状态图导出（调试用，环境变量）：P5 PGM，行序 = 图像行序。
    // 用于离线核对"四色图里看不到的状态"（状态色会被材质权重压暗）。
    if (const char* pgm = std::getenv("SSR_HINT_STATE_PGM")) {
        FILE* f = std::fopen(pgm, "wb");
        if (f != nullptr) {
            std::fprintf(f, "P5\n%d %d\n255\n", w, h);
            for (int y = h - 1; y >= 0; --y) {
                std::fwrite(state_readback_.data() + static_cast<size_t>(y) * w, 1, w, f);
            }
            std::fclose(f);
        }
    }

    // ② 抽样：状态匹配 + hash % ratio == 0；按 hash 排序取前 N 个（确定性、不闪烁）。
    struct Cand {
        uint32_t hash;
        int x;
        int y;
        int backface;
    };
    std::vector<Cand> cand;
    cand.reserve(256);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const unsigned char bits = state_readback_[static_cast<size_t>(y) * w + x];
            if (static_cast<int>(bits & 0x0fu) != state) {
                continue;
            }
            // 只抽**真反射体**：合成端对 attr.a <= 0.75 的像素返回原 hdr，状态色不可见。
            if ((bits & 0x20u) == 0u) {
                continue;
            }
            const uint32_t hv = HashPixel(x, y);
            if (hv % static_cast<uint32_t>(ratio) != 0u) {
                continue;
            }
            cand.push_back({hv, x, y, ((bits & 0x10u) != 0u) ? 1 : 0});
        }
    }
    std::sort(cand.begin(), cand.end(),
              [](const Cand& a, const Cand& b) { return a.hash < b.hash; });
    if (static_cast<int>(cand.size()) > kDebugMaxObjects) {
        cand.resize(kDebugMaxObjects);
    }
    const int n = static_cast<int>(cand.size());
    if (n == 0) {
        return;   // 没有对象：outputs_.debug_overlay_tex 保持 0（消费端不混合）
    }

    std::vector<GLint> px(static_cast<size_t>(n) * 2);
    std::vector<GLint> bf(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        px[static_cast<size_t>(i) * 2] = cand[i].x;
        px[static_cast<size_t>(i) * 2 + 1] = cand[i].y;
        bf[i] = cand[i].backface;
    }

    // ③ 画：射线（线段）+ 实际命中点 + 4 个 Q 核。颜色 = 对象序号的紫色系循环。
    //    clear 颜色 / 线宽是我们改的全局状态，画完立刻还回去（调用方不该看见）。
    GLfloat prev_clear[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    GLfloat prev_line_width = 1.0f;
    glGetFloatv(GL_COLOR_CLEAR_VALUE, prev_clear);
    glGetFloatv(GL_LINE_WIDTH, &prev_line_width);
    glBindFramebuffer(GL_FRAMEBUFFER, overlay_fbo_);
    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(prog_debug_draw_);
    // 抽样顶点着色器要读同一批 hint 纹理（主 pass 刚用完，仍绑在同一组单元上）。
    SetHintUniforms(prog_debug_draw_, in);
    glUniform2iv(shader_mgr_->GetUniform(prog_debug_draw_, "uDbgPx"), n, px.data());
    glUniform1iv(shader_mgr_->GetUniform(prog_debug_draw_, "uDbgBf"), n, bf.data());
    glUniform1i(shader_mgr_->GetUniform(prog_debug_draw_, "uDbgCount"), n);
    glEnable(GL_PROGRAM_POINT_SIZE);
    glUniform1i(shader_mgr_->GetUniform(prog_debug_draw_, "uDbgKind"), 0);
    glUniform1i(shader_mgr_->GetUniform(prog_debug_draw_, "uDbgRound"), 0);
    glLineWidth(1.0f);
    glDrawArraysInstanced(GL_LINES, 0, 2, n);
    glUniform1i(shader_mgr_->GetUniform(prog_debug_draw_, "uDbgKind"), 1);
    glUniform1i(shader_mgr_->GetUniform(prog_debug_draw_, "uDbgRound"), 1);
    glUniform1f(shader_mgr_->GetUniform(prog_debug_draw_, "uDbgPointPx"), 9.0f);
    glDrawArraysInstanced(GL_POINTS, 0, 1, n);
    glUniform1i(shader_mgr_->GetUniform(prog_debug_draw_, "uDbgKind"), 2);
    glUniform1f(shader_mgr_->GetUniform(prog_debug_draw_, "uDbgPointPx"), 5.0f);
    glDrawArraysInstanced(GL_POINTS, 0, 1, n * 4);
    // 起点 P（= 抽样到的橙色像素本身）：小点，让"两端"都有标记。
    glUniform1i(shader_mgr_->GetUniform(prog_debug_draw_, "uDbgKind"), 3);
    glUniform1f(shader_mgr_->GetUniform(prog_debug_draw_, "uDbgPointPx"), 7.0f);
    glDrawArraysInstanced(GL_POINTS, 0, 1, n);
    glDisable(GL_PROGRAM_POINT_SIZE);
    glClearColor(prev_clear[0], prev_clear[1], prev_clear[2], prev_clear[3]);
    glLineWidth(prev_line_width);
    outputs_.debug_overlay_tex = overlay_tex_;
}

const SsrUpsample::Outputs& SsrUpsample::Run(const Inputs& in) {
    CHECK(shader_mgr_ != nullptr) << "SsrUpsample::Run 前必须先 Init";
    CHECK_NE(in.mip_tex, 0u) << "SsrUpsample::Inputs::mip_tex 未设置";
    CHECK_GE(in.mip_levels, 1) << "SsrUpsample::Inputs::mip_levels 必须 ≥ 1";
    CHECK_NE(in.down_w_tex, 0u) << "SsrUpsample::Inputs::down_w_tex 未设置";
    CHECK_NE(in.down_normal_tex, 0u) << "SsrUpsample::Inputs::down_normal_tex 未设置";
    CHECK_NE(in.query_depth_tex, 0u) << "SsrUpsample::Inputs::query_depth_tex 未设置";
    CHECK_NE(in.query_normal_tex, 0u) << "SsrUpsample::Inputs::query_normal_tex 未设置";
    CHECK_NE(in.query_rough_tex, 0u) << "SsrUpsample::Inputs::query_rough_tex 未设置";
    CHECK_NE(in.backface_tex, 0u) << "SsrUpsample::Inputs::backface_tex 未设置";
    CHECK_GT(in.full_w, 0);
    CHECK_GT(in.full_h, 0);
    CHECK_GT(in.ssr_w, 0);
    CHECK_GT(in.ssr_h, 0);
    CHECK_GE(in.scale, 1);
    CHECK_LE(in.scale, 4);
    CHECK_GT(in.near_plane, 0.0f);
    CHECK_GT(in.far_plane, in.near_plane);
    CHECK_GT(in.depth_tolerance, 0.0f) << "depth_tolerance 必须 > 0（= 0 会让权重变成 inf）";
    CHECK_GT(in.hard_cut, 0.0f);
    CHECK_GE(in.weight_floor, 0.0f);
    CHECK_GE(in.roughness_to_lod, 0.0f);

    // hint 打开时才校验那一组（关闭时允许全为 0 ⇒ 不绑定、零成本）。
    if (in.hint_enabled) {
        CHECK_NE(in.hit_uv_tex, 0u) << "hint 打开但 hit_uv_tex 未设置";
        CHECK_NE(in.source_color_tex, 0u) << "hint 打开但 source_color_tex 未设置";
        CHECK_NE(in.source_depth_tex, 0u) << "hint 打开但 source_depth_tex 未设置";
        CHECK_NE(in.source_normal_tex, 0u) << "hint 打开但 source_normal_tex 未设置";
        CHECK_NE(in.slab_back_tex, 0u) << "hint 打开但 slab_back_tex 未设置";
        CHECK_GT(in.tan_half_fov_y, 0.0f) << "hint 打开但 tan_half_fov_y 未设置";
        CHECK_GT(in.aspect, 0.0f) << "hint 打开但 aspect 未设置";
        CHECK_GT(in.max_distance_m, 0.0f) << "hint 打开但 max_distance_m 未设置";
        CHECK_GT(in.thickness_pixels, 0.0f) << "hint 打开但 thickness_pixels 未设置";
        CHECK_GT(in.min_thickness_m, 0.0f) << "hint 打开但 min_thickness_m 未设置";
    }

    EnsureTargets(in.full_w, in.full_h);
    outputs_.debug_overlay_tex = 0;

    // 调试档 / 抽样参数的唯一解析点（环境变量是 headless 的覆盖入口）。
    int dbg_mode = in.hint_debug;
    int dbg_x = 0;
    int dbg_y = 0;
    int dbg_ratio = std::max(2, in.hint_debug_ratio);
    int dbg_state = in.hint_debug_state;
    if (const char* dbg = std::getenv("SSR_HINT_DEBUG")) {
        if (std::sscanf(dbg, "px:%d,%d", &dbg_x, &dbg_y) == 2) {
            dbg_mode = 2;
        } else if (std::strcmp(dbg, "alpha") == 0) {
            dbg_mode = 3;
        } else if (std::strcmp(dbg, "conf") == 0) {
            dbg_mode = 4;
        } else if (std::strncmp(dbg, "sample", 6) == 0) {
            dbg_mode = 5;
            int r = 0;
            if (std::sscanf(dbg, "sample:%d", &r) == 1 && r > 1) {
                dbg_ratio = r;
            }
        } else {
            dbg_mode = 1;
        }
    }
    if (const char* senv = std::getenv("SSR_HINT_SAMPLE_STATE")) {
        dbg_state = std::atoi(senv);
    }
    CHECK_GE(dbg_state, 1) << "SSR_HINT_SAMPLE_STATE 必须在 1..5";
    CHECK_LE(dbg_state, 5) << "SSR_HINT_SAMPLE_STATE 必须在 1..5";

    GLint prev_fbo = 0;
    GLint prev_viewport[4] = {0, 0, 0, 0};
    GLint prev_prog = 0;
    GLint prev_active = 0;
    GLint prev_blend = 0;
    GLint prev_depth = 0;
    GLint prev_cull = 0;
    GLint prev_scissor = 0;
    GLint prev_point_size = 0;
    GLint prev_bind[kTexUnitCount] = {};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_VIEWPORT, prev_viewport);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    prev_blend = glIsEnabled(GL_BLEND);
    prev_depth = glIsEnabled(GL_DEPTH_TEST);
    prev_cull = glIsEnabled(GL_CULL_FACE);
    prev_scissor = glIsEnabled(GL_SCISSOR_TEST);
    prev_point_size = glIsEnabled(GL_PROGRAM_POINT_SIZE);
    for (int u = 0; u < kTexUnitCount; ++u) {
        glActiveTexture(GL_TEXTURE0 + u);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind[u]);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, in.full_w, in.full_h);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glUseProgram(prog_);

    glActiveTexture(GL_TEXTURE0 + kTexUnitMip);
    glBindTexture(GL_TEXTURE_2D, in.mip_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitDownW);
    glBindTexture(GL_TEXTURE_2D, in.down_w_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitDownNormal);
    glBindTexture(GL_TEXTURE_2D, in.down_normal_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitQueryDepth);
    glBindTexture(GL_TEXTURE_2D, in.query_depth_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitQueryNormal);
    glBindTexture(GL_TEXTURE_2D, in.query_normal_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitQueryRough);
    glBindTexture(GL_TEXTURE_2D, in.query_rough_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitBackface);
    glBindTexture(GL_TEXTURE_2D, in.backface_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitHitDist);
    glBindTexture(GL_TEXTURE_2D, in.hit_dist_tex);
    // hint 关闭时这几张可以是 0：绑 0 = 解绑，而着色器里那一整块被 uniform 分支跳过。
    glActiveTexture(GL_TEXTURE0 + kTexUnitHintUv);
    glBindTexture(GL_TEXTURE_2D, in.hit_uv_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitSrcColor);
    glBindTexture(GL_TEXTURE_2D, in.source_color_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitSrcDepth);
    glBindTexture(GL_TEXTURE_2D, in.source_depth_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitSrcNormal);
    glBindTexture(GL_TEXTURE_2D, in.source_normal_tex);
    glActiveTexture(GL_TEXTURE0 + kTexUnitSlabBack);
    glBindTexture(GL_TEXTURE_2D, in.slab_back_tex);

    SetHintUniforms(prog_, in);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uHintDebug"), dbg_mode);
    glUniform2i(shader_mgr_->GetUniform(prog_, "uHintDebugPx"), dbg_x, dbg_y);

    glUniform1i(shader_mgr_->GetUniform(prog_, "uSsrMip"), kTexUnitMip);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uDownW"), kTexUnitDownW);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uDownNormal"), kTexUnitDownNormal);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uQueryDepth"), kTexUnitQueryDepth);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uQueryNormal"), kTexUnitQueryNormal);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uQueryRough"), kTexUnitQueryRough);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uBackface"), kTexUnitBackface);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uHitDist"), kTexUnitHitDist);
    glUniform1i(shader_mgr_->GetUniform(prog_, "uHitDistOn"),
                in.hit_dist_tex != 0u ? 1 : 0);
    glUniform2i(shader_mgr_->GetUniform(prog_, "uFullRes"), in.full_w, in.full_h);
    glUniform2f(shader_mgr_->GetUniform(prog_, "uSsrRes"), static_cast<float>(in.ssr_w),
                static_cast<float>(in.ssr_h));
    glUniform1i(shader_mgr_->GetUniform(prog_, "uScale"), in.scale);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uNear"), in.near_plane);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uFar"), in.far_plane);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uMipMaxLod"),
                static_cast<float>(in.mip_levels - 1));
    glUniform1f(shader_mgr_->GetUniform(prog_, "uRoughToLod"), in.roughness_to_lod);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uRangeDepthRatio"), in.depth_tolerance);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uHardCut"), in.hard_cut);
    glUniform1f(shader_mgr_->GetUniform(prog_, "uWeightFloor"), in.weight_floor);

    glDrawArrays(GL_TRIANGLES, 0, 3);

    // 抽样叠加（调试档 5）：状态图刚画完，读回来挑对象再画一遍。
    if (dbg_mode == 5) {
        BuildDebugOverlay(in, dbg_ratio, dbg_state);
    }

    glUseProgram(static_cast<GLuint>(prev_prog));
    for (int u = 0; u < kTexUnitCount; ++u) {
        glActiveTexture(GL_TEXTURE0 + u);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_bind[u]));
    }
    glActiveTexture(static_cast<GLenum>(prev_active));
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
    glViewport(prev_viewport[0], prev_viewport[1], prev_viewport[2], prev_viewport[3]);
    if (prev_blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    if (prev_depth) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    if (prev_cull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
    if (prev_scissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
    if (prev_point_size) glEnable(GL_PROGRAM_POINT_SIZE); else glDisable(GL_PROGRAM_POINT_SIZE);

    return outputs_;
}

}  // namespace jpov
