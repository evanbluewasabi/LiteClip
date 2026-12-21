#include "edit/ClipRender.h"

#include "capture/D3DContext.h"
#include "core/FileNaming.h"
#include "core/Log.h"
#include "edit/ClipDecoders.h"
#include "edit/FrameBlitter.h"
#include "encode/AudioEncoder.h"
#include "encode/VideoEncoder.h"
#include "export/FileOutput.h"
#include "media/H264Nal.h"
#include "media/MediaTime.h"
#include "media/Mp4Inspect.h"
#include "media/Mp4Muxer.h"

#include <algorithm>
#include <cmath>

namespace lc::edit {
namespace {

constexpr uint32_t kVideoTimescale = 90000;
constexpr uint32_t kRate = AudioDecoder::kRate;
constexpr uint32_t kChannels = AudioDecoder::kChannels;
constexpr uint32_t kStemKbps = 128;
constexpr double kSmallTargetBytes = 9.5 * 1000 * 1000;  // stays under the common 10 MB upload limit

struct Packet {
    uint64_t offset = 0;
    uint32_t size = 0;
    int64_t pts = 0, duration = 0;
    bool key = false;
};

// Encoded data staged on disk (deleted automatically when closed), read back by the muxer.
class PayloadStore {
public:
    bool Open(const std::wstring& path) {
        file_.reset(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_TEMPORARY | FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
        if (!file_.valid()) { error_ = GetLastError(); return false; }
        buf_.reserve(1 << 20);
        return true;
    }
    bool Append(const uint8_t* data, size_t size, Packet* p) {
        p->offset = end_;
        p->size = static_cast<uint32_t>(size);
        end_ += size;
        while (size > 0) {
            const size_t n = std::min(size, buf_.capacity() - buf_.size());
            buf_.insert(buf_.end(), data, data + n);
            data += n;
            size -= n;
            if (buf_.size() == buf_.capacity() && !Flush()) return false;
        }
        return true;
    }
    bool Flush() {
        size_t done = 0;
        while (done < buf_.size()) {
            OVERLAPPED ov{};
            const uint64_t at = written_ + done;
            ov.Offset = static_cast<DWORD>(at);
            ov.OffsetHigh = static_cast<DWORD>(at >> 32);
            DWORD w = 0;
            if (!WriteFile(file_.get(), buf_.data() + done, static_cast<DWORD>(buf_.size() - done), &w, &ov) || w == 0) {
                error_ = GetLastError();
                return false;
            }
            done += w;
        }
        written_ += buf_.size();
        buf_.clear();
        return true;
    }
    bool Read(const Packet& p, uint8_t* out) {
        DWORD got = 0;
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(p.offset);
        ov.OffsetHigh = static_cast<DWORD>(p.offset >> 32);
        if (!ReadFile(file_.get(), out, p.size, &got, &ov) || got != p.size) { error_ = GetLastError(); return false; }
        return true;
    }
    DWORD Error() const { return error_; }

private:
    UniqueHandle file_;
    std::vector<uint8_t> buf_;
    uint64_t end_ = 0, written_ = 0;
    DWORD error_ = 0;
};

uint32_t Even(double v) { return std::max<uint32_t>(2, static_cast<uint32_t>(std::lround(v)) & ~1u); }

// Waits ~0.5 ms without busy-spinning (high-resolution timer when available).
class ShortWait {
public:
    ShortWait() {
        timer_.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS));
    }
    void Wait() {
        if (!timer_.valid()) { Sleep(1); return; }
        LARGE_INTEGER due{};
        due.QuadPart = -5000;  // 0.5 ms
        if (SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer_.get(), 50);
        else Sleep(1);
    }

private:
    UniqueHandle timer_;
};

void ToPcm16(const float* in, size_t samples, int16_t* out) {
    for (size_t i = 0; i < samples; ++i)
        out[i] = static_cast<int16_t>(std::lround(std::clamp(in[i], -1.0f, 1.0f) * 32767.0f));
}

}  // namespace

