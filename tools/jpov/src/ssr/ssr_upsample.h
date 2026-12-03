// JPOV SSR — 升采样（SSR 分辨率的 A 预乘结果 → 全分辨率）
//
// 输入是 SsrFilter 的**覆盖率预乘 mip 链**（rgb = 覆盖率加权平均辐亮度，a = 该级覆盖率）
// 加上**查询像素自己的**全分辨率几何（深度/法线/roughness），输出全分辨率的两张图：
//   reflection_tex —— RGBA32F：rgb = 平均辐亮度（未乘 Fresnel/AO），a = 覆盖率 A
//   backface_tex   —— R8UI：bit0 = 该像素采用的是**背面命中**（见 ssr_shader.h 的编码）
//
// 为什么需要它（不在低分辨率直接合成）：
//   ① 反射体边界要抗锯齿。A 是"这一格有多少像素真的是命中"，覆盖率随 mip 一起下降 ⇒
//      边缘天然软化，不需要额外开关。
//   ② 低分辨率格子跨到另一张表面时不能把颜色串过来 —— 这就是**双边**值域项
//      （1/z 的屏幕仿射预测 + 法线夹角），见下面 WScreenGrad 的注释。
//
// 三条必须守住的细节（都是这一行算法最容易做错的地方）：
//   ① 颜色按覆盖率**预乘加权**（Σ(w·A·L) / Σ(w·A)），不是简单 box 平均。
//      未命中像素的 rgb 无意义（写 0），直接平均 ⇒ "越粗糙越暗"。
//   ② 空间权用**双线性**（2×2），值域权用软权 + 权重下限 ⇒ Σw 永不为 0，不出孔洞。
//   ③ A 从预乘和里**除回去**（den/wsum），不是直接相加。
//
// 生命周期：Init(shader_mgr) → 每帧 Run(inputs) → Finalize()（析构也会调）。
// 输入纹理全部**借用**（mip_tex / backface_tex 是装置的内部目标，其余是全分辨率输入）；
// 两张输出是本类持有的，下一次 Run 改写。Run 自己保存/恢复调用方的 GL 状态。

#ifndef JPOV_SRC_SSR_SSR_UPSAMPLE_H_
#define JPOV_SRC_SSR_SSR_UPSAMPLE_H_

#include <vector>

namespace jpov {

class ShaderManager;

class SsrUpsample {
public:
    // 一趟的全部输入（只读）。全部必填：0 = 未设置 ⇒ FATAL。
    struct Inputs {
        unsigned int mip_tex = 0;           // RGBA16F，带 mip 链（SsrFilter::mip_tex()）
        int mip_levels = 0;                 // ≥ 1（LOD 上限 = 级数 − 1）
        unsigned int down_w_tex = 0;        // R32F，**查询**的 SSR 分辨率 w = 1/z（0 = 空）
        unsigned int down_normal_tex = 0;   // RGBA16F，查询的 SSR 分辨率视空间法线
        unsigned int query_depth_tex = 0;   // R32F，全分辨率窗口深度（1 = 无数据）
        unsigned int query_normal_tex = 0;  // RGBA16F，全分辨率视空间法线
        unsigned int query_rough_tex = 0;   // RGBA16F，全分辨率，**只读 .a** = roughness
        unsigned int backface_tex = 0;      // R8UI，SSR 分辨率 bit0 = 背面命中
        int full_w = 0;                     // > 0
        int full_h = 0;                     // > 0
        int ssr_w = 0;                      // > 0
        int ssr_h = 0;
        int scale = 0;                      // 1..4（全分辨率 / SSR 分辨率的整数倍率）
        float near_plane = 0.0f;            // > 0
        float far_plane = 0.0f;             // > near
        float roughness_to_lod = 0.0f;      // ≥ 0：roughness → LOD 的斜率

