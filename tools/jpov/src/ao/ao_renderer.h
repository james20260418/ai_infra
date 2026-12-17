// JPOV AoRenderer — 屏幕空间环境遮蔽（固定 GTAO 高精度 + 同面双边降噪）后处理 pass
//
// 生命周期：Init(shader_mgr) → 每帧 Render(inputs, dst_fbo) → Finalize()。
//
// 管线位置（Renderer 里）：不透明 3D 之后、SSR 之前、透明层/雾合成之前。
// 输入：全分辨率场景深度（MRT#1 R32F）+ HDR 颜色副本（other）+ ambient 副本（MRT#2）；
// 输出：dst_fbo 的 COLOR_ATTACHMENT0（other + ambient × AO）。
//
// 管线步骤：GTAO 高精度（8 slices × 12 steps/侧，固定）；
//   half_res=true ：GTAO 写 1/2×1/2 目标（每低分 texel 代表 2×2 全分方块）→
//                   kAoUpsampleFs 同面双边 4-tap 升回全分辨率；
//   half_res=false：GTAO 直接写全分辨率。
// → 可选同面双边降噪（kAoBlurFs 跑 2 遍可分离 5-tap，ao/blur ping-pong；
//   开关 = AoConfig::blur；恒在全分辨率上做）
// → 合成（other + ambient × AO：只乘 MRT#2 的 ambient 项）。
// 为什么需要 bgcopy：合成要读「颜色」又写回同一张颜色纹理会形成反馈环，
// 所以调用方先把颜色 blit 到 bgcopy，再让本类读 bgcopy + AO 写回目标颜色。
//
// 本类持有的 GPU 资源：half_fbo_/half_tex_（R16F 半分辨率 AO，ceil(w/2)×ceil(h/2)）、
// ao_fbo_/ao_tex_（R16F 全分辨率 AO）与 blur_fbo_/blur_tex_（R16F 模糊结果）。
// program 归 ShaderManager。

#ifndef JPOV_SRC_AO_AO_RENDERER_H_
#define JPOV_SRC_AO_AO_RENDERER_H_

#include "tools/jpov/interface/render_command.h"
#include "tools/jpov/src/shader_manager.h"

namespace jpov {

// 一帧的输入（全部只读）。
struct AoPassInputs {
    unsigned int depth_tex = 0;        // 全分辨率 R32F 场景深度（gl_FragCoord.z）
    unsigned int color_copy_tex = 0;   // 全分辨率 HDR「其它项」副本（bgcopy，RGBA16F）
    unsigned int ambient_copy_tex = 0; // 全分辨率 HDR ambient 项副本（MRT#2 bgcopy，RGBA16F）
    int width = 0;
    int height = 0;
    float near_plane = 0.0f;
    float far_plane = 0.0f;
    float tan_half_fov_y = 0.0f;
    float aspect = 0.0f;
    AoConfig cfg;
};

class AoRenderer {
public:
    AoRenderer();
    ~AoRenderer();

    AoRenderer(const AoRenderer&) = delete;
    AoRenderer& operator=(const AoRenderer&) = delete;

    // 编译四个 program（GTAO + 半分辨率升采样 + blur + composite）。
    // Pre-condition: GL context 已激活。可重复调用（先 Finalize 再重建）。
    void Init(ShaderManager* shader_mgr);
    void Finalize();

    // 跑一遍 AO：算 AO →（half_res 升采样）→（可选 blur）→ 合成写 dst_fbo 的
    // COLOR_ATTACHMENT0。
    // 副作用：把 dst_fbo 的 draw buffer 设为仅 COLOR_ATTACHMENT0；调用方如需 MRT
    //        请自行恢复；函数返回前恢复 FBO 绑定 / viewport / depth-test 等状态。
    // Pre-condition: Init 已调用；depth_tex / color_copy_tex / ambient_copy_tex 非 0；
    //   in.width/height ∈ [1, 4096] 且两张纹理尺寸与之相符；cfg.enabled。
    void Render(const AoPassInputs& in, unsigned int dst_fbo);

private:
    void EnsureTargets(int w, int h);
    void DestroyTargets();

    ShaderManager* shader_mgr_ = nullptr;
    unsigned int prog_gtao_ = 0;
    unsigned int prog_upsample_ = 0;
    unsigned int prog_blur_ = 0;
    unsigned int prog_composite_ = 0;

    unsigned int ao_fbo_ = 0;
    unsigned int ao_tex_ = 0;
    unsigned int blur_fbo_ = 0;
    unsigned int blur_tex_ = 0;
    unsigned int half_fbo_ = 0;     // 半分辨率 AO（GTAO 直接写这里）
    unsigned int half_tex_ = 0;
    int w_ = 0;
    int h_ = 0;
    bool initialized_ = false;
};

}  // namespace jpov

#endif  // JPOV_SRC_AO_AO_RENDERER_H_
