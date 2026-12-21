#include "Test.h"
#include "buffer/ByteStore.h"
#include "buffer/ReplayBuffer.h"
#include "core/Util.h"

#include <filesystem>
#include <vector>

using namespace lc;

namespace {
constexpr int64_t kSec = kTicksPerSecond;

std::shared_ptr<ReplayBuffer> MakeBuffer(uint64_t bytes, uint32_t packets, int64_t retention) {
    return ReplayBuffer::Create(MemoryByteStore::Create(bytes), packets, retention);
}

std::vector<uint8_t> Payload(size_t size, uint32_t seed) {
    std::vector<uint8_t> v(size);
    for (size_t i = 0; i < size; ++i) v[i] = static_cast<uint8_t>((seed * 131 + i * 7) & 0xFF);
    return v;
}

// Appends `seconds` of 30 fps video with a keyframe every 30 frames, starting at frame `first`.
void FeedVideo(ReplayBuffer& b, int64_t first, int64_t frames, size_t size = 1000) {
    const int64_t dur = kSec / 30;
    for (int64_t i = first; i < first + frames; ++i) {
        auto p = Payload(size, static_cast<uint32_t>(i));
        b.Append(StreamKind::Video, p.data(), p.size(), i * dur, dur, i % 30 == 0);
    }
}
}  // namespace

TEST(buffer_drops_leading_non_keyframes) {
    auto b = MakeBuffer(1 << 20, 1000, 5 * kSec);
    auto p = Payload(100, 1);
    CHECK(!b->Append(StreamKind::Video, p.data(), p.size(), 0, 1, false));
    CHECK(b->Append(StreamKind::Video, p.data(), p.size(), 1, 1, true));
    CHECK_EQ(b->Stats().packets, 1u);
}

TEST(buffer_time_eviction_keeps_retention_plus_gop) {
    auto b = MakeBuffer(8 << 20, 10000, 5 * kSec);
    FeedVideo(*b, 0, 30 * 30);  // 30 s
    const auto st = b->Stats();
    CHECK_EQ(st.availableDuration, 5 * kSec);
    // At most retention + one GOP of frames are kept.
    CHECK(st.packets <= 6u * 30u + 1u);
    CHECK(st.packets >= 5u * 30u);
    CHECK_EQ(st.forcedEvictions, 0u);
}

TEST(buffer_snapshot_starts_on_keyframe_and_covers_request) {
    auto b = MakeBuffer(8 << 20, 10000, 10 * kSec);
    FeedVideo(*b, 0, 20 * 30 + 15);  // 20.5 s
    ClipSnapshot s;
    REQUIRE(b->Snapshot(10 * kSec, &s));
    REQUIRE(!s.videoPackets.empty());
    CHECK(s.videoPackets.front().keyframe);
    const int64_t end = s.presentationEnd;
    CHECK_EQ(s.presentationStart, s.videoPackets.front().pts);  // clip starts on the keyframe
    CHECK(end - s.presentationStart >= 10 * kSec);              // covers the request...
    CHECK(end - s.presentationStart < 11 * kSec);               // ...plus at most one GOP
    for (size_t i = 1; i < s.videoPackets.size(); ++i) CHECK(s.videoPackets[i].pts > s.videoPackets[i - 1].pts);
}

TEST(buffer_snapshot_shorter_than_available_uses_oldest_keyframe_when_needed) {
    auto b = MakeBuffer(8 << 20, 10000, 10 * kSec);
    FeedVideo(*b, 0, 3 * 30);  // only 3 s buffered
    ClipSnapshot s;
    REQUIRE(b->Snapshot(10 * kSec, &s));
    CHECK_EQ(s.videoPackets.front().pts, 0);
    CHECK_EQ(s.presentationStart, 0);
    CHECK_EQ(s.videoPackets.size(), size_t(90));
}

