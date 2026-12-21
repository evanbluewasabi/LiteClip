#include "audio/AudioCapture.h"

#include "audio/AudioApps.h"
#include "audio/AudioDevices.h"
#include "core/Budget.h"
#include "core/Log.h"
#include "media/MediaTime.h"

#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>

#include <algorithm>
#include <set>
#include <cmath>
#include <mutex>
#include <vector>

namespace lc {
namespace {

constexpr int64_t kBufferDuration = 2'000'000;   // 200 ms WASAPI buffer
constexpr uint32_t kLatencyMs = 100;             // mix this far behind "now" so late packets still land

// Completion handler for ActivateAudioInterfaceAsync (must be agile).
class ActivationHandler final : public IActivateAudioInterfaceCompletionHandler, public IAgileObject {
public:
    ActivationHandler() : done_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IActivateAudioInterfaceCompletionHandler)) {
            *ppv = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
        } else if (riid == __uuidof(IAgileObject)) {
            *ppv = static_cast<IAgileObject*>(this);
        } else {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG r = --refs_;
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP ActivateCompleted(IActivateAudioInterfaceAsyncOperation* op) override {
        HRESULT activateHr = E_FAIL;
        ComPtr<IUnknown> unk;
        const HRESULT hr = op->GetActivateResult(&activateHr, &unk);
        result_ = FAILED(hr) ? hr : activateHr;
        if (SUCCEEDED(result_)) unk.As(&client_);
        SetEvent(done_.get());
        return S_OK;
    }
    HRESULT Wait(DWORD ms, ComPtr<IAudioClient>* out) {
        if (WaitForSingleObject(done_.get(), ms) != WAIT_OBJECT_0) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        if (FAILED(result_)) return result_;
        *out = client_;
        return client_ ? S_OK : E_NOINTERFACE;
    }

private:
    std::atomic<ULONG> refs_{1};
    UniqueHandle done_;
    HRESULT result_ = E_PENDING;
    ComPtr<IAudioClient> client_;
};

WAVEFORMATEX FloatFormat() {
    WAVEFORMATEX f{};
    f.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    f.nChannels = AudioCapture::kChannels;
    f.nSamplesPerSec = AudioCapture::kSampleRate;
    f.wBitsPerSample = 32;
    f.nBlockAlign = static_cast<WORD>(f.nChannels * 4);
    f.nAvgBytesPerSec = f.nSamplesPerSec * f.nBlockAlign;
    return f;
}

WAVEFORMATEX Pcm16Format() {
    WAVEFORMATEX f{};
    f.wFormatTag = WAVE_FORMAT_PCM;
    f.nChannels = AudioCapture::kChannels;
    f.nSamplesPerSec = AudioCapture::kSampleRate;
    f.wBitsPerSample = 16;
    f.nBlockAlign = static_cast<WORD>(f.nChannels * 2);
    f.nAvgBytesPerSec = f.nSamplesPerSec * f.nBlockAlign;
    return f;
}

class WasapiSource {
public:
    enum class Kind { ProcessLoopback, ProcessExcludeLoopback, RenderLoopback, Microphone };

