#include "media/Mp4Muxer.h"

#include <windows.h>

#include <algorithm>
#include <cstring>

namespace lc::mp4 {
namespace {

constexpr uint32_t kMovieTimescale = 1000;

class Buf {
public:
    void u8(uint32_t v) { d.push_back(static_cast<uint8_t>(v)); }
    void u16(uint32_t v) { u8(v >> 8); u8(v); }
    void u24(uint32_t v) { u8(v >> 16); u8(v >> 8); u8(v); }
    void u32(uint32_t v) { u8(v >> 24); u8(v >> 16); u8(v >> 8); u8(v); }
    void u64(uint64_t v) { u32(static_cast<uint32_t>(v >> 32)); u32(static_cast<uint32_t>(v)); }
    void fourcc(const char* c) { d.insert(d.end(), c, c + 4); }
    void bytes(const void* p, size_t n) { const auto* b = static_cast<const uint8_t*>(p); d.insert(d.end(), b, b + n); }
    void zeros(size_t n) { d.insert(d.end(), n, 0); }

    size_t begin(const char* type) {
        const size_t pos = d.size();
        u32(0);
        fourcc(type);
        return pos;
    }
    size_t beginFull(const char* type, uint8_t version, uint32_t flags) {
        const size_t pos = begin(type);
        u8(version);
        u24(flags);
        return pos;
    }
    void end(size_t pos) {
        const uint32_t size = static_cast<uint32_t>(d.size() - pos);
        d[pos] = static_cast<uint8_t>(size >> 24);
        d[pos + 1] = static_cast<uint8_t>(size >> 16);
        d[pos + 2] = static_cast<uint8_t>(size >> 8);
        d[pos + 3] = static_cast<uint8_t>(size);
    }

