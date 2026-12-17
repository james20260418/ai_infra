// JPOV SSR V2 —— Hi-Z 加速的屏幕空间反射（Phase 1 + Phase 2）
//
// 与 V1（ssr_chain.h 的 SsrChain）**并列**的另一条路：
//
//   V1: 降采样 → 同面并集 → 分段并行 DDA → 粗糙度预滤波 mip 链 → 升采样
//   V2: 不做升降采样；全分辨率 **N=1**；建 min-max Hi-Z 金字塔 → 每像素一条射线
//       做 stackless 逐层遍历 → 取色 + A（直接全分辨率输出）
//
// 为什么要它：V1 的逐像素 DDA 的覆盖 = max_ray_pixels（屏幕预算）；
// Hi-Z 用 64 次迭代就能覆盖整屏（空旷处整块跳过），代价是"同一预算下
// 掠射/大平面会退化成逐像素"——那正是 max_iterations 硬上限 + 后续 A 衰减要管的事。
//
// ── Phase 1（结构，2026-12-17 Danis 定）──
//   · **不加** s_span（预算）衰减；fade_budget_pixels 在这里**强制为 0**。
//   · A 只保留 V1 的其它效应（反射体贴边 / 命中点贴边 / 掠射 kappa）。
//   · 正确性先过关：`max_level = 0` 时整条循环退化成逐像素 DDA（level 0 的
//     [back, front] 就是该 texel 的柱体 ⇒ 判据与 V1 的 SsrCellHit 逐字等价）。
//     先跑通 0，再逐级把 max_level 加大。
//   · 与 V1 共享的"踩过的坑"：窗口深度→w 的预处理（SsrDownsample，scale=1 直通）、
//     同面并集柱体（SsrSlabBack）、朝向判据（法线，不是 w_in）和背面命中编码、
//     起点格跳过、`s = 格内中点`、A 的三条淡出（除预算带外）。
// ── Phase 2（A 的预算衰减，2026-12-17 Danis 定）──
//   · 按「迭代次数」淡出在 Hi-Z 下不行：迭代数被粗块粒度量化 ⇒ 全图织出格子纹
//     （Danis 实测；Babylon 线性式成立的前提是固定步长 marcher 的 iter ≈ 连续距离）。
//   · 改成「预算耗尽附近的门控 à-trous 小波遮丑」：
//     trace 的 type=4（Exhausted）→ 1/8 粗 gate（8×8 块内是否耗尽）→ 粗图膨胀 halo 圈
//     → 全分辨率门控 à-trous（gate=0 像素直通 1 fetch；gate=1 才跑 5×5 B3 小波）。
//     只在「附近」付代价；纯空间、确定性、无需 TAA。半径 = budget_denoise_px（0 = 关）。
//
// 输入/输出类型直接复用 ssr_chain.h 的 SsrSource / SsrQuery / SsrParams / SsrChainResult
// （同契约：全分辨率进、全分辨率出；rgb 纯辐亮度；a = A；a=0 时 rgb 无意义）。
//
// 采样器槽位：公共 6 张（uSrcW/uQueryW/uSrcNormal/uQueryNormal/uQueryRough/uSlabBack）
//   + uColor + Hi-Z 13 层 = 20 个；④b 门控小波再用 20/21 两个（uSrc/uGate 或 uType）
//   ⇒ 22 个，低于本机 fragment 纹理单元上限（32）。
//
// 资源所有权与 V1 相同：输入纹理调用方所有（只借）；本类自持的目标在 Finalize 释放；
// 所有目标懒创建、尺寸变化才重建（Render 热路径零分配）。

#ifndef JPOV_SRC_SSR_V2_SSR_V2_RENDERER_H_
#define JPOV_SRC_SSR_V2_SSR_V2_RENDERER_H_

#include <vector>

#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/ssr/ssr_chain.h"
#include "tools/jpov/src/ssr/ssr_filter.h"

namespace jpov {

// V2 的两个旋钮（都不进 SsrParams：那是 V1 的参数表）。
struct SsrV2Params {
    // 允许升到的最高层。0 = 只走 level 0（等价逐像素 DDA）。
    // 宿主按"建出来的层数 − 1"钳制（屏幕小的时候不需要满层）。
    int max_level = 0;
    // 每像素迭代硬上限（= 最坏时间复杂度上界；一条迭代 = 一次 Hi-Z fetch + 跨格算术）。
    int max_iterations = 64;
    // Phase 2：预算耗尽附近的「门控 à-trous 小波遮丑」半径（SSR 像素，8 像素对齐）。0 = 关。
    // > 0 时 trace 之后：type=4 → 1/8 粗 gate → 膨胀 halo 圈 → 只在 gate=1 的像素上跑
    // 5×5 B3 小波（2 趟，step 1/2），其余直通。见 ssr_v2_shader.h 的 kSsrV2Gate* / kSsrV2BudgetAtrousFs。
    int budget_denoise_px = 16;
};

class SsrV2Renderer {
public:
    SsrV2Renderer();
    ~SsrV2Renderer();