        // ---- hint 细化（"喷雾"，2026-12-01）----
        // 语义：用低分辨率 SSR 的命中位置（Q）当提示，在本像素自己的候选窗口里重新做
        // 全分辨率求交，命中的格子用它的颜色**覆盖** L。**只改 L** —— A 与 backface 由
        // 本趟原样输出（调用方不需要做任何事）。
        // `hint_enabled == false` 时下面四个纹理可以不设（0），也不参与校验。
        unsigned int hit_uv_tex = 0;        // SSR 分辨率 RG32F：xy = Q 的 uv；x < 0 = 无命中
        unsigned int source_color_tex = 0;  // 全分辨率 RGBA16F（纯辐亮度）
        unsigned int source_depth_tex = 0;  // 全分辨率 R32F 窗口深度（1 = 无数据）
        unsigned int source_normal_tex = 0; // 全分辨率 RGBA16F（rgb = 法线，a = 掩码）
        unsigned int slab_back_tex = 0;     // SSR 分辨率 R32F：同面并集柱体的 back（w 阈值）
        bool hint_enabled = false;          // 总闸（默认关 ⇒ 逐字节等于旧行为）
        float hint_radius_texels = 0.0f;    // > 0：Q 盘半径 r，**单位 = SSR texel**
        // 替换率的掠射项（与主 pass 的 A 掠射淡出同一套 kappa 公式）。
        float grazing_start = 2.0f;         // kappa ≥ 它开始降低替换率
        float grazing_end = 10.0f;          // kappa ≥ 它替换率为 0
        int hint_debug = 0;                 // 0=关 1=三色状态 2=叠加 3=alpha 4=置信度 5=抽样叠加
        int hint_normal_source = 2;         // 2=低分最近邻（默认）；1=低分双线性；0=全分辨率
        // 抽样叠加（hint_debug == 5）：在状态 == hint_debug_state 的像素里按 1/N 抽样，
        // 把射线/实际命中点/4 个 Q 核画到 debug_overlay_tex（同一对象一种紫色系颜色）。
        int hint_debug_ratio = 50;           // > 1：抽样比例 1/N
        int hint_debug_state = 5;            // 要抽的状态（5 = 橙 / 窗口外命中）；调试用
        // Q 核邻域边长 K：2 = 4 邻（2×2，默认/旧行为）；3 = 9 核；4 = 16 核。
        // 只影响 q_pred 的插值（生产与四色图都会变），是"加大核能否缓解类型 1 miss"的开关。
        int hint_kernel = 2;
        // 核的用法：1 = 每核一盘并集（设计原方案，默认）；0 = 加权平均单盘（A/B 用）。
        int hint_kernel_mode = 1;
        float tan_half_fov_y = 0.0f;        // > 0（hint 打开时必填）
        float aspect = 0.0f;                // > 0（hint 打开时必填）
        float max_distance_m = 0.0f;        // > 0（hint 打开时必填）
        // 厚度：喷雾必须与 march 用**同一个世界厚度** ⇒ 系数按 **SSR 分辨率**的 θ_px 算
        //（θ_px_ssr = fov_y / ssr_height = N·θ_px_full）。用全分辨率高度会让柱子薄 N 倍。
        float thickness_pixels = 0.0f;      // > 0（hint 打开时必填），单位 = SSR 像素
        float min_thickness_m = 0.0f;       // > 0（hint 打开时必填）
        float depth_tolerance = 0.0f;       // > 0：值域软权尺度（相对残差）
        float hard_cut = 0.0f;              // > 0：残差超过它 ⇒ 硬拒（跨剪影）
        float weight_floor = 0.0f;          // ≥ 0：非硬拒像素的权重下限（相对空间权）
    };

    // 本帧的输出（模块自持，别跨帧缓存）。
    struct Outputs {
        unsigned int reflection_tex = 0;  // RGBA32F：rgb = 辐亮度，a = 覆盖率
        unsigned int backface_tex = 0;    // R8UI：bit0
        // 抽样叠加图（RGBA8，全分辨率）：a = 0 表示这里没有叠加。
        // **只有** hint_debug == 5 时非 0；其余档位恒 0（消费端据此决定是否混合）。
        unsigned int debug_overlay_tex = 0;
        int width = 0;
        int height = 0;
    };

    SsrUpsample();
    ~SsrUpsample();
    SsrUpsample(const SsrUpsample&) = delete;
    SsrUpsample& operator=(const SsrUpsample&) = delete;

    // Pre-condition: GL context 已激活。可重复调用（先内部 Finalize 再重建）。
    void Init(ShaderManager* shader_mgr);
    void Finalize();

    // 跑一趟。尺寸变化时内部重建目标（热路径零分配）；返回前恢复调用方的 GL 状态。
    const Outputs& Run(const Inputs& in);

private:
    void EnsureTargets(int w, int h);
    void DestroyTargets();
    void EnsureOverlayTarget(int w, int h);
    void DestroyOverlayTarget();
    // 抽样叠加：读回状态 → 选对象 → 用线段/点画进 overlay。
    // Pre-condition: 主 pass 已经画完（状态纹理里有本帧结果）。
    void BuildDebugOverlay(const Inputs& in, int ratio, int state, int normal_source,
                           int kernel, int kernel_mode);
    // hint 相关的 uniform（核心块 + 抽样绘制 program 共用；调用前先 glUseProgram）。
    void SetHintUniforms(unsigned int prog, const Inputs& in, int normal_source, int kernel,
                         int kernel_mode);

    ShaderManager* shader_mgr_ = nullptr;
    unsigned int prog_ = 0;
    unsigned int fbo_ = 0;
    unsigned int debug_state_tex_ = 0;   // R8UI：bit0-3 = gHintState，bit4 = 背面命中
    unsigned int overlay_fbo_ = 0;
    unsigned int overlay_tex_ = 0;       // RGBA8 全分辨率叠加图
    unsigned int prog_debug_draw_ = 0;   // 抽样叠加（GL_LINES/GL_POINTS）
    int overlay_w_ = 0;
    int overlay_h_ = 0;
    std::vector<unsigned char> state_readback_;
    Outputs outputs_;
    int width_ = 0;
    int height_ = 0;
};

}  // namespace jpov

#endif  // JPOV_SRC_SSR_SSR_UPSAMPLE_H_
