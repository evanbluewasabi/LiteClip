#include "edit/ClipPlayer.h"

#include "core/Log.h"
#include "edit/ClipDecoders.h"
#include "edit/FrameBlitter.h"
#include "media/MediaTime.h"

#include <audioclient.h>
#include <mmdeviceapi.h>

#include <algorithm>
#include <future>

namespace lc::edit {
namespace {

constexpr COLORREF kBackground = RGB(10, 10, 12);
constexpr uint32_t kRate = AudioDecoder::kRate;
constexpr uint32_t kChannels = AudioDecoder::kChannels;
constexpr uint32_t kAudioAheadFrames = kRate * 150 / 1000;  // keep ~150 ms queued at the device

}  // namespace

struct ClipPlayer::Impl {
    ClipPlayer* owner = nullptr;
    ClipInfo info;
    HWND videoWindow = nullptr, notifyWindow = nullptr;
    UINT notifyMsg = 0;

    // Commands (guarded by m).
    std::mutex m;
    UniqueHandle wake{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    bool quit = false, wantPlay = false, wantPause = false, wantResize = false, wantRepaint = false;
    std::optional<int64_t> seekTo;
    int step = 0;
    std::optional<std::vector<TimeRange>> newKept;
    std::unique_ptr<std::atomic<float>[]> gains;
    size_t trackCount = 0;
    std::wstring error;
    std::thread thread;

    // Player thread state.
    std::shared_ptr<D3DContext> d3d;
    ComPtr<IDXGISwapChain1> swap;
    FrameBlitter blit;
    VideoDecoder video;
    std::vector<std::unique_ptr<AudioDecoder>> audio;
    DecodedFrame current, next;
    std::vector<TimeRange> kept;
    bool videoEnded = false;

    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    ComPtr<IAudioClock> clock;
    UINT32 bufferFrames = 0;
    UINT64 clockFreq = 1;

    bool playing = false;
    int64_t outBase = 0;      // output time at the start of this playback run
    int64_t qpcStart = 0;     // clock without audio output
    int64_t srcFrame = 0;     // next audio frame to produce (48 kHz frames of source time)
    size_t audioSeg = 0;
    bool audioDone = false;
    std::vector<float> mixBuf, trackBuf;

    void Post(WPARAM code) {
        if (notifyWindow) PostMessageW(notifyWindow, notifyMsg, code, 0);
    }
    void Fail(const std::wstring& what, HRESULT hr) {
        {
            std::lock_guard lock(m);
            error = what + L" (" + HrToString(hr) + L")";
        }
        log::Warn(L"player: " + what + L": " + HrToString(hr));
        StopPlayback();
        Post(2);
    }

    // ------------------------------------------------------------------ setup
    Status Init() {
        Status st = D3DContext::Create(&d3d);
        if (!st) return st;
        st = blit.Initialize(d3d->Device(), d3d->Context());
        if (!st) return st;
        st = CreateSwapChain();
        if (!st) return st;
        st = video.Open(info.path, info.videoStream, d3d->Device(), d3d->DeviceManager());
        if (!st) return st;
        for (const auto& t : info.tracks) {
            auto dec = std::make_unique<AudioDecoder>();
            st = dec->Open(info.path, t);
            if (!st) return st;
            audio.push_back(std::move(dec));
        }
        if (!audio.empty()) OpenAudioOutput();
        kept = {TimeRange{0, std::max<int64_t>(info.duration, 1)}};
        ShowAt(0);
        return Status::Ok();
    }

    Status CreateSwapChain() {
        RECT rc{};
        GetClientRect(videoWindow, &rc);
        ComPtr<IDXGIDevice> dxgiDevice;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        HRESULT hr = d3d->Device()->QueryInterface(IID_PPV_ARGS(&dxgiDevice));
        if (SUCCEEDED(hr)) hr = dxgiDevice->GetAdapter(&adapter);
        if (SUCCEEDED(hr)) hr = adapter->GetParent(IID_PPV_ARGS(&factory));
        DXGI_SWAP_CHAIN_DESC1 d{};
        d.Width = static_cast<UINT>(std::max<LONG>(rc.right, 16));
        d.Height = static_cast<UINT>(std::max<LONG>(rc.bottom, 16));
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = 2;
        d.Scaling = DXGI_SCALING_STRETCH;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        if (SUCCEEDED(hr)) hr = factory->CreateSwapChainForHwnd(d3d->Device(), videoWindow, &d, nullptr, nullptr, &swap);
        if (FAILED(hr)) return Status::Fail(hr, L"Cannot create the video preview (" + HrToString(hr) + L").");
        factory->MakeWindowAssociation(videoWindow, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
        return Status::Ok();
    }

    void OpenAudioOutput() {
        client.Reset();
        render.Reset();
        clock.Reset();
        owner->audioOut_ = false;
        ComPtr<IMMDeviceEnumerator> en;
        ComPtr<IMMDevice> dev;
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
        if (SUCCEEDED(hr)) hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
        if (SUCCEEDED(hr)) hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client);
        WAVEFORMATEX f{};
        f.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        f.nChannels = kChannels;
        f.nSamplesPerSec = kRate;
        f.wBitsPerSample = 32;
        f.nBlockAlign = static_cast<WORD>(kChannels * 4);
        f.nAvgBytesPerSec = kRate * f.nBlockAlign;
        if (SUCCEEDED(hr))
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                    2'000'000, 0, &f, nullptr);
        if (SUCCEEDED(hr)) hr = client->GetBufferSize(&bufferFrames);
        if (SUCCEEDED(hr)) hr = client->GetService(IID_PPV_ARGS(&render));
        if (SUCCEEDED(hr)) hr = client->GetService(IID_PPV_ARGS(&clock));
        if (SUCCEEDED(hr)) hr = clock->GetFrequency(&clockFreq);
        if (FAILED(hr) || clockFreq == 0) {
            log::Warn(L"player: no audio output (" + HrToString(hr) + L"); previewing without sound");
            client.Reset();
            render.Reset();
            clock.Reset();
            return;
        }
        owner->audioOut_ = true;
    }