    SsrV2Renderer(const SsrV2Renderer&) = delete;
    SsrV2Renderer& operator=(const SsrV2Renderer&) = delete;

    // Pre-condition: GL context 已激活。可重复调用（先内部 Finalize 再重建）。
    void Init(ShaderManager* shader_mgr);
    void Finalize();

    // 跑一遍，返回本次结果（**借用**：下一次 Render 会改写，Finalize 后失效）。
    //
    // Pre-condition（不满足 ⇒ LOG(FATAL)）：
    //   · 已 Init；Source 三张 + Query 三张纹理都 ≠ 0 且尺寸 == width×height；
    //   · 相机 / 厚度 / 预算 / 同面并集参数合法（与 V1 同一套校验）；
    //   · max_level ≥ 0、max_iterations > 0。
    const SsrChainResult& Render(const SsrSource& source, const SsrQuery& query,
                                 const SsrParams& params, const SsrV2Params& v2);

private:
    void EnsureTargets(int w, int h);
    void DestroyTargets();

    ShaderManager* shader_mgr_ = nullptr;

    unsigned int prog_seed_ = 0;    // level 0 建塔
    unsigned int prog_down_ = 0;    // level L 建塔（2×2 聚合）
    unsigned int prog_trace_ = 0;   // Hi-Z 遍历 + resolve
    // Phase 2：预算耗尽附近的门控小波遮丑（gate 建图 / gate 膨胀 / 门控 à-trous）
    unsigned int prog_gate_ = 0;
    unsigned int prog_gate_dilate_ = 0;
    unsigned int prog_budget_atrous_ = 0;

    // 复用 V1 的输入准备（scale = 1 时是"全分辨率直通"，只做 w 换算与纹理复制）。
    SsrDownsample ds_source_;   // 源：color + w + normal
    SsrDownsample ds_query_;    // 查询：w + normal + rough
    SsrSlabBack slab_back_;     // 同面并集柱体 back（全分辨率）
    // 遮丑三件套（补洞 / 离群 / à-trous）：直接复用 V1 的 SsrFilter（同一份 GLSL）。
    // 全分辨率（V2 的 SSR 分辨率就是全分辨率）；三件套全关时不跑（默认关）。
    SsrFilter filter_;

    // Hi-Z 金字塔：每层独立纹理（R32G32F：x = front(max w)，y = back(min back)）。
    // ⚠️ 不做成同一张带 mip 的纹理：建第 L 级要渲染进第 L 级同时采样第 L-1 级，
    //    同一张纹理 = GL 反馈环（V1 时代踩过，llvmpipe 会默默容忍）。
    std::vector<unsigned int> hiz_tex_;
    std::vector<int> hiz_w_;
    std::vector<int> hiz_h_;
    int hiz_levels_ = 0;
    unsigned int fbo_build_ = 0;

    // 全分辨率输出（与 SsrChainResult 的语义一致）
    unsigned int reflection_tex_ = 0;   // RGBA32F：rgb = L，a = A
    unsigned int backface_tex_ = 0;     // R8UI：bit0 = 背面命中
    unsigned int hit_dist_tex_ = 0;     // R32F：P→Q 世界距离（米）
    unsigned int type_tex_ = 0;         // R8UI：SsrResultType（遮丑滤波器用它区分"结构空位"与"淡出"）
    unsigned int fbo_trace_ = 0;

    // Phase 2 门控小波遮丑的中间资源（trace 之后、SsrFilter 之前）：
    //   gate_tex_[0/1] = 1/8 粗 gate（R8：0/1）；gate_fbo_ 复用（逐趟换 attachment）
    //   denoise_tex_[0/1] = 全分辨率 RGBA32F 的 ping-pong（2 趟 à-trous 用）
    unsigned int gate_tex_[2] = {0, 0};
    unsigned int gate_fbo_ = 0;
    unsigned int denoise_tex_[2] = {0, 0};
    unsigned int denoise_fbo_ = 0;
    int gate_w_ = 0;
    int gate_h_ = 0;

    int width_ = 0;
    int height_ = 0;
    SsrChainResult result_;
    bool initialized_ = false;
};

}  // namespace jpov

#endif  // JPOV_SRC_SSR_V2_SSR_V2_RENDERER_H_
