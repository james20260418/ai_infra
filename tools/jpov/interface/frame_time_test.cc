#include "tools/jpov/interface/frame_time.h"

#include <chrono>
#include <cstdint>

#include <gtest/gtest.h>

namespace jpov {
namespace {

// PTP 纪元（1900-01-01）→ Unix 纪元（1970-01-01）的秒数。
constexpr int64_t kPtpUnixEpochOffsetSeconds = 2208988800LL;

int64_t NowUnixNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

TEST(FrameTimeTest, DefaultConstructIsZero) {
    const FrameTime t;
    EXPECT_EQ(t.frame_index, 0);
    EXPECT_DOUBLE_EQ(t.dt_seconds, 0.0);
    EXPECT_DOUBLE_EQ(t.elapsed_seconds, 0.0);
    EXPECT_EQ(t.tsn.seconds, 0);
    EXPECT_EQ(t.tsn.nanoseconds, 0);
}

TEST(FrameTimeTest, NowTsnIsBetweenBeforeAndAfter) {
    const int64_t before_ns = NowUnixNs();
    const TsnTime tsn = NowTsn();
    const int64_t after_ns = NowUnixNs();

    const int64_t before_seconds =
        before_ns / 1000000000LL + kPtpUnixEpochOffsetSeconds;
    const int64_t after_seconds =
        after_ns / 1000000000LL + kPtpUnixEpochOffsetSeconds;

    EXPECT_GE(tsn.seconds, before_seconds);
    EXPECT_LE(tsn.seconds, after_seconds);
    EXPECT_GE(tsn.nanoseconds, 0);
    EXPECT_LT(tsn.nanoseconds, 1000000000);
}

TEST(FrameClockTest, FirstFrameHasZeroDt) {
    FrameClock clock;
    clock.Reset();

    const TsnTime tsn = {4000000000LL, 123};
    const FrameTime first = clock.Tick(/*monotonic_now_seconds=*/10.0, tsn,
                                       /*frame_index=*/0);
    EXPECT_EQ(first.frame_index, 0);
    EXPECT_DOUBLE_EQ(first.dt_seconds, 0.0);
    EXPECT_DOUBLE_EQ(first.elapsed_seconds, 0.0);
    // TSN 原样带出。
    EXPECT_EQ(first.tsn.seconds, 4000000000LL);
    EXPECT_EQ(first.tsn.nanoseconds, 123);
}

TEST(FrameClockTest, DtAndElapsedAccumulate) {
    FrameClock clock;
    clock.Reset();
    const TsnTime tsn = {4000000000LL, 0};

    clock.Tick(10.0, tsn, 0);

    const FrameTime second = clock.Tick(10.5, tsn, 1);
    EXPECT_DOUBLE_EQ(second.dt_seconds, 0.5);
    EXPECT_DOUBLE_EQ(second.elapsed_seconds, 0.5);

    const FrameTime third = clock.Tick(10.5, tsn, 2);
    EXPECT_DOUBLE_EQ(third.dt_seconds, 0.0);
    EXPECT_DOUBLE_EQ(third.elapsed_seconds, 0.5);
}

TEST(FrameClockTest, BackwardsClockClampsToZeroDt) {
    FrameClock clock;
    clock.Reset();
    const TsnTime tsn = {4000000000LL, 0};

    clock.Tick(10.0, tsn, 0);
    clock.Tick(11.0, tsn, 1);   // elapsed = 1.0

    const FrameTime backwards = clock.Tick(10.5, tsn, 2);
    EXPECT_DOUBLE_EQ(backwards.dt_seconds, 0.0);
    EXPECT_DOUBLE_EQ(backwards.elapsed_seconds, 1.0);   // 不倒退
}

TEST(FrameClockTest, ResetStartsOver) {
    FrameClock clock;
    const TsnTime tsn = {4000000000LL, 0};

    clock.Reset();
    clock.Tick(10.0, tsn, 0);
    clock.Tick(11.0, tsn, 1);   // elapsed = 1.0

    clock.Reset();
    const FrameTime restarted = clock.Tick(20.0, tsn, 0);
    EXPECT_DOUBLE_EQ(restarted.dt_seconds, 0.0);
    EXPECT_DOUBLE_EQ(restarted.elapsed_seconds, 0.0);
}

}  // namespace
}  // namespace jpov