    HRESULT Open(Kind kind, DWORD pid, const std::wstring& deviceId) {
        Close();
        kind_ = kind;
        HRESULT hr = S_OK;
        if (kind == Kind::ProcessLoopback || kind == Kind::ProcessExcludeLoopback) {
            AUDIOCLIENT_ACTIVATION_PARAMS params{};
            params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
            params.ProcessLoopbackParams.TargetProcessId = pid;
            params.ProcessLoopbackParams.ProcessLoopbackMode = kind == Kind::ProcessLoopback
                                                                   ? PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE
                                                                   : PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;
            PROPVARIANT pv{};
            pv.vt = VT_BLOB;
            pv.blob.cbSize = sizeof(params);
            pv.blob.pBlobData = reinterpret_cast<BYTE*>(&params);
            auto* handler = new ActivationHandler();
            ComPtr<IActivateAudioInterfaceAsyncOperation> op;
            hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &pv, handler, &op);
            if (SUCCEEDED(hr)) hr = handler->Wait(5000, &client_);
            handler->Release();
            if (FAILED(hr)) return hr;
            // The process-loopback device has no mix format; it converts to whatever we request.
            const DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
            WAVEFORMATEX f = FloatFormat();
            hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, kBufferDuration, 0, &f, nullptr);
            if (FAILED(hr)) {
                f = Pcm16Format();
                hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, kBufferDuration, 0, &f, nullptr);
            }
            if (FAILED(hr)) { Close(); return hr; }
            format_ = f;
            event_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
            hr = client_->SetEventHandle(event_.get());
        } else {
            ComPtr<IMMDeviceEnumerator> en;
            hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
            if (FAILED(hr)) return hr;
            ComPtr<IMMDevice> dev;
            if (kind == Kind::RenderLoopback) hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
            else if (deviceId.empty()) hr = en->GetDefaultAudioEndpoint(eCapture, eConsole, &dev);
            else hr = en->GetDevice(deviceId.c_str(), &dev);
            if (FAILED(hr)) return hr;
            hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client_);
            if (FAILED(hr)) return hr;
            DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            if (kind == Kind::RenderLoopback) flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
            WAVEFORMATEX f = FloatFormat();
            hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, kBufferDuration, 0, &f, nullptr);
            if (FAILED(hr)) { Close(); return hr; }
            format_ = f;
        }
        if (SUCCEEDED(hr)) hr = client_->GetService(IID_PPV_ARGS(&capture_));
        if (FAILED(hr)) Close();
        return hr;
    }

    HRESULT Start() {
        if (!client_) return E_UNEXPECTED;
        const HRESULT hr = client_->Start();
        running_ = SUCCEEDED(hr) || hr == AUDCLNT_E_NOT_STOPPED;
        return running_ ? S_OK : hr;
    }

    void Stop() {
        if (client_ && running_) {
            client_->Stop();
            client_->Reset();  // discard anything captured but not yet read
        }
        running_ = false;
    }

    void Close() {
        Stop();
        capture_.Reset();
        client_.Reset();
        event_.reset();
    }

    bool IsOpen() const { return client_ != nullptr; }

    template <class Sink>
    HRESULT Read(const SessionClock& clock, std::vector<float>& scratch, Sink&& sink) {
        if (!capture_ || !running_) return S_OK;
        for (int guard = 0; guard < 128; ++guard) {
            UINT32 packet = 0;
            HRESULT hr = capture_->GetNextPacketSize(&packet);
            if (FAILED(hr)) return hr;
            if (packet == 0) return S_OK;
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            UINT64 devicePos = 0, qpcPos = 0;
            hr = capture_->GetBuffer(&data, &frames, &flags, &devicePos, &qpcPos);
            if (hr == AUDCLNT_S_BUFFER_EMPTY) return S_OK;
            if (FAILED(hr)) return hr;
            const int64_t now = QpcNow100ns();
            int64_t t = static_cast<int64_t>(qpcPos);
            if ((flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) || t <= 0 || t > now + kTicksPerSecond ||
                t < now - 2 * kTicksPerSecond) {
                t = now - static_cast<int64_t>(frames) * kTicksPerSecond / format_.nSamplesPerSec;
            }
            const int64_t session = clock.ToSession(t);
            const int64_t frame = RescaleTicks(session, format_.nSamplesPerSec);
            const size_t samples = static_cast<size_t>(frames) * format_.nChannels;
            scratch.resize(samples);
            if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) || !data) {
                std::fill(scratch.begin(), scratch.end(), 0.0f);
            } else if (format_.wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
                memcpy(scratch.data(), data, samples * sizeof(float));
            } else {
                const auto* s16 = reinterpret_cast<const int16_t*>(data);
                for (size_t i = 0; i < samples; ++i) scratch[i] = s16[i] / 32768.0f;
            }
            capture_->ReleaseBuffer(frames);
            sink(frame, scratch.data(), static_cast<size_t>(frames));
        }
        return S_OK;
    }

