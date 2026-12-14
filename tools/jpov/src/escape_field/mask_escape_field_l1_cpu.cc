// JPOV 掩码逃逸场 L1 —— CPU 参考实现。算法与口径见同目录 mask_escape_field_l1_cpu.h。

#include "tools/jpov/src/escape_field/mask_escape_field_l1_cpu.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include <glog/logging.h>

namespace jpov {
namespace {

// 倍增阶段的「还没找到出口」。远大于任何画面尺寸，加一次跳距也不会溢出。
constexpr int kUnreached = std::numeric_limits<int>::max() / 4;

// 屏外 = 非 mask ⇒ 竖直走出画面本身就是一条真实逃逸路径，步数就是距离。
int EscapeUpPx(int y) { return y + 1; }
int EscapeDownPx(int h, int y) { return h - y; }

// Pass 0：播种。非 mask 自己就是出口（距离 0）；mask 内先记为未到达。
void SeedHorizontalSides(const uint8_t* mask, int n, std::vector<int>* left, std::vector<int>* right) {
    for (int i = 0; i < n; ++i) {
        const int seed = (mask[i] != 0) ? kUnreached : 0;
        (*left)[i] = seed;
        (*right)[i] = seed;
    }
}

// 单侧倍增扫描的一趟：prev → next。
// 已经有限的像素直接搬运（每条被赋的值都是一条真实路径，所以有限值必等于真实距离）；
// 其余像素尝试经 x ± jump 的中继接上，跳距从 1 倍速增长到 cap 覆盖。
// `step` = −1 向左、+1 向右。
void RelaxRowSide(const std::vector<int>& prev, int w, int h, int jump, int step,
                  std::vector<int>* next /*output*/) {
    for (int y = 0; y < h; ++y) {
        const int row = y * w;
        for (int x = 0; x < w; ++x) {
            const int i = row + x;
            const int known = prev[i];
            if (known != kUnreached) {
                (*next)[i] = known;
                continue;
            }
            const int bridge_x = x + step * jump;
            if (bridge_x < 0) {
                // 越过左边界：屏外的 x = −1 是非 mask，故距离 = x + 1。
                (*next)[i] = x + 1;
                continue;
            }
            if (bridge_x >= w) {
                // 越过右边界：屏外的 x = w 是非 mask，故距离 = w − x。
                (*next)[i] = w - x;
                continue;
            }
            const int bridge = prev[row + bridge_x];
            (*next)[i] = (bridge == kUnreached) ? kUnreached : jump + bridge;
        }
    }
}

// 竖扫的播种：lr = min(left, right) **全量**播种（不是只播 lr == 0），
// 并叠加竖直走出画面的两条真实路径。整行都是 mask 的水面若只播 lr == 0，
// 这一行一个种子都没有，竖扫会永远拿不到它。
void SeedVertical(const std::vector<int>& left, const std::vector<int>& right, int w, int h,
                  std::vector<int>* field /*output*/) {
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int i = y * w + x;
            const int horizontal = std::min(left[i], right[i]);
            const int vertical = std::min(EscapeUpPx(y), EscapeDownPx(h, y));
            (*field)[i] = std::min(horizontal, vertical);
        }
    }
}

// 竖扫的一趟：min-plus 松弛。**只取 min，不 early-out** ——
// 经上方/下方中继绕行得到的路径可能比当前值更短，跳过这一趟就会留下高估值。
void RelaxColumn(const std::vector<int>& prev, int w, int h, int jump,
                 std::vector<int>* next /*output*/) {
    for (int y = 0; y < h; ++y) {
        const int row = y * w;
        const int up_row = (y - jump) * w;
        const int down_row = (y + jump) * w;
        for (int x = 0; x < w; ++x) {
            int best = prev[row + x];
            if (y - jump >= 0) {
                best = std::min(best, prev[up_row + x] + jump);
            }
            if (y + jump < h) {
                best = std::min(best, prev[down_row + x] + jump);
            }
            (*next)[row + x] = best;
        }
    }
}

// 屏外一律按非 mask 取样，与 MaskTexel() 的出屏语义一致。
bool IsMaskTexel(const uint8_t* mask, int w, int h, int x, int y) {
    if (x < 0 || x >= w || y < 0 || y >= h) {
        return false;
    }
    return mask[y * w + x] != 0;
}

}  // namespace