    // ------------------------------------------------------------------ video
    void Present(const DecodedFrame& f) {
        if (!f || !swap) return;
        ComPtr<ID3D11Texture2D> back;
        if (FAILED(swap->GetBuffer(0, IID_PPV_ARGS(&back)))) return;
        if (FAILED(blit.Blit(f.texture.Get(), f.slice, video.Picture(), back.Get(), kBackground))) return;
        swap->Present(0, 0);
        ++owner->presented_;
    }

    void ShowAt(int64_t t) {
        t = std::clamp<int64_t>(t, 0, std::max<int64_t>(info.duration - 1, 0));
        next = DecodedFrame{};
        videoEnded = false;
        const HRESULT hr = video.Seek(t, &current);
        if (FAILED(hr)) { Fail(L"Decoding the video failed", hr); return; }
        Present(current);
        owner->position_ = t;
    }

    void Resize() {
        if (!swap) return;
        RECT rc{};
        GetClientRect(videoWindow, &rc);
        blit.ForgetViews();
        swap->ResizeBuffers(0, static_cast<UINT>(std::max<LONG>(rc.right, 16)), static_cast<UINT>(std::max<LONG>(rc.bottom, 16)),
                            DXGI_FORMAT_UNKNOWN, 0);
        Present(current);
    }

    // The next frame to show, skipping removed parts. False at the end of the kept parts.
    bool DecodeNextKept() {
        if (videoEnded) return false;
        DecodedFrame f;
        HRESULT hr = video.Next(&f);
        if (FAILED(hr)) { Fail(L"Decoding the video failed", hr); return false; }
        if (!f) { videoEnded = true; return false; }
        if (SegmentAt(kept, f.pts) < 0) {
            const int64_t k = NextKept(kept, f.pts);
            if (k < 0) { videoEnded = true; return false; }
            hr = video.Seek(k, &f);  // jump over the removed part
            if (FAILED(hr)) { Fail(L"Decoding the video failed", hr); return false; }
            if (!f) { videoEnded = true; return false; }
        }
        next = std::move(f);
        return true;
    }

