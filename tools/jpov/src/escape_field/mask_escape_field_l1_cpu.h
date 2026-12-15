// JPOV 掩码逃逸场 L1 —— CPU 参考实现（GL-free）
//
// 掩码逃逸场回答一个问题：**从像素 p 出发，沿任意方向走多远还留在 mask 内**。
// 算法（Hillis–Steele 倍增扫描）分两个阶段：
//   ① 同行左右各一组倍增扫描 → left / right = 沿行第一次出界的步数；
//   ② lr = min(left, right) 全量播种后做**竖向** min-plus 倍增松弛。
// 竖向只有一个通道就够：最近出口按「先竖直走到目标行、再用该行的 lr」分解，
// 所以 result 恰好等于 L1 距离（不需要四方向、也不需要用出口坐标反算）。
//
// 本文件是 GPU 实现（`mask_escape_field_l1.{h,cc}`）的 oracle：单测断言两者逐格相等，
// 因此两边的口径必须逐字一致：
//   · `mask[i] != 0` = 在 mask 内；非 mask 像素自身的距离 = 0；
//   · **出屏 = 非 mask**（屏外那一圈也是边界，贴边 mask 像素距离 = 1）；
//   · 单位 = 像素步数，像素中心到像素中心；
//   · 输出 = min(d_L1, cap)，封顶是**低估** ⇒ 用作「能走多远」的上界永远安全。
//
// 为什么要 CPU 版：本链路的错误只表现为「边界带里位移多走一两个像素」，出图几乎看不出来。
// 先在无 GL 的环境里把每条路径钉死，GPU 那 12 趟只负责搬同一套算式。
//
// 本文件不进 dist、不暴露给应用层：只有 `test/escape_field/` 引用它。

#ifndef JPOV_SRC_ESCAPE_FIELD_MASK_ESCAPE_FIELD_L1_CPU_H_
#define JPOV_SRC_ESCAPE_FIELD_MASK_ESCAPE_FIELD_L1_CPU_H_

#include <cstdint>
#include <vector>

namespace jpov {

// 场的尺寸与距离封顶。
struct EscapeFieldL1Params {
    int width = 0;   // 像素；≥ 1
    int height = 0;  // 像素；≥ 1
    // 距离封顶：真距离超过 cap 时一律存 cap。≥ 1，≤ 1023。
    // GPU 版本按 cap ≤ 63（6+6 趟）实现；CPU 参考放宽到 1023 只为将来加趟时仍能对账。
    int cap = 0;
};

// 计算掩码逃逸场。
// Pre-condition: `mask != nullptr`；`params.width/height ≥ 1`；`1 ≤ params.cap ≤ 1023`。
// 返回 `width*height` 个值，下标 `y*width + x` = min(d_L1(p), cap)，
// 其中 d_L1(p) = min{ |dx|+|dy| : mask(q) == 0 }（屏外像素视为非 mask）。
std::vector<uint16_t> ComputeEscapeFieldL1Cpu(const uint8_t* mask, EscapeFieldL1Params params);

// 沿单位方向 (ux, uy) 从像素 (x, y) 的中心射出的「出口距离」：第一次进入非 mask 像素
// （含屏外）时走过的距离，单位像素。起点自己就是非 mask ⇒ 0。
//
// 与场相差半步的口径（故意保留）：本函数量到**像素边界**（相邻非 mask ⇒ 0.5），
// 场量到**像素中心**（相邻非 mask ⇒ 1）。消费侧因此统一减 1 px 余量。
// Pre-condition: `mask != nullptr`；`w,h ≥ 1`；`0 ≤ x < w`；`0 ≤ y < h`；
//                (ux, uy) 是单位向量（|len − 1| < 1e-3）。
float RayExitDistancePx(const uint8_t* mask, int w, int h, int x, int y, float ux, float uy);

}  // namespace jpov

#endif  // JPOV_SRC_ESCAPE_FIELD_MASK_ESCAPE_FIELD_L1_CPU_H_