RenderPlan PlanRender(const ClipInfo& info, int64_t outputDuration, ExportQuality quality) {
    RenderPlan p;
    p.fps = static_cast<uint32_t>(std::clamp(std::lround(info.fps > 0 ? info.fps : 60.0), 1L, 240L));
    const double fpsScale = std::clamp(p.fps / 60.0, 0.5, 2.0);
    const uint32_t srcW = std::max<uint32_t>(info.width, 2), srcH = std::max<uint32_t>(info.height, 2);
    auto fitHeight = [&](uint32_t maxH) {
        if (srcH <= maxH) {
            p.width = Even(srcW);
            p.height = Even(srcH);
        } else {
            p.height = Even(maxH);
            p.width = Even(static_cast<double>(srcW) * maxH / srcH);
        }
    };
    const uint32_t srcKbps = info.videoKbps ? info.videoKbps : 15000;
    switch (quality) {
        case ExportQuality::Original:
            fitHeight(srcH);
            // Re-encoding costs some quality; a little more bitrate than the source keeps it close.
            p.videoKbps = std::clamp<uint32_t>(srcKbps + srcKbps / 4, 4000, 100000);
            break;
        case ExportQuality::P1080:
            fitHeight(1080);
            p.videoKbps = std::min<uint32_t>(static_cast<uint32_t>(12000 * fpsScale), std::max<uint32_t>(srcKbps + srcKbps / 4, 4000));
            break;
        case ExportQuality::P720:
            fitHeight(720);
            p.videoKbps = std::min<uint32_t>(static_cast<uint32_t>(7000 * fpsScale), std::max<uint32_t>(srcKbps + srcKbps / 4, 3000));
            break;
        case ExportQuality::Small: {
            p.mixKbps = 96;
            p.sourceTracks = false;
            const double secs = std::max(outputDuration / 1e7, 0.5);
            const double totalKbps = kSmallTargetBytes * 8 / secs / 1000 * 0.97;  // 3% container overhead
            const double video = std::max(totalKbps - p.mixKbps, 150.0);
            p.videoKbps = static_cast<uint32_t>(video);
            fitHeight(video >= 4000 ? 1080 : video >= 1500 ? 720 : 480);
            break;
        }
    }
    return p;
}

std::wstring SuggestEditedPath(const std::wstring& sourcePath) {
    std::wstring name = FileNameOf(sourcePath);
    const size_t dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos) name.resize(dot);
    return UniqueClipPath(DirectoryOf(sourcePath), name + L"_edited.mp4",
                          [](const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; });
}

