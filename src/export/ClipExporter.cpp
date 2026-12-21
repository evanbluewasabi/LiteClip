#include "export/ClipExporter.h"

#include "core/FileNaming.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "export/FileOutput.h"
#include "media/H264Nal.h"
#include "media/MediaTime.h"
#include "media/Mp4Inspect.h"
#include "media/Mp4Muxer.h"

#include <algorithm>
#include <cmath>

namespace lc {
namespace {

constexpr uint32_t kVideoTimescale = 90000;
constexpr size_t kMaxQueued = 2;

}  // namespace

void CleanupPartialFiles(const std::wstring& directory) {
    WIN32_FIND_DATAW fd;
    const std::wstring pattern = directory + L"\\*" + kPartialSuffix;
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && IEndsWith(fd.cFileName, kPartialSuffix)) {
            const std::wstring p = directory + L"\\" + fd.cFileName;
            SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
            DeleteFileW(p.c_str());
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

ExportResult WriteClip(const ExportRequest& req, const std::atomic<bool>* cancel) {
    ExportResult res;
    const int64_t t0 = QpcNow100ns();
    const ClipSnapshot& s = req.snapshot;
    if (s.videoPackets.empty() || s.video.sps.empty() || s.video.pps.empty()) {
        res.message = L"Nothing to save yet: the replay buffer is empty.";
        return res;
    }

    // Output folder: create the default location on demand; validate an existing one.
    if (!EnsureDirectory(req.directory)) {
        res.message = L"Cannot use the output folder " + req.directory + L": " + DescribeFileError(GetLastError()) + L".";
        return res;
    }
    ULARGE_INTEGER freeBytes{};
    if (GetDiskFreeSpaceExW(req.directory.c_str(), &freeBytes, nullptr, nullptr) &&
        freeBytes.QuadPart < s.payloadBytes + 64ull * 1024 * 1024) {
        res.message = L"Not enough disk space in " + req.directory + L" for this clip (" +
                      std::to_wstring(s.payloadBytes / (1024 * 1024) + 1) + L" MB needed).";
        return res;
    }

    // Tracks.
    std::vector<mp4::Track> tracks;
    std::vector<const std::vector<PacketInfo>*> sources;
    {
        mp4::Track v;
        v.kind = mp4::Track::Kind::Video;
        v.timescale = kVideoTimescale;
        v.width = s.video.width;
        v.height = s.video.height;
        v.avcConfig = h264::BuildAvcDecoderConfig(s.video.sps, s.video.pps);
        if (v.avcConfig.empty()) { res.message = L"The encoder produced no usable parameter sets."; return res; }
        const auto& vp = s.videoPackets;
        const int64_t base = vp.front().pts;
        for (size_t i = 0; i < vp.size(); ++i) {
            const int64_t a = RescaleTicks(vp[i].pts - base, kVideoTimescale);
            const int64_t b = i + 1 < vp.size() ? RescaleTicks(vp[i + 1].pts - base, kVideoTimescale)
                                                 : RescaleTicks(vp[i].pts + vp[i].duration - base, kVideoTimescale);
            v.samples.push_back({vp[i].size, static_cast<uint32_t>(std::max<int64_t>(b - a, 1)), vp[i].keyframe});
        }
        // Trim the keyframe pre-roll: show from the requested start.
        v.editMediaTime = std::max<int64_t>(0, RescaleTicks(s.presentationStart - base, kVideoTimescale));
        tracks.push_back(std::move(v));
        sources.push_back(&s.videoPackets);
    }
    // Audio: the mix (enabled, what every player plays), then one disabled track per source for the
    // clip editor. All audio tracks share one alternate group.
    std::vector<std::vector<PacketInfo>> audioByTrack(1 + s.sourceTracks.size());
    for (const auto& p : s.audioPackets)
        if (p.track < audioByTrack.size()) audioByTrack[p.track].push_back(p);
    auto addAudio = [&](const AudioTrackInfo& info, const std::vector<PacketInfo>& ap, bool enabled) {
        if (ap.empty() || info.audioSpecificConfig.empty()) return;
        mp4::Track a;
        a.kind = mp4::Track::Kind::Audio;
        a.name = WideToUtf8(info.name);
        a.enabled = enabled;
        a.timescale = info.sampleRate;
        a.sampleRate = info.sampleRate;
        a.channels = info.channels;
        a.avgBitrate = info.bitrate;
        a.audioSpecificConfig = info.audioSpecificConfig;
        const int64_t base = ap.front().pts;
        for (size_t i = 0; i < ap.size(); ++i) {
            const int64_t x = RescaleTicks(ap[i].pts - base, a.timescale);
            const int64_t y = i + 1 < ap.size() ? RescaleTicks(ap[i + 1].pts - base, a.timescale)
                                                 : RescaleTicks(ap[i].pts + ap[i].duration - base, a.timescale);
            a.samples.push_back({ap[i].size, static_cast<uint32_t>(std::max<int64_t>(y - x, 1)), true});
        }
        if (base <= s.presentationStart) {
            a.editMediaTime = RescaleTicks(s.presentationStart - base, a.timescale);
        } else {
            a.leadingEmptyMs = RescaleTicks(base - s.presentationStart, 1000);
        }
        // Drop the track if the edit would start beyond its media (audio began after the clip ended).
        uint64_t total = 0;
        for (const auto& smp : a.samples) total += smp.duration;
        if (static_cast<uint64_t>(a.editMediaTime) < total) {
            tracks.push_back(std::move(a));
            sources.push_back(&ap);
        }
    };
    if (s.audio.present) {
        AudioTrackInfo mix = s.audio;
        if (mix.name.empty()) mix.name = L"Mix";
        addAudio(mix, audioByTrack[0], true);
        for (size_t i = 0; i < s.sourceTracks.size(); ++i) addAudio(s.sourceTracks[i], audioByTrack[1 + i], false);
    }

    // File names.
    const std::wstring name = BuildClipFileName(req.baseName, req.localTime);
    std::wstring finalPath = UniqueClipPath(req.directory, name, [](const std::wstring& p) {
        return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
    });
    if (finalPath.empty()) { res.message = L"Too many clips with the same name in the output folder."; return res; }
    const std::wstring partial = PartialPathFor(finalPath);

    UniqueHandle file(CreateFileW(partial.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file.valid()) {
        res.message = L"Cannot write to " + req.directory + L": " + DescribeFileError(GetLastError()) + L".";
        return res;
    }
    auto discard = [&] {
        file.reset();
        SetFileAttributesW(partial.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(partial.c_str());
    };

    FileSink sink(file.get());
    bool overwritten = false, cancelled = false;
    const mp4::PayloadFn payload = [&](size_t t, size_t i, std::vector<uint8_t>& out) {
        if (cancel && cancel->load()) { cancelled = true; return false; }
        const PacketInfo& p = (*sources[t])[i];
        out.resize(p.size);
        if (!req.buffer->ReadPacket(p, out.data())) { overwritten = true; return false; }
        return true;
    };
    const mp4::MuxResult mux = mp4::WriteMp4(tracks, sink, payload, mp4::Mp4TimeNow());
    if (!mux.ok || !sink.Flush()) {
        const DWORD err = sink.Error();
        discard();
        if (cancelled) res.message = L"Clip export was cancelled.";
        else if (overwritten)
            res.message = L"The clip could not be saved because capture overwrote it before it was written (the output "
                          L"drive is too slow). Try a faster drive or a shorter duration.";
        else if (err) res.message = L"Writing the clip failed: " + DescribeFileError(err) + L".";
        else res.message = L"Writing the clip failed (" + Utf8ToWide(mux.error) + L").";
        return res;
    }
    if (!FlushFileBuffers(file.get())) {
        const DWORD err = GetLastError();
        discard();
        res.message = L"Writing the clip failed: " + DescribeFileError(err) + L".";
        return res;
    }
    file.reset();

    // Integrity check before the clip becomes visible.
    const mp4::InspectResult check = mp4::InspectMp4File(partial);
    if (!check.ok || check.fileSize != mux.fileSize) {
        SetFileAttributesW(partial.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(partial.c_str());
        res.message = L"The written clip failed validation (" + Utf8ToWide(check.error) + L") and was discarded.";
        return res;
    }

    // Atomic finalization without overwriting: MoveFileEx without REPLACE_EXISTING fails if the
    // name was taken meanwhile; pick the next free name and retry.
    SetFileAttributesW(partial.c_str(), FILE_ATTRIBUTE_NORMAL);
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (MoveFileExW(partial.c_str(), finalPath.c_str(), MOVEFILE_WRITE_THROUGH)) {
            res.ok = true;
            break;
        }
        const DWORD err = GetLastError();
        if (err != ERROR_ALREADY_EXISTS && err != ERROR_FILE_EXISTS) {
            DeleteFileW(partial.c_str());
            res.message = L"Could not finalize the clip: " + DescribeFileError(err) + L".";
            return res;
        }
        finalPath = UniqueClipPath(req.directory, name, [&](const std::wstring& p) {
            return p != partial && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
        });
        if (finalPath.empty()) break;
    }
    if (!res.ok) {
        DeleteFileW(partial.c_str());
        res.message = L"Could not find a free file name for the clip.";
        return res;
    }
    res.path = finalPath;
    res.bytes = mux.fileSize;
    res.seconds = static_cast<double>(mux.movieDurationMs) / 1000.0;
    res.elapsedMs = static_cast<double>(QpcNow100ns() - t0) / 10000.0;
    wchar_t msg[64];
    swprintf_s(msg, L"Saved a %.0f s clip", std::round(res.seconds));
    res.message = std::wstring(msg) + L": " + FileNameOf(finalPath);
    return res;
}

ClipExporter::ClipExporter(DoneFn done) : done_(std::move(done)) {
    thread_ = std::thread([this] { Run(); });
}

ClipExporter::~ClipExporter() { Shutdown(0); }

bool ClipExporter::Enqueue(ExportRequest req) {
    {
        std::lock_guard lock(m_);
        if (stop_ || queue_.size() >= kMaxQueued) return false;
        queue_.push_back(std::move(req));
    }
    cv_.notify_one();
    return true;
}

bool ClipExporter::Busy() const {
    std::lock_guard lock(m_);
    return running_ || !queue_.empty();
}

void ClipExporter::Run() {
    SetThreadName(L"LiteClip export");
    // Background I/O priority: clip writing yields disk bandwidth to the game.
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
    for (;;) {
        ExportRequest req;
        {
            std::unique_lock lock(m_);
            cv_.wait(lock, [&] { return stop_ || !queue_.empty(); });
            if (queue_.empty()) break;  // stop requested and nothing left
            req = std::move(queue_.front());
            queue_.pop_front();
            running_ = true;
        }
        ExportResult r = WriteClip(req, &cancel_);
        req = ExportRequest{};  // release the buffer reference promptly
        if (r.ok) log::Info(L"clip saved: " + r.path + L" (" + std::to_wstring(r.bytes) + L" bytes, " +
                            std::to_wstring(static_cast<int>(r.elapsedMs)) + L" ms)");
        else log::Warn(L"clip export failed: " + r.message);
        {
            // Mark idle before reporting, so a status published from the callback never shows an
            // export that has already finished.
            std::lock_guard lock(m_);
            running_ = false;
        }
        if (done_) done_(r);
        std::lock_guard lock(m_);
        cv_.notify_all();
    }
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
}

bool ClipExporter::Shutdown(DWORD timeoutMs) {
    bool finished = true;
    {
        std::unique_lock lock(m_);
        if (!thread_.joinable()) return true;
        finished = cv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return !running_ && queue_.empty(); });
        stop_ = true;
        if (!finished) {
            queue_.clear();
            cancel_ = true;
        }
    }
    cv_.notify_all();
    thread_.join();
    return finished;
}

}  // namespace lc
