#include "Test.h"
#include "media/MediaTime.h"
#include "media/Mp4Inspect.h"
#include "media/Mp4Muxer.h"

using namespace lc;

namespace {

class MemSink final : public mp4::ByteSink {
public:
    std::vector<uint8_t> bytes;
    bool Write(const void* d, size_t n) override {
        const auto* p = static_cast<const uint8_t*>(d);
        bytes.insert(bytes.end(), p, p + n);
        return true;
    }
};

std::vector<mp4::Track> MakeTracks(size_t videoFrames, size_t audioFrames) {
    mp4::Track v;
    v.kind = mp4::Track::Kind::Video;
    v.timescale = 90000;
    v.width = 1920;
    v.height = 1080;
    v.avcConfig = {1, 100, 0, 40, 0xFF, 0xE1, 0, 4, 0x67, 100, 0, 40, 1, 0, 2, 0x68, 0xEB, 0xFD, 0xF8, 0xF8, 0};
    for (size_t i = 0; i < videoFrames; ++i) v.samples.push_back({static_cast<uint32_t>(100 + i % 7), 1500, i % 60 == 0});
    v.editMediaTime = 4500;
    mp4::Track a;
    a.kind = mp4::Track::Kind::Audio;
    a.timescale = 48000;
    a.audioSpecificConfig = BuildAacLcAudioSpecificConfig(48000, 2);
    for (size_t i = 0; i < audioFrames; ++i) a.samples.push_back({static_cast<uint32_t>(20 + i % 3), 1024, true});
    a.editMediaTime = 2400;
    return {v, a};
}

// The payload callback must produce exactly the sample's size (the muxer verifies it).
mp4::PayloadFn Filler(const std::vector<mp4::Track>& tracks) {
    return [&tracks](size_t t, size_t i, std::vector<uint8_t>& buf) {
        buf.assign(tracks[t].samples[i].size, static_cast<uint8_t>(t * 100 + i));
        return true;
    };
}

}  // namespace

TEST(mp4_structure_is_fast_start_and_consistent) {
    auto tracks = MakeTracks(600, 470);
    MemSink sink;
    const auto res = mp4::WriteMp4(tracks, sink, Filler(tracks), mp4::Mp4TimeNow());
    REQUIRE(res.ok);
    CHECK_EQ(res.fileSize, uint64_t(sink.bytes.size()));
    const auto info = mp4::InspectMp4Bytes(sink.bytes);
    REQUIRE(info.ok);
    CHECK(info.moovBeforeMdat);
    REQUIRE(info.tracks.size() == 2);
    const auto& v = info.tracks[0];
    CHECK_EQ(v.handler, std::string("vide"));
    CHECK_EQ(v.codec, std::string("avc1"));
    CHECK_EQ(v.sampleCount, 600u);
    CHECK_EQ(v.syncSampleCount, 10u);
    CHECK(v.firstSampleIsSync);
    CHECK_EQ(v.sttsTotal, uint64_t(600 * 1500));
    CHECK_EQ(v.width, 1920u);
    CHECK_EQ(v.height, 1080u);
    CHECK_EQ(v.editMediaTime, int64_t(4500));
    const auto& a = info.tracks[1];
    CHECK_EQ(a.handler, std::string("soun"));
    CHECK_EQ(a.codec, std::string("mp4a"));
    CHECK_EQ(a.sampleCount, 470u);
    CHECK_EQ(a.sampleRate, 48000u);
    CHECK_EQ(a.channels, 2u);
    CHECK_EQ(a.editMediaTime, int64_t(2400));
}

TEST(mp4_sample_sizes_and_payload_bytes_match) {
    auto tracks = MakeTracks(50, 40);
    MemSink sink;
    REQUIRE(mp4::WriteMp4(tracks, sink, Filler(tracks)).ok);
    const auto info = mp4::InspectMp4Bytes(sink.bytes);
    REQUIRE(info.ok);
    REQUIRE(info.tracks[0].sampleSizes.size() == 50);
    for (size_t i = 0; i < 50; ++i) CHECK_EQ(info.tracks[0].sampleSizes[i], tracks[0].samples[i].size);
    uint64_t payload = 0;
    for (const auto& t : tracks)
        for (const auto& s : t.samples) payload += s.size;
    CHECK(sink.bytes.size() > payload);
}

