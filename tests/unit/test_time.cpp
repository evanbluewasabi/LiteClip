#include "Test.h"
#include "core/Util.h"
#include "media/MediaTime.h"
#include "session/SessionClock.h"

using namespace lc;

TEST(time_frame_times_are_exact_and_monotonic) {
    CHECK_EQ(FrameTime(0, 60), int64_t(0));
    CHECK_EQ(FrameTime(60, 60), kTicksPerSecond);
    CHECK_EQ(FrameTime(3600 * 60, 60), 3600 * kTicksPerSecond);  // no drift after an hour
    CHECK_EQ(FrameTime(1, 60), int64_t(166666));
    for (int64_t i = 1; i < 1000; ++i) CHECK(FrameTime(i, 60) > FrameTime(i - 1, 60));
    CHECK_EQ(FrameTime(30, 30), kTicksPerSecond);
}

TEST(time_rescale_rounds_to_nearest) {
    CHECK_EQ(RescaleTicks(kTicksPerSecond, 90000), int64_t(90000));
    CHECK_EQ(RescaleTicks(166667, 90000), int64_t(15000 / 10));  // 16.67 ms at 90 kHz
    CHECK_EQ(RescaleTicks(TicksFromTimescale(1024, 48000), 48000), int64_t(1024));
    CHECK_EQ(RescaleTicks(166666, 90000), int64_t(1500));  // rounds to nearest, not down
    CHECK_EQ(RescaleTicks(-kTicksPerSecond, 1000), int64_t(-1000));
    CHECK_EQ(RescaleTicks(8 * 3600 * kTicksPerSecond, 90000), int64_t(8) * 3600 * 90000);
}

TEST(time_rescale_roundtrip) {
    for (int64_t units : {0LL, 1LL, 1024LL, 48000LL, 123456789LL}) {
        CHECK_EQ(RescaleTicks(TicksFromTimescale(units, 48000), 48000), units);
        CHECK_EQ(RescaleTicks(TicksFromTimescale(units, 90000), 90000), units);
    }
    CHECK_EQ(TicksFromTimescale(5, 0), int64_t(0));
}

TEST(time_aac_audio_specific_config) {
    CHECK(BuildAacLcAudioSpecificConfig(48000, 2) == (std::vector<uint8_t>{0x11, 0x90}));
    CHECK(BuildAacLcAudioSpecificConfig(44100, 2) == (std::vector<uint8_t>{0x12, 0x10}));
    CHECK(BuildAacLcAudioSpecificConfig(48000, 1) == (std::vector<uint8_t>{0x11, 0x88}));
    CHECK(BuildAacLcAudioSpecificConfig(12345, 2).empty());
}

TEST(time_session_clock_excludes_pauses) {
    SessionClock clock;
    const int64_t t0 = 1'000'000'000;
    const int64_t ms = 10'000;
    clock.Start(t0);
    CHECK_EQ(clock.ToSession(t0 + 20 * ms), 20 * ms);
    clock.Pause(t0 + 20 * ms);
    CHECK(clock.IsPaused());
    CHECK_EQ(clock.ToSession(t0 + 50 * ms), 20 * ms);  // frozen while paused
    clock.Resume(t0 + 80 * ms);
    CHECK(!clock.IsPaused());
    CHECK_EQ(clock.ToSession(t0 + 100 * ms), 40 * ms);  // the 60 ms pause is excluded
    clock.Pause(t0 + 200 * ms);
    clock.Resume(t0 + 1200 * ms);
    CHECK_EQ(clock.ToSession(t0 + 1300 * ms), 240 * ms);
}

TEST(time_session_clock_maps_qpc_both_ways) {
    SessionClock clock;
    const int64_t t0 = 5'000'000;
    clock.Start(t0);
    clock.Pause(t0 + 100);
    clock.Resume(t0 + 600);
    for (int64_t s : {200LL, 1000LL, 123456LL}) CHECK_EQ(clock.ToSession(clock.ToQpc(s)), s);
    CHECK_EQ(clock.ToQpc(200), t0 + 700);
}
