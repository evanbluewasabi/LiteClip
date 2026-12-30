#include "media/Mp4Inspect.h"

#include "core/Util.h"

#include <cstring>

namespace lc::mp4 {
namespace {

struct Cursor {
    const uint8_t* p;
    size_t n;
    size_t pos = 0;
    bool ok = true;

    bool need(size_t k) {
        if (!ok || pos + k > n) { ok = false; return false; }
        return true;
    }
    uint32_t u8() { if (!need(1)) return 0; return p[pos++]; }
    uint32_t u16() { if (!need(2)) return 0; uint32_t v = (p[pos] << 8) | p[pos + 1]; pos += 2; return v; }
    uint32_t u32() {
        if (!need(4)) return 0;
        uint32_t v = (static_cast<uint32_t>(p[pos]) << 24) | (p[pos + 1] << 16) | (p[pos + 2] << 8) | p[pos + 3];
        pos += 4;
        return v;
    }
    uint64_t u64() { uint64_t hi = u32(); return (hi << 32) | u32(); }
    void skip(size_t k) { if (need(k)) pos += k; }
};

struct Box {
    char type[5] = {};
    size_t start = 0;    // offset of the payload within the parent buffer
    size_t size = 0;     // payload size
};

// Iterates child boxes of a payload range.
bool Children(const uint8_t* p, size_t n, std::vector<Box>* out) {
    size_t pos = 0;
    while (pos + 8 <= n) {
        uint64_t size = (static_cast<uint64_t>(p[pos]) << 24) | (p[pos + 1] << 16) | (p[pos + 2] << 8) | p[pos + 3];
        Box b;
        memcpy(b.type, p + pos + 4, 4);
        size_t header = 8;
        if (size == 1) {
            if (pos + 16 > n) return false;
            size = 0;
            for (int i = 0; i < 8; ++i) size = (size << 8) | p[pos + 8 + i];
            header = 16;
        } else if (size == 0) {
            size = n - pos;
        }
        if (size < header || size > n - pos) return false;  // not pos + size: a 64-bit size can wrap around
        b.start = pos + header;
        b.size = static_cast<size_t>(size - header);
        out->push_back(b);
        pos += static_cast<size_t>(size);
    }
    return pos == n;
}

const Box* Find(const std::vector<Box>& boxes, const char* type) {
    for (const auto& b : boxes)
        if (memcmp(b.type, type, 4) == 0) return &b;
    return nullptr;
}

bool ParseTrak(const uint8_t* base, const Box& trak, uint32_t movieTimescale, uint64_t mdatBegin, uint64_t mdatEnd,
               InspectTrack* t, std::string* err) {
    (void)movieTimescale;
    std::vector<Box> kids;
    if (!Children(base + trak.start, trak.size, &kids)) { *err = "malformed trak"; return false; }
    const uint8_t* tb = base + trak.start;

    if (const Box* tkhd = Find(kids, "tkhd")) {
        Cursor c{tb + tkhd->start, tkhd->size};
        const uint32_t vf = c.u32();
        t->enabled = (vf & 1) != 0;
        if ((vf >> 24) == 1) { c.u64(); c.u64(); } else { c.u32(); c.u32(); }
        t->trackId = c.u32();
    }

    if (const Box* edts = Find(kids, "edts")) {
        std::vector<Box> ek;
        if (Children(tb + edts->start, edts->size, &ek)) {
            if (const Box* elst = Find(ek, "elst")) {
                Cursor c{tb + edts->start + elst->start, elst->size};
                const uint32_t vf = c.u32();
                const bool v1 = (vf >> 24) == 1;
                t->editCount = c.u32();
                bool media = false;
                for (uint32_t i = 0; i < t->editCount && c.ok && i < 16; ++i) {
                    const uint64_t dur = v1 ? c.u64() : c.u32();
                    const int64_t mt = v1 ? static_cast<int64_t>(c.u64()) : static_cast<int32_t>(c.u32());
                    c.u32();  // rate
                    if (mt == -1 && !media) t->editLeadingEmpty += dur;
                    else if (!media) { t->editMediaTime = mt; media = true; }
                }
            }
        }
    }

    const Box* mdia = Find(kids, "mdia");
    if (!mdia) { *err = "trak without mdia"; return false; }
    std::vector<Box> mk;
    const uint8_t* mb = tb + mdia->start;
    if (!Children(mb, mdia->size, &mk)) { *err = "malformed mdia"; return false; }
    const Box* mdhd = Find(mk, "mdhd");
    const Box* hdlr = Find(mk, "hdlr");
    const Box* minf = Find(mk, "minf");
    if (!mdhd || !hdlr || !minf) { *err = "mdia missing mdhd/hdlr/minf"; return false; }
    {
        Cursor c{mb + mdhd->start, mdhd->size};
        const bool v1 = (c.u32() >> 24) == 1;
        if (v1) { c.u64(); c.u64(); t->timescale = c.u32(); t->mediaDuration = c.u64(); }
        else { c.u32(); c.u32(); t->timescale = c.u32(); t->mediaDuration = c.u32(); }
        if (!c.ok || t->timescale == 0) { *err = "bad mdhd"; return false; }
    }
    {
        Cursor c{mb + hdlr->start, hdlr->size};
        c.u32(); c.u32();
        if (c.need(4)) t->handler.assign(reinterpret_cast<const char*>(c.p + c.pos), 4);
        c.skip(4 + 12);
        if (c.ok && c.pos < c.n) {
            const char* s = reinterpret_cast<const char*>(c.p + c.pos);
            size_t len = 0;
            while (c.pos + len < c.n && s[len] != 0) ++len;
            t->name.assign(s, len);
        }
    }
    std::vector<Box> ik;
    const uint8_t* ib = mb + minf->start;
    if (!Children(ib, minf->size, &ik)) { *err = "malformed minf"; return false; }
    const Box* stbl = Find(ik, "stbl");
    if (!stbl) { *err = "minf without stbl"; return false; }
    std::vector<Box> sk;
    const uint8_t* sb = ib + stbl->start;
    if (!Children(sb, stbl->size, &sk)) { *err = "malformed stbl"; return false; }

    const Box* stsd = Find(sk, "stsd");
    const Box* stts = Find(sk, "stts");
    const Box* stsc = Find(sk, "stsc");
    const Box* stsz = Find(sk, "stsz");
    const Box* stco = Find(sk, "stco");
    const Box* co64 = Find(sk, "co64");
    if (!stsd || !stts || !stsc || !stsz || (!stco && !co64)) { *err = "incomplete sample table"; return false; }

    {
        Cursor c{sb + stsd->start, stsd->size};
        c.u32();
        if (c.u32() < 1 || !c.need(8)) { *err = "empty stsd"; return false; }
        c.u32();
        t->codec.assign(reinterpret_cast<const char*>(c.p + c.pos), 4);
        c.skip(4);
        if (t->handler == "vide") {
            c.skip(6 + 2 + 2 + 2 + 12);
            t->width = c.u16();
            t->height = c.u16();
        } else if (t->handler == "soun") {
            c.skip(6 + 2 + 8);
            t->channels = c.u16();
            c.u16(); c.u16(); c.u16();
            t->sampleRate = c.u32() >> 16;
        }
    }
    {
        Cursor c{sb + stsz->start, stsz->size};
        c.u32();
        const uint32_t fixed = c.u32();
        t->sampleCount = c.u32();
        if (t->sampleCount > 50'000'000) { *err = "absurd sample count"; return false; }
        t->sampleSizes.resize(t->sampleCount, fixed);
        if (fixed == 0)
            for (uint32_t i = 0; i < t->sampleCount; ++i) t->sampleSizes[i] = c.u32();
        if (!c.ok) { *err = "truncated stsz"; return false; }
    }
    {
        Cursor c{sb + stts->start, stts->size};
        c.u32();
        const uint32_t entries = c.u32();
        uint64_t samples = 0;
        t->sampleDeltas.reserve(t->sampleCount);
        for (uint32_t i = 0; i < entries && c.ok; ++i) {
            const uint32_t count = c.u32();
            const uint32_t delta = c.u32();
            samples += count;
            if (samples > t->sampleCount) break;
            t->sampleDeltas.insert(t->sampleDeltas.end(), count, delta);
            t->sttsTotal += static_cast<uint64_t>(count) * delta;
        }
        if (!c.ok || samples != t->sampleCount) { *err = "stts sample count does not match stsz"; return false; }
        if (t->sttsTotal != t->mediaDuration) { *err = "stts duration does not match mdhd"; return false; }
    }
    t->syncSampleCount = t->sampleCount;
    t->firstSampleIsSync = t->sampleCount > 0;
    if (const Box* stss = Find(sk, "stss")) {
        Cursor c{sb + stss->start, stss->size};
        c.u32();
        t->syncSampleCount = c.u32();
        const uint32_t first = t->syncSampleCount ? c.u32() : 0;
        t->firstSampleIsSync = first == 1;
        if (!c.ok) { *err = "truncated stss"; return false; }
    }
    std::vector<uint64_t> offsets;
    {
        const Box* co = co64 ? co64 : stco;
        Cursor c{sb + co->start, co->size};
        c.u32();
        const uint32_t n = c.u32();
        if (n > 50'000'000) { *err = "absurd chunk count"; return false; }
        offsets.resize(n);
        for (uint32_t i = 0; i < n; ++i) offsets[i] = co64 ? c.u64() : c.u32();
        if (!c.ok) { *err = "truncated chunk offsets"; return false; }
        t->chunkCount = n;
    }
    {
        // Expand stsc to per-chunk sample counts and check every chunk lies inside mdat.
        Cursor c{sb + stsc->start, stsc->size};
        c.u32();
        const uint32_t entries = c.u32();
        std::vector<std::pair<uint32_t, uint32_t>> runs;  // first_chunk (1-based), samples per chunk
        for (uint32_t i = 0; i < entries && c.ok; ++i) {
            const uint32_t first = c.u32();
            const uint32_t per = c.u32();
            c.u32();
            runs.emplace_back(first, per);
        }
        if (!c.ok || runs.empty() || runs[0].first != 1) { *err = "bad stsc"; return false; }
        uint64_t sample = 0;
        t->sampleOffsets.resize(t->sampleCount);
        size_t run = 0;
        for (uint32_t ch = 0; ch < t->chunkCount; ++ch) {
            while (run + 1 < runs.size() && runs[run + 1].first <= ch + 1) ++run;
            const uint32_t per = runs[run].first <= ch + 1 ? runs[run].second : 0;
            uint64_t bytes = 0;
            for (uint32_t k = 0; k < per; ++k) {
                if (sample >= t->sampleCount) { *err = "stsc references more samples than stsz"; return false; }
                t->sampleOffsets[static_cast<size_t>(sample)] = offsets[ch] + bytes;
                bytes += t->sampleSizes[static_cast<size_t>(sample++)];
            }
            if (offsets[ch] < mdatBegin || offsets[ch] > mdatEnd || bytes > mdatEnd - offsets[ch]) { *err = "chunk outside mdat"; return false; }
        }
        if (sample != t->sampleCount) { *err = "stsc does not cover every sample"; return false; }
    }
    return true;
}

}  // namespace

InspectResult InspectMp4(uint64_t fileSize, const ReadAtFn& readAt) {
    InspectResult r;
    r.fileSize = fileSize;
    uint64_t pos = 0;
    bool first = true, haveMoov = false, haveMdat = false;
    uint64_t moovPos = 0, moovSize = 0, mdatBegin = 0, mdatEnd = 0;
    while (pos < fileSize) {
        uint8_t h[16];
        if (fileSize - pos < 8 || !readAt(pos, h, 8)) { r.error = "truncated box header"; return r; }
        uint64_t size = (static_cast<uint64_t>(h[0]) << 24) | (h[1] << 16) | (h[2] << 8) | h[3];
        char type[5] = {};
        memcpy(type, h + 4, 4);
        uint64_t header = 8;
        if (size == 1) {
            if (fileSize - pos < 16 || !readAt(pos + 8, h + 8, 8)) { r.error = "truncated large box"; return r; }
            size = 0;
            for (int i = 0; i < 8; ++i) size = (size << 8) | h[8 + i];
            header = 16;
        } else if (size == 0) {
            size = fileSize - pos;
        }
        if (size < header || size > fileSize - pos) { r.error = std::string("box size out of range: ") + type; return r; }
        if (first && memcmp(type, "ftyp", 4) != 0) { r.error = "file does not start with ftyp"; return r; }
        first = false;
        if (memcmp(type, "moov", 4) == 0) {
            if (haveMoov) { r.error = "multiple moov boxes"; return r; }
            haveMoov = true;
            moovPos = pos + header;
            moovSize = size - header;
            r.moovBeforeMdat = !haveMdat;
        } else if (memcmp(type, "mdat", 4) == 0) {
            haveMdat = true;
            mdatBegin = pos + header;
            mdatEnd = pos + size;
        }
        pos += size;
    }
    if (!haveMoov || !haveMdat) { r.error = "missing moov or mdat"; return r; }
    if (moovSize > 64ull * 1024 * 1024) { r.error = "moov too large"; return r; }
    std::vector<uint8_t> moov(static_cast<size_t>(moovSize));
    if (!readAt(moovPos, moov.data(), moov.size())) { r.error = "cannot read moov"; return r; }
    std::vector<Box> kids;
    if (!Children(moov.data(), moov.size(), &kids)) { r.error = "malformed moov"; return r; }
    const Box* mvhd = Find(kids, "mvhd");
    if (!mvhd) { r.error = "missing mvhd"; return r; }
    {
        Cursor c{moov.data() + mvhd->start, mvhd->size};
        const bool v1 = (c.u32() >> 24) == 1;
        if (v1) { c.u64(); c.u64(); r.movieTimescale = c.u32(); r.movieDuration = c.u64(); }
        else { c.u32(); c.u32(); r.movieTimescale = c.u32(); r.movieDuration = c.u32(); }
        if (!c.ok || r.movieTimescale == 0) { r.error = "bad mvhd"; return r; }
    }
    for (const auto& b : kids) {
        if (memcmp(b.type, "trak", 4) != 0) continue;
        InspectTrack t;
        if (!ParseTrak(moov.data(), b, r.movieTimescale, mdatBegin, mdatEnd, &t, &r.error)) return r;
        r.tracks.push_back(std::move(t));
    }
    if (r.tracks.empty()) { r.error = "no tracks"; return r; }
    r.ok = true;
    return r;
}

InspectResult InspectMp4File(const std::wstring& path) {
    UniqueHandle f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!f.valid()) {
        InspectResult r;
        r.error = "cannot open file";
        return r;
    }
    LARGE_INTEGER size{};
    GetFileSizeEx(f.get(), &size);
    HANDLE h = f.get();
    return InspectMp4(static_cast<uint64_t>(size.QuadPart), [h](uint64_t off, void* dst, size_t n) {
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(off);
        ov.OffsetHigh = static_cast<DWORD>(off >> 32);
        DWORD got = 0;
        return ReadFile(h, dst, static_cast<DWORD>(n), &got, &ov) && got == n;
    });
}

InspectResult InspectMp4Bytes(const std::vector<uint8_t>& bytes) {
    return InspectMp4(bytes.size(), [&bytes](uint64_t off, void* dst, size_t n) {
        if (off > bytes.size() || n > bytes.size() - off) return false;
        memcpy(dst, bytes.data() + off, n);
        return true;
    });
}

}  // namespace lc::mp4
