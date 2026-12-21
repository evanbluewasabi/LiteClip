#include "session/CaptureSession.h"

#include "capture/VideoScaler.h"
#include "capture/WgcCapture.h"
#include "core/Budget.h"
#include "core/Log.h"
#include "encode/VideoEncoder.h"
#include "media/H264Nal.h"
#include "media/MediaTime.h"

#include <atomic>
#include <thread>

namespace lc {
namespace {

// Frame source used by the pump: WGC or a synthetic test pattern.
class VideoSource {
public:
    virtual ~VideoSource() = default;
    // Calls fn with the newest frame for (approximately) sessionTime. False: nothing yet.
    virtual bool Produce(int64_t sessionTime, const std::function<void(ID3D11Texture2D*, const RECT&)>& fn) = 0;
    virtual uint64_t Arrivals() const = 0;
    virtual HRESULT LastError() const = 0;
    virtual SIZE Size() const = 0;
    virtual void Stop() = 0;
};

class WgcSource final : public VideoSource {
public:
    WgcCapture capture;
    bool Produce(int64_t, const std::function<void(ID3D11Texture2D*, const RECT&)>& fn) override {
        return capture.WithLatest(fn);
    }
    uint64_t Arrivals() const override { return capture.FramesArrived(); }
    HRESULT LastError() const override { return capture.LastError(); }
    SIZE Size() const override { return capture.ContentSize(); }
    void Stop() override { capture.Stop(); }
};

class SyntheticSource final : public VideoSource {
public:
    std::shared_ptr<D3DContext> d3d;
    ComPtr<ID3D11Texture2D> texture;
    std::function<void(ID3D11DeviceContext*, ID3D11Texture2D*, int64_t)> render;
    uint64_t frames = 0;
    SIZE size{};

    HRESULT Init(uint32_t w, uint32_t h) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w;
        d.Height = h;
        d.MipLevels = 1;
        d.ArraySize = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        size = {static_cast<LONG>(w), static_cast<LONG>(h)};
        return d3d->Device()->CreateTexture2D(&d, nullptr, &texture);
    }
    bool Produce(int64_t t, const std::function<void(ID3D11Texture2D*, const RECT&)>& fn) override {
        render(d3d->Context(), texture.Get(), t);
        ++frames;
        fn(texture.Get(), RECT{0, 0, size.cx, size.cy});
        return true;
    }
    uint64_t Arrivals() const override { return frames; }
    HRESULT LastError() const override { return S_OK; }
    SIZE Size() const override { return size; }
    void Stop() override { texture.Reset(); }
};

}  // namespace

struct CaptureSession::Impl {
    SessionConfig cfg;
    ErrorFn onError;
    NoticeFn onNotice;
    ClosedFn onClosed;

    std::shared_ptr<D3DContext> d3d;
    std::unique_ptr<VideoSource> source;
    VideoScaler scaler;
    VideoEncoder encoder;
    AudioCapture audio;
    bool audioStarted = false;
    std::shared_ptr<SessionClock> clock = std::make_shared<SessionClock>();
    std::shared_ptr<ReplayBuffer> buffer;

