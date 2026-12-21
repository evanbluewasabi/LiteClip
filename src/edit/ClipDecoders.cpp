#include "edit/ClipDecoders.h"

#include "media/MediaTime.h"
#include "media/Mp4Inspect.h"

#include <mfapi.h>
#include <mferror.h>

#include <algorithm>
#include <cmath>

namespace lc::edit {
namespace {

HRESULT SetPosition(IMFSourceReader* reader, int64_t t) {
    PROPVARIANT pv;
    PropVariantInit(&pv);
    pv.vt = VT_I8;
    pv.hVal.QuadPart = std::max<int64_t>(t, 0);
    const HRESULT hr = reader->SetCurrentPosition(GUID_NULL, pv);
    PropVariantClear(&pv);
    return hr;
}

}  // namespace

// ----------------------------------------------------------------------------------------------
// VideoDecoder

Status VideoDecoder::Open(const std::wstring& path, DWORD stream, ID3D11Device* device, IMFDXGIDeviceManager* manager) {
    device_ = device;
    stream_ = stream;
    ComPtr<IMFAttributes> attr;
    HRESULT hr = MFCreateAttributes(&attr, 4);
    if (SUCCEEDED(hr) && manager) {
        attr->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, manager);
        attr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        attr->SetUINT32(MF_SOURCE_READER_DISABLE_DXVA, FALSE);
    }
    if (SUCCEEDED(hr)) hr = MFCreateSourceReaderFromURL(path.c_str(), attr.Get(), &reader_);
    if (FAILED(hr)) return Status::Fail(hr, L"Cannot open the clip for decoding (" + HrToString(hr) + L").");
    reader_->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    reader_->SetStreamSelection(stream_, TRUE);
    ComPtr<IMFMediaType> type;
    hr = MFCreateMediaType(&type);
    if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    if (SUCCEEDED(hr)) hr = reader_->SetCurrentMediaType(stream_, nullptr, type.Get());
    if (FAILED(hr)) return Status::Fail(hr, L"No video decoder is available for this clip (" + HrToString(hr) + L").");
    ReadOutputType();
    return Status::Ok();
}

void VideoDecoder::ReadOutputType() {
    ComPtr<IMFMediaType> cur;
    if (FAILED(reader_->GetCurrentMediaType(stream_, &cur))) return;
    UINT32 w = 0, h = 0;
    MFGetAttributeSize(cur.Get(), MF_MT_FRAME_SIZE, &w, &h);
    codedW_ = w;
    codedH_ = h;
    picture_ = RECT{0, 0, static_cast<LONG>(w), static_cast<LONG>(h)};
    MFVideoArea area{};
    if (SUCCEEDED(cur->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), nullptr)) &&
        area.Area.cx > 0 && area.Area.cy > 0)
        picture_ = RECT{area.OffsetX.value, area.OffsetY.value, area.OffsetX.value + area.Area.cx, area.OffsetY.value + area.Area.cy};
    UINT32 num = 0, den = 0;
    if (SUCCEEDED(MFGetAttributeRatio(cur.Get(), MF_MT_FRAME_RATE, &num, &den)) && num && den)
        frameDuration_ = static_cast<int64_t>(10'000'000.0 * den / num + 0.5);
    uploads_.clear();
}