std::vector<uint16_t> ComputeEscapeFieldL1Cpu(const uint8_t* mask, EscapeFieldL1Params params) {
    CHECK(mask != nullptr);
    CHECK_GE(params.width, 1);
    CHECK_GE(params.height, 1);
    CHECK_GE(params.cap, 1);
    CHECK_LE(params.cap, 1023);

    const int w = params.width;
    const int h = params.height;
    const int cap = params.cap;
    const int n = w * h;

    std::vector<int> left(n);
    std::vector<int> right(n);
    SeedHorizontalSides(mask, n, &left, &right);

    // 水平倍增：第 m 趟（跳距 2^(m-1)）覆盖所有 ≤ 2^m − 1 的同行距离；
    // 趟数由 cap 决定（cap = 63 ⇒ 6 趟）。
    std::vector<int> left_next(n);
    std::vector<int> right_next(n);
    for (int jump = 1; jump <= cap; jump <<= 1) {
        RelaxRowSide(left, w, h, jump, -1, &left_next);
        RelaxRowSide(right, w, h, jump, +1, &right_next);
        left.swap(left_next);
        right.swap(right_next);
    }

    std::vector<int> field(n);
    SeedVertical(left, right, w, h, &field);

    // 竖向倍增：第 m 趟覆盖所有 |dy| ≤ 2^m − 1 的中继绕行（cap = 63 ⇒ 6 趟）。
    std::vector<int> field_next(n);
    for (int jump = 1; jump <= cap; jump <<= 1) {
        RelaxColumn(field, w, h, jump, &field_next);
        field.swap(field_next);
    }

    std::vector<uint16_t> out(n);
    for (int i = 0; i < n; ++i) {
        out[i] = static_cast<uint16_t>(std::min(field[i], cap));
    }
    return out;
}

float RayExitDistancePx(const uint8_t* mask, int w, int h, int x, int y, float ux, float uy) {
    CHECK(mask != nullptr);
    CHECK_GE(w, 1);
    CHECK_GE(h, 1);
    CHECK_GE(x, 0);
    CHECK_LT(x, w);
    CHECK_GE(y, 0);
    CHECK_LT(y, h);
    CHECK_LT(std::abs(std::sqrt(ux * ux + uy * uy) - 1.0f), 1.0e-3f);

    if (!IsMaskTexel(mask, w, h, x, y)) {
        return 0.0f;
    }

    // Amanatides–Woo：逐步跨过像素边界，第一次落进非 mask 像素（含屏外）就停。
    // 中心到边界的半步口径与着色器里的 DDA 一致（相邻非 mask ⇒ 0.5）。
    const int step_x = (ux > 0.0f) ? 1 : ((ux < 0.0f) ? -1 : 0);
    const int step_y = (uy > 0.0f) ? 1 : ((uy < 0.0f) ? -1 : 0);
    const float kNever = std::numeric_limits<float>::infinity();

    float t_boundary_x = kNever;
    float t_step_x = kNever;
    if (step_x != 0) {
        t_boundary_x = (static_cast<float>(step_x) * 0.5f) / ux;
        t_step_x = 1.0f / std::abs(ux);
    }
    float t_boundary_y = kNever;
    float t_step_y = kNever;
    if (step_y != 0) {
        t_boundary_y = (static_cast<float>(step_y) * 0.5f) / uy;
        t_step_y = 1.0f / std::abs(uy);
    }

    int cell_x = x;
    int cell_y = y;
    // 单位方向 + 有限画面 ⇒ 必然在 w + h 次跨界内出屏；上限只为防御非法输入。
    const int max_crossings = 2 * (w + h) + 8;
    for (int i = 0; i < max_crossings; ++i) {
        if (t_boundary_x < t_boundary_y) {
            const float exit_px = t_boundary_x;
            cell_x += step_x;
            t_boundary_x += t_step_x;
            if (!IsMaskTexel(mask, w, h, cell_x, cell_y)) {
                return exit_px;
            }
        } else {
            const float exit_px = t_boundary_y;
            cell_y += step_y;
            t_boundary_y += t_step_y;
            if (!IsMaskTexel(mask, w, h, cell_x, cell_y)) {
                return exit_px;
            }
        }
    }
    LOG(FATAL) << "RayExitDistancePx: " << w << "x" << h << " 的射线未在 " << max_crossings
               << " 次跨界内出屏，输入非法";
    return 0.0f;  // LOG(FATAL) 已终止进程，这里只为满足返回值。
}

}  // namespace jpov