    std::thread pump;
    UniqueHandle wake{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    std::atomic<bool> stop{false};
    std::atomic<bool> paused{false};
    std::atomic<bool> failed{false};
    std::atomic<uint64_t> encoded{0};
    std::atomic<uint64_t> dropped{0};
    std::vector<uint8_t> sps, pps;
    h264::AccessUnit au;
    bool upscaleChecked = false;

    void Fail(HRESULT hr, const std::wstring& msg) {
        if (failed.exchange(true)) return;
        log::Error(L"capture session failed: " + msg + L" " + HrToString(hr));
        if (onError) onError(hr, msg);
    }

    void OnVideoPacket(const uint8_t* data, size_t size, int64_t pts, int64_t dur, bool clean) {
        if (!h264::AnnexBToAvcc(std::span<const uint8_t>(data, size), &au)) return;
        const bool key = au.keyframe || (clean && au.keyframe);
        if (!au.sps.empty() && !au.pps.empty() && (au.sps != sps || au.pps != pps)) {
            if (!sps.empty()) {
                // Parameter sets changed mid-stream: older packets cannot share one avcC; restart the buffer.
                log::Warn(L"encoder parameter sets changed; clearing the replay buffer");
                buffer->Clear();
            }
            sps = au.sps;
            pps = au.pps;
            VideoTrackInfo vi;
            vi.width = cfg.width;
            vi.height = cfg.height;
            vi.fps = cfg.fps;
            vi.sps = sps;
            vi.pps = pps;
            buffer->SetVideoInfo(vi);
        }
        if (sps.empty()) {
            // Encoders that publish parameter sets only on the media type.
            const auto header = encoder.SequenceHeader();
            if (!header.empty()) {
                h264::AccessUnit hdr;
                h264::AnnexBToAvcc(header, &hdr);
                if (hdr.avcc.empty() && !hdr.sps.empty() && !hdr.pps.empty()) {
                    sps = hdr.sps;
                    pps = hdr.pps;
                    VideoTrackInfo vi{cfg.width, cfg.height, cfg.fps, sps, pps};
                    buffer->SetVideoInfo(vi);
                }
            }
            if (sps.empty()) return;  // cannot be muxed without parameter sets
        }
        buffer->Append(StreamKind::Video, au.avcc.data(), au.avcc.size(), pts, dur, key);
    }

    void Pump() {
        SetThreadName(L"LiteClip frame pump");
        ComInit com(COINIT_MULTITHREADED);
        UniqueHandle timer(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS));
        if (!timer.valid()) timer.reset(CreateWaitableTimerW(nullptr, FALSE, nullptr));
        const uint32_t fps = cfg.fps;
        const int64_t period = kTicksPerSecond / fps;
        int64_t k = 0;
        bool firstFrame = false;
        uint32_t tick = 0;
        while (!stop) {
            if (paused) {
                WaitForSingleObject(wake.get(), INFINITE);
                continue;
            }
            const int64_t targetQpc = clock->ToQpc(FrameTime(k, fps));
            const int64_t now = QpcNow100ns();
            if (targetQpc > now) {
                LARGE_INTEGER due;
                due.QuadPart = -(targetQpc - now);
                SetWaitableTimer(timer.get(), &due, 0, nullptr, nullptr, FALSE);
                const HANDLE hs[2] = {timer.get(), wake.get()};
                WaitForMultipleObjects(2, hs, FALSE, INFINITE);
                if (stop) break;
                if (paused) continue;
                if (QpcNow100ns() < targetQpc - 5000) continue;  // woken early (resume): re-evaluate
            }
            // Catch up after a stall: skip ticks rather than bursting stale frames.
            const int64_t late = clock->Now() - FrameTime(k, fps);
            if (late > 2 * period) {
                const int64_t skip = late / period;
                k += skip;
                if (firstFrame) dropped += static_cast<uint64_t>(skip);
            }

            ID3D11Texture2D* tex = encoder.AcquireInputTexture();
            if (!tex) {
                if (firstFrame) ++dropped;  // encoder still holds every input texture: overload
            } else {
                HRESULT convertHr = S_OK;
                RECT usedCrop{};
                const bool have = source->Produce(FrameTime(k, fps), [&](ID3D11Texture2D* src, const RECT& crop) {
                    convertHr = scaler.Convert(src, crop, tex);
                    usedCrop = crop;
                });
                if (!have || FAILED(convertHr)) {
                    encoder.ReleaseInputTexture(tex);
                    if (FAILED(convertHr)) {
                        Fail(convertHr, L"GPU scaling failed.");
                        break;
                    }
                    if (firstFrame) ++dropped;
                } else {
                    if (!upscaleChecked) {
                        upscaleChecked = true;
                        const LONG cw = usedCrop.right - usedCrop.left, ch = usedCrop.bottom - usedCrop.top;
                        if (cw > 0 && ch > 0 && static_cast<uint32_t>(cw) < cfg.width && static_cast<uint32_t>(ch) < cfg.height &&
                            onNotice) {
                            onNotice(L"The capture source is " + std::to_wstring(cw) + L"\u00D7" + std::to_wstring(ch) +
                                     L"; clips are upscaled to " + std::to_wstring(cfg.width) + L"\u00D7" +
                                     std::to_wstring(cfg.height) + L" and are not native resolution.");
                        }
                    }
                    firstFrame = true;
                    const int64_t pts = FrameTime(k, fps);
                    const HRESULT hr = encoder.Submit(tex, pts, FrameTime(k + 1, fps) - pts);
                    if (FAILED(hr)) {
                        Fail(hr, L"The video encoder rejected a frame.");
                        break;
                    }
                    if (hr == S_FALSE) ++dropped;
                    ++encoded;
                }
            }
            const HRESULT pollHr = encoder.Poll();
            if (FAILED(pollHr)) {
                Fail(pollHr, L"The video encoder stopped working.");
                break;
            }
            if (++tick % 30 == 0) {
                HRESULT reason = d3d->DeviceRemovedReason();
                if (SUCCEEDED(reason)) reason = source->LastError();
                if (FAILED(reason)) {
                    Fail(reason, L"The graphics device was reset or removed.");
                    break;
                }
            }
            ++k;
        }
        CancelWaitableTimer(timer.get());
    }
};

