// JPOV 深度误差模型 —— 唯一定义处（实心 pass 深度纹理 + CSM 阴影深度比较）
//
// 为什么需要这个头文件：
//   2026-12-21 跨平台（Windows RTX 5060 Ti / NVIDIA vs Linux llvmpipe）实测发现：
//   同一个相机、同一场景，实心 pass 的深度结果在两台机器上**逐像素不同**，且这不是
//   bug —— GL 规范只约束 depth buffer 的存储格式与「minimum resolvable difference r」，
//   不约束片元深度的插值精度（GL_ARB_depth_buffer_float：r 是 implementation-dependent；
//   GL_ARB_clip_control 明确说精度取决于 plane equation setup / 亚像素位数 / 插值实现）。
//   这些误差会原样流进两个下游消费者：
//     · GTAO / SSR 等屏幕空间效果：用 MRT#1 深度反投影视空间位置；
//     · CSM 阴影比较：shadow map 的 caster 深度是 varying 插值，与主 pass 的解析深度
//       存在同类的 GPU 间差异。
//   所以把「误差有多大、怎么随深度缩放、容差取多少」集中到这一处，shader 只引用
//   Jpov* 函数/常量，不再各自散落 hardcode。
//
// ── 实测数据（2026-12-21，R=900 机位，near=0.05 / far=12000，1280×720）──
//   文件：solid_scene_depth_mrt.bin（MRT#1，gl_FragCoord.z，reversed-Z 窗口深度）
//        Windows vs Linux 共 732,416 个非空像素：
//      |Δz_ndc|：mean 3.8e-8，p99 9.2e-8，max 1.0e-7
//      并且 Δz_ndc 与深度几乎无关（近似加性），另带一个屏幕 x 的线性项
//        （拟合 Δz_ndc ≈ -2.49e-8 + 6.18e-8·x_ndc，残差 rms 1.1e-8）。
//   换算到线性视深 d（米；reversed-Z：z_ndc = n(f-d)/(d(f-n))）：
//      |Δd| = |Δz_ndc| · (f-n) · d² / (n·f)     ← **二次**（不是乘法常数、不是分段线性）
//      |Δd|/d = |Δz_ndc| · (f-n) · d / (n·f)    ← 相对误差随 d 线性增长
//   实测分箱（|Δd| 的均值 / p99；相对误差的均值 / p99）：
//      d≈300m：0.12m / 0.28m；3.1e-4 / 7.1e-4
//      d≈750m：0.43m / 1.01m；5.9e-4 / 1.2e-3
//      d≈1500m：1.45m / 3.52m；9.4e-4 / 2.0e-3
//      d≈3000m：3.89m / 12.06m；1.32e-3 / 3.7e-3
//    整体相对误差：mean 6.6e-4，p99 2.7e-3，max 4.0e-3。
//   注：量级比 Vulkan 规范对非 shader 浮点运算的 "about 1 part in 10^5" 和经验值
//   （XeGTAO 对 FP32 depth 用 0.99999 的 1e-5 偏置）更大，怀疑来自本场景顶天立地的
//   地面大三角形（被 near 裁剪）与 near/far=0.05/12000 的大比例；换场景可能不同。
//   → 因此统一模型定义在 **NDC z 的绝对误差界** 上：这是与 near/far 无关的量，
//     下游换算时自动随 near/far 与距相机远近平滑缩放，不需要分段表。
//
// 用法：
//   1) 需要 GLSL 片段的 shader：把 JpovDepthErrorGlsl() 拼进 fragment shader（见
//      Object3DRenderer / InstancedObjectRenderer / SkeletonRenderer / AoRenderer）。
//   2) CSM 消费端（三份 PBR FS）：逐 tap 深度比较用 JpovShadowDepthCompareEps(cur, texel_w)。
//   3) 屏幕空间深度消费者（GTAO）：用 JpovSolidDepthErrorBound(d, n, f) 得到
//      线性视深 d 处的绝对位置误差界（米），用于中心样本向相机偏置与可信度截断。
//
// ⚠️ 数值只有这一份（下面的 constexpr），GLSL 字符串由它们格式化生成 —— 不要另抄数字。

#ifndef JPOV_SRC_DEPTH_ERROR_H_
#define JPOV_SRC_DEPTH_ERROR_H_

#include <cstdio>
#include <string>

