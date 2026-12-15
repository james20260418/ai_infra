// JPOV 掩码逃逸场 L1 —— 消费侧 GLSL 换算（菱形界）
//
// 场里存的是**曼哈顿**距离 `min(d_L1(p), cap)`（像素、中心到中心）。它直接当
// 「还能走多远」用会**越界**：L1 对欧氏距离是**高估**（对角线方向最多 +41.4%）。
//
// 正确换算是把 L1 半径的球按对偶范数换算成欧氏长度，几何上等于在 p 处内接一个
// 菱形 `{|dx| + |dy| < d}`（严格小于 d 的部分整个落在 mask 内；恰好等于 d 的壳上可以
// 有最近的非 mask 像素）。「沿单位方向 u 射到菱形边界的长度」是安全步长：
//
//     s_safe(u) = max(0, min(d, cap) / (|u.x| + |u.y|) − margin)
//
// u 沿轴 ⇒ 退化回 d（最紧）；u 对角 ⇒ d/√2（最松，浪费 29%）。
// 注意它是「开」菱形上的长度再减 margin：margin_px ≥ 1 覆盖了 0.5 px 的中心/边界口径差，
// 也覆盖了「恰好等于 d 的壳可能落在非 mask 像素上」这一层。
// 已知代价：与墙**平行**的方向会被砍（各向同性场只认证有面积的内接形状），
// 所以它只是「免走 DDA」的 fast path，超出 s_safe 时仍要回落到逐像素精确解。
//
// 用法（本文件是 GLSL 片段，拼进自己的 FS，位置在 #version 之后）：
//     uniform sampler2D uEscapeField;   // 来自 MaskEscapeFieldL1::field_tex()
//     ...
//     float s = EscapeFieldL1SafePx(uEscapeField, uv, dir_px, cap, 1.0);
//
// Pre-condition:
//   · field 必须是 **NEAREST** 过滤的 R16F（插值出来的距离没有意义，且会高估）；
//   · dir_px 是**像素空间**的单位方向（已归一化，注意是 dx/dy 轴对齐而非 uv 轴）；
//   · margin_px ≥ 1：场是「中心到中心」，DDA 是「中心到纹素边界」，相邻非 mask
//     差 0.5 px ⇒ 统一留 1 px 与既有 SeamFade / kBoundaryEpsPx 同口径。
//
// 本文件不进 dist：它服务于渲染器内部，应用层拿不到场纹理。

#ifndef JPOV_SRC_ESCAPE_FIELD_ESCAPE_FIELD_GLSL_H_
#define JPOV_SRC_ESCAPE_FIELD_ESCAPE_FIELD_GLSL_H_

namespace jpov {

// 需要 `textureSize` / `texelFetch`（GLSL 330 core）。
inline constexpr const char* kEscapeFieldSafePxGlsl = R"glsl(

// 从像素 p（纹理坐标 uv 落点）出发、沿单位方向 dir_px（像素空间）的安全采样长度（像素）。
// 出屏（uv 落在场之外）⇒ 0：屏外按非 mask 处理，那里没有任何可走的路。
float EscapeFieldL1SafePx(sampler2D field, vec2 uv, vec2 dir_px, float cap, float margin_px) {
    ivec2 size = textureSize(field, 0);
    ivec2 p = ivec2(floor(uv * vec2(size)));
    if (p.x < 0 || p.y < 0 || p.x >= size.x || p.y >= size.y) {
        return 0.0;
    }
    // 对偶范数分母。方向退化（|dir_px| ≈ 0）时保守返回 0，不猜。
    float l1 = abs(dir_px.x) + abs(dir_px.y);
    if (l1 < 1.0e-6) {
        return 0.0;
    }
    // min(d, cap) 再压一次：封顶是低估，方向安全；提前 clamp 只为挡住「场未 clamp」的实现。
    float d = min(texelFetch(field, p, 0).r, cap);
    return max(0.0, d / l1 - margin_px);
}
)glsl";

}  // namespace jpov

#endif  // JPOV_SRC_ESCAPE_FIELD_ESCAPE_FIELD_GLSL_H_
