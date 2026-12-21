#include "common/MediaProbe.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>

using Microsoft::WRL::ComPtr;

namespace lctest {

ProbeResult ProbeMedia(const std::wstring& path, const ProbeOptions& opts) {
    ProbeResult r;
    ComPtr<IMFAttributes> attrs;
    MFCreateAttributes(&attrs, 2);
    attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    ComPtr<IMFSourceReader> reader;
    HRESULT hr = MFCreateSourceReaderFromURL(path.c_str(), attrs.Get(), &reader);
    if (FAILED(hr)) {
        wchar_t buf[64];
        swprintf_s(buf, L"MFCreateSourceReaderFromURL 0x%08X", static_cast<unsigned>(hr));
        r.error = buf;
        return r;
    }
    PROPVARIANT var;
    PropVariantInit(&var);
    if (SUCCEEDED(reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &var))) {
        r.durationHns = static_cast<int64_t>(var.uhVal.QuadPart);
        PropVariantClear(&var);
    }

    const DWORD kVideo = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    const DWORD kAudio = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
    reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);

    // Video: decode to RGB32.
    ComPtr<IMFMediaType> native;
    if (SUCCEEDED(reader->GetNativeMediaType(kVideo, 0, &native))) {
        r.hasVideo = true;
        UINT32 num = 0, den = 0;
        if (SUCCEEDED(MFGetAttributeRatio(native.Get(), MF_MT_FRAME_RATE, &num, &den)) && den) r.frameRate = double(num) / den;
        if (opts.decodeVideo) {
            ComPtr<IMFMediaType> want;
            MFCreateMediaType(&want);
            want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            want->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
            hr = reader->SetCurrentMediaType(kVideo, nullptr, want.Get());
            if (FAILED(hr)) { r.error = L"cannot decode video to RGB32"; return r; }
            reader->SetStreamSelection(kVideo, TRUE);
        }
        UINT32 w = 0, h = 0;
        MFGetAttributeSize(native.Get(), MF_MT_FRAME_SIZE, &w, &h);
        r.width = w;
        r.height = h;
    }
    ComPtr<IMFMediaType> nativeAudio;
    if (SUCCEEDED(reader->GetNativeMediaType(kAudio, 0, &nativeAudio))) {
        r.hasAudio = true;
        r.sampleRate = MFGetAttributeUINT32(nativeAudio.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 0);
        r.channels = MFGetAttributeUINT32(nativeAudio.Get(), MF_MT_AUDIO_NUM_CHANNELS, 0);
        if (opts.decodeAudio) {
            ComPtr<IMFMediaType> want;
            MFCreateMediaType(&want);
            want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            want->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
            hr = reader->SetCurrentMediaType(kAudio, nullptr, want.Get());
            if (FAILED(hr)) { r.error = L"cannot decode audio to float"; return r; }
            reader->SetStreamSelection(kAudio, TRUE);
        }
    }

    // Output geometry (may differ from the coded size, e.g. 1088 -> 1080).
    UINT32 outW = r.width, outH = r.height;
    LONG stride = 0;
    // The visible picture: the display aperture when the decoder pads (e.g. 1088 coded lines).
    int apX = 0, apY = 0;
    UINT32 apW = 0, apH = 0;
    auto readGeometry = [&](IMFMediaType* t) {
        MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &outW, &outH);
        stride = static_cast<LONG>(MFGetAttributeUINT32(t, MF_MT_DEFAULT_STRIDE, outW * 4));
        MFVideoArea area{};
        UINT32 got = 0;
        if (SUCCEEDED(t->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), &got)) &&
            got == sizeof(area) && area.Area.cx > 0) {
            apX = area.OffsetX.value;
            apY = area.OffsetY.value;
            apW = static_cast<UINT32>(area.Area.cx);
            apH = static_cast<UINT32>(area.Area.cy);
        } else {
            apX = apY = 0;
            apW = outW;
            apH = outH;
        }
    };
    if (r.hasVideo && opts.decodeVideo) {
        ComPtr<IMFMediaType> cur;
        if (SUCCEEDED(reader->GetCurrentMediaType(kVideo, &cur))) readGeometry(cur.Get());
    }
    uint32_t audioCh = r.channels ? r.channels : 2;
    std::vector<double> envAccum;  // sum of squares per ms bucket
    std::vector<uint32_t> envCount;
    const double framesPerMs = r.sampleRate ? r.sampleRate / 1000.0 : 48.0;

    bool videoDone = !(r.hasVideo && opts.decodeVideo), audioDone = !(r.hasAudio && opts.decodeAudio);
    while (!videoDone || !audioDone) {
        DWORD stream = 0, flags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> sample;
        hr = reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_ANY_STREAM), 0, &stream, &flags, &ts, &sample);
        if (FAILED(hr)) {
            ++r.decodeErrors;
            wchar_t buf[64];
            swprintf_s(buf, L"ReadSample 0x%08X", static_cast<unsigned>(hr));
            r.error = buf;
            return r;
        }
        if (flags & MF_SOURCE_READERF_ERROR) { r.error = L"stream error"; return r; }
        ComPtr<IMFMediaType> cur;
        const bool isVideo = SUCCEEDED(reader->GetCurrentMediaType(stream, &cur)) && [&] {
            GUID major{};
            cur->GetGUID(MF_MT_MAJOR_TYPE, &major);
            return major == MFMediaType_Video;
        }();
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED && isVideo) readGeometry(cur.Get());
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            if (isVideo) videoDone = true;
            else audioDone = true;
            continue;
        }
        if (!sample) continue;
        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(sample->ConvertToContiguousBuffer(&buf))) { ++r.decodeErrors; continue; }
        if (isVideo) {
            r.videoTimestamps.push_back(ts);
            if (r.colors.size() < opts.maxFramesWithColors) {
                BYTE* base = nullptr;
                LONG pitch = 0;
                ComPtr<IMF2DBuffer> b2;
                bool locked2d = false;
                BYTE* raw = nullptr;
                DWORD len = 0;
                if (SUCCEEDED(buf.As(&b2)) && SUCCEEDED(b2->Lock2D(&base, &pitch))) {
                    locked2d = true;
                } else if (SUCCEEDED(buf->Lock(&raw, nullptr, &len))) {
                    pitch = stride;
                    base = pitch < 0 ? raw + static_cast<size_t>(-pitch) * (outH - 1) : raw;
                }
                std::vector<std::array<uint8_t, 3>> pts;
                if (base) {
                    for (const auto& sp : opts.samplePoints) {
                        const int cx = apX + std::clamp(static_cast<int>(sp.fx * apW), 2, static_cast<int>(apW) - 3);
                        const int cy = apY + std::clamp(static_cast<int>(sp.fy * apH), 2, static_cast<int>(apH) - 3);
                        uint32_t sum[3] = {};
                        for (int dy = -2; dy <= 2; ++dy)
                            for (int dx = -2; dx <= 2; ++dx) {
                                const BYTE* px = base + static_cast<ptrdiff_t>(cy + dy) * pitch + (cx + dx) * 4;
                                sum[0] += px[2];
                                sum[1] += px[1];
                                sum[2] += px[0];
                            }
                        pts.push_back({static_cast<uint8_t>(sum[0] / 25), static_cast<uint8_t>(sum[1] / 25),
                                       static_cast<uint8_t>(sum[2] / 25)});
                    }
                }
                if (locked2d) b2->Unlock2D();
                else if (raw) buf->Unlock();
                r.colors.push_back(std::move(pts));
            }
        } else {
            BYTE* data = nullptr;
            DWORD len = 0;
            if (FAILED(buf->Lock(&data, nullptr, &len))) { ++r.decodeErrors; continue; }
            if (r.firstAudioTs < 0) r.firstAudioTs = ts;
            const auto* f = reinterpret_cast<const float*>(data);
            const size_t frames = len / (sizeof(float) * audioCh);
            // Position from the sample timestamp, so gaps in the stream show up as gaps.
            const double startMs = (ts - r.firstAudioTs) / 10000.0;
            for (size_t i = 0; i < frames; ++i) {
                double e = 0;
                for (uint32_t c = 0; c < audioCh; ++c) e += double(f[i * audioCh + c]) * f[i * audioCh + c];
                const size_t bucket = static_cast<size_t>(startMs + i / framesPerMs);
                if (bucket >= envAccum.size()) {
                    envAccum.resize(bucket + 1, 0);
                    envCount.resize(bucket + 1, 0);
                }
                envAccum[bucket] += e / audioCh;
                ++envCount[bucket];
            }
            r.audioFrames += frames;
            buf->Unlock();
        }
    }
    r.envelope.resize(envAccum.size());
    for (size_t i = 0; i < envAccum.size(); ++i)
        r.envelope[i] = envCount[i] ? static_cast<float>(std::sqrt(envAccum[i] / envCount[i])) : 0.0f;
    if (r.hasVideo && opts.decodeVideo) {
        r.codedWidth = outW;
        r.codedHeight = outH;
        r.width = apW;
        r.height = apH;
    }
    r.ok = true;
    return r;
}

std::vector<int64_t> FlashOnsets(const ProbeResult& r, size_t point, int threshold) {
    std::vector<int64_t> out;
    bool bright = true;  // require a dark frame first
    for (size_t i = 0; i < r.colors.size() && i < r.videoTimestamps.size(); ++i) {
        if (point >= r.colors[i].size()) continue;
        const auto& c = r.colors[i][point];
        const int luma = (c[0] * 299 + c[1] * 587 + c[2] * 114) / 1000;
        if (luma > threshold && !bright) out.push_back(r.videoTimestamps[i]);
        bright = luma > threshold;
    }
    return out;
}

std::vector<int64_t> BeepOnsets(const ProbeResult& r, float threshold) {
    std::vector<int64_t> out;
    int quietMs = 0;
    for (size_t i = 0; i < r.envelope.size(); ++i) {
        if (r.envelope[i] > threshold) {
            if (quietMs >= 100) out.push_back(r.firstAudioTs + static_cast<int64_t>(i) * 10000);
            quietMs = 0;
        } else {
            ++quietMs;
        }
    }
    return out;
}

}  // namespace lctest