    std::vector<uint8_t> d;
};

void Matrix(Buf& b) {
    const uint32_t m[9] = {0x00010000, 0, 0, 0, 0x00010000, 0, 0, 0, 0x40000000};
    for (uint32_t v : m) b.u32(v);
}

struct Chunk {
    size_t track = 0;
    size_t firstSample = 0;
    size_t count = 0;
    double startSeconds = 0;
    uint64_t bytes = 0;
    uint64_t offset = 0;  // relative to mdat payload start, then absolute
};

struct TrackLayout {
    uint64_t mediaDuration = 0;           // sum of sample durations (track timescale)
    uint64_t presentationMs = 0;          // shown duration incl. leading empty edit (movie timescale)
    std::vector<size_t> chunkIndices;     // into the global chunk list, in this track's order
};

void WriteDescriptor(Buf& b, uint8_t tag, const std::vector<uint8_t>& body) {
    b.u8(tag);
    // 4-byte expandable length form, as most muxers write.
    const uint32_t n = static_cast<uint32_t>(body.size());
    b.u8(0x80 | ((n >> 21) & 0x7F));
    b.u8(0x80 | ((n >> 14) & 0x7F));
    b.u8(0x80 | ((n >> 7) & 0x7F));
    b.u8(n & 0x7F);
    b.bytes(body.data(), body.size());
}

void WriteEsds(Buf& b, const Track& t, uint32_t maxSampleSize) {
    Buf decSpecific;
    decSpecific.bytes(t.audioSpecificConfig.data(), t.audioSpecificConfig.size());

    Buf decConfig;
    decConfig.u8(0x40);              // objectTypeIndication: MPEG-4 Audio
    decConfig.u8((0x05 << 2) | 1);   // streamType audio, upStream 0, reserved 1
    decConfig.u24(std::max<uint32_t>(maxSampleSize, 768));  // bufferSizeDB
    decConfig.u32(t.avgBitrate);     // maxBitrate (CBR AAC)
    decConfig.u32(t.avgBitrate);     // avgBitrate
    WriteDescriptor(decConfig, 0x05, decSpecific.d);

    Buf es;
    es.u16(0);  // ES_ID
    es.u8(0);   // flags
    WriteDescriptor(es, 0x04, decConfig.d);
    Buf sl;
    sl.u8(0x02);  // predefined: MP4
    WriteDescriptor(es, 0x06, sl.d);

    const size_t esds = b.beginFull("esds", 0, 0);
    WriteDescriptor(b, 0x03, es.d);
    b.end(esds);
}

void WriteStbl(Buf& b, const Track& t, const TrackLayout& lay, const std::vector<Chunk>& chunks, bool co64) {
    const size_t stbl = b.begin("stbl");

    // stsd
    {
        const size_t stsd = b.beginFull("stsd", 0, 0);
        b.u32(1);
        if (t.kind == Track::Kind::Video) {
            const size_t avc1 = b.begin("avc1");
            b.zeros(6);
            b.u16(1);       // data_reference_index
            b.u16(0);       // pre_defined
            b.u16(0);       // reserved
            b.zeros(12);    // pre_defined
            b.u16(t.width);
            b.u16(t.height);
            b.u32(0x00480000);  // 72 dpi
            b.u32(0x00480000);
            b.u32(0);
            b.u16(1);       // frame_count
            char name[32] = {};
            const char* enc = "LiteClip H.264";
            name[0] = static_cast<char>(strlen(enc));
            memcpy(name + 1, enc, strlen(enc));
            b.bytes(name, 32);
            b.u16(0x0018);  // depth
            b.u16(0xFFFF);  // pre_defined = -1
            const size_t avcC = b.begin("avcC");
            b.bytes(t.avcConfig.data(), t.avcConfig.size());
            b.end(avcC);
            const size_t pasp = b.begin("pasp");
            b.u32(1);
            b.u32(1);
            b.end(pasp);
            b.end(avc1);
        } else {
            uint32_t maxSize = 0;
            for (const auto& s : t.samples) maxSize = std::max(maxSize, s.size);
            const size_t mp4a = b.begin("mp4a");
            b.zeros(6);
            b.u16(1);
            b.zeros(8);     // reserved (version 0)
            b.u16(t.channels);
            b.u16(16);      // samplesize
            b.u16(0);       // pre_defined
            b.u16(0);       // reserved
            b.u32(t.sampleRate << 16);
            WriteEsds(b, t, maxSize);
            b.end(mp4a);
        }
        b.end(stsd);
    }

    // stts: run-length sample durations
    {
        const size_t stts = b.beginFull("stts", 0, 0);
        const size_t countPos = b.d.size();
        b.u32(0);
        uint32_t entries = 0;
        for (size_t i = 0; i < t.samples.size();) {
            size_t j = i;
            while (j < t.samples.size() && t.samples[j].duration == t.samples[i].duration) ++j;
            b.u32(static_cast<uint32_t>(j - i));
            b.u32(t.samples[i].duration);
            ++entries;
            i = j;
        }
        b.d[countPos] = static_cast<uint8_t>(entries >> 24);
        b.d[countPos + 1] = static_cast<uint8_t>(entries >> 16);
        b.d[countPos + 2] = static_cast<uint8_t>(entries >> 8);
        b.d[countPos + 3] = static_cast<uint8_t>(entries);
        b.end(stts);
    }

    // stss: only when some samples are not sync samples (video)
    if (t.kind == Track::Kind::Video) {
        std::vector<uint32_t> sync;
        for (size_t i = 0; i < t.samples.size(); ++i)
            if (t.samples[i].sync) sync.push_back(static_cast<uint32_t>(i + 1));
        if (sync.size() != t.samples.size()) {
            const size_t stss = b.beginFull("stss", 0, 0);
            b.u32(static_cast<uint32_t>(sync.size()));
            for (uint32_t s : sync) b.u32(s);
            b.end(stss);
        }
    }

    // stsc: run-length samples-per-chunk
    {
        const size_t stsc = b.beginFull("stsc", 0, 0);
        const size_t countPos = b.d.size();
        b.u32(0);
        uint32_t entries = 0;
        size_t prevCount = SIZE_MAX;
        for (size_t c = 0; c < lay.chunkIndices.size(); ++c) {
            const size_t n = chunks[lay.chunkIndices[c]].count;
            if (n != prevCount) {
                b.u32(static_cast<uint32_t>(c + 1));
                b.u32(static_cast<uint32_t>(n));
                b.u32(1);
                ++entries;
                prevCount = n;
            }
        }
        b.d[countPos] = static_cast<uint8_t>(entries >> 24);
        b.d[countPos + 1] = static_cast<uint8_t>(entries >> 16);
        b.d[countPos + 2] = static_cast<uint8_t>(entries >> 8);
        b.d[countPos + 3] = static_cast<uint8_t>(entries);
        b.end(stsc);
    }

    // stsz
    {
        const size_t stsz = b.beginFull("stsz", 0, 0);
        b.u32(0);
        b.u32(static_cast<uint32_t>(t.samples.size()));
        for (const auto& s : t.samples) b.u32(s.size);
        b.end(stsz);
    }

    // stco / co64
    {
        const size_t box = b.beginFull(co64 ? "co64" : "stco", 0, 0);
        b.u32(static_cast<uint32_t>(lay.chunkIndices.size()));
        for (size_t ci : lay.chunkIndices) {
            if (co64) b.u64(chunks[ci].offset);
            else b.u32(static_cast<uint32_t>(chunks[ci].offset));
        }
        b.end(box);
    }
    b.end(stbl);
}

void WriteTrak(Buf& b, const Track& t, uint32_t trackId, const TrackLayout& lay, const std::vector<Chunk>& chunks,
               bool co64, uint64_t ctime) {
    const bool video = t.kind == Track::Kind::Video;
    const size_t trak = b.begin("trak");

    const size_t tkhd = b.beginFull("tkhd", 0, t.enabled ? 0x3 : 0x2);  // (enabled |) in_movie
    b.u32(static_cast<uint32_t>(ctime));
    b.u32(static_cast<uint32_t>(ctime));
    b.u32(trackId);
    b.u32(0);
    b.u32(static_cast<uint32_t>(lay.presentationMs));
    b.zeros(8);
    b.u16(0);                      // layer
    b.u16(video ? 0 : 1);          // alternate_group
    b.u16(video ? 0 : 0x0100);     // volume
    b.u16(0);
    Matrix(b);
    b.u32(video ? t.width << 16 : 0);
    b.u32(video ? t.height << 16 : 0);
    b.end(tkhd);

    // Edit list: optional empty edit, then the media from editMediaTime.
    {
        const size_t edts = b.begin("edts");
        const size_t elst = b.beginFull("elst", 0, 0);
        const bool empty = t.leadingEmptyMs > 0;
        b.u32(empty ? 2 : 1);
        if (empty) {
            b.u32(static_cast<uint32_t>(t.leadingEmptyMs));
            b.u32(0xFFFFFFFF);  // media_time = -1: empty edit
            b.u16(1);
            b.u16(0);
        }
        b.u32(static_cast<uint32_t>(lay.presentationMs - static_cast<uint64_t>(std::max<int64_t>(t.leadingEmptyMs, 0))));
        b.u32(static_cast<uint32_t>(t.editMediaTime));
        b.u16(1);
        b.u16(0);
        b.end(elst);
        b.end(edts);
    }

    const size_t mdia = b.begin("mdia");
    const size_t mdhd = b.beginFull("mdhd", 0, 0);
    b.u32(static_cast<uint32_t>(ctime));
    b.u32(static_cast<uint32_t>(ctime));
    b.u32(t.timescale);
    b.u32(static_cast<uint32_t>(lay.mediaDuration));
    b.u16(0x55C4);  // language "und"
    b.u16(0);
    b.end(mdhd);

    const size_t hdlr = b.beginFull("hdlr", 0, 0);
    b.u32(0);
    b.fourcc(video ? "vide" : "soun");
    b.zeros(12);
    const std::string name = !t.name.empty() ? t.name : video ? "VideoHandler" : "SoundHandler";
    b.bytes(name.c_str(), name.size() + 1);
    b.end(hdlr);

    const size_t minf = b.begin("minf");
    if (video) {
        const size_t vmhd = b.beginFull("vmhd", 0, 1);
        b.zeros(8);
        b.end(vmhd);
    } else {
        const size_t smhd = b.beginFull("smhd", 0, 0);
        b.zeros(4);
        b.end(smhd);
    }
    const size_t dinf = b.begin("dinf");
    const size_t dref = b.beginFull("dref", 0, 0);
    b.u32(1);
    const size_t url = b.beginFull("url ", 0, 1);  // self-contained
    b.end(url);
    b.end(dref);
    b.end(dinf);
    WriteStbl(b, t, lay, chunks, co64);
    b.end(minf);
    b.end(mdia);
    b.end(trak);
}

std::vector<uint8_t> BuildMoov(const std::vector<Track>& tracks, const std::vector<TrackLayout>& layouts,
                               const std::vector<Chunk>& chunks, bool co64, uint64_t movieMs, uint64_t ctime) {
    Buf b;
    const size_t moov = b.begin("moov");
    const size_t mvhd = b.beginFull("mvhd", 0, 0);
    b.u32(static_cast<uint32_t>(ctime));
    b.u32(static_cast<uint32_t>(ctime));
    b.u32(kMovieTimescale);
    b.u32(static_cast<uint32_t>(movieMs));
    b.u32(0x00010000);  // rate 1.0
    b.u16(0x0100);      // volume 1.0
    b.zeros(10);
    Matrix(b);
    b.zeros(24);
    b.u32(static_cast<uint32_t>(tracks.size() + 1));  // next_track_ID
    b.end(mvhd);
    for (size_t i = 0; i < tracks.size(); ++i)
        WriteTrak(b, tracks[i], static_cast<uint32_t>(i + 1), layouts[i], chunks, co64, ctime);
    b.end(moov);
    return std::move(b.d);
}

std::vector<uint8_t> BuildFtyp() {
    Buf b;
    const size_t ftyp = b.begin("ftyp");
    b.fourcc("isom");
    b.u32(0x200);
    b.fourcc("isom");
    b.fourcc("iso2");
    b.fourcc("avc1");
    b.fourcc("mp41");
    b.end(ftyp);
    return std::move(b.d);
}

}  // namespace

uint64_t Mp4TimeNow() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    const uint64_t t100 = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    // FILETIME epoch 1601-01-01; MP4 epoch 1904-01-01 = 9561628800 s later.
    const uint64_t secs = t100 / 10'000'000;
    return secs > 9561628800ull ? secs - 9561628800ull : 0;
}