TEST(buffer_payloads_roundtrip) {
    auto b = MakeBuffer(1 << 20, 1000, 5 * kSec);
    FeedVideo(*b, 0, 60, 777);
    ClipSnapshot s;
    REQUIRE(b->Snapshot(5 * kSec, &s));
    std::vector<uint8_t> out;
    for (const auto& p : s.videoPackets) {
        out.resize(p.size);
        REQUIRE(b->ReadPacket(p, out.data()));
        const uint32_t frame = static_cast<uint32_t>(p.pts / (kSec / 30));
        CHECK(out == Payload(777, frame));
    }
}

TEST(buffer_byte_capacity_is_never_exceeded) {
    auto b = MakeBuffer(64 * 1024, 10000, 60 * kSec);  // far too small for 60 s
    FeedVideo(*b, 0, 600, 1500);
    const auto st = b->Stats();
    CHECK(st.usedBytes <= st.capacityBytes);
    CHECK(st.forcedEvictions > 0);
    ClipSnapshot s;
    REQUIRE(b->Snapshot(60 * kSec, &s));
    CHECK(s.videoPackets.front().keyframe);
}

TEST(buffer_index_capacity_is_never_exceeded) {
    auto b = MakeBuffer(8 << 20, 50, 60 * kSec);
    FeedVideo(*b, 0, 600, 100);
    CHECK(b->Stats().packets <= 50u);
}

TEST(buffer_rejects_oversized_packet) {
    auto b = MakeBuffer(64 * 1024, 100, 5 * kSec);
    auto big = Payload(20 * 1024, 3);
    CHECK(!b->Append(StreamKind::Video, big.data(), big.size(), 0, 1, true));
    CHECK_EQ(b->Stats().rejectedPackets, 1u);
}

TEST(buffer_detects_overwritten_payload) {
    auto b = MakeBuffer(64 * 1024, 10000, 600 * kSec);
    FeedVideo(*b, 0, 30, 1000);
    ClipSnapshot s;
    REQUIRE(b->Snapshot(600 * kSec, &s));
    const PacketInfo old = s.videoPackets.front();
    FeedVideo(*b, 30, 300, 1000);  // wraps the 64 KiB ring several times
    std::vector<uint8_t> out(old.size);
    CHECK(!b->ReadPacket(old, out.data()));
}

TEST(buffer_clear_discards_everything) {
    auto b = MakeBuffer(1 << 20, 1000, 5 * kSec);
    FeedVideo(*b, 0, 60);
    b->Clear();
    const auto st = b->Stats();
    CHECK_EQ(st.packets, 0u);
    CHECK_EQ(st.usedBytes, 0u);
    CHECK_EQ(st.availableDuration, 0);
    ClipSnapshot s;
    CHECK(!b->Snapshot(5 * kSec, &s));
    auto p = Payload(10, 1);
    CHECK(!b->Append(StreamKind::Video, p.data(), p.size(), 100 * kSec, 1, false));  // needs a keyframe again
}

TEST(buffer_audio_packets_join_snapshot) {
    auto b = MakeBuffer(4 << 20, 10000, 5 * kSec);
    AudioTrackInfo ai;
    ai.present = true;
    ai.audioSpecificConfig = {0x11, 0x90};
    b->SetAudioInfo(ai);
    const int64_t adur = 1024 * kSec / 48000;
    int64_t at = 0;
    for (int64_t f = 0; f < 30 * 10; ++f) {
        auto v = Payload(500, static_cast<uint32_t>(f));
        b->Append(StreamKind::Video, v.data(), v.size(), f * kSec / 30, kSec / 30, f % 30 == 0);
        while (at < (f + 1) * kSec / 30) {
            auto a = Payload(64, 9);
            b->Append(StreamKind::Audio, a.data(), a.size(), at, adur, false);
            at += adur;
        }
    }
    ClipSnapshot s;
    REQUIRE(b->Snapshot(5 * kSec, &s));
    REQUIRE(!s.audioPackets.empty());
    // Audio starts within half a packet of the video keyframe.
    CHECK(std::llabs(s.audioPackets.front().pts - s.videoPackets.front().pts) <= adur / 2);
    CHECK(s.audioPackets.back().pts < s.presentationEnd);
    CHECK(s.audio.present);
}