TEST(mp4_movie_duration_follows_edit_list) {
    auto tracks = MakeTracks(600, 0);
    tracks.pop_back();
    MemSink sink;
    const auto res = mp4::WriteMp4(tracks, sink, Filler(tracks));
    REQUIRE(res.ok);
    // 600 frames at 1/60 s = 10 s of media, 4500/90000 = 50 ms trimmed by the edit list.
    CHECK_EQ(res.movieDurationMs, uint64_t(9950));
}

TEST(mp4_leading_empty_edit_for_late_audio) {
    auto tracks = MakeTracks(120, 90);
    tracks[1].editMediaTime = 0;
    tracks[1].leadingEmptyMs = 120;
    MemSink sink;
    REQUIRE(mp4::WriteMp4(tracks, sink, Filler(tracks)).ok);
    const auto info = mp4::InspectMp4Bytes(sink.bytes);
    REQUIRE(info.ok);
    CHECK_EQ(info.tracks[1].editCount, 2u);
    CHECK_EQ(info.tracks[1].editLeadingEmpty, uint64_t(120));
}

TEST(mp4_payload_failure_aborts) {
    auto tracks = MakeTracks(30, 10);
    MemSink sink;
    const auto fill = Filler(tracks);
    const auto res = mp4::WriteMp4(tracks, sink, [&](size_t t, size_t i, std::vector<uint8_t>& b) {
        return i < 5 && fill(t, i, b);
    });
    CHECK(!res.ok);
}

TEST(mp4_rejects_empty_or_invalid_tracks) {
    MemSink sink;
    auto tracks = MakeTracks(10, 0);
    const std::vector<mp4::Track> none;
    CHECK(!mp4::WriteMp4(none, sink, Filler(none)).ok);
    tracks.pop_back();
    tracks[0].avcConfig.clear();
    CHECK(!mp4::WriteMp4(tracks, sink, Filler(tracks)).ok);
}

TEST(mp4_inspect_rejects_truncated_file) {
    auto tracks = MakeTracks(60, 40);
    MemSink sink;
    REQUIRE(mp4::WriteMp4(tracks, sink, Filler(tracks)).ok);
    auto truncated = sink.bytes;
    truncated.resize(truncated.size() - 100);
    CHECK(!mp4::InspectMp4Bytes(truncated).ok);
    std::vector<uint8_t> garbage(1000, 0x41);
    CHECK(!mp4::InspectMp4Bytes(garbage).ok);
}

TEST(mp4_inspect_detects_sample_table_mismatch) {
    auto tracks = MakeTracks(60, 0);
    tracks.pop_back();
    MemSink sink;
    REQUIRE(mp4::WriteMp4(tracks, sink, Filler(tracks)).ok);
    // Corrupt the stsz sample count: find "stsz" and bump the count field.
    auto& b = sink.bytes;
    for (size_t i = 0; i + 16 < b.size(); ++i) {
        if (b[i] == 's' && b[i + 1] == 't' && b[i + 2] == 's' && b[i + 3] == 'z') {
            b[i + 15] = static_cast<uint8_t>(b[i + 15] + 1);  // low byte of sample_count
            break;
        }
    }
    CHECK(!mp4::InspectMp4Bytes(b).ok);
}

TEST(mp4_inspect_rejects_box_size_that_wraps) {
    // ftyp, then a moov whose second child has a 64-bit size of 2^64 - 8: added to its position (8)
    // it wraps to 0, which used to send the parser back to the first child forever.
    const std::vector<uint8_t> file = {
        0, 0, 0, 8, 'f', 't', 'y', 'p',
        0, 0, 0, 32, 'm', 'o', 'o', 'v',
        0, 0, 0, 8, 'f', 'r', 'e', 'e',
        0, 0, 0, 1, 'f', 'r', 'e', 'e', 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xF8,
        0, 0, 0, 8, 'm', 'd', 'a', 't'};
    const auto r = mp4::InspectMp4Bytes(file);
    CHECK(!r.ok);
    CHECK_EQ(r.error, std::string("malformed moov"));
}