    // ------------------------------------------------------------------ audio
    void Mix(size_t frames, float* out) {
        std::fill(out, out + frames * kChannels, 0.0f);
        trackBuf.resize(frames * kChannels);
        for (size_t i = 0; i < audio.size(); ++i) {
            // Every track is read (even muted ones) so all stay at the same position.
            if (FAILED(audio[i]->Read(frames, trackBuf.data()))) continue;
            const float g = i < trackCount ? gains[i].load() : 1.0f;
            if (g <= 0.0f) continue;
            for (size_t k = 0; k < frames * kChannels; ++k) out[k] += g * trackBuf[k];
        }
        for (size_t k = 0; k < frames * kChannels; ++k) out[k] = std::clamp(out[k], -1.0f, 1.0f);
    }

    void SeekAudio(int64_t t) {
        srcFrame = RescaleTicks(t, kRate);
        for (auto& a : audio) a->Seek(t);
    }

    bool FeedAudio() {
        if (!client || audioDone) return true;
        UINT32 padding = 0;
        HRESULT hr = client->GetCurrentPadding(&padding);
        if (FAILED(hr)) return false;
        const UINT32 target = std::min(kAudioAheadFrames, bufferFrames);
        if (padding >= target) return true;
        const size_t want = target - padding;
        mixBuf.resize(want * kChannels);
        size_t produced = 0;
        while (produced < want && !audioDone) {
            const int64_t segEnd = RescaleTicks(kept[audioSeg].end, kRate);
            if (srcFrame >= segEnd) {
                if (++audioSeg >= kept.size()) { audioDone = true; break; }
                SeekAudio(kept[audioSeg].start);
                continue;
            }
            const size_t n = std::min<size_t>(want - produced, static_cast<size_t>(segEnd - srcFrame));
            Mix(n, mixBuf.data() + produced * kChannels);
            srcFrame += static_cast<int64_t>(n);
            produced += n;
        }
        if (produced == 0) return true;
        BYTE* data = nullptr;
        hr = render->GetBuffer(static_cast<UINT32>(produced), &data);
        if (FAILED(hr)) return false;
        memcpy(data, mixBuf.data(), produced * kChannels * sizeof(float));
        hr = render->ReleaseBuffer(static_cast<UINT32>(produced), 0);
        return SUCCEEDED(hr);
    }

    int64_t OutputNow() {
        if (client && clock) {
            UINT64 pos = 0, qpc = 0;
            if (SUCCEEDED(clock->GetPosition(&pos, &qpc)))
                return outBase + static_cast<int64_t>(static_cast<double>(pos) * 10'000'000.0 / static_cast<double>(clockFreq));
        }
        return outBase + (QpcNow100ns() - qpcStart);
    }

    // The audio device failed mid-playback: continue on the system clock without sound.
    void DropAudioOutput() {
        const int64_t now = OutputNow();
        log::Warn(L"player: audio output lost; continuing without sound");
        client.Reset();
        render.Reset();
        clock.Reset();
        owner->audioOut_ = false;
        outBase = now;
        qpcStart = QpcNow100ns();
    }