HRESULT VideoDecoder::ToFrame(IMFSample* sample, DecodedFrame* frame) {
    *frame = DecodedFrame{};
    LONGLONG pts = 0, dur = 0;
    sample->GetSampleTime(&pts);
    if (FAILED(sample->GetSampleDuration(&dur)) || dur <= 0) dur = frameDuration_;
    ComPtr<IMFMediaBuffer> buf;
    HRESULT hr = sample->GetBufferByIndex(0, &buf);
    if (FAILED(hr)) return hr;
    ComPtr<IMFDXGIBuffer> dxgi;
    if (SUCCEEDED(buf.As(&dxgi))) {
        hr = dxgi->GetResource(IID_PPV_ARGS(&frame->texture));
        if (FAILED(hr)) return hr;
        dxgi->GetSubresourceIndex(&frame->slice);
        hardware_ = true;
    } else {
        // Software decoding: upload the NV12 picture into a texture of our own.
        hardware_ = false;
        if (uploads_.empty()) {
            for (int i = 0; i < 4; ++i) {
                D3D11_TEXTURE2D_DESC d{};
                d.Width = codedW_;
                d.Height = codedH_;
                d.MipLevels = 1;
                d.ArraySize = 1;
                d.Format = DXGI_FORMAT_NV12;
                d.SampleDesc.Count = 1;
                d.Usage = D3D11_USAGE_DEFAULT;
                d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                ComPtr<ID3D11Texture2D> t;
                hr = device_->CreateTexture2D(&d, nullptr, &t);
                if (FAILED(hr)) return hr;
                uploads_.push_back(t);
            }
        }
        ComPtr<ID3D11Texture2D> t = uploads_[uploadNext_++ % uploads_.size()];
        ComPtr<ID3D11DeviceContext> ctx;
        device_->GetImmediateContext(&ctx);
        ComPtr<IMF2DBuffer> b2;
        BYTE* scan0 = nullptr;
        LONG pitch = 0;
        if (SUCCEEDED(buf.As(&b2)) && SUCCEEDED(b2->Lock2D(&scan0, &pitch))) {
            ctx->UpdateSubresource(t.Get(), 0, nullptr, scan0, static_cast<UINT>(pitch), 0);
            b2->Unlock2D();
        } else {
            BYTE* data = nullptr;
            DWORD len = 0;
            hr = buf->Lock(&data, nullptr, &len);
            if (FAILED(hr)) return hr;
            if (len >= codedW_ * codedH_ * 3 / 2) ctx->UpdateSubresource(t.Get(), 0, nullptr, data, codedW_, 0);
            buf->Unlock();
        }
        frame->texture = t;
        frame->slice = 0;
    }
    frame->sample = sample;
    frame->pts = pts;
    frame->duration = dur;
    return S_OK;
}

HRESULT VideoDecoder::ReadOne(DecodedFrame* frame, bool* eos) {
    *eos = false;
    *frame = DecodedFrame{};
    for (int guard = 0; guard < 1000; ++guard) {
        DWORD idx = 0, flags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> sample;
        HRESULT hr = reader_->ReadSample(stream_, 0, &idx, &flags, &ts, &sample);
        if (FAILED(hr)) return hr;
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) ReadOutputType();
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) { *eos = true; return S_OK; }
        if (sample) return ToFrame(sample.Get(), frame);
    }
    return E_FAIL;
}

HRESULT VideoDecoder::Seek(int64_t t, DecodedFrame* frame) {
    lookahead_ = DecodedFrame{};
    *frame = DecodedFrame{};
    HRESULT hr = SetPosition(reader_.Get(), t);
    if (FAILED(hr)) return hr;
    DecodedFrame best;
    for (;;) {
        DecodedFrame f;
        bool eos = false;
        hr = ReadOne(&f, &eos);
        if (FAILED(hr)) return hr;
        if (eos) break;
        if (f.pts > t && best) {
            lookahead_ = std::move(f);  // the frame after the target: returned by Next
            break;
        }
        best = std::move(f);
        if (best.pts + best.duration > t) break;
    }
    *frame = std::move(best);
    return S_OK;
}

HRESULT VideoDecoder::Next(DecodedFrame* frame) {
    if (lookahead_) {
        *frame = std::move(lookahead_);
        lookahead_ = DecodedFrame{};
        return S_OK;
    }
    bool eos = false;
    return ReadOne(frame, &eos);
}

// ----------------------------------------------------------------------------------------------
// AudioDecoder

Status AudioDecoder::Open(const std::wstring& path, const ClipAudioTrack& track) {
    return track.trackId ? OpenTrack(path, track.trackId) : OpenReader(path, track.stream);
}

