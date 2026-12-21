#include "Test.h"
#include "core/Budget.h"
#include "core/Config.h"

using namespace lc;

TEST(budget_bitrate_table_matches_spec) {
    CHECK_EQ(DefaultVideoBitrateKbps(ResolutionPreset::P480, 60), 4000u);
    CHECK_EQ(DefaultVideoBitrateKbps(ResolutionPreset::P720, 60), 8000u);
    CHECK_EQ(DefaultVideoBitrateKbps(ResolutionPreset::P1080, 60), 15000u);
    CHECK_EQ(DefaultVideoBitrateKbps(ResolutionPreset::P1440, 60), 25000u);
    CHECK_EQ(DefaultVideoBitrateKbps(ResolutionPreset::P2160, 60), 50000u);
}

TEST(budget_30fps_uses_two_thirds_rounded) {
    CHECK_EQ(DefaultVideoBitrateKbps(ResolutionPreset::P1080, 30), 10000u);
    CHECK_EQ(DefaultVideoBitrateKbps(ResolutionPreset::P2160, 30), 33000u);
    CHECK_EQ(DefaultVideoBitrateKbps(ResolutionPreset::P480, 30), 3000u);
}

TEST(budget_preset_sizes_and_keys) {
    CHECK_EQ(PresetSize(ResolutionPreset::P1080).width, 1920u);
    CHECK_EQ(PresetSize(ResolutionPreset::P1080).height, 1080u);
    CHECK_EQ(PresetSize(ResolutionPreset::P2160).width, 3840u);
    CHECK_EQ(PresetSize(ResolutionPreset::P480).height, 480u);
    CHECK_EQ(PresetSize(ResolutionPreset::P480).width % 2, 0u);
    ResolutionPreset p;
    CHECK(PresetFromKey("1440p", &p) && p == ResolutionPreset::P1440);
    CHECK(PresetFromKey("4K", &p) && p == ResolutionPreset::P2160);
    CHECK(!PresetFromKey("8k", &p));
}

TEST(budget_ring_covers_duration_plus_gop) {
    BufferRequest r;  // 15 Mbps + 192 kbps, 60 s
    const BufferPlan plan = PlanBuffer(r);
    const uint64_t minimum = (15000ull + 192) * 1000 / 8 * (60 + 1);
    CHECK(plan.ringBytes >= minimum);
    CHECK(plan.ringBytes <= minimum * 2);
    CHECK(plan.ringBytes % 65536 == 0);
    CHECK(plan.maxPackets >= (60u + 47u) * 61u);
    CHECK(plan.fitsInMemory);
}

TEST(budget_default_1080p60_is_within_active_target) {
    BufferRequest r;
    const BufferPlan plan = PlanBuffer(r);
    CHECK(plan.estimatedRamBytes < 500ull * 1024 * 1024);
}

TEST(budget_rejects_oversized_memory_configuration) {
    BufferRequest r;
    r.resolution = ResolutionPreset::P2160;
    r.videoKbps = 50000;
    r.replaySeconds = 600;
    const BufferPlan plan = PlanBuffer(r);
    CHECK(!plan.fitsInMemory);
    std::wstring reason;
    CHECK(!ValidateBufferPlan(r, plan, 0, 0, &reason));
    CHECK(reason.find(L"disk-backed") != std::wstring::npos);
}

TEST(budget_disk_backed_accepts_large_configuration) {
    BufferRequest r;
    r.resolution = ResolutionPreset::P2160;
    r.videoKbps = 50000;
    r.replaySeconds = 600;
    r.diskBacked = true;
    const BufferPlan plan = PlanBuffer(r);
    CHECK(ValidateBufferPlan(r, plan, 0, 0, nullptr));
    CHECK_EQ(plan.estimatedRamBytes, plan.overheadBytes);  // the ring is on disk, not resident
    CHECK(plan.ringBytes > 2ull * 1024 * 1024 * 1024);      // a 10-minute 4K ring (about 4.5 GB)
}

TEST(budget_disk_buffer_limited_by_free_space_not_by_length) {
    BufferRequest r;
    r.videoKbps = 15000;
    r.replaySeconds = 12 * 3600;  // 12 hours at 1080p60: about 100 GB on disk, 5.8 M packets
    r.diskBacked = true;
    const BufferPlan plan = PlanBuffer(r);
    CHECK(plan.ringBytes > 32ull * 1024 * 1024 * 1024);
    CHECK(plan.maxPackets >= (60u + 47u) * r.replaySeconds);  // the index covers the whole length (old cap: 4 M)
    CHECK(ValidateBufferPlan(r, plan, 0, 0, nullptr));                                  // free space unknown
    CHECK(ValidateBufferPlan(r, plan, 0, plan.ringBytes + kDiskReserveBytes, nullptr));  // exactly enough
    std::wstring reason;
    CHECK(!ValidateBufferPlan(r, plan, 0, plan.ringBytes, &reason));  // would leave the drive full
    CHECK(reason.find(L"disk space") != std::wstring::npos);
}

TEST(budget_disk_buffer_index_ram_still_budgeted) {
    BufferRequest r;
    r.replaySeconds = 100 * 3600;  // 100 hours: the in-RAM packet index alone exceeds the budget
    r.diskBacked = true;
    const BufferPlan plan = PlanBuffer(r);
    std::wstring reason;
    CHECK(plan.overheadBytes > kMemoryBudgetBytes);
    CHECK(!ValidateBufferPlan(r, plan, 0, 0, &reason));
    CHECK(reason.find(L"index") != std::wstring::npos);
}

TEST(budget_replay_length_has_no_maximum) {
    BufferRequest r;
    r.replaySeconds = 0;
    CHECK(!ValidateBufferPlan(r, PlanBuffer(r), 0, 0, nullptr));
    r.replaySeconds = 1;
    CHECK(ValidateBufferPlan(r, PlanBuffer(r), 0, 0, nullptr));
    r.replaySeconds = UINT32_MAX;  // no overflow in the sizing arithmetic; refused only by budgets
    const BufferPlan huge = PlanBuffer(r);
    CHECK(huge.ringBytes > static_cast<uint64_t>(UINT32_MAX) * 1'000'000);
    CHECK(!huge.fitsInMemory);
    r.diskBacked = true;
    CHECK(!ValidateBufferPlan(r, huge, 0, 0, nullptr));
}

TEST(budget_low_free_memory_rejected) {
    BufferRequest r;
    const BufferPlan plan = PlanBuffer(r);
    std::wstring reason;
    CHECK(!ValidateBufferPlan(r, plan, 300ull * 1024 * 1024, 0, &reason));
    CHECK(!reason.empty());
    CHECK(ValidateBufferPlan(r, plan, 8ull * 1024 * 1024 * 1024, 0, nullptr));
}

TEST(budget_all_presets_at_default_duration_fit) {
    for (int p = 0; p <= static_cast<int>(ResolutionPreset::P2160); ++p) {
        Config c;
        c.resolution = static_cast<ResolutionPreset>(p);
        const BufferRequest r = c.ToBufferRequest();
        CHECK(PlanBuffer(r).fitsInMemory);
    }
}

TEST(budget_audio_off_shrinks_plan) {
    Config c;
    BufferRequest a = c.ToBufferRequest();
    c.captureAudio = false;
    c.captureOtherAudio = false;
    c.microphoneEnabled = false;
    BufferRequest b = c.ToBufferRequest();
    CHECK_EQ(b.audioKbps, 0u);
    CHECK(PlanBuffer(b).ringBytes < PlanBuffer(a).ringBytes);
}
