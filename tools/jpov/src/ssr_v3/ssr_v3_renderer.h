// JPOV SSR V3 —— 精简版「纯 DDA 工程加速」屏幕空间反射。
//
// 与 V1（ssr_chain.h 的 SsrChain）**并列**的另一条路，与 V2（Hi-Z）同构但遍历是纯 DDA：
//
//   V1: 降采样 → 同面并集 → 分段并行 DDA → 粗糙度预滤波 mip 链 → 升采样
//   V2: 不做升降采样；全分辨率 Hi-Z 金字塔 + stackless 遍历
//   V3: 不做升降采样；全分辨率、每像素一条射线做**纯 DDA**（不分 lane），
//       工程加速 = **w 用 fp16（R16F）量化** + 判据 fetch 重排 / 算术外提。
//
// V3 相对 V1 去掉的东西（都是 V3 不需要的结构，不是功能缺失）：
//   · 降采样 / 升采样（全分辨率直跑，没有低分缓冲需要往返）；
//   · hint 细化（"喷雾"依赖低分辨率 Q 提示，无降采样后前提消失）；
//   · lane 分段并行（单射线 DDA 覆盖 = max_ray_pixels，判据次数 ≤ 1.414·max_ray_pixels）。
//
// V3 相对 V1 保留的东西（"尽可能别遗漏原 N=1 功能"）：
//   · 同面并集柱体（SsrSlabBack，三源取最厚）；朝向判据 + 背面命中编码；
//   · 遮丑三件套（补洞/离群/à-trous，复用 V1 的 SsrFilter）；
//   · 粗糙度预滤波（覆盖率加权 mip 链 + roughness→LOD）；
//   · 掠射淡出 / 三个 A 淡出 / P→Q 世界距离（水下介质衰减）。
//
// 输入/输出类型直接复用 ssr_chain.h 的 SsrSource / SsrQuery / SsrParams / SsrChainResult
//（同契约：全分辨率进、全分辨率出；rgb 纯辐亮度；a = A；a=0 时 rgb 无意义）。
//
// 资源所有权与 V1/V2 相同：输入纹理调用方所有（只借）；本类自持的目标在 Finalize 释放；
// 所有目标懒创建、尺寸变化才重建（Render 热路径零分配）。

#ifndef JPOV_SRC_SSR_V3_SSR_V3_RENDERER_H_
#define JPOV_SRC_SSR_V3_SSR_V3_RENDERER_H_

#include <vector>

#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/ssr/ssr_chain.h"
#include "tools/jpov/src/ssr/ssr_filter.h"
#include "tools/jpov/src/ssr/ssr_slab_back.h"

namespace jpov {

class SsrV3Renderer {
public:
    SsrV3Renderer();
    ~SsrV3Renderer();

    SsrV3Renderer(const SsrV3Renderer&) = delete;
    SsrV3Renderer& operator=(const SsrV3Renderer&) = delete;

    // Pre-condition: GL context 已激活。可重复调用（先内部 Finalize 再重建）。
    void Init(ShaderManager* shader_mgr);
    void Finalize();

    // 跑一遍，返回本次结果（**借用**：下一次 Render 会改写，Finalize 后失效）。
    //
    // Pre-condition（不满足 ⇒ LOG(FATAL)）：
    //   · 已 Init；Source 三张 + Query 三张纹理都 ≠ 0 且尺寸 == width×height；
    //   · 相机 / 厚度 / 预算 / 同面并集 / 遮丑参数合法（与 V1 同一套校验）；
    //   · params 里升采样/hint 相关字段被忽略（V3 没有这两段）。
    const SsrChainResult& Render(const SsrSource& source, const SsrQuery& query,
                                 const SsrParams& params);

private:
    void EnsureTargets(int w, int h);
    void DestroyTargets();

    ShaderManager* shader_mgr_ = nullptr;

    unsigned int prog_w_ = 0;       // 窗口深度 → w（R16F，源 + 查询一趟 MRT）
    unsigned int prog_trace_ = 0;   // 纯 DDA march + resolve
    unsigned int prog_glossy_ = 0;  // mip 链 → 全分辨率反射图（roughness→LOD）

    // 复用 V1 的柱体与预滤波（同一份 GLSL，分辨率无关）。
    SsrSlabBack slab_back_;   // 同面并集柱体 back（全分辨率，读 R16F w）
    SsrFilter filter_;        // 遮丑三件套 + 覆盖率加权 mip 链（全分辨率）

    // 输入准备：R16F 的 w = 1/z（源 + 查询各一张）。工程加速的核心（见 shader 头）。
    unsigned int src_w_tex_ = 0;
    unsigned int query_w_tex_ = 0;
    unsigned int fbo_w_ = 0;

    // trace 输出（全分辨率）。
    unsigned int radiance_tex_ = 0;   // RGBA16F：rgb = 命中颜色, a = A
    unsigned int type_tex_ = 0;       // R8UI：SsrResultType（遮丑滤波器用它区分结构空位）
    unsigned int backface_tex_ = 0;   // R8UI：bit0 = 背面命中
    unsigned int hit_dist_tex_ = 0;   // R32F：P→Q 世界距离（米）
    unsigned int fbo_trace_ = 0;

    // 最终反射图（RGBA32F，与 V1 升采样输出同格式）。backface/hit_dist 直接用 trace 的。
    unsigned int reflection_tex_ = 0;
    unsigned int fbo_glossy_ = 0;

    int width_ = 0;
    int height_ = 0;
    SsrChainResult result_;
    bool initialized_ = false;
};

}  // namespace jpov

#endif  // JPOV_SRC_SSR_V3_SSR_V3_RENDERER_H_
