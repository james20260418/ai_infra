// JPOV FrameTime —— 一帧的时间快照（授时）
//
// 定位：JPOV 是宿主，**时间由宿主给**。OneIteration 里调用 `GetJPOVTime()` 拿到的
// 就是本文件定义的结构；同一帧内所有字段恒定（帧开始时取样一次）。
//
// 绝对时间**只有一个口径：TSN**（PTP/gPTP 纪元 1900-01-01T00:00:00，UTC）。
// 需要年月日 / 时区 / Unix 时间的调用方自己从 TSN 换算 —— 那不属于 JPOV 的职责，
// 也避免把平台时区（localtime / tzdata）拖进渲染宿主。
//
// 为什么时间必须由宿主给，而不是用户自己 std::chrono：
//   1. 复现性：录下来的输入要在另一台机器/另一次运行里复现，时间序列必须同源；
//      用户自己取时钟，回放时 dt 对不上，逻辑就发散。
//   2. 单步仿真：逐帧调试要求「推进一帧」能停住；时钟在宿主手里才停得住。
//   3. 唯一口径：dt / elapsed / TSN 一次取齐，避免各 demo 各写一套。
//
// ⚠️ 不要与 `interface/frame_timing.h` 的 `FrameTiming` 混淆：
//      FrameTime   = **时间**快照（第几帧、Δt、TSN）
//      FrameTiming = **耗时**快照（各 pass 的 CPU/GPU 毫秒数）
//
// GL-free、纯 CPU：可以脱离 GL context 单测（frame_time_test.cc）。

#ifndef JPOV_INTERFACE_FRAME_TIME_H_
#define JPOV_INTERFACE_FRAME_TIME_H_

#include <cstdint>

namespace jpov {

// ==================== TSN 绝对时间 ====================

// PTP / gPTP 时间戳：纪元 1900-01-01T00:00:00，按 **UTC** 计。
//
// 注意：**不含闰秒修正**（转 TAI 需要 +37 s，调用方自行处理）。
// 换算 Unix 秒：`unix_seconds = seconds - 2208988800`（同样不含闰秒修正）。
struct TsnTime {
    int64_t seconds = 0;
    int32_t nanoseconds = 0;   // [0, 999999999]
};

// 当前系统时间的 TSN。
// ⚠️ 不保证单调（系统校时会跳）；帧间时间请用 FrameTime::dt_seconds / elapsed_seconds。
TsnTime NowTsn();

// ==================== 一帧的时间快照 ====================

// 所有字段在帧开始时取样一次，帧内不变。默认构造 = 全 0（TSN 指向 PTP 纪元本身）。
struct FrameTime {
    // ---- 帧序 / 步长 ----

    // 帧号，从 0 开始。等于 OneIteration 的 frame_count 参数（同一份数据）。
    int64_t frame_index = 0;

    // 距上一帧的步长（秒）。首帧 = 0（没有上一帧）。
    // 单调时钟倒退时按 0 处理（不产生负 dt）。
    // 由调用方显式给出（RunOnce 没有默认步长）。
    double dt_seconds = 0.0;

    // 累计时间（秒），单调不减。**这是逻辑/动画应该用的时间**。
    //   Run()    : 自 Run() 开始累计 = Σdt
    //   RunOnce  : 由调用方给（通常 = frame_index × dt_seconds）
    double elapsed_seconds = 0.0;

    // 绝对时间（唯一口径）。
    TsnTime tsn;
};

// ==================== 帧时钟 ====================

// 把「单调时钟读数 + TSN + 帧号」推进成 FrameTime。
//
// 用法（JPOV 内部）：
//   clock.Reset();
//   FrameTime t = clock.Tick(glfwGetTime(), jpov::NowTsn(), frame_index);
//
// 纯 CPU、无 GL、可单测。非线程安全：只应在 JPOV 的渲染线程上使用。
class FrameClock {
public:
    // 重新开始：下一次 Tick 视为首帧（dt = 0，elapsed = 0）。
    void Reset();

    // 推进一帧并返回快照。
    //
    // monotonic_now_seconds: 单调时钟读数（秒）。必须不减；若比上一帧小，
    //   按 dt = 0 处理并打 WARNING（不产生负 dt / 不让 elapsed 倒退）。
    // tsn: 本帧的绝对时间（见 NowTsn）。
    // frame_index: 帧号（>= 0）。
    // Pre-condition: frame_index >= 0
    FrameTime Tick(double monotonic_now_seconds, TsnTime tsn, int64_t frame_index);

private:
    bool started_ = false;
    double last_seconds_ = 0.0;
    double elapsed_seconds_ = 0.0;
};

}  // namespace jpov

#endif  // JPOV_INTERFACE_FRAME_TIME_H_