private:
    Kind kind_ = Kind::Microphone;
    ComPtr<IAudioClient> client_;
    ComPtr<IAudioCaptureClient> capture_;
    UniqueHandle event_;
    WAVEFORMATEX format_{};
    bool running_ = false;
};

class DeviceWatcher final : public IMMNotificationClient {
public:
    std::atomic<bool> renderChanged{false};
    std::atomic<bool> captureChanged{false};

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
            *ppv = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG r = --refs_;
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
        if (role != eConsole) return S_OK;
        if (flow == eRender) renderChanged = true;
        if (flow == eCapture) captureChanged = true;
        return S_OK;
    }
    STDMETHODIMP OnDeviceAdded(LPCWSTR) override { return S_OK; }
    STDMETHODIMP OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    STDMETHODIMP OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
    STDMETHODIMP OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

private:
    std::atomic<ULONG> refs_{1};
};

// Wakes the audio thread when any app opens a new audio session, so its sound is captured from
// the start instead of at the next periodic scan.
class SessionWatcher final : public IAudioSessionNotification {
public:
    explicit SessionWatcher(HANDLE wake) : wake_(wake) {}
    std::atomic<bool> created{false};
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IAudioSessionNotification)) {
            *ppv = static_cast<IAudioSessionNotification*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG r = --refs_;
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP OnSessionCreated(IAudioSessionControl*) override {
        created = true;
        SetEvent(wake_);
        return S_OK;
    }

private:
    std::atomic<ULONG> refs_{1};
    HANDLE wake_;
};

bool HasSound(const std::vector<float>& v) {
    for (float x : v)
        if (std::abs(x) > 1e-4f) return true;  // about -80 dBFS
    return false;
}

}  // namespace

struct AudioCapture::Impl {
    AudioCaptureConfig cfg;
    std::shared_ptr<SessionClock> clock;
    PacketFn packets;
    NoticeFn notice;
    AacEncoder mixEncoder;
    std::unique_ptr<AudioTimelineMixer> mixer;

    // An output track (packet track 1 + index): a fixed source, or an app (key = executable name;
    // empty key = the shared "Other apps" track once kMaxAppTracks apps have their own).
    struct Track {
        std::wstring name, key;
        bool app = false;
        AacEncoder encoder;
        bool open = false;  // encoder running (fixed tracks: from the start; apps: from first sound)
    };
    std::vector<std::unique_ptr<Track>> tracks;  // grows on the audio thread; other threads lock tracksMutex
    mutable std::mutex tracksMutex;
    size_t appTracks = 0;

    // A capture client feeding one mixer source.
    struct Input {
        bool app = false;
        AudioSourceSpec spec;           // fixed sources
        std::wstring key, name;         // apps
        DWORD pid = 0;
        UniqueHandle process;           // apps: to notice when the app exits
        WasapiSource::Kind kind = WasapiSource::Kind::Microphone;
        WasapiSource source;
        size_t mixerSource = 0;
        int track = -1;                 // index into tracks; apps: assigned on first sound
        uint32_t attempts = 0;
        int64_t retryAt = 0;
        bool reported = false;
        bool closing = false;           // released after the next mix (its buffered audio is used first)
        bool isMic() const { return kind == WasapiSource::Kind::Microphone; }
        const std::wstring& Label() const { return app ? name : spec.name; }
    };
    std::vector<std::unique_ptr<Input>> inputs;  // fixed sources first, in cfg.sources order
    std::vector<size_t> freeMixerSources;
    static constexpr size_t kMaxAppInputs = 24;