TEST(buffer_bounded_ring_semantics) {
    BoundedRing<int> r(4);
    CHECK(r.push_back(1) && r.push_back(2) && r.push_back(3) && r.push_back(4));
    CHECK(!r.push_back(5));
    r.pop_front();
    CHECK(r.push_back(5));
    CHECK_EQ(r.front(), 2);
    CHECK_EQ(r.back(), 5);
}

TEST(buffer_soak_simulated_hours_stays_bounded) {
    // 2 simulated hours of 60 fps at ~15 Mbps-sized packets in a 60 s buffer.
    auto b = MakeBuffer(160ull << 20, 10000, 60 * kSec);
    const int64_t dur = kSec / 60;
    std::vector<uint8_t> p(31000, 0x5A), key(93000, 0x6B);
    uint32_t maxPackets = 0;
    uint64_t maxBytes = 0;
    for (int64_t i = 0; i < 60 * 60 * 60 * 2; ++i) {
        const auto& payload = i % 60 == 0 ? key : p;
        b->Append(StreamKind::Video, payload.data(), payload.size(), i * dur, dur, i % 60 == 0);
        if (i % 6000 == 0) {
            const auto st = b->Stats();
            maxPackets = std::max(maxPackets, st.packets);
            maxBytes = std::max(maxBytes, st.usedBytes);
        }
    }
    CHECK(maxPackets <= 62u * 60u);
    CHECK(maxBytes <= 160ull << 20);
    CHECK_EQ(b->Stats().forcedEvictions, 0u);
}

TEST(bytestore_file_backed_roundtrip_and_cleanup) {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring dir = std::wstring(tmp) + L"liteclip-unit-store-" + std::to_wstring(GetCurrentProcessId());
    std::filesystem::create_directories(dir);
    std::wstring path;
    {
        std::wstring err;
        auto store = FileByteStore::Create(dir, 4 << 20, &err);
        REQUIRE(store != nullptr);
        path = store->Path();
        CHECK(std::filesystem::exists(path));
        auto data = Payload(1 << 16, 77);
        CHECK(store->Write((4 << 20) - 1000, data.data(), 1000));
        CHECK(store->Write(12345, data.data(), data.size()));
        std::vector<uint8_t> back(data.size());
        CHECK(store->Read(12345, back.data(), back.size()));
        CHECK(back == data);
        CHECK(!store->Write((4 << 20) - 10, data.data(), 100));  // beyond capacity
        CHECK(store->IsDiskBacked());
    }
    CHECK(!std::filesystem::exists(path));  // delete-on-close
    std::filesystem::remove_all(dir);
}

TEST(bytestore_memory_bounds_checked) {
    auto s = MemoryByteStore::Create(4096);
    REQUIRE(s != nullptr);
    uint8_t buf[16] = {1, 2, 3};
    CHECK(s->Write(4080, buf, 16));
    CHECK(!s->Write(4090, buf, 16));
    uint8_t out[16] = {};
    CHECK(s->Read(4080, out, 16));
    CHECK_EQ(out[2], uint8_t(3));
    CHECK(!s->Read(5000, out, 1));
}

TEST(buffer_app_tracks_added_while_recording_are_kept) {
    auto b = MakeBuffer(1 << 20, 1000, 10 * kSec);
    AudioTrackInfo t;
    t.present = true;
    t.name = L"Discord";
    b->SetAudioSourceTrack(2, t);  // an app appears (audio thread) before the fixed tracks are set
    AudioTrackInfo g = t, mic = t;
    g.name = L"Game";
    mic.name = L"Microphone";
    b->SetAudioSourceTracks({g, mic});
    FeedVideo(*b, 0, 60);
    ClipSnapshot s;
    REQUIRE(b->Snapshot(10 * kSec, &s));
    REQUIRE(s.sourceTracks.size() == 3);
    CHECK(s.sourceTracks[0].name == L"Game");
    CHECK(s.sourceTracks[1].name == L"Microphone");
    CHECK(s.sourceTracks[2].name == L"Discord");
}
