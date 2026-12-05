#include "tools/jpov/interface/frame_time.h"

#include <chrono>

#include "tools/jpov/interface/log.h"

namespace jpov {

namespace {

// 1900-01-01T00:00:00 → 1970-01-01T00:00:00 的秒数（PTP/NTP 纪元偏移）。
constexpr int64_t kPtpUnixEpochOffsetSeconds = 2208988800LL;

// 向下取整的整数除法（C++ 的 / 对负数是向零截断，纳秒拆秒需要 floor）。
int64_t FloorDiv(int64_t a, int64_t b) {
    JPOV_CHECK_GT(b, 0);
    const int64_t q = a / b;
    const int64_t r = a % b;
    return (r != 0 && a < 0) ? q - 1 : q;
}

}  // namespace

TsnTime NowTsn() {
    const std::chrono::nanoseconds since_epoch =
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::system_clock::now().time_since_epoch());
    const int64_t unix_ns = since_epoch.count();
    const int64_t unix_seconds = FloorDiv(unix_ns, 1000000000LL);

    TsnTime out;
    out.seconds = unix_seconds + kPtpUnixEpochOffsetSeconds;
    out.nanoseconds = static_cast<int32_t>(unix_ns - unix_seconds * 1000000000LL);
    JPOV_CHECK_GE(out.nanoseconds, 0);
    JPOV_CHECK_LT(out.nanoseconds, 1000000000);
    return out;
}

void FrameClock::Reset() {
    started_ = false;
    last_seconds_ = 0.0;
    elapsed_seconds_ = 0.0;
}

FrameTime FrameClock::Tick(double monotonic_now_seconds, TsnTime tsn,
                           int64_t frame_index) {
    JPOV_CHECK_GE(frame_index, 0);
    JPOV_CHECK_GE(tsn.nanoseconds, 0);
    JPOV_CHECK_LT(tsn.nanoseconds, 1000000000);

    FrameTime out;
    out.frame_index = frame_index;
    out.tsn = tsn;

    if (!started_) {
        started_ = true;
        last_seconds_ = monotonic_now_seconds;
        elapsed_seconds_ = 0.0;
        out.dt_seconds = 0.0;
        out.elapsed_seconds = 0.0;
        return out;
    }

    double dt_seconds = monotonic_now_seconds - last_seconds_;
    if (dt_seconds < 0.0) {
        // 单调时钟理论上不会倒退；真倒退时按 0 处理，保证 elapsed 单调不减。
        JPOV_LOG_WARNING() << "FrameClock: monotonic clock went backwards by "
                     << -dt_seconds << " s; dt clamped to 0";
        dt_seconds = 0.0;
    }
    last_seconds_ = monotonic_now_seconds;
    elapsed_seconds_ += dt_seconds;

    out.dt_seconds = dt_seconds;
    out.elapsed_seconds = elapsed_seconds_;
    return out;
}

}  // namespace jpov