    std::thread thread;
    UniqueHandle wake{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    std::atomic<bool> stop{false};
    std::atomic<bool> paused{false};
    std::atomic<bool> pauseChanged{false};
    ComPtr<IMMDeviceEnumerator> enumerator;
    DeviceWatcher* watcher = nullptr;
    int64_t syntheticPos = 0;
    int64_t nextScan = 0;
    std::set<DWORD> seenOwners;  // session owners already handled (cleared when an app goes away)
    std::set<DWORD> failedApps;  // app processes that could not be captured: not tried again

    std::mutex volumesMutex;
    std::vector<AppVolume> pendingVolumes;
    std::atomic<bool> volumesChanged{false};
    std::vector<AppVolume> volumes;  // audio thread's copy

    mutable std::mutex statsMutex;
    AudioCaptureStats stats;

    void Notice(const std::wstring& m) {
        log::Warn(L"audio: " + m);
        if (notice) notice(m);
    }

    std::function<void(const uint8_t*, size_t, int64_t, int64_t)> Output(size_t track) {
        return [this, track](const uint8_t* d, size_t n, int64_t pts, int64_t dur) {
            if (track == 0) {
                std::lock_guard lock(statsMutex);
                ++stats.packetsEncoded;
            }
            if (packets) packets(track, d, n, pts, dur);
        };
    }

    void TryOpen(Input& s) {
        const HRESULT hr = s.source.Open(s.kind, s.pid, cfg.microphoneId);
        HRESULT startHr = hr;
        if (SUCCEEDED(hr) && !paused) startHr = s.source.Start();
        if (SUCCEEDED(startHr)) {
            if (s.attempts > 0) log::Info(L"audio source " + s.Label() + L" recovered");
            s.attempts = 0;
            s.reported = false;
            return;
        }
        s.source.Close();
        ++s.attempts;
        if (s.app) {
            // An app that cannot be captured (protected, or exiting) is dropped after a few tries.
            log::Warn(L"audio: app " + s.key + L" could not be captured: " + HrToString(startHr));
            if (s.attempts >= 3) {
                s.closing = true;
                failedApps.insert(s.pid);
            }
        } else if (!s.reported) {
            s.reported = true;
            Notice(s.isMic() ? L"The microphone could not be opened (" + HrToString(startHr) + L"); recording without it."
                             : s.spec.name + L" audio could not be captured (" + HrToString(startHr) +
                                   L"); that track stays silent.");
        }
        s.retryAt = QpcNow100ns() + kTicksPerSecond * (1ll << std::min<uint32_t>(s.attempts, 4));
    }

    size_t NewMixerSource() {
        if (!freeMixerSources.empty()) {
            const size_t m = freeMixerSources.back();
            freeMixerSources.pop_back();
            mixer->ClearSource(m);
            return m;
        }
        return mixer->AddSource();
    }

    void ReleaseInput(size_t i) {
        Input& in = *inputs[i];
        if (in.app) seenOwners.clear();  // look at every session again (the app may come back)
        in.source.Close();
        mixer->ClearSource(in.mixerSource);
        freeMixerSources.push_back(in.mixerSource);
        inputs.erase(inputs.begin() + static_cast<ptrdiff_t>(i));
    }

    Input* AddApp(const std::wstring& key, const std::wstring& name, DWORD pid) {
        size_t apps = 0;
        for (const auto& in : inputs) apps += in->app ? 1 : 0;
        if (apps >= kMaxAppInputs) return nullptr;
        auto in = std::make_unique<Input>();
        in->app = true;
        in->key = key;
        in->name = name;
        in->pid = pid;
        in->kind = WasapiSource::Kind::ProcessLoopback;
        if (pid) in->process.reset(OpenProcess(SYNCHRONIZE, FALSE, pid));
        in->mixerSource = NewMixerSource();
        inputs.push_back(std::move(in));
        return inputs.back().get();
    }

    // Finds apps that play (or can play) sound and opens a capture client for each new one.
    void ScanApps() {
        if (!cfg.recordApps || cfg.synthetic || paused) return;
        const int64_t t0 = QpcNow100ns();
        const std::vector<AudioApp> found = FindAudioApps(cfg.processId, &seenOwners);
        for (const AudioApp& a : found) {
            bool known = false;
            for (const auto& in : inputs) known = known || (in->app && in->pid == a.pid && !in->closing);
            if (known || failedApps.contains(a.pid)) continue;
            Input* in = AddApp(a.key, a.name, a.pid);
            if (!in) {
                log::Warn(L"audio: too many apps; not capturing " + a.key);
                continue;
            }
            log::Info(L"audio: capturing app " + a.name + L" (" + a.key + L")");
            TryOpen(*in);
        }
        const int64_t ms = (QpcNow100ns() - t0) / 10'000;
        if (ms > 50) log::Info(L"audio: app scan took " + std::to_wstring(ms) + L" ms");
        // New sessions wake the thread at once (SessionWatcher); this periodic scan only catches
        // what notifications miss (a playback device added while recording).
        nextScan = QpcNow100ns() + 5 * kTicksPerSecond;
    }

    // Gives an app's input its track on its first sound: the app's existing track (another process
    // of the same app, or the app came back), a new one, or the shared "Other apps" track.
    void AssignTrack(Input& in) {
        int found = -1, overflow = -1;
        for (size_t t = 0; t < tracks.size(); ++t) {
            if (!tracks[t]->app) continue;
            if (tracks[t]->key.empty()) overflow = static_cast<int>(t);
            else if (IEquals(tracks[t]->key, in.key)) found = static_cast<int>(t);
        }
        if (found < 0 && appTracks >= kMaxAppTracks) found = overflow;
        if (found < 0) {
            auto t = std::make_unique<Track>();
            t->app = true;
            const bool shared = appTracks >= kMaxAppTracks;
            t->key = shared ? L"" : in.key;
            std::wstring name = shared ? L"Other apps" : in.name;
            // Two different programs can share a display name: keep track names unique.
            for (int n = 2;; ++n) {
                bool taken = false;
                for (const auto& o : tracks) taken = taken || IEquals(o->name, name);
                if (!taken) break;
                name = (shared ? std::wstring(L"Other apps") : in.name) + L" (" + std::to_wstring(n) + L")";
            }
            t->name = name;
            const size_t index = tracks.size();
            const Status st = t->encoder.Initialize(kSampleRate, kChannels, kAppTrackKbps * 1000, Output(1 + index));
            if (!st) {
                log::Warn(L"audio: no encoder for app track " + name + L": " + st.message);
                in.track = -2;  // never retried
                return;
            }
            t->open = true;
            {
                std::lock_guard lock(tracksMutex);
                tracks.push_back(std::move(t));
            }
            if (!shared) ++appTracks;
            if (cfg.onTrackAdded) cfg.onTrackAdded(1 + index, name, tracks[index]->encoder.AudioSpecificConfig());
            log::Info(L"audio: track " + std::to_wstring(1 + index) + L" for " + name);
            std::lock_guard lock(statsMutex);
            stats.appTracks = static_cast<uint32_t>(appTracks);
            found = static_cast<int>(index);
        }
        in.track = found;
    }

    void Run() {
        SetThreadName(L"LiteClip audio");
        ComInit com(COINIT_MULTITHREADED);
        // New audio sessions trigger an immediate app scan (registered on this MTA thread).
        SessionWatcher* sessions = nullptr;
        std::vector<ComPtr<IAudioSessionManager2>> managers;
        if (cfg.recordApps && !cfg.synthetic && enumerator) {
            sessions = new SessionWatcher(wake.get());
            ComPtr<IMMDeviceCollection> devices;
            UINT count = 0;
            if (SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices))) devices->GetCount(&count);
            for (UINT d = 0; d < count; ++d) {
                ComPtr<IMMDevice> dev;
                ComPtr<IAudioSessionManager2> mgr;
                ComPtr<IAudioSessionEnumerator> e;
                if (FAILED(devices->Item(d, &dev)) ||
                    FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                         reinterpret_cast<void**>(mgr.GetAddressOf()))))
                    continue;
                mgr->GetSessionEnumerator(&e);  // required before notifications are delivered
                if (SUCCEEDED(mgr->RegisterSessionNotification(sessions))) managers.push_back(mgr);
            }
        }
        ScanApps();

        std::vector<float> scratch, mixTmp, mix;
        std::vector<std::vector<float>> own, trackBufs;
        std::vector<int16_t> pcm;
        const int64_t latencyFrames = static_cast<int64_t>(kSampleRate) * kLatencyMs / 1000;
        while (!stop) {
            WaitForSingleObject(wake.get(), 10);
            if (stop) break;
            if (pauseChanged.exchange(false)) {
                // Pausing releases every audio client, so nothing is acquired while paused. Resuming
                // opens fresh clients: a per-process loopback stream that is stopped and started
                // again delivers no more data (found with integration test audio_pause_resume).
                // Apps are found again on resume; their tracks continue.
                for (size_t i = inputs.size(); i-- > 0;) {
                    Input& s = *inputs[i];
                    if (paused) {
                        if (s.app && !cfg.synthetic) ReleaseInput(i);
                        else s.source.Close();
                    } else {
                        s.attempts = 0;
                        s.retryAt = 0;  // reopened by the loop below
                    }
                }
                if (!paused) {
                    nextScan = 0;
                    seenOwners.clear();
                }
            }
            if (paused) continue;
            if (volumesChanged.exchange(false)) {
                std::lock_guard lock(volumesMutex);
                volumes = pendingVolumes;
            }

            if (watcher) {
                const bool render = watcher->renderChanged.exchange(false);
                const bool capture = watcher->captureChanged.exchange(false);
                for (auto& s : inputs) {
                    const bool reopen = (render && s->kind == WasapiSource::Kind::RenderLoopback) ||
                                        (capture && s->isMic() && cfg.microphoneId.empty());
                    if (!reopen) continue;
                    log::Info(L"default audio device changed; reopening " + s->Label());
                    s->source.Close();
                    s->attempts = 0;
                    s->retryAt = 0;
                }
                if (render) nextScan = 0;  // a new device may have sessions
            }
            const int64_t nowQpc = QpcNow100ns();
            if (sessions && sessions->created.exchange(false)) nextScan = 0;
            if (cfg.recordApps && nowQpc >= nextScan) ScanApps();

            for (size_t i = 0; i < inputs.size() && !cfg.synthetic; ++i) {
                Input& s = *inputs[i];
                if (s.closing) continue;
                if (s.app && s.process.valid() && WaitForSingleObject(s.process.get(), 0) == WAIT_OBJECT_0) {
                    log::Info(L"audio: app " + s.key + L" exited");
                    s.source.Close();
                    s.closing = true;
                    continue;
                }
                if (!s.source.IsOpen()) {
                    // Keep retrying with backoff (capped at 16 s) so an unplugged device that comes
                    // back, including a specific microphone, recovers during the session.
                    if (nowQpc >= s.retryAt) TryOpen(s);
                    continue;
                }
                const HRESULT hr = s.source.Read(*clock, scratch, [&](int64_t frame, const float* d, size_t n) {
                    mixer->Push(s.mixerSource, frame, d, n);
                });
                if (FAILED(hr)) {
                    log::Warn(L"audio source " + s.Label() + L" failed: " + HrToString(hr));
                    s.source.Close();
                    // Reopen soon (device change or invalidation), but never in a tight loop if
                    // the device opens and then fails again at once.
                    s.retryAt = QpcNow100ns() + kTicksPerSecond / 4;
                    std::lock_guard lock(statsMutex);
                    ++stats.restarts;
                }
            }

            const int64_t nowFrame = RescaleTicks(clock->Now(), kSampleRate);
            if (cfg.synthetic && nowFrame > syntheticPos) {
                const size_t n = static_cast<size_t>(nowFrame - syntheticPos);
                scratch.resize(n * kChannels);
                for (size_t i = 0; i < inputs.size(); ++i) {
                    cfg.synthetic(i, syntheticPos, scratch.data(), n);
                    mixer->Push(inputs[i]->mixerSource, syntheticPos, scratch.data(), n);
                }
                syntheticPos = nowFrame;
            }

            const int64_t until = nowFrame - latencyFrames;
            const int64_t start = mixer->Position();
            const size_t n = mixer->Pull(until, mixTmp, &own);
            if (n == 0) continue;
            const int64_t pts = TicksFromTimescale(start, kSampleRate);
            const size_t samples = n * kChannels;

            // Mix (apps at their saved levels) and each track's own audio (always at 100%).
            mix.assign(samples, 0.0f);
            for (auto& in : inputs) {
                const std::vector<float>& o = own[in->mixerSource];
                if (in->app && in->track == -1 && HasSound(o)) AssignTrack(*in);
                const float gain = in->app ? AppGain(volumes, in->key) : 1.0f;
                if (gain > 0)
                    for (size_t k = 0; k < samples; ++k) mix[k] += gain * o[k];
            }
            trackBufs.resize(tracks.size());
            for (size_t t = 0; t < tracks.size(); ++t) trackBufs[t].assign(samples, 0.0f);
            for (auto& in : inputs) {
                if (in->track < 0) continue;
                const std::vector<float>& o = own[in->mixerSource];
                std::vector<float>& dst = trackBufs[static_cast<size_t>(in->track)];
                for (size_t k = 0; k < samples; ++k) dst[k] += o[k];
            }
            // Source tracks first, the mix last: a clip ends where the mix ends, so every mix packet
            // the replay buffer holds already has its source packets (encoders output synchronously).
            pcm.resize(samples);
            HRESULT hr = S_OK;
            for (size_t t = 0; t < tracks.size(); ++t) {
                if (!tracks[t]->open) continue;
                FloatToPcm16(trackBufs[t].data(), pcm.data(), samples);
                hr = tracks[t]->encoder.Encode(pcm.data(), n, pts);
                if (FAILED(hr)) log::Warn(L"AAC encode failed (" + tracks[t]->name + L"): " + HrToString(hr));
            }
            FloatToPcm16(mix.data(), pcm.data(), samples);  // clamps
            hr = mixEncoder.Encode(pcm.data(), n, pts);
            if (FAILED(hr)) log::Warn(L"AAC encode failed (mix): " + HrToString(hr));
            // Apps that exited: their last audio is in this mix; release their clients now.
            for (size_t i = inputs.size(); i-- > 0;)
                if (inputs[i]->closing) ReleaseInput(i);

            std::lock_guard lock(statsMutex);
            stats.framesMixed += n;
            stats.gameSourceActive = cfg.synthetic != nullptr;
            stats.micActive = false;
            stats.appsCapturing = 0;
            stats.framesPadded = stats.framesDropped = 0;
            for (auto& in : inputs) {
                if (in->source.IsOpen()) {
                    if (in->app) ++stats.appsCapturing;
                    else (in->isMic() ? stats.micActive : stats.gameSourceActive) = true;
                }
                stats.framesPadded += mixer->Stats(in->mixerSource).framesPadded;
                stats.framesDropped += mixer->Stats(in->mixerSource).framesDropped;
            }
        }
        for (auto& s : inputs) s->source.Close();
        for (auto& m : managers) m->UnregisterSessionNotification(sessions);
        managers.clear();
        if (sessions) sessions->Release();
    }
};