    // ------------------------------------------------------------------ transport
    void StartPlayback(int64_t from) {
        if (kept.empty()) return;
        const int64_t frameDur = current ? current.duration : 166'667;
        if (from >= kept.back().end - frameDur / 2) from = kept.front().start;  // at the end: play from the start
        int64_t s = NextKept(kept, from);
        if (s < 0) s = kept.front().start;
        if (!(current && current.pts <= s && s < current.pts + current.duration)) {
            next = DecodedFrame{};
            videoEnded = false;
            const HRESULT hr = video.Seek(s, &current);
            if (FAILED(hr)) { Fail(L"Decoding the video failed", hr); return; }
            Present(current);
        }
        outBase = SourceToOutput(kept, s);
        audioSeg = static_cast<size_t>(std::max(SegmentAt(kept, s), 0));
        audioDone = false;
        SeekAudio(s);
        if (!client && !audio.empty()) OpenAudioOutput();  // the device may be back
        if (client) {
            client->Stop();
            client->Reset();
            if (!FeedAudio() || FAILED(client->Start())) DropAudioOutput();
        }
        qpcStart = QpcNow100ns();
        owner->position_ = s;
        playing = true;
        owner->playing_ = true;
    }

    void StopPlayback() {
        if (client) client->Stop();
        playing = false;
        owner->playing_ = false;
    }