namespace jpov {

// 实心 pass 深度纹理（MRT#1 gl_FragCoord.z）在 NDC z 上的绝对误差上界。
// 实测 max 1.0e-7（732k 像素），取 1.5× 余量。经验上界，非规范保证；换 GPU / near-far
// 比例时应重新标定（若有新 dump：更新这里 + 注释里的实测表）。
inline constexpr float kSolidDepthNdcErr = 1.5e-7f;

// CSM 阴影深度比较容差（shadow map 存的是线性光空间深度，单位米）：
//   2026-12-21 导出 C4 cascade 的 Windows/Linux shadow dump 对比（14,064 个非空 texel）：
//   |Δdepth| **近似常数、与 cur 基本无关**：mean 6.7e-3 m，max 2.09e-2 m（cur 0..2000m
//   各分箱的 max 都在 1.4e-2..2.1e-2）；相对误差只在 cur 很小时才大（max 0.15% @ cur=10m）。
//   来源是光栅化亚像素量化：error ≈ 纹素深度跨度 / 2^subpixel ≈ 0.4% × texelW（C4 5.43m
//   → 0.021m）⇒ 容差必须带一个**纹素相对项**（只按 cur 相对缩放会在 cur≈0 附近漏掉）。
//   三项取 max：
//   · 常数 kShadowDepthEps = 0.01m；
//   · 相对 2e-4·|cur|（~3× 实测 7e-5 的 C4 柱面差）；
//   · 纹素 0.01·texelW（C4=0.054m，≈2.6× 实测 max；cascade 纹素越大插值误差越大）。
//   ⚠️ 2026-12-21 曾把本常数临时提到 0.04：当时依据「地面投影条带需 gain×4」——后来查明那个
//     条带是 snprintf 格式串里裸 '%' 把三个常量打乱成 eps=2e-4/rel=0/texel≈0 导致的回归
//     （见下方注释的 %%）；gain×4 只是把 2e-4 拉到 8e-4。修好转义后 eps=0.01 即恢复原值，
//     不需要 0.04（否则近景小物体有 peter-pan 风险，此前 eps=0.05 实测会抹蓝人真自阴影）。
inline constexpr float kShadowDepthEps = 0.01f;
inline constexpr float kShadowDepthEpsRel = 2.0e-4f;
inline constexpr float kShadowDepthEpsTexel = 0.01f;

// 与上面三个 constexpr 同源的 GLSL 片段（格式化一次，进程内常驻）。
// 说明：GLSL 侧函数名 JpovSolidDepthErrorBound / JpovSolidDepthRelErrorBound 等。
inline const char* JpovDepthErrorGlsl() {
    static const std::string src = []() {
        char buf[4096];
        std::snprintf(buf, sizeof(buf), R"glsl(
// ===== JPOV 深度误差模型（唯一真值源：tools/jpov/src/depth_error.h） =====
// 实心 pass 深度纹理（MRT#1，gl_FragCoord.z）测量：两平台 |Δz_ndc| max ≈ 1.0e-7，
// mean 3.8e-8；在 NDC z 上是加性误差（→ 线性深度误差 ∝ d²）。
const float kJpovSolidDepthNdcErr = %.9g;

// 线性视深 d（米）处的绝对位置误差界（米）；d = n*f/(z*(f-n)+n) 的逆。
// 推导：|Δd| = |Δz_ndc| * (f-n) * d² / (n*f)。
float JpovSolidDepthErrorBound(float d, float near_plane, float far_plane) {
    return kJpovSolidDepthNdcErr * d * d * (far_plane - near_plane)
           / max(near_plane * far_plane, 1.0e-20);
}

// 相对误差界（无量纲）：|Δd|/d = |Δz_ndc|*(f-n)*d/(n*f)。
float JpovSolidDepthRelErrorBound(float d, float near_plane, float far_plane) {
    return JpovSolidDepthErrorBound(d, near_plane, far_plane) / max(d, 1.0e-6);
}

// CSM 逐 tap 深度比较容差（米）：常数 + 相对项 + 纹素项（shadow dump 实测：误差近似常数
// ~0.4%% texelW；三项取 max 给足余量）。
const float kJpovShadowDepthEps = %.9g;
const float kJpovShadowDepthEpsRel = %.9g;
const float kJpovShadowDepthEpsTexel = %.9g;
float JpovShadowDepthCompareEps(float cur, float texel_w) {
    return max(kJpovShadowDepthEps,
               max(kJpovShadowDepthEpsRel * abs(cur), kJpovShadowDepthEpsTexel * texel_w));
}
)glsl",
                     static_cast<double>(kSolidDepthNdcErr),
                     static_cast<double>(kShadowDepthEps),
                     static_cast<double>(kShadowDepthEpsRel),
                     static_cast<double>(kShadowDepthEpsTexel));
        return std::string(buf);
    }();
    return src.c_str();
}

}  // namespace jpov

#endif  // JPOV_SRC_DEPTH_ERROR_H_