Status CaptureSession::Create(const SessionConfig& cfg, ErrorFn onError, NoticeFn onNotice, ClosedFn onClosed,
                              std::unique_ptr<CaptureSession>* out) {
    std::unique_ptr<CaptureSession> s(new CaptureSession());
    s->cfg_ = cfg;
    s->impl_ = std::make_unique<Impl>();
    Impl& m = *s->impl_;
    m.cfg = cfg;
    m.onError = std::move(onError);
    m.onNotice = std::move(onNotice);
    m.onClosed = std::move(onClosed);

    if (cfg.fps == 0 || cfg.width < 64 || cfg.height < 64) return Status::Fail(E_INVALIDARG, L"Invalid video settings.");

    // 1. Replay buffer (deterministic allocation up front).
    BufferRequest req;
    req.videoKbps = cfg.bitrateKbps;
    SetAudioSources(req, cfg.audioEnabled ? static_cast<uint32_t>(cfg.audio.sources.size()) : 0,
                    cfg.audioEnabled && cfg.audio.recordApps ? kAppTrackSlots : 0);
    req.replaySeconds = cfg.replaySeconds;
    req.fps = cfg.fps;
    req.diskBacked = cfg.diskBacked;
    req.resolution = cfg.height >= 2160 ? ResolutionPreset::P2160 : cfg.height >= 1440 ? ResolutionPreset::P1440
                   : cfg.height >= 1080 ? ResolutionPreset::P1080 : cfg.height >= 720 ? ResolutionPreset::P720
                                        : ResolutionPreset::P480;
    const BufferPlan plan = PlanBuffer(req);
    // Defense in depth: the controller validates first, but the engine itself never allocates a
    // memory ring beyond the budget.
    if (std::wstring reason; !ValidateBufferPlan(req, plan, 0, 0, &reason)) return Status::Fail(E_INVALIDARG, reason);
    std::unique_ptr<ByteStore> store;
    if (cfg.diskBacked) {
        std::wstring err;
        store = FileByteStore::Create(cfg.diskBufferDirectory, plan.ringBytes, &err);
        if (!store) return Status::Fail(E_FAIL, err);
    } else {
        store = MemoryByteStore::Create(plan.ringBytes);
        if (!store)
            return Status::Fail(E_OUTOFMEMORY, L"Not enough memory for a " +
                                                   std::to_wstring(plan.ringBytes / (1024 * 1024)) + L" MB replay buffer.");
    }
    m.buffer = ReplayBuffer::Create(std::move(store), plan.maxPackets,
                                    static_cast<int64_t>(cfg.replaySeconds) * kTicksPerSecond);
    if (!m.buffer) return Status::Fail(E_FAIL, L"Cannot create the replay buffer.");
    s->buffer_ = m.buffer;

    // 2. GPU device shared by capture, scaling and encoding.
    Status st = D3DContext::Create(&m.d3d);
    if (!st) return st;

    // 3. Capture source.
    if (cfg.target == SessionConfig::Target::Synthetic) {
        auto src = std::make_unique<SyntheticSource>();
        src->d3d = m.d3d;
        src->render = cfg.syntheticVideo;
        const HRESULT hr = src->Init(cfg.syntheticWidth, cfg.syntheticHeight);
        if (FAILED(hr)) return Status::Fail(hr, L"Cannot create the synthetic source.");
        m.source = std::move(src);
    } else {
        auto src = std::make_unique<WgcSource>();
        Impl* impl = &m;
        src->capture.SetClosedCallback([impl] {
            if (impl->onClosed && !impl->stop) impl->onClosed();
        });
        st = cfg.target == SessionConfig::Target::Window ? src->capture.StartWindow(m.d3d, cfg.window)
                                                         : src->capture.StartMonitor(m.d3d, cfg.monitor);
        if (!st) return st;
        m.source = std::move(src);
    }

    // 4. GPU scaler and hardware encoder.
    st = m.scaler.Initialize(m.d3d, cfg.width, cfg.height, cfg.fps);
    if (!st) return st;
    VideoEncoderConfig ec;
    ec.width = cfg.width;
    ec.height = cfg.height;
    ec.fps = cfg.fps;
    ec.bitrateKbps = cfg.bitrateKbps;
    ec.gopFrames = cfg.fps * kGopSeconds;
    ec.allowSoftware = cfg.allowSoftwareEncoder;
    ec.forceSoftware = cfg.forceSoftwareEncoder;
    Impl* impl = &m;
    st = m.encoder.Initialize(m.d3d, ec, [impl](const uint8_t* d, size_t n, int64_t pts, int64_t dur, bool key) {
        impl->OnVideoPacket(d, n, pts, dur, key);
    });
    if (!st) return st;

    // 5. Clock, audio, frame pump.
    m.clock->Start(QpcNow100ns());
    if (cfg.audioEnabled) {
        AudioTrackInfo ai;
        ai.present = true;
        ai.sampleRate = AudioCapture::kSampleRate;
        ai.channels = AudioCapture::kChannels;
        ai.bitrate = kMixBitrate;
        ai.name = L"Mix";
        auto buffer = m.buffer;
        AudioCaptureConfig audioCfg = cfg.audio;
        // An app's track is announced (audio thread) before its first packet.
        audioCfg.onTrackAdded = [buffer, ai](size_t track, const std::wstring& name, const std::vector<uint8_t>& asc) {
            AudioTrackInfo t = ai;
            t.name = name;
            t.bitrate = kAppTrackKbps * 1000;
            t.audioSpecificConfig = asc;
            buffer->SetAudioSourceTrack(track - 1, t);
        };
        st = m.audio.Start(
            audioCfg, m.clock,
            [buffer](size_t track, const uint8_t* d, size_t n, int64_t pts, int64_t dur) {
                buffer->Append(StreamKind::Audio, d, n, pts, dur, true, static_cast<uint8_t>(track));
            },
            [impl](const std::wstring& msg) {
                if (impl->onNotice) impl->onNotice(msg);
            });
        if (st) {
            ai.audioSpecificConfig = m.audio.AudioSpecificConfig(0);
            m.buffer->SetAudioInfo(ai);
            std::vector<AudioTrackInfo> sources;
            for (size_t i = 0; i < cfg.audio.sources.size(); ++i) {
                AudioTrackInfo t = ai;
                t.name = cfg.audio.sources[i].name;
                t.bitrate = kSourceTrackBitrate;
                t.audioSpecificConfig = m.audio.AudioSpecificConfig(1 + i);
                sources.push_back(std::move(t));
            }
            m.buffer->SetAudioSourceTracks(sources);
            m.audioStarted = true;
        } else {
            log::Warn(L"audio disabled for this session: " + st.message);
            if (m.onNotice) m.onNotice(L"Audio could not be started (" + st.message + L"); recording video only.");
        }
    }
    m.pump = std::thread([impl] { impl->Pump(); });
    *out = std::move(s);
    return Status::Ok();
}

