#include "Test.h"
#include "media/AudioMixer.h"

#include <cmath>

using namespace lc;

namespace {
std::vector<float> Const(size_t frames, float v) { return std::vector<float>(frames * 2, v); }
}

TEST(mixer_sums_aligned_sources) {
    AudioTimelineMixer m(48000, 2, 2);
    m.Reset(0);
    auto a = Const(480, 0.25f), b = Const(480, 0.5f);
    m.Push(0, 0, a.data(), 480);
    m.Push(1, 0, b.data(), 480);
    std::vector<float> out;
    CHECK_EQ(m.Pull(480, out), size_t(480));
    CHECK(std::fabs(out[0] - 0.75f) < 1e-6f);
    CHECK(std::fabs(out[959] - 0.75f) < 1e-6f);
    CHECK_EQ(m.Position(), int64_t(480));
}

TEST(mixer_pads_gaps_with_silence_at_true_position) {
    AudioTimelineMixer m(48000, 2, 1);
    m.Reset(0);
    auto a = Const(100, 1.0f);
    m.Push(0, 0, a.data(), 100);
    m.Push(0, 1000, a.data(), 100);  // 900-frame gap (beyond tolerance)
    std::vector<float> out;
    m.Pull(1100, out);
    CHECK_EQ(out[2 * 50], 1.0f);
    CHECK_EQ(out[2 * 500], 0.0f);
    CHECK_EQ(out[2 * 1050], 1.0f);
    CHECK_EQ(m.Stats(0).framesPadded, uint64_t(900));
}

TEST(mixer_small_jitter_is_absorbed) {
    AudioTimelineMixer m(48000, 2, 1);
    m.Reset(0);
    auto a = Const(480, 0.5f);
    m.Push(0, 0, a.data(), 480);
    m.Push(0, 480 + m.ToleranceFrames() / 2, a.data(), 480);  // within tolerance: appended contiguously
    CHECK_EQ(m.Stats(0).framesPadded, uint64_t(0));
    std::vector<float> out;
    m.Pull(960, out);
    CHECK_EQ(out[2 * 959], 0.5f);
}

TEST(mixer_drops_overlap) {
    AudioTimelineMixer m(48000, 2, 1);
    m.Reset(0);
    auto a = Const(1000, 0.5f);
    m.Push(0, 0, a.data(), 1000);
    m.Push(0, 200, a.data(), 1000);  // 800 frames overlap
    CHECK_EQ(m.Stats(0).framesDropped, uint64_t(800));
    std::vector<float> out;
    CHECK_EQ(m.Pull(1200, out), size_t(1200));
    CHECK_EQ(out[2 * 1199], 0.5f);
}

TEST(mixer_silent_source_does_not_stall_output) {
    AudioTimelineMixer m(48000, 2, 2);
    m.Reset(0);
    auto a = Const(4800, 0.3f);
    m.Push(0, 0, a.data(), 4800);
    std::vector<float> out;
    CHECK_EQ(m.Pull(4800, out), size_t(4800));  // source 1 produced nothing: treated as silence
    CHECK(std::fabs(out[100] - 0.3f) < 1e-6f);
    // Late data for already-mixed time is dropped, not mixed into the future.
    m.Push(1, 0, a.data(), 4800);
    CHECK_EQ(m.Stats(1).framesDropped, uint64_t(4800));
}

TEST(mixer_ring_is_bounded) {
    AudioTimelineMixer m(48000, 2, 1, 100);  // 100 ms
    m.Reset(0);
    auto a = Const(48000, 0.1f);
    m.Push(0, 0, a.data(), 48000);  // 1 s into a 100 ms ring
    CHECK(m.Stats(0).framesDropped >= uint64_t(48000 - 4800));
    std::vector<float> out;
    CHECK_EQ(m.Pull(4800, out), size_t(4800));
}

TEST(mixer_output_is_clamped) {
    AudioTimelineMixer m(48000, 2, 2);
    m.Reset(0);
    auto a = Const(10, 0.9f);
    m.Push(0, 0, a.data(), 10);
    m.Push(1, 0, a.data(), 10);
    std::vector<float> out;
    m.Pull(10, out);
    CHECK_EQ(out[0], 1.0f);
}

TEST(mixer_float_to_pcm16) {
    const float in[] = {0.0f, 1.0f, -1.0f, 0.5f, 2.0f, -3.0f};
    int16_t out[6];
    FloatToPcm16(in, out, 6);
    CHECK_EQ(out[0], int16_t(0));
    CHECK_EQ(out[1], int16_t(32767));
    CHECK(out[2] <= -32767);
    CHECK(std::abs(out[3] - 16384) <= 1);
    CHECK_EQ(out[4], int16_t(32767));
    CHECK(out[5] <= -32767);
}

TEST(mixer_sources_added_while_running_start_at_the_output_position) {
    AudioTimelineMixer m(48000, 2, 1);
    m.Reset(0);
    auto a = Const(480, 0.25f);
    m.Push(0, 0, a.data(), 480);
    std::vector<float> out;
    std::vector<std::vector<float>> own;
    CHECK_EQ(m.Pull(480, out, &own), size_t(480));
    const size_t added = m.AddSource();
    CHECK_EQ(added, size_t(1));
    CHECK_EQ(m.SourceCount(), size_t(2));
    auto b = Const(480, 0.5f);
    m.Push(0, 480, a.data(), 480);
    m.Push(added, 480, b.data(), 480);
    CHECK_EQ(m.Pull(960, out, &own), size_t(480));
    REQUIRE(own.size() == 2);
    CHECK(std::fabs(out[0] - 0.75f) < 1e-6f);
    CHECK(std::fabs(own[1][0] - 0.5f) < 1e-6f);
    // A cleared source holds nothing and can be reused at the current position.
    m.Push(added, 960, b.data(), 480);
    m.ClearSource(added);
    m.Push(0, 960, a.data(), 480);
    CHECK_EQ(m.Pull(1440, out, &own), size_t(480));
    CHECK(std::fabs(out[0] - 0.25f) < 1e-6f);
    CHECK_EQ(own[1][0], 0.0f);
}