RenderResult RenderClip(const RenderRequest& req, const std::atomic<bool>* cancel, const std::function<void(double)>& progress) {
    RenderResult res;
    auto cancelled = [&] { return cancel && cancel->load(); };
    auto report = [&](double f) {
        if (progress) progress(std::clamp(f, 0.0, 1.0));
    };
    const ClipInfo& info = req.info;
    if (req.kept.empty() || KeptLength(req.kept) <= 0) { res.message = L"Nothing is left to export: every part of the clip was removed."; return res; }
    if (req.outputPath.empty()) { res.message = L"No output file was chosen."; return res; }
    {
        wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
        if (GetFullPathNameW(req.outputPath.c_str(), MAX_PATH * 2, a, nullptr) &&
            GetFullPathNameW(info.path.c_str(), MAX_PATH * 2, b, nullptr) && IEquals(a, b)) {
            res.message = L"The edited clip cannot replace the original. Choose another name.";
            return res;
        }
    }
    if (!req.replaceExisting && GetFileAttributesW(req.outputPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        res.message = L"A file named " + FileNameOf(req.outputPath) + L" already exists.";
        return res;
    }
    const int64_t total = KeptLength(req.kept);
    const RenderPlan plan = PlanRender(info, total, req.quality);
    res.width = plan.width;
    res.height = plan.height;
    res.videoKbps = plan.videoKbps;

    const std::wstring directory = DirectoryOf(req.outputPath);
    ULARGE_INTEGER freeBytes{};
    const uint64_t estimate = static_cast<uint64_t>(total / 1e7 * (plan.videoKbps + plan.mixKbps + 3 * kStemKbps) * 1000 / 8);
    if (GetDiskFreeSpaceExW(directory.c_str(), &freeBytes, nullptr, nullptr) && freeBytes.QuadPart < 2 * estimate + 64ull * 1024 * 1024) {
        res.message = L"Not enough disk space in " + directory + L" to export this clip.";
        return res;
    }

    const std::wstring partial = PartialPathFor(req.outputPath);
    PayloadStore store;
    if (!store.Open(req.outputPath + L".data" + kPartialSuffix)) {
        res.message = L"Cannot write to " + directory + L": " + DescribeFileError(store.Error()) + L".";
        return res;
    }

    // ---------------------------------------------------------------- video
    std::shared_ptr<D3DContext> d3d;
    Status st = D3DContext::Create(&d3d);
    if (!st) { res.message = st.message; return res; }
    VideoDecoder decoder;
    st = decoder.Open(info.path, info.videoStream, d3d->Device(), d3d->DeviceManager());
    if (!st) { res.message = st.message; return res; }
    FrameBlitter blit;
    st = blit.Initialize(d3d->Device(), d3d->Context());
    if (!st) { res.message = st.message; return res; }

    std::vector<Packet> video;
    std::vector<uint8_t> sps, pps;
    bool storeFailed = false, paramsChanged = false;
    h264::AccessUnit au;
    VideoEncoder encoder;
    VideoEncoderConfig ec;
    ec.width = plan.width;
    ec.height = plan.height;
    ec.fps = plan.fps;
    ec.bitrateKbps = plan.videoKbps;
    ec.gopFrames = plan.fps * 2;
    ec.allowSoftware = true;
    st = encoder.Initialize(d3d, ec, [&](const uint8_t* data, size_t size, int64_t pts, int64_t dur, bool) {
        if (!h264::AnnexBToAvcc(std::span<const uint8_t>(data, size), &au)) return;
        if (!au.sps.empty() && !au.pps.empty()) {
            if (!sps.empty() && (au.sps != sps || au.pps != pps)) paramsChanged = true;
            sps = au.sps;
            pps = au.pps;
        }
        if (au.avcc.empty()) return;
        Packet p;
        p.pts = pts;
        p.duration = dur;
        p.key = au.keyframe;
        if (!store.Append(au.avcc.data(), au.avcc.size(), &p)) storeFailed = true;
        video.push_back(p);
    });
    if (!st) { res.message = st.message; return res; }
    res.encoder = encoder.Name();

    ShortWait wait;
    HRESULT hr = S_OK;
    int64_t outBase = 0;
    uint64_t framesIn = 0;
    auto submit = [&](const DecodedFrame& f, int64_t outPts, int64_t outDur) -> HRESULT {
        ID3D11Texture2D* tex = nullptr;
        const int64_t deadline = QpcNow100ns() + 20 * 10'000'000LL;
        for (;;) {
            HRESULT h = encoder.Poll();
            if (FAILED(h)) return h;
            if (encoder.PendingInputs() < VideoEncoder::kMaxPendingInputs && (tex = encoder.AcquireInputTexture())) break;
            if (cancelled()) return E_ABORT;
            if (QpcNow100ns() > deadline) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
            wait.Wait();
        }
        HRESULT h = blit.Blit(f.texture.Get(), f.slice, decoder.Picture(), tex, RGB(0, 0, 0));
        if (FAILED(h)) { encoder.ReleaseInputTexture(tex); return h; }
        h = encoder.Submit(tex, outPts, outDur);
        if (h == S_FALSE) return E_UNEXPECTED;  // a frame was dropped: never acceptable offline
        ++framesIn;
        return h;
    };
    for (const TimeRange& seg : req.kept) {
        DecodedFrame f;
        hr = decoder.Seek(seg.start, &f);
        while (SUCCEEDED(hr) && f && f.pts < seg.end) {
            if (cancelled()) { hr = E_ABORT; break; }
            const int64_t a = std::max(f.pts, seg.start);
            const int64_t b = std::min(f.pts + f.duration, seg.end);
            if (b - a >= 10'000) {  // shorter than 1 ms: nothing to show
                hr = submit(f, outBase + (a - seg.start), b - a);
                if (FAILED(hr)) break;
            }
            report(0.85 * static_cast<double>(outBase + (b - seg.start)) / static_cast<double>(total));
            hr = decoder.Next(&f);
        }
        if (FAILED(hr)) break;
        outBase += seg.Length();
    }
    if (SUCCEEDED(hr)) hr = encoder.Drain(30'000);
    encoder.Shutdown();
    if (hr == E_ABORT || cancelled()) {
        res.cancelled = true;
        res.message = L"Export cancelled.";
        return res;
    }
    if (FAILED(hr)) { res.message = L"Encoding the video failed (" + HrToString(hr) + L")."; return res; }
    if (storeFailed) { res.message = L"Writing the clip failed: " + DescribeFileError(store.Error()) + L"."; return res; }
    if (paramsChanged) { res.message = L"The encoder changed its stream settings during the export. Try again."; return res; }
    if (sps.empty()) {
        h264::AccessUnit hdr;
        const auto header = encoder.SequenceHeader();
        if (!header.empty() && h264::AnnexBToAvcc(header, &hdr)) {
            sps = hdr.sps;
            pps = hdr.pps;
        }
    }
    if (video.empty() || sps.empty() || pps.empty()) { res.message = L"The encoder produced no video."; return res; }
    log::Info(L"editor export: " + std::to_wstring(framesIn) + L" frames in, " + std::to_wstring(video.size()) + L" packets out (" +
              res.encoder + L")");

    // ---------------------------------------------------------------- audio
    // Mix (enabled) + one stem per kept (not muted) source track.
    struct OutTrack {
        std::wstring name;
        bool isMix = false;
        size_t source = 0;  // index in info.tracks (stems)
        uint32_t kbps = 0;
        AacEncoder enc;
        std::vector<Packet> packets;
        std::vector<int16_t> pcm;
    };
    std::vector<std::unique_ptr<OutTrack>> outTracks;
    std::vector<std::unique_ptr<AudioDecoder>> decoders;
    std::vector<float> gains;
    bool anyAudible = false;
    for (size_t i = 0; i < info.tracks.size(); ++i) {
        const TrackMix m = i < req.mix.size() ? req.mix[i] : TrackMix{};
        gains.push_back(m.Gain());
        if (m.Gain() > 0.0f) anyAudible = true;
    }
    if (anyAudible) {
        for (size_t i = 0; i < info.tracks.size(); ++i) {
            auto d = std::make_unique<AudioDecoder>();
            st = d->Open(info.path, info.tracks[i]);
            if (!st) { res.message = st.message; return res; }
            decoders.push_back(std::move(d));
        }
        auto mix = std::make_unique<OutTrack>();
        mix->name = L"Mix";
        mix->isMix = true;
        mix->kbps = plan.mixKbps;
        outTracks.push_back(std::move(mix));
        if (plan.sourceTracks && info.perSourceTracks) {
            for (size_t i = 0; i < info.tracks.size(); ++i) {
                if (gains[i] <= 0.0f) continue;  // muted: left out of the new file
                auto t = std::make_unique<OutTrack>();
                t->name = info.tracks[i].name;
                t->source = i;
                t->kbps = kStemKbps;
                outTracks.push_back(std::move(t));
            }
        }
        for (auto& t : outTracks) {
            OutTrack* tp = t.get();
            st = tp->enc.Initialize(kRate, kChannels, tp->kbps * 1000, [&store, &storeFailed, tp](const uint8_t* d, size_t n, int64_t pts, int64_t dur) {
                Packet p;
                p.pts = pts;
                p.duration = dur;
                p.key = true;
                if (!store.Append(d, n, &p)) storeFailed = true;
                tp->packets.push_back(p);
            });
            if (!st) { res.message = st.message; return res; }
        }
        constexpr size_t kChunk = 4800;
        std::vector<std::vector<float>> trackBuf(decoders.size(), std::vector<float>(kChunk * kChannels));
        std::vector<float> mixBuf(kChunk * kChannels);
        int64_t outFrame = 0;
        const int64_t totalFrames = std::max<int64_t>(RescaleTicks(total, kRate), 1);
        for (const TimeRange& seg : req.kept) {
            for (auto& d : decoders) d->Seek(seg.start);
            int64_t left = RescaleTicks(seg.end, kRate) - RescaleTicks(seg.start, kRate);
            while (left > 0) {
                if (cancelled()) {
                    res.cancelled = true;
                    res.message = L"Export cancelled.";
                    return res;
                }
                const size_t n = static_cast<size_t>(std::min<int64_t>(left, kChunk));
                std::fill(mixBuf.begin(), mixBuf.begin() + static_cast<ptrdiff_t>(n * kChannels), 0.0f);
                for (size_t i = 0; i < decoders.size(); ++i) {
                    hr = decoders[i]->Read(n, trackBuf[i].data());
                    if (FAILED(hr)) { res.message = L"Decoding the audio failed (" + HrToString(hr) + L")."; return res; }
                    const float g = gains[i];
                    if (g <= 0.0f) continue;
                    for (size_t k = 0; k < n * kChannels; ++k) {
                        trackBuf[i][k] *= g;
                        mixBuf[k] += trackBuf[i][k];
                    }
                }
                const int64_t pts = outFrame * 10'000'000LL / kRate;
                for (auto& t : outTracks) {
                    const float* src = t->isMix ? mixBuf.data() : trackBuf[t->source].data();
                    t->pcm.resize(n * kChannels);
                    ToPcm16(src, n * kChannels, t->pcm.data());
                    hr = t->enc.Encode(t->pcm.data(), n, pts);
                    if (FAILED(hr)) { res.message = L"Encoding the audio failed (" + HrToString(hr) + L")."; return res; }
                }
                outFrame += static_cast<int64_t>(n);
                left -= static_cast<int64_t>(n);
                report(0.85 + 0.12 * static_cast<double>(outFrame) / static_cast<double>(totalFrames));
            }
        }
        for (auto& t : outTracks) t->enc.Shutdown();
        if (storeFailed) { res.message = L"Writing the clip failed: " + DescribeFileError(store.Error()) + L"."; return res; }
    }
    if (!store.Flush()) { res.message = L"Writing the clip failed: " + DescribeFileError(store.Error()) + L"."; return res; }

    // ---------------------------------------------------------------- mux
    std::vector<mp4::Track> tracks;
    std::vector<const std::vector<Packet>*> sources;
    {
        mp4::Track v;
        v.kind = mp4::Track::Kind::Video;
        v.timescale = kVideoTimescale;
        v.width = plan.width;
        v.height = plan.height;
        v.avcConfig = h264::BuildAvcDecoderConfig(sps, pps);
        if (v.avcConfig.empty()) { res.message = L"The encoder produced no usable parameter sets."; return res; }
        const int64_t base = video.front().pts;
        for (size_t i = 0; i < video.size(); ++i) {
            const int64_t a = RescaleTicks(video[i].pts - base, kVideoTimescale);
            const int64_t b = i + 1 < video.size() ? RescaleTicks(video[i + 1].pts - base, kVideoTimescale)
                                                    : RescaleTicks(video[i].pts + video[i].duration - base, kVideoTimescale);
            v.samples.push_back({video[i].size, static_cast<uint32_t>(std::max<int64_t>(b - a, 1)), video[i].key});
        }
        tracks.push_back(std::move(v));
        sources.push_back(&video);
    }
    for (size_t ti = 0; ti < outTracks.size(); ++ti) {
        const OutTrack& t = *outTracks[ti];
        if (t.packets.empty()) continue;
        mp4::Track a;
        a.kind = mp4::Track::Kind::Audio;
        a.name = WideToUtf8(t.name);
        a.enabled = ti == 0;  // the mix plays; source tracks are for editing
        a.timescale = kRate;
        a.sampleRate = kRate;
        a.channels = kChannels;
        a.avgBitrate = t.kbps * 1000;
        a.audioSpecificConfig = t.enc.AudioSpecificConfig();
        const int64_t base = t.packets.front().pts;
        for (size_t i = 0; i < t.packets.size(); ++i) {
            const int64_t x = RescaleTicks(t.packets[i].pts - base, kRate);
            const int64_t y = i + 1 < t.packets.size() ? RescaleTicks(t.packets[i + 1].pts - base, kRate)
                                                        : RescaleTicks(t.packets[i].pts + t.packets[i].duration - base, kRate);
            a.samples.push_back({t.packets[i].size, static_cast<uint32_t>(std::max<int64_t>(y - x, 1)), true});
        }
        if (base > 0) a.leadingEmptyMs = RescaleTicks(base, 1000);
        tracks.push_back(std::move(a));
        sources.push_back(&t.packets);
        ++res.audioTracks;
    }

    UniqueHandle file(CreateFileW(partial.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file.valid()) {
        res.message = L"Cannot write to " + directory + L": " + DescribeFileError(GetLastError()) + L".";
        return res;
    }
    auto discard = [&] {
        file.reset();
        SetFileAttributesW(partial.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(partial.c_str());
    };
    FileSink sink(file.get());
    bool readFailed = false, muxCancelled = false;
    size_t written = 0, totalSamples = 0;
    for (const auto& t : tracks) totalSamples += t.samples.size();
    const mp4::PayloadFn payload = [&](size_t t, size_t i, std::vector<uint8_t>& out) {
        if (cancelled()) { muxCancelled = true; return false; }
        const Packet& p = (*sources[t])[i];
        out.resize(p.size);
        if (!store.Read(p, out.data())) { readFailed = true; return false; }
        if ((++written & 255) == 0) report(0.97 + 0.03 * static_cast<double>(written) / static_cast<double>(std::max<size_t>(totalSamples, 1)));
        return true;
    };
    const mp4::MuxResult mux = mp4::WriteMp4(tracks, sink, payload, mp4::Mp4TimeNow());
    if (!mux.ok || !sink.Flush() || !FlushFileBuffers(file.get())) {
        const DWORD err = sink.Error() ? sink.Error() : GetLastError();
        discard();
        if (muxCancelled) {
            res.cancelled = true;
            res.message = L"Export cancelled.";
        } else if (readFailed) {
            res.message = L"Reading the staged clip data failed: " + DescribeFileError(store.Error()) + L".";
        } else {
            res.message = L"Writing the clip failed: " + (err ? DescribeFileError(err) : Utf8ToWide(mux.error)) + L".";
        }
        return res;
    }
    file.reset();
    const mp4::InspectResult check = mp4::InspectMp4File(partial);
    if (!check.ok || check.fileSize != mux.fileSize) {
        discard();
        res.message = L"The exported clip failed validation (" + Utf8ToWide(check.error) + L") and was discarded.";
        return res;
    }
    SetFileAttributesW(partial.c_str(), FILE_ATTRIBUTE_NORMAL);
    const DWORD moveFlags = MOVEFILE_WRITE_THROUGH | (req.replaceExisting ? MOVEFILE_REPLACE_EXISTING : 0);
    if (!MoveFileExW(partial.c_str(), req.outputPath.c_str(), moveFlags)) {
        const DWORD err = GetLastError();
        DeleteFileW(partial.c_str());
        res.message = err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS
                          ? L"A file named " + FileNameOf(req.outputPath) + L" appeared meanwhile; export again to pick a new name."
                          : L"Could not finalize the clip: " + DescribeFileError(err) + L".";
        return res;
    }
    report(1.0);
    res.ok = true;
    res.path = req.outputPath;
    res.bytes = mux.fileSize;
    res.seconds = static_cast<double>(mux.movieDurationMs) / 1000.0;
    wchar_t msg[96];
    swprintf_s(msg, L"Exported a %.1f s clip", res.seconds);
    res.message = std::wstring(msg) + L": " + FileNameOf(req.outputPath);
    return res;
}

}  // namespace lc::edit
