// JPOV ShadowBlurRenderer — CSM 遮蔽标量的屏幕空间同面双边模糊
//
// 生命周期：Init(shader_mgr) → 每帧 Render(inputs) 返回模糊后的遮蔽纹理 → Finalize()。
// 管线位置：不透明 3D 之后、AO 合成/SSR 之前（独立于 AO 开关，只要 HDR + 有不透明 3D）。
// 输入：全分辨率 CSM 遮蔽标量（实心 pass 的 MRT#4，R16F，1=受照）+ 全分辨率场景深度
//       （MRT#1，R32F，用于同面判定）。
// 输出：全分辨率 R16F 模糊后的遮蔽纹理（内部持有）；cfg.enabled=false 时零开销，返回输入纹理。
// 本类持有的 GPU 资源：两个全分辨率 R16F 目标（ping-pong）。program 归 ShaderManager。

#ifndef JPOV_SRC_SHADOW_BLUR_SHADOW_BLUR_RENDERER_H_
#define JPOV_SRC_SHADOW_BLUR_SHADOW_BLUR_RENDERER_H_

#include "tools/jpov/interface/render_command.h"
#include "tools/jpov/src/shader_manager.h"

namespace jpov {

// 一帧的输入（全部只读）。
struct ShadowBlurPassInputs {
    unsigned int shadow_tex = 0;   // 全分辨率 R16F CSM 遮蔽标量（1=受照）
    unsigned int depth_tex = 0;    // 全分辨率 R32F 场景深度（gl_FragCoord.z）
    int width = 0;
    int height = 0;
    float near_plane = 0.0f;
    float far_plane = 0.0f;
    float tan_half_fov_y = 0.0f;
    float aspect = 0.0f;
    ShadowBlurConfig cfg;
};

class ShadowBlurRenderer {
public:
    ShadowBlurRenderer();
    ~ShadowBlurRenderer();

    ShadowBlurRenderer(const ShadowBlurRenderer&) = delete;
    ShadowBlurRenderer& operator=(const ShadowBlurRenderer&) = delete;

    // 编译模糊 program。Pre-condition: GL context 已激活。可重复调用（先 Finalize 再重建）。
    void Init(ShaderManager* shader_mgr);
    void Finalize();

    // 跑 N 遍可分离 5-tap 同面双边（H → V）。
    // 返回：cfg.enabled=false（或 iterations<=0）时直接返回 in.shadow_tex；否则返回内部
    //       模糊结果纹理（R16F，全分辨率，直到下次 Render 前有效）。
    // 副作用：恢复函数进入时的 FBO / viewport / program / 深度/剔除/混合状态。
    // Pre-condition: Init 已调用；shadow_tex / depth_tex 非 0；
    //   width/height ∈ [1, 4096] 且两张纹理尺寸与之相符；cfg.iterations >= 0。
    unsigned int Render(const ShadowBlurPassInputs& in);

private:
    void EnsureTargets(int w, int h);
    void DestroyTargets();

    ShaderManager* shader_mgr_ = nullptr;
    unsigned int prog_blur_ = 0;
    unsigned int fbo_a_ = 0;
    unsigned int tex_a_ = 0;
    unsigned int fbo_b_ = 0;
    unsigned int tex_b_ = 0;
    int w_ = 0;
    int h_ = 0;
    bool initialized_ = false;
};

}  // namespace jpov

#endif  // JPOV_SRC_SHADOW_BLUR_SHADOW_BLUR_RENDERER_H_