Status AudioDecoder::OpenReader(const std::wstring& path, DWORD stream) {
    stream_ = stream;
    HRESULT hr = MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader_);
    if (FAILED(hr)) return Status::Fail(hr, L"Cannot open the clip's audio (" + HrToString(hr) + L").");
    reader_->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    reader_->SetStreamSelection(stream_, TRUE);
    // Ask for 48 kHz stereo float; if the reader cannot convert, take float at the native format
    // and convert here.
    ComPtr<IMFMediaType> type;
    MFCreateMediaType(&type);
    type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
    type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, kChannels);
    type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kRate);
    type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 32);
    type->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, kChannels * 4);
    type->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kRate * kChannels * 4);
    hr = reader_->SetCurrentMediaType(stream_, nullptr, type.Get());
    if (FAILED(hr)) {
        ComPtr<IMFMediaType> partial;
        MFCreateMediaType(&partial);
        partial->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        partial->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
        hr = reader_->SetCurrentMediaType(stream_, nullptr, partial.Get());
        if (FAILED(hr)) return Status::Fail(hr, L"No audio decoder is available for this clip (" + HrToString(hr) + L").");
    }
    ComPtr<IMFMediaType> cur;
    if (SUCCEEDED(reader_->GetCurrentMediaType(stream_, &cur))) {
        srcRate_ = MFGetAttributeUINT32(cur.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, kRate);
        srcChannels_ = MFGetAttributeUINT32(cur.Get(), MF_MT_AUDIO_NUM_CHANNELS, kChannels);
    }
    if (srcRate_ == 0 || srcChannels_ == 0) return Status::Fail(E_FAIL, L"The clip's audio format is not supported.");
    convert_ = srcRate_ != kRate || srcChannels_ != kChannels;
    return Status::Ok();
}

