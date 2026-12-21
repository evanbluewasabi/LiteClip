#include "audio/SoundEffect.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmeapi.h>
#include <mmsystem.h>

#include <algorithm>
#include <cstring>

namespace lc::audio {

namespace {

void PutU32(std::vector<uint8_t>& v, size_t at, uint32_t x) { std::memcpy(v.data() + at, &x, 4); }

void AppendTag(std::vector<uint8_t>& v, const char* tag) { v.insert(v.end(), tag, tag + 4); }

void AppendU32(std::vector<uint8_t>& v, uint32_t x) {
    const auto* p = reinterpret_cast<const uint8_t*>(&x);
    v.insert(v.end(), p, p + 4);
}

}  // namespace

Status DecodeSoundToWav(const std::wstring& path, double maxSeconds, std::vector<uint8_t>* wav, double* seconds) {
    wav->clear();
    *seconds = 0;
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa))
        return Status::Fail(HRESULT_FROM_WIN32(GetLastError()), L"Cannot find the sound file " + FileNameOf(path) + L".");
    const uint64_t size = (static_cast<uint64_t>(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow;
    if (size > SoundEffect::kMaxFileBytes)
        return Status::Fail(E_INVALIDARG, L"The sound file is too big (over 32 MB). Choose a short sound.");

    ComPtr<IMFAttributes> attrs;
    HRESULT hr = MFCreateAttributes(&attrs, 1);
    if (SUCCEEDED(hr)) hr = attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
    ComPtr<IMFSourceReader> reader;
    if (SUCCEEDED(hr)) hr = MFCreateSourceReaderFromURL(path.c_str(), attrs.Get(), &reader);
    if (FAILED(hr))
        return Status::Fail(hr, L"Cannot open " + FileNameOf(path) + L" as a sound (" + HrToString(hr) + L").");
    const DWORD stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
    reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    hr = reader->SetStreamSelection(stream, TRUE);
    if (FAILED(hr)) return Status::Fail(hr, FileNameOf(path) + L" has no audio.");

    ComPtr<IMFMediaType> want;
    hr = MFCreateMediaType(&want);
    if (SUCCEEDED(hr)) hr = want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    if (SUCCEEDED(hr)) hr = want->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    if (SUCCEEDED(hr)) hr = want->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    if (SUCCEEDED(hr)) hr = reader->SetCurrentMediaType(stream, nullptr, want.Get());
    ComPtr<IMFMediaType> got;
    if (SUCCEEDED(hr)) hr = reader->GetCurrentMediaType(stream, &got);
    WAVEFORMATEX* wf = nullptr;
    UINT32 wfBytes = 0;
    if (SUCCEEDED(hr)) hr = MFCreateWaveFormatExFromMFMediaType(got.Get(), &wf, &wfBytes);
    if (FAILED(hr) || !wf || wf->nAvgBytesPerSec == 0 || wf->nBlockAlign == 0) {
        if (wf) CoTaskMemFree(wf);
        return Status::Fail(FAILED(hr) ? hr : E_FAIL, L"Windows cannot decode " + FileNameOf(path) + L".");
    }
    std::vector<uint8_t> format(reinterpret_cast<const uint8_t*>(wf), reinterpret_cast<const uint8_t*>(wf) + wfBytes);
    const uint32_t bytesPerSec = wf->nAvgBytesPerSec, block = wf->nBlockAlign;
    CoTaskMemFree(wf);

    const uint64_t maxBytes = static_cast<uint64_t>(maxSeconds * bytesPerSec) / block * block;
    std::vector<uint8_t> pcm;
    for (;;) {
        DWORD flags = 0;
        ComPtr<IMFSample> sample;
        hr = reader->ReadSample(stream, 0, nullptr, &flags, nullptr, &sample);
        if (FAILED(hr)) return Status::Fail(hr, L"Decoding " + FileNameOf(path) + L" failed (" + HrToString(hr) + L").");
        if (flags & MF_SOURCE_READERF_ERROR) return Status::Fail(E_FAIL, L"Decoding " + FileNameOf(path) + L" failed.");
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)
            return Status::Fail(MF_E_INVALIDMEDIATYPE, FileNameOf(path) + L" changes format part-way; use another file.");
        if (sample) {
            ComPtr<IMFMediaBuffer> buf;
            if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf))) {
                BYTE* data = nullptr;
                DWORD len = 0;
                if (SUCCEEDED(buf->Lock(&data, nullptr, &len))) {
                    const size_t take = static_cast<size_t>(std::min<uint64_t>(len, maxBytes - pcm.size()));
                    pcm.insert(pcm.end(), data, data + take);
                    buf->Unlock();
                }
            }
        }
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) || pcm.size() >= maxBytes) break;
    }
    pcm.resize(pcm.size() / block * block);
    if (pcm.empty()) return Status::Fail(E_FAIL, FileNameOf(path) + L" contains no sound.");

    // RIFF/WAVE: "fmt " holds the WAVEFORMATEX(TENSIBLE) exactly as Media Foundation described it.
    std::vector<uint8_t>& w = *wav;
    w.reserve(12 + 8 + format.size() + 8 + pcm.size() + 1);
    AppendTag(w, "RIFF");
    AppendU32(w, 0);  // patched below
    AppendTag(w, "WAVE");
    AppendTag(w, "fmt ");
    AppendU32(w, static_cast<uint32_t>(format.size()));
    w.insert(w.end(), format.begin(), format.end());
    if (format.size() & 1) w.push_back(0);
    AppendTag(w, "data");
    AppendU32(w, static_cast<uint32_t>(pcm.size()));
    w.insert(w.end(), pcm.begin(), pcm.end());
    if (pcm.size() & 1) w.push_back(0);
    PutU32(w, 4, static_cast<uint32_t>(w.size() - 8));
    *seconds = static_cast<double>(pcm.size()) / bytesPerSec;
    return Status::Ok();
}

SoundEffect::~SoundEffect() { Unload(); }

Status SoundEffect::Load(const std::wstring& path) {
    if (Loaded() && IEquals(path, path_)) return Status::Ok();
    std::vector<uint8_t> wav;
    double seconds = 0;
    Status st = DecodeSoundToWav(path, kMaxSeconds, &wav, &seconds);
    if (!st) return st;
    Unload();  // PlaySound may still be reading the old buffer
    wav_ = std::move(wav);
    seconds_ = seconds;
    path_ = path;
    return Status::Ok();
}

void SoundEffect::Unload() {
    if (!wav_.empty()) StopAll();
    wav_.clear();
    path_.clear();
    seconds_ = 0;
}

bool SoundEffect::Play() const {
    if (wav_.empty()) return false;
    // SND_ASYNC with SND_MEMORY: wav_ stays alive until Unload, which stops playback first.
    return PlaySoundW(reinterpret_cast<LPCWSTR>(wav_.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT) != FALSE;
}

void SoundEffect::StopAll() { PlaySoundW(nullptr, nullptr, 0); }

}  // namespace lc::audio