AudioCapture::AudioCapture() : impl_(std::make_unique<Impl>()) {}
AudioCapture::~AudioCapture() { Stop(); }

Status AudioCapture::Start(const AudioCaptureConfig& cfg, std::shared_ptr<SessionClock> clock, PacketFn packets,
                           NoticeFn notice) {
    Impl& m = *impl_;
    const bool processLoopback = IsProcessLoopbackSupported();
    if (cfg.sources.empty() && !(cfg.recordApps && (processLoopback || cfg.synthetic)))
        return Status::Fail(E_INVALIDARG, L"No audio sources were requested.");
    m.cfg = cfg;
    if (!processLoopback && !cfg.synthetic) m.cfg.recordApps = false;  // the caller records "All audio" instead
    m.clock = std::move(clock);
    m.packets = std::move(packets);
    m.notice = std::move(notice);
    m.volumes = cfg.appVolumes;
    Status st = m.mixEncoder.Initialize(kSampleRate, kChannels, kMixBitrate, m.Output(0));
    if (!st) return st;

    m.tracks.clear();
    m.inputs.clear();
    m.freeMixerSources.clear();
    m.appTracks = 0;
    m.mixer = std::make_unique<AudioTimelineMixer>(kSampleRate, kChannels, 0);
    m.mixer->Reset(0);
    for (size_t i = 0; i < cfg.sources.size(); ++i) {
        auto in = std::make_unique<Impl::Input>();
        in->spec = cfg.sources[i];
        switch (in->spec.kind) {
            case AudioSourceKind::Game:
                in->kind = WasapiSource::Kind::ProcessLoopback;
                in->pid = cfg.processId;
                break;
            case AudioSourceKind::OtherApps:
                in->kind = processLoopback ? WasapiSource::Kind::ProcessExcludeLoopback : WasapiSource::Kind::RenderLoopback;
                in->pid = cfg.processId;
                break;
            case AudioSourceKind::System:
                // Everything except LiteClip itself (its clip preview must not end up in clips).
                in->kind = processLoopback ? WasapiSource::Kind::ProcessExcludeLoopback : WasapiSource::Kind::RenderLoopback;
                in->pid = GetCurrentProcessId();
                break;
            case AudioSourceKind::Microphone:
                in->kind = WasapiSource::Kind::Microphone;
                break;
        }
        auto track = std::make_unique<Impl::Track>();
        track->name = in->spec.name;
        st = track->encoder.Initialize(kSampleRate, kChannels, kSourceTrackBitrate, m.Output(1 + i));
        if (!st) {
            m.mixEncoder.Shutdown();
            for (auto& t : m.tracks) t->encoder.Shutdown();
            m.tracks.clear();
            m.inputs.clear();
            return st;
        }
        track->open = true;
        in->track = static_cast<int>(i);
        in->mixerSource = m.mixer->AddSource();
        m.tracks.push_back(std::move(track));
        m.inputs.push_back(std::move(in));
    }
    // Tests: apps present from the start, generated by cfg.synthetic.
    for (const auto& a : cfg.syntheticApps) m.AddApp(a.key, a.name, 0);
    m.syntheticPos = 0;
    m.nextScan = 0;

    if (!cfg.synthetic) {
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&m.enumerator)))) {
            m.watcher = new DeviceWatcher();
            if (FAILED(m.enumerator->RegisterEndpointNotificationCallback(m.watcher))) {
                m.watcher->Release();
                m.watcher = nullptr;
            }
        }
        // Open synchronously so the first failure is reported at session start. Apps are found by
        // the audio thread right after it starts.
        for (auto& in : m.inputs) m.TryOpen(*in);
    }
    m.stop = false;
    m.thread = std::thread([this] { impl_->Run(); });
    return Status::Ok();
}