Status AudioDecoder::OpenTrack(const std::wstring& path, uint32_t trackId) {
    const mp4::InspectResult boxes = mp4::InspectMp4File(path);
    if (!boxes.ok) return Status::Fail(E_FAIL, L"The clip's structure could not be read (" + Utf8ToWide(boxes.error) + L").");
    const mp4::InspectTrack* t = nullptr;
    for (const auto& x : boxes.tracks)
        if (x.trackId == trackId && x.handler == "soun") t = &x;
    if (!t || t->codec != "mp4a" || t->sampleRate == 0 || t->channels == 0)
        return Status::Fail(E_INVALIDARG, L"The clip's audio track is not AAC.");
    srcRate_ = t->sampleRate;
    srcChannels_ = t->channels;
    // Presentation times: decode time minus the edit's media start, plus a leading empty edit.
    offsets_ = t->sampleOffsets;
    sizes_ = t->sampleSizes;
    times_.resize(sizes_.size());
    const int64_t lead = boxes.movieTimescale ? static_cast<int64_t>(t->editLeadingEmpty) * 10'000'000 / boxes.movieTimescale : 0;
    uint64_t dts = 0;
    for (size_t i = 0; i < times_.size(); ++i) {
        times_[i] = lead + (static_cast<int64_t>(dts) - t->editMediaTime) * 10'000'000 / static_cast<int64_t>(t->timescale);
        dts += i < t->sampleDeltas.size() ? t->sampleDeltas[i] : 1024;
    }
    file_.reset(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file_.valid()) return Status::Fail(HRESULT_FROM_WIN32(GetLastError()), L"Cannot open the clip's audio.");

    // The system AAC decoder.
    MFT_REGISTER_TYPE_INFO in{MFMediaType_Audio, MFAudioFormat_AAC};
    IMFActivate** acts = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_AUDIO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER,
                           &in, nullptr, &acts, &count);
    if (SUCCEEDED(hr) && count > 0) hr = acts[0]->ActivateObject(IID_PPV_ARGS(&aac_));
    else if (SUCCEEDED(hr)) hr = MF_E_TOPO_CODEC_NOT_FOUND;
    for (UINT32 i = 0; i < count; ++i) acts[i]->Release();
    CoTaskMemFree(acts);
    if (FAILED(hr)) return Status::Fail(hr, L"No AAC decoder is available (" + HrToString(hr) + L").");

    // Input: raw AAC with the AudioSpecificConfig after the HEAACWAVEINFO fields.
    const std::vector<uint8_t> asc = BuildAacLcAudioSpecificConfig(srcRate_, srcChannels_);
    std::vector<uint8_t> userData(12, 0);  // payload type 0 (raw), profile 0xFE (unspecified)
    userData[2] = 0xFE;
    userData.insert(userData.end(), asc.begin(), asc.end());
    ComPtr<IMFMediaType> it;
    MFCreateMediaType(&it);
    it->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    it->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    it->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, srcRate_);
    it->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, srcChannels_);
    it->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    it->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
    it->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29);
    it->SetBlob(MF_MT_USER_DATA, userData.data(), static_cast<UINT32>(userData.size()));
    hr = aac_->SetInputType(0, it.Get(), 0);
    if (FAILED(hr)) return Status::Fail(hr, L"The AAC decoder rejected the clip's audio format (" + HrToString(hr) + L").");
    // Output: float if offered, else 16-bit PCM.
    ComPtr<IMFMediaType> chosen;
    for (DWORD i = 0;; ++i) {
        ComPtr<IMFMediaType> ot;
        if (FAILED(aac_->GetOutputAvailableType(0, i, &ot))) break;
        GUID sub{};
        ot->GetGUID(MF_MT_SUBTYPE, &sub);
        if (sub == MFAudioFormat_Float) { chosen = ot; outputFloat_ = true; break; }
        if (sub == MFAudioFormat_PCM && !chosen && MFGetAttributeUINT32(ot.Get(), MF_MT_AUDIO_BITS_PER_SAMPLE, 0) == 16) {
            chosen = ot;
            outputFloat_ = false;
        }
    }
    if (!chosen) return Status::Fail(MF_E_INVALIDMEDIATYPE, L"The AAC decoder offers no usable output format.");
    hr = aac_->SetOutputType(0, chosen.Get(), 0);
    if (FAILED(hr)) return Status::Fail(hr, L"The AAC decoder output could not be set (" + HrToString(hr) + L").");
    srcRate_ = MFGetAttributeUINT32(chosen.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, srcRate_);
    srcChannels_ = MFGetAttributeUINT32(chosen.Get(), MF_MT_AUDIO_NUM_CHANNELS, srcChannels_);
    MFT_OUTPUT_STREAM_INFO si{};
    aac_->GetOutputStreamInfo(0, &si);
    aacProvidesSamples_ = (si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    aacOutSize_ = std::max<DWORD>(si.cbSize, 1024 * 8 * 2 * 4);
    aac_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    aac_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    convert_ = srcRate_ != kRate || srcChannels_ != kChannels;
    return Status::Ok();
}

HRESULT AudioDecoder::Seek(int64_t t) {
    pending_.clear();
    havePending_ = false;
    eos_ = false;
    pos_ = RescaleTicks(std::max<int64_t>(t, 0), kRate);
    if (reader_) return SetPosition(reader_.Get(), t);
    // MP4 track: restart decoding two frames before t (AAC frames overlap their neighbours).
    aac_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    const auto it = std::upper_bound(times_.begin(), times_.end(), t);
    const size_t idx = static_cast<size_t>(it - times_.begin());
    nextSample_ = idx >= 3 ? idx - 3 : 0;
    return S_OK;
}

void AudioDecoder::Append(int64_t frame, const float* data, size_t frames) {
    if (!havePending_) {
        pendingStart_ = frame;
        havePending_ = true;
    }
    const int64_t expected = pendingStart_ + static_cast<int64_t>(pending_.size() / kChannels);
    const int64_t tolerance = kRate / 200;  // 5 ms of timestamp jitter is absorbed
    if (frame > expected + tolerance) {
        pending_.insert(pending_.end(), static_cast<size_t>(frame - expected) * kChannels, 0.0f);  // gap: silence
    } else if (frame < expected - tolerance) {
        const int64_t overlap = expected - frame;
        if (overlap >= static_cast<int64_t>(frames)) return;
        data += static_cast<size_t>(overlap) * kChannels;
        frames -= static_cast<size_t>(overlap);
    }
    pending_.insert(pending_.end(), data, data + frames * kChannels);
}

