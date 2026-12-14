// JPOV MaskEscapeFieldL1 —— 掩码逃逸场的 GPU 实现（12 趟全屏，纹理进、纹理出）
//
// 回答的问题：**从像素 p 出发，附近还有多大一片区域允许走**。
// 场值 = min(d_L1(p), cap)：p 到最近的「mask 外」像素的曼哈顿距离，按 cap 封顶。
// 消费侧用菱形界把它换算成「沿方向 u 的安全步长」（见 escape_field_glsl.h）。
//
// 算法（Hillis–Steele 倍增扫描）：
//   ① 同行 left / right 各一组倍增扫描 ⇒ 沿行第一次出界的步数；
//   ② lr = min(left, right) **全量**播种（整行都是 mask 时这一行没有任何 0 值种子，
//      只播 lr == 0 会让整行失去起点）；
//   ③ 竖向 min-plus 倍增松弛（只取 min，不 early-out）⇒ 恰好等于 L1 距离。
// 竖向单通道就够：最近出口可以按「先竖直走到目标行、再用该行的 lr」分解。
//
// 12 趟怎么来的（朴素结构是 Pass0 + 6 + Pass0' + 6 + 收尾 = 15 趟全屏）：
//   · 播种折进水平第 1 趟（首趟直接从 mask 读，等价于「播种 + 跳距 1 的松弛」）；
//   · lr 合并折进竖扫第 1 趟（首趟从水平场读 r/g 现算 min）；
//   · 收尾 min(v, cap) 写在竖扫最后一趟。
//   ⇒ 水平 6 趟 + 竖扫 6 趟 = **12**，没有额外全屏。两处差异由一个 uniform 切换，
//     每个阶段只有一份 FS 源码。
//
// 工程约束（错一条都是「画面悄悄错、测试未必红」）：
//   · **双缓冲**：同一趟绝不读写同一张纹理（UB）；目标取「不是当前源的那张」，
//     不按趟数奇偶推（RunPass 里有断言兜底）；
//   · **出屏 = 非 mask**：texelFetch 前显式判界，不依赖 wrap 模式；
//   · **有限值 early-out 安全**（left/right）：每条被赋的值都是一条真实路径 ⇒ 精确；
//   · **竖扫只 relax 不 early-out**：经上方/下方中继绕行可能更短；
//   · 哨兵 INF 取 fp16 可表示的 1e4（fp16 上限 65504 装不下 1e20），判定一律用 `>=`；
//   · 全屏三角形 `kFogVs`（gl_VertexID，无 VAO/VBO）；GLSL 330 core。
//
// 资源与生命周期：本类自持 FBO / 纹理（12 趟 ping-pong 是内部细节，不该让调用方
// 反复绑附件）。`Init` ↔ `Finalize` 成对；尺寸变化在 Draw 内幂等重建。
// `Finalize` 必须在 GL context 存活时调用。
//
// 本文件不进 dist、不暴露给应用层：目前只有单测引用它，渲染链路尚未接线。

#ifndef JPOV_SRC_ESCAPE_FIELD_MASK_ESCAPE_FIELD_L1_H_
#define JPOV_SRC_ESCAPE_FIELD_MASK_ESCAPE_FIELD_L1_H_

namespace jpov {

class ShaderManager;

class MaskEscapeFieldL1 {
public:
    // 距离封顶的硬上限：6 + 6 趟覆盖 |d| ≤ 2^6 − 1 = 63。
    // 再大就要加趟数（1023 需要 10 + 10 趟），而 warp 只需要 max_offset_px(32) 内的值。
    static constexpr int kCapMax = 63;
    static constexpr int kHorizontalPasses = 6;
    static constexpr int kVerticalPasses = 6;
    static constexpr int kTotalPasses = kHorizontalPasses + kVerticalPasses;

    MaskEscapeFieldL1() = default;
    ~MaskEscapeFieldL1() = default;   // 不在这里释放：GL 资源必须在 context 存活时 Finalize()

    MaskEscapeFieldL1(const MaskEscapeFieldL1&) = delete;
    MaskEscapeFieldL1& operator=(const MaskEscapeFieldL1&) = delete;

    // Pre-condition: `shader_mgr != nullptr`；GL context 已激活；只调用一次。
    void Init(ShaderManager* shader_mgr);

    // 释放 FBO / 纹理。必须在 GL context 存活时调用；可重复调用。
    void Finalize();

    // mask（R16F 二值，NEAREST）→ 场（R16F，NEAREST）。每帧都要重算（mask 每帧变）。
    // cap ∈ [1, kCapMax]；只影响 uniform，不触发资源重建。
    // 尺寸变化 ⇒ 内部资源按新尺寸重建。
    // Pre-condition: `mask_tex` 是 w × h 的 R16F 二值纹理（尺寸不符会被 CHECK 拦下，
    //                否则 texelFetch 越界会整幅读成非 mask）；GL context 已激活；
    //                mask_tex 不能是本类自己的纹理（同一趟读写同一张纹理是 UB）。
    void Draw(unsigned int mask_tex, int w, int h, int cap);

    // 场纹理：R16F，NEAREST，值 = min(d_L1, cap)（像素数，中心到中心）。
    // Draw 之前为 0。调用方只读不写。
    unsigned int field_tex() const { return tex_out_; }

private:
    // 一个阶段的 program 及其 uniform 位置（-1 = 该阶段没有这个 uniform，
    // glUniform*(−1, …) 按 GL 规范是静默忽略）。
    struct Program {
        unsigned int program = 0;
        int u_source = -1;
        int u_size = -1;
        int u_jump = -1;
        int u_first_pass = -1;
        int u_inf = -1;
        int u_cap = -1;
        int u_final_pass = -1;
    };

    Program BuildProgram(const char* name, const char* fragment_glsl);
    // 按 w × h 备好内部资源；返回是否真的删旧建新（调用方据此决定要不要跳过刚失效的纹理名）。
    bool Ensure(int w, int h);
    void Destroy();
    static void CreateTexture(unsigned int* tex, unsigned int internal_format,
                              unsigned int format, int w, int h);
    static void CreateTarget(unsigned int* fbo, unsigned int tex);
    // 一趟全屏：src_tex → dst_fbo。
    void RunPass(const Program& prog, unsigned int src_tex, unsigned int dst_fbo, int jump,
                 bool first_pass, bool final_pass, int cap);

    ShaderManager* shader_mgr_ = nullptr;
    Program horizontal_;
    Program vertical_;
    unsigned int fbo_[2] = {0, 0};
    unsigned int tex_[2] = {0, 0};   // RG16F ping-pong：.r = left / 竖扫中的结果，.g = right
    unsigned int fbo_out_ = 0;
    unsigned int tex_out_ = 0;       // R16F：最终场
    int w_ = 0;
    int h_ = 0;
};

}  // namespace jpov

#endif  // JPOV_SRC_ESCAPE_FIELD_MASK_ESCAPE_FIELD_L1_H_
