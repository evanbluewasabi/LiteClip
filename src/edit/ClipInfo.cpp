#include "edit/ClipInfo.h"

#include "media/Mp4Inspect.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include <algorithm>

namespace lc::edit {

std::wstring TrackKind(const std::wstring& name) {
    const std::wstring n = ToLower(name);
    if (n.find(L"mic") != std::wstring::npos) return L"mic";
    if (n.find(L"game") != std::wstring::npos) return L"game";
    if (n.find(L"other") != std::wstring::npos || n.find(L"system") != std::wstring::npos ||
        n.find(L"all audio") != std::wstring::npos)
        return L"other";
    return L"audio";
}

Status ReadClipInfo(const std::wstring& path, ClipInfo* out) {
    ClipInfo info;
    info.path = path;
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa))
        return Status::Fail(HRESULT_FROM_WIN32(GetLastError()), L"The clip file cannot be opened.");
    info.fileBytes = (static_cast<uint64_t>(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow;

    // Track names, ids and enabled flags from the MP4 boxes (LiteClip's own layout).
    const mp4::InspectResult boxes = mp4::InspectMp4File(path);
    ComPtr<IMFAttributes> attr;
    MFCreateAttributes(&attr, 1);
    ComPtr<IMFSourceReader> reader;
    HRESULT hr = MFCreateSourceReaderFromURL(path.c_str(), attr.Get(), &reader);
    if (FAILED(hr)) return Status::Fail(hr, L"This file is not a playable video (" + HrToString(hr) + L").");
    PROPVARIANT pv;
    PropVariantInit(&pv);
    if (SUCCEEDED(reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &pv)) && pv.vt == VT_UI8)
        info.duration = static_cast<int64_t>(pv.uhVal.QuadPart);
    PropVariantClear(&pv);

    struct AudioStream {
        DWORD index;
        bool selected;
    };
    std::vector<AudioStream> audio;
    bool haveVideo = false;
    for (DWORD i = 0;; ++i) {
        ComPtr<IMFMediaType> type;
        hr = reader->GetNativeMediaType(i, 0, &type);
        if (hr == MF_E_INVALIDSTREAMNUMBER) break;
        if (FAILED(hr)) continue;
        GUID major{};
        type->GetMajorType(&major);
        BOOL selected = FALSE;
        reader->GetStreamSelection(i, &selected);
        if (major == MFMediaType_Video && !haveVideo) {
            haveVideo = true;
            info.videoStream = i;
            UINT32 w = 0, h = 0;
            MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h);
            MFVideoArea area{};
            if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), nullptr)) &&
                area.Area.cx > 0 && area.Area.cy > 0) {
                w = static_cast<UINT32>(area.Area.cx);
                h = static_cast<UINT32>(area.Area.cy);
            }
            info.width = w;
            info.height = h;
            UINT32 num = 0, den = 0;
            if (SUCCEEDED(MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &num, &den)) && den) info.fps = double(num) / den;
        } else if (major == MFMediaType_Audio) {
            audio.push_back({i, selected != FALSE});
        }
    }
    if (!haveVideo) return Status::Fail(E_INVALIDARG, L"This file has no video track.");
    if (info.fps <= 0) info.fps = 60;

    // Video bitrate from the MP4 sample sizes.
    if (boxes.ok)
        for (const auto& t : boxes.tracks)
            if (t.handler == "vide" && t.mediaDuration && t.timescale) {
                uint64_t bytes = 0;
                for (uint32_t sz : t.sampleSizes) bytes += sz;
                const double secs = double(t.mediaDuration) / t.timescale;
                if (secs > 0) info.videoKbps = static_cast<uint32_t>(bytes * 8 / secs / 1000);
                break;
            }
    if (info.videoKbps == 0 && info.duration > 0)
        info.videoKbps = static_cast<uint32_t>(info.fileBytes * 8 / (info.duration / 1e7) / 1000);

    // LiteClip layout: an enabled mix plus disabled, named AAC source tracks. Edit the sources.
    if (boxes.ok)
        for (const auto& t : boxes.tracks)
            if (t.handler == "soun" && !t.enabled && !t.name.empty() && t.codec == "mp4a" && t.sampleCount > 0)
                info.tracks.push_back({t.trackId, 0, Utf8ToWide(t.name)});
    info.perSourceTracks = !info.tracks.empty();
    if (!info.perSourceTracks && !audio.empty()) {
        // One playable audio track (older clips and other files): the one Media Foundation plays.
        AudioStream a = audio.front();
        for (const auto& s2 : audio)
            if (s2.selected) { a = s2; break; }
        std::wstring name = L"Audio";
        if (boxes.ok) {
            size_t audioBoxes = 0;
            const mp4::InspectTrack* only = nullptr;
            for (const auto& t : boxes.tracks)
                if (t.handler == "soun") { ++audioBoxes; only = &t; }
            if (audioBoxes == 1 && !only->name.empty() && only->name != "SoundHandler" && only->name != "Mix")
                name = Utf8ToWide(only->name);
        }
        info.tracks.push_back({0, a.index, name});
    }
    *out = std::move(info);
    return Status::Ok();
}

}  // namespace lc::edit