HRESULT AudioDecoder::Decode(bool* eos) { return reader_ ? DecodeReader(eos) : DecodeTrack(eos); }

HRESULT AudioDecoder::DeliverFloat(const float* f, size_t srcFrames, int64_t time) {
    const int64_t at = RescaleTicks(time, kRate);
    if (!convert_) {
        Append(at, f, srcFrames);
        return S_OK;
    }
    // Channels to stereo, then linear resampling to 48 kHz.
    const size_t outFrames = static_cast<size_t>(static_cast<uint64_t>(srcFrames) * kRate / srcRate_);
    convertBuf_.resize(outFrames * kChannels);
    for (size_t i = 0; i < outFrames; ++i) {
        const double x = static_cast<double>(i) * srcRate_ / kRate;
        const size_t i0 = std::min(static_cast<size_t>(x), srcFrames ? srcFrames - 1 : 0);
        const size_t i1 = std::min(i0 + 1, srcFrames ? srcFrames - 1 : 0);
        const float w = static_cast<float>(x - static_cast<double>(i0));
        for (uint32_t c = 0; c < kChannels; ++c) {
            const uint32_t sc = std::min(c, srcChannels_ - 1);
            const float a = f[i0 * srcChannels_ + sc], b = f[i1 * srcChannels_ + sc];
            convertBuf_[i * kChannels + c] = a + (b - a) * w;
        }
    }
    Append(at, convertBuf_.data(), outFrames);
    return S_OK;
}

HRESULT AudioDecoder::DecodeTrack(bool* eos) {
    *eos = false;
    for (int guard = 0; guard < 64; ++guard) {
        // Collect decoded output first.
        MFT_OUTPUT_DATA_BUFFER ob{};
        ComPtr<IMFSample> own;
        if (!aacProvidesSamples_) {
            ComPtr<IMFMediaBuffer> buf;
            HRESULT hr = MFCreateMemoryBuffer(aacOutSize_, &buf);
            if (SUCCEEDED(hr)) hr = MFCreateSample(&own);
            if (SUCCEEDED(hr)) hr = own->AddBuffer(buf.Get());
            if (FAILED(hr)) return hr;
            ob.pSample = own.Get();
        }
        DWORD status = 0;
        HRESULT hr = aac_->ProcessOutput(0, 1, &ob, &status);
        if (ob.pEvents) ob.pEvents->Release();
        ComPtr<IMFSample> out;
        if (aacProvidesSamples_) out.Attach(ob.pSample);
        else out = own;
        if (SUCCEEDED(hr) && out) {
            LONGLONG time = 0;
            out->GetSampleTime(&time);
            ComPtr<IMFMediaBuffer> buf;
            hr = out->ConvertToContiguousBuffer(&buf);
            if (FAILED(hr)) return hr;
            BYTE* data = nullptr;
            DWORD len = 0;
            hr = buf->Lock(&data, nullptr, &len);
            if (FAILED(hr)) return hr;
            if (outputFloat_) {
                hr = DeliverFloat(reinterpret_cast<const float*>(data), len / (sizeof(float) * srcChannels_), time);
            } else {
                const size_t n = len / sizeof(int16_t);
                floatBuf_.resize(n);
                const auto* p = reinterpret_cast<const int16_t*>(data);
                for (size_t i = 0; i < n; ++i) floatBuf_[i] = p[i] / 32768.0f;
                hr = DeliverFloat(floatBuf_.data(), n / srcChannels_, time);
            }
            buf->Unlock();
            return hr;
        }
        if (hr != MF_E_TRANSFORM_NEED_MORE_INPUT) return FAILED(hr) ? hr : E_UNEXPECTED;
        // Feed the next AAC frame.
        if (nextSample_ >= sizes_.size()) { *eos = true; return S_OK; }
        const size_t i = nextSample_++;
        packet_.resize(sizes_[i]);
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(offsets_[i]);
        ov.OffsetHigh = static_cast<DWORD>(offsets_[i] >> 32);
        DWORD got = 0;
        if (!ReadFile(file_.get(), packet_.data(), sizes_[i], &got, &ov) || got != sizes_[i]) return HRESULT_FROM_WIN32(GetLastError());
        ComPtr<IMFMediaBuffer> buf;
        hr = MFCreateMemoryBuffer(sizes_[i], &buf);
        if (FAILED(hr)) return hr;
        BYTE* dst = nullptr;
        buf->Lock(&dst, nullptr, nullptr);
        memcpy(dst, packet_.data(), sizes_[i]);
        buf->Unlock();
        buf->SetCurrentLength(sizes_[i]);
        ComPtr<IMFSample> in;
        hr = MFCreateSample(&in);
        if (SUCCEEDED(hr)) hr = in->AddBuffer(buf.Get());
        if (FAILED(hr)) return hr;
        const int64_t dur = i + 1 < times_.size() ? times_[i + 1] - times_[i] : 1024LL * 10'000'000 / srcRate_;
        in->SetSampleTime(times_[i]);
        in->SetSampleDuration(dur);
        hr = aac_->ProcessInput(0, in.Get(), 0);
        if (FAILED(hr)) return hr;
    }
    return E_FAIL;
}