MuxResult WriteMp4(const std::vector<Track>& tracks, ByteSink& sink, const PayloadFn& payload, uint64_t ctime) {
    MuxResult r;
    if (tracks.empty()) { r.error = "no tracks"; return r; }
    for (const auto& t : tracks) {
        if (t.samples.empty()) { r.error = "empty track"; return r; }
        if (t.timescale == 0) { r.error = "invalid timescale"; return r; }
        if (t.kind == Track::Kind::Video && (t.avcConfig.empty() || t.width == 0 || t.height == 0)) {
            r.error = "video track missing codec configuration";
            return r;
        }
        if (t.kind == Track::Kind::Audio && t.audioSpecificConfig.empty()) {
            r.error = "audio track missing AudioSpecificConfig";
            return r;
        }
        if (t.editMediaTime < 0 || t.leadingEmptyMs < 0) { r.error = "invalid edit"; return r; }
    }
    if (ctime > UINT32_MAX) ctime = 0;

    // Chunking: ~0.5 s per chunk, interleaved by start time.
    std::vector<Chunk> chunks;
    std::vector<TrackLayout> layouts(tracks.size());
    for (size_t ti = 0; ti < tracks.size(); ++ti) {
        const Track& t = tracks[ti];
        const uint64_t chunkUnits = t.timescale / 2;
        uint64_t time = 0;
        size_t i = 0;
        while (i < t.samples.size()) {
            Chunk c;
            c.track = ti;
            c.firstSample = i;
            c.startSeconds = static_cast<double>(time) / t.timescale;
            uint64_t span = 0;
            while (i < t.samples.size() && (c.count == 0 || span < chunkUnits)) {
                span += t.samples[i].duration;
                c.bytes += t.samples[i].size;
                ++c.count;
                ++i;
            }
            time += span;
            chunks.push_back(c);
        }
        layouts[ti].mediaDuration = time;
    }
    // Presentation durations.
    uint64_t movieMs = 0;
    for (size_t ti = 0; ti < tracks.size(); ++ti) {
        const Track& t = tracks[ti];
        const uint64_t md = layouts[ti].mediaDuration;
        if (static_cast<uint64_t>(t.editMediaTime) >= md) { r.error = "edit starts after the media ends"; return r; }
        const uint64_t shownUnits = md - static_cast<uint64_t>(t.editMediaTime);
        const uint64_t shownMs = (shownUnits * kMovieTimescale + t.timescale / 2) / t.timescale;
        layouts[ti].presentationMs = shownMs + static_cast<uint64_t>(t.leadingEmptyMs);
        movieMs = std::max(movieMs, layouts[ti].presentationMs);
    }
    std::stable_sort(chunks.begin(), chunks.end(), [](const Chunk& a, const Chunk& b) {
        return a.startSeconds < b.startSeconds;
    });
    uint64_t payloadBytes = 0;
    for (size_t ci = 0; ci < chunks.size(); ++ci) {
        chunks[ci].offset = payloadBytes;
        payloadBytes += chunks[ci].bytes;
        layouts[chunks[ci].track].chunkIndices.push_back(ci);
    }

    const std::vector<uint8_t> ftyp = BuildFtyp();
    const bool largeMdat = payloadBytes + 8 > UINT32_MAX;
    const uint64_t mdatHeader = largeMdat ? 16 : 8;
    // Decide stco vs co64 from a conservative file size bound, then size the moov.
    bool co64 = false;
    std::vector<uint8_t> moov = BuildMoov(tracks, layouts, chunks, co64, movieMs, ctime);
    if (ftyp.size() + moov.size() + mdatHeader + payloadBytes > UINT32_MAX) {
        co64 = true;
        moov = BuildMoov(tracks, layouts, chunks, co64, movieMs, ctime);
    }
    const uint64_t base = ftyp.size() + moov.size() + mdatHeader;
    for (auto& c : chunks) c.offset += base;
    moov = BuildMoov(tracks, layouts, chunks, co64, movieMs, ctime);  // same size, real offsets
    if (ftyp.size() + moov.size() + mdatHeader != base) { r.error = "internal layout mismatch"; return r; }

    if (!sink.Write(ftyp.data(), ftyp.size()) || !sink.Write(moov.data(), moov.size())) {
        r.error = "write failed";
        return r;
    }
    Buf mdat;
    if (largeMdat) {
        mdat.u32(1);
        mdat.fourcc("mdat");
        mdat.u64(payloadBytes + 16);
    } else {
        mdat.u32(static_cast<uint32_t>(payloadBytes + 8));
        mdat.fourcc("mdat");
    }
    if (!sink.Write(mdat.d.data(), mdat.d.size())) { r.error = "write failed"; return r; }

    std::vector<uint8_t> buffer;
    for (const Chunk& c : chunks) {
        const Track& t = tracks[c.track];
        for (size_t s = c.firstSample; s < c.firstSample + c.count; ++s) {
            buffer.clear();
            if (!payload(c.track, s, buffer)) { r.error = "payload unavailable"; return r; }
            if (buffer.size() != t.samples[s].size) { r.error = "payload size mismatch"; return r; }
            if (!sink.Write(buffer.data(), buffer.size())) { r.error = "write failed"; return r; }
        }
    }
    r.ok = true;
    r.fileSize = base + payloadBytes;
    r.movieDurationMs = movieMs;
    return r;
}

}  // namespace lc::mp4