void AudioCapture::Pause() {
    impl_->paused = true;
    impl_->pauseChanged = true;
    SetEvent(impl_->wake.get());
}

void AudioCapture::Resume() {
    impl_->paused = false;
    impl_->pauseChanged = true;
    SetEvent(impl_->wake.get());
}

void AudioCapture::SetAppVolumes(std::vector<AppVolume> volumes) {
    {
        std::lock_guard lock(impl_->volumesMutex);
        impl_->pendingVolumes = std::move(volumes);
    }
    impl_->volumesChanged = true;
}

void AudioCapture::Stop() {
    Impl& m = *impl_;
    m.stop = true;
    SetEvent(m.wake.get());
    if (m.thread.joinable()) m.thread.join();
    for (auto& s : m.inputs) s->source.Close();
    m.inputs.clear();
    if (m.watcher) {
        if (m.enumerator) m.enumerator->UnregisterEndpointNotificationCallback(m.watcher);
        m.watcher->Release();
        m.watcher = nullptr;
    }
    m.enumerator.Reset();
    m.mixEncoder.Shutdown();
    for (auto& t : m.tracks) t->encoder.Shutdown();
}

std::vector<uint8_t> AudioCapture::AudioSpecificConfig(size_t track) const {
    if (track == 0) return impl_->mixEncoder.AudioSpecificConfig();
    std::lock_guard lock(impl_->tracksMutex);
    if (track - 1 < impl_->tracks.size()) return impl_->tracks[track - 1]->encoder.AudioSpecificConfig();
    return {};
}

size_t AudioCapture::TrackCount() const {
    std::lock_guard lock(impl_->tracksMutex);
    return impl_->tracks.size() + 1;
}

AudioCaptureStats AudioCapture::Stats() const {
    std::lock_guard lock(impl_->statsMutex);
    return impl_->stats;
}

}  // namespace lc