HRESULT AudioDecoder::DecodeReader(bool* eos) {
    *eos = false;
    for (int guard = 0; guard < 1000; ++guard) {
        DWORD idx = 0, flags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> sample;
        HRESULT hr = reader_->ReadSample(stream_, 0, &idx, &flags, &ts, &sample);
        if (FAILED(hr)) return hr;
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) { *eos = true; return S_OK; }
        if (!sample) continue;
        ComPtr<IMFMediaBuffer> buf;
        hr = sample->ConvertToContiguousBuffer(&buf);
        if (FAILED(hr)) return hr;
        BYTE* data = nullptr;
        DWORD len = 0;
        hr = buf->Lock(&data, nullptr, &len);
        if (FAILED(hr)) return hr;
        hr = DeliverFloat(reinterpret_cast<const float*>(data), len / (sizeof(float) * srcChannels_), ts);
        buf->Unlock();
        return hr;
    }
    return E_FAIL;
}

HRESULT AudioDecoder::Read(size_t frames, float* out) {
    size_t done = 0;
    while (done < frames) {
        // Data needed from pos_; decode until the pending buffer covers it (or the track ends).
        const int64_t pendingEnd = pendingStart_ + static_cast<int64_t>(pending_.size() / kChannels);
        if ((!havePending_ || pendingEnd <= pos_) && !eos_) {
            bool eos = false;
            const HRESULT hr = Decode(&eos);
            if (FAILED(hr)) return hr;
            if (eos) eos_ = true;
            continue;
        }
        const size_t want = frames - done;
        if (!havePending_ || pos_ >= pendingEnd || pos_ < pendingStart_) {
            // No data at pos_: silence up to where data starts (or for the rest, at the end).
            size_t n = want;
            if (havePending_ && pos_ < pendingStart_) n = std::min<size_t>(want, static_cast<size_t>(pendingStart_ - pos_));
            std::fill(out + done * kChannels, out + (done + n) * kChannels, 0.0f);
            done += n;
            pos_ += static_cast<int64_t>(n);
            continue;
        }
        const size_t offset = static_cast<size_t>(pos_ - pendingStart_);
        const size_t n = std::min<size_t>(want, static_cast<size_t>(pendingEnd - pos_));
        std::copy(pending_.begin() + static_cast<ptrdiff_t>(offset * kChannels),
                  pending_.begin() + static_cast<ptrdiff_t>((offset + n) * kChannels), out + done * kChannels);
        done += n;
        pos_ += static_cast<int64_t>(n);
        // Drop consumed data.
        const size_t consumed = static_cast<size_t>(pos_ - pendingStart_);
        if (consumed > kRate) {
            pending_.erase(pending_.begin(), pending_.begin() + static_cast<ptrdiff_t>(consumed * kChannels));
            pendingStart_ += static_cast<int64_t>(consumed);
        }
    }
    return S_OK;
}

}  // namespace lc::edit