    // One playback step; returns how long to wait before the next one (ms).
    DWORD Tick() {
        if (client && !FeedAudio()) DropAudioOutput();
        const int64_t outNow = OutputNow();
        const int64_t total = KeptLength(kept);
        if (outNow >= total) {
            StopPlayback();
            // Show the last kept frame.
            if (next && SourceToOutput(kept, next.pts) < total) {
                current = std::move(next);
                next = DecodedFrame{};
                Present(current);
            }
            owner->position_ = kept.back().end;
            Post(1);
            return INFINITE;
        }
        bool changed = false;
        for (int guard = 0; guard < 16; ++guard) {
            if (!next && !DecodeNextKept()) break;
            if (!playing) return INFINITE;  // a decode error stopped playback
            if (SourceToOutput(kept, next.pts) > outNow) break;
            current = std::move(next);
            next = DecodedFrame{};
            changed = true;
        }
        if (changed) Present(current);
        owner->position_ = OutputToSource(kept, outNow);
        int64_t waitMs = 5;
        if (next) waitMs = std::clamp<int64_t>((SourceToOutput(kept, next.pts) - outNow) / 10'000, 1, 5);
        return static_cast<DWORD>(waitMs);
    }

    void Step(int dir) {
        if (dir > 0) {
            DecodedFrame f;
            if (next) {
                f = std::move(next);
                next = DecodedFrame{};
            } else {
                const HRESULT hr = video.Next(&f);
                if (FAILED(hr)) { Fail(L"Decoding the video failed", hr); return; }
            }
            if (!f) return;  // already the last frame
            current = std::move(f);
            Present(current);
            owner->position_ = current.pts;
        } else if (current && current.pts > 0) {
            const int64_t target = current.pts - 1;
            ShowAt(target);
            if (current) owner->position_ = current.pts;
        }
    }

    void Run() {
        SetThreadName(L"LiteClip preview");
        ComInit com(COINIT_MULTITHREADED);
        for (;;) {
            bool doPlay = false, doPause = false, doResize = false, doRepaint = false;
            std::optional<int64_t> doSeek;
            std::optional<std::vector<TimeRange>> doKept;
            int doStep = 0;
            {
                std::lock_guard lock(m);
                if (quit) break;
                std::swap(doPlay, wantPlay);
                std::swap(doPause, wantPause);
                std::swap(doResize, wantResize);
                std::swap(doRepaint, wantRepaint);
                doSeek.swap(seekTo);
                doKept.swap(newKept);
                std::swap(doStep, step);
            }
            if (doKept && !doKept->empty()) {
                kept = std::move(*doKept);
                if (playing) StartPlayback(owner->position_);
            }
            if (doResize) Resize();
            else if (doRepaint) Present(current);
            if (doSeek) {
                if (playing) {
                    // Show the target now, then continue playing from it.
                    ShowAt(*doSeek);
                    StartPlayback(*doSeek);
                } else {
                    ShowAt(*doSeek);
                }
                int64_t done = *doSeek;
                owner->seekTarget_.compare_exchange_strong(done, -1);  // keep a newer Seek() pending
            }
            if (doStep != 0 && !playing) Step(doStep);
            if (doPause && playing) StopPlayback();
            if (doPlay && !playing) StartPlayback(owner->position_);
            const DWORD wait = playing ? Tick() : INFINITE;
            WaitForSingleObject(wake.get(), wait);
        }
        StopPlayback();
        current = DecodedFrame{};
        next = DecodedFrame{};
        audio.clear();
        video = VideoDecoder{};
        client.Reset();
        render.Reset();
        clock.Reset();
        swap.Reset();
        blit = FrameBlitter{};
        d3d.reset();
    }
};

ClipPlayer::ClipPlayer() = default;
ClipPlayer::~ClipPlayer() { Close(); }

Status ClipPlayer::Open(const ClipInfo& info, HWND videoWindow, HWND notifyWindow, UINT notifyMsg) {
    Close();
    impl_ = std::make_unique<Impl>();
    Impl& m = *impl_;
    m.owner = this;
    m.info = info;
    m.videoWindow = videoWindow;
    m.notifyWindow = notifyWindow;
    m.notifyMsg = notifyMsg;
    m.trackCount = info.tracks.size();
    m.gains = std::make_unique<std::atomic<float>[]>(std::max<size_t>(m.trackCount, 1));
    for (size_t i = 0; i < m.trackCount; ++i) m.gains[i] = 1.0f;
    position_ = 0;
    seekTarget_ = -1;
    playing_ = false;
    presented_ = 0;
    std::promise<Status> ready;
    auto result = ready.get_future();
    m.thread = std::thread([&m, &ready] {
        // Init on the player thread, which owns every decoder and the swap chain.
        Status st;
        {
            ComInit com(COINIT_MULTITHREADED);
            st = m.Init();
        }
        const bool ok = static_cast<bool>(st);
        ready.set_value(std::move(st));
        if (ok) m.Run();
    });
    Status st = result.get();
    if (!st) {
        m.thread.join();
        impl_.reset();
    }
    return st;
}

void ClipPlayer::Close() {
    if (!impl_) return;
    {
        std::lock_guard lock(impl_->m);
        impl_->quit = true;
    }
    SetEvent(impl_->wake.get());
    if (impl_->thread.joinable()) impl_->thread.join();
    impl_.reset();
    playing_ = false;
    seekTarget_ = -1;
}

#define LC_PLAYER_COMMAND(stmt)                 \
    if (!impl_) return;                         \
    {                                           \
        std::lock_guard lock(impl_->m);         \
        stmt;                                   \
    }                                           \
    SetEvent(impl_->wake.get());

void ClipPlayer::Play() { LC_PLAYER_COMMAND(impl_->wantPlay = true; impl_->wantPause = false) }
void ClipPlayer::Pause() { LC_PLAYER_COMMAND(impl_->wantPause = true; impl_->wantPlay = false) }
void ClipPlayer::Seek(int64_t t) {
    if (!impl_) return;
    t = std::max<int64_t>(t, 0);
    seekTarget_ = t;
    LC_PLAYER_COMMAND(impl_->seekTo = t; impl_->step = 0)
}
void ClipPlayer::Step(int direction) { LC_PLAYER_COMMAND(impl_->step = direction) }
void ClipPlayer::SetKept(std::vector<TimeRange> kept) { LC_PLAYER_COMMAND(impl_->newKept = std::move(kept)) }
void ClipPlayer::Resize() { LC_PLAYER_COMMAND(impl_->wantResize = true) }
void ClipPlayer::Repaint() { LC_PLAYER_COMMAND(impl_->wantRepaint = true) }

void ClipPlayer::SetGains(const std::vector<float>& gains) {
    if (!impl_) return;
    for (size_t i = 0; i < impl_->trackCount && i < gains.size(); ++i) impl_->gains[i] = gains[i];
}

std::wstring ClipPlayer::Error() const {
    if (!impl_) return {};
    std::lock_guard lock(impl_->m);
    return impl_->error;
}

}  // namespace lc::edit
