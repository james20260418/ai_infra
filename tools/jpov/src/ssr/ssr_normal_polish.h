// JPOV SSR — 输入侧高分法线「抛光」（同面低通）
//
// 动机：低分辨率 hint 的 Q 核只携带 2×2 压缩后的法线，而高分辨率喷雾用逐像素
// 原始法线求交。水皮/高频表面上的法线扰动会让高分辨率射线方向超出低分 Q 窗口，
// 产生大量 state 5（橙色）像素。在 SSR 装置**输入侧**、降采样之前，先对外部传入的
// 全分辨率 query 法线做一轮「同面内低通」，降低同面内的法线扰动，同时用本装置已有的
// 同面判定（预测式 1/z 残差 + 法线夹角）阻止跨表面串色。
//
// 三种低通模式（0 = 关闭，默认零回归）：
//   1 = 同面双边平均（joint bilateral）：空间高斯 × 深度同面软权 × 法线同面软权；
//   2 = 同面向量中值（vector median）：在同面邻域里选与加权邻域角距离和最小的候选法线；
//   3 = 同面硬门限盒式扩散（constrained Laplacian）：同面硬判定的 3×3 均值，可迭代。
// iterations > 1 时对上一轮结果重复做同一算子（两纹理 ping-pong），即「抛光程度」。
//
// 只动 query normal：深度、roughness、source 三张输入都不碰；输出是全分辨率 RGBA16F
// （rgb = 归一化后的视空间法线，a = 原像素的掩码）。关闭时 SsrChain 直接使用输入纹理，
// 链路逐字节等于旧行为。

#ifndef JPOV_SRC_SSR_SSR_NORMAL_POLISH_H_
#define JPOV_SRC_SSR_SSR_NORMAL_POLISH_H_

#include <glog/logging.h>

namespace jpov {

class ShaderManager;

class SsrNormalPolish {
public:
    struct Inputs {
        unsigned int depth_tex = 0;    // R32F：全分辨率窗口深度
        unsigned int normal_tex = 0;   // RGBA16F：全分辨率 query 视空间法线
        int full_w = 0;
        int full_h = 0;
        float near_plane = 0.0f;
        float far_plane = 0.0f;
        int mode = 1;                  // 1 双边 / 2 向量中值 / 3 硬门限扩散
        int iterations = 1;            // >= 1
        float depth_tolerance = 0.02f; // 与升采样同款软权尺度
        float hard_cut = 0.5f;         // 与升采样同款深度残差硬拒阈值
        float cos_min = 0.25f;         // 硬同面判定的法线 cos 下限
    };

    SsrNormalPolish();
    ~SsrNormalPolish();
    SsrNormalPolish(const SsrNormalPolish&) = delete;
    SsrNormalPolish& operator=(const SsrNormalPolish&) = delete;

    void Init(ShaderManager* shader_mgr);
    void Finalize();

    // 返回本类持有的全分辨率抛光后法线纹理（下一次 Run/Finalize 后失效）。
    // Pre-condition：Init 已调用；mode ∈ [1,3]；iterations >= 1；输入纹理非 0。
    unsigned int Run(const Inputs& in);

private:
    void DestroyTargets();
    void EnsureTargets(int w, int h);

    ShaderManager* shader_mgr_ = nullptr;
    unsigned int prog_ = 0;
    unsigned int tex_[2] = {0, 0};
    unsigned int fbo_[2] = {0, 0};
    int width_ = 0;
    int height_ = 0;
};

}  // namespace jpov

#endif  // JPOV_SRC_SSR_SSR_NORMAL_POLISH_H_