CaptureSession::~CaptureSession() { Stop(); }

void CaptureSession::Pause() {
    if (!impl_ || impl_->paused.exchange(true)) return;
    impl_->clock->Pause(QpcNow100ns());
    if (impl_->audioStarted) impl_->audio.Pause();
    SetEvent(impl_->wake.get());
}

void CaptureSession::Resume() {
    if (!impl_ || !impl_->paused.load()) return;
    impl_->clock->Resume(QpcNow100ns());
    if (impl_->audioStarted) impl_->audio.Resume();
    impl_->paused = false;
    SetEvent(impl_->wake.get());
}

void CaptureSession::SetAppVolumes(std::vector<AppVolume> volumes) {
    if (impl_ && impl_->audioStarted) impl_->audio.SetAppVolumes(std::move(volumes));
}

bool CaptureSession::IsPaused() const { return impl_ && impl_->paused.load(); }

void CaptureSession::Stop() {
    if (!impl_) return;
    Impl& m = *impl_;
    m.stop = true;
    SetEvent(m.wake.get());
    if (m.pump.joinable()) m.pump.join();
    if (m.audioStarted) {
        m.audio.Stop();
        m.audioStarted = false;
    }
    if (m.source) m.source->Stop();
    m.encoder.Shutdown();
}

SessionStats CaptureSession::Stats() const {
    SessionStats s;
    if (!impl_) return s;
    const Impl& m = *impl_;
    s.sourceFrames = m.source ? m.source->Arrivals() : 0;
    s.framesEncoded = m.encoded.load();
    s.framesDropped = m.dropped.load();
    s.encoderName = m.encoder.Name();
    s.hardwareEncoder = m.encoder.IsHardware();
    s.sourceSize = m.source ? m.source->Size() : SIZE{};
    s.buffer = m.buffer ? m.buffer->Stats() : ReplayBufferStats{};
    s.audioEnabled = m.audioStarted;
    if (m.audioStarted) s.audio = const_cast<AudioCapture&>(m.audio).Stats();
    s.gpuMemoryBytes = m.d3d ? m.d3d->LocalVideoMemoryUsage() : 0;
    return s;
}

}  // namespace lc
