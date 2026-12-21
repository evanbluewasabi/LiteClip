// Integration tests: the real capture/encode/buffer/export pipeline on this machine's GPU.
// Usage: liteclip_integration <test-name>
// Prints measured values, then "RESULT PASS" or "RESULT FAIL"; exit code 0 only on PASS.

#include "app/Controller.h"
#include "audio/AudioApps.h"
#include "audio/AudioDevices.h"
#include "buffer/ByteStore.h"
#include "capture/D3DContext.h"
#include "capture/VideoScaler.h"
#include "common/MediaProbe.h"
#include "common/TestWindow.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "core/Util.h"
#include "edit/ClipDecoders.h"
#include "edit/ClipInfo.h"
#include "edit/ClipRender.h"
#include "edit/EditModel.h"
#include "encode/VideoEncoder.h"
#include "export/ClipExporter.h"
#include "media/MediaTime.h"
#include "media/Mp4Inspect.h"
#include "session/CaptureSession.h"
#include "res/resource.h"
#include "ui/Toast.h"

#include <commctrl.h>
#include <d3d11.h>
#include <psapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <thread>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <numeric>
#include <set>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace lc;
using namespace lctest;

namespace {

int g_failures = 0;

bool Check(bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
    if (!ok) ++g_failures;
    return ok;
}

std::string N(std::wstring_view w) { return WideToUtf8(w); }

std::string Fmt(const char* f, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, f);
    vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return buf;
}

std::wstring TempDir(const wchar_t* name) {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring dir = std::wstring(tmp) + L"liteclip-it\\" + name;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    return dir;
}

uint64_t PrivateBytes() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));
    return pmc.PrivateUsage;
}

double Sec(int64_t ticks) { return static_cast<double>(ticks) / kTicksPerSecond; }

// ---------------------------------------------------------------------------------------------
// Synthetic content

// Video: background color chosen by `color(sessionTime)`; full-frame white flash for 50 ms at
// 0.5 s past every whole second (shared with the audio beep below).
struct SyntheticPainter {
    std::function<std::array<float, 4>(int64_t)> color;
    bool flashes = true;
    std::map<ID3D11Texture2D*, ComPtr<ID3D11RenderTargetView>> rtvs;

    void operator()(ID3D11DeviceContext* ctx, ID3D11Texture2D* tex, int64_t t) {
        auto& rtv = rtvs[tex];
        if (!rtv) {
            ComPtr<ID3D11Device> dev;
            ctx->GetDevice(&dev);
            dev->CreateRenderTargetView(tex, nullptr, &rtv);
        }
        const int64_t inSecond = t % kTicksPerSecond;
        const bool flash = flashes && inSecond >= kTicksPerSecond / 2 && inSecond < kTicksPerSecond / 2 + 500000;
        std::array<float, 4> c = flash ? std::array<float, 4>{1, 1, 1, 1}
                                       : (color ? color(t) : std::array<float, 4>{0.05f, 0.08f, 0.2f, 1});
        ctx->ClearRenderTargetView(rtv.Get(), c.data());
    }
};

// Audio: 1 kHz beep, 50 ms, at 0.5 s past every whole second of session time.
void BeepGenerator(int64_t frame, float* out, size_t frames) {
    for (size_t i = 0; i < frames; ++i) {
        const int64_t f = frame + static_cast<int64_t>(i);
        const int64_t inSecond = f % 48000;
        float v = 0;
        if (inSecond >= 24000 && inSecond < 24000 + 2400) v = 0.5f * (float)std::sin(2.0 * 3.14159265358979 * 1000.0 * f / 48000.0);
        out[i * 2] = v;
        out[i * 2 + 1] = v;
    }
}

SessionConfig SyntheticConfig(uint32_t srcW, uint32_t srcH, uint32_t outW, uint32_t outH, uint32_t fps,
                              uint32_t replaySeconds, bool audio, std::shared_ptr<SyntheticPainter> painter) {
    SessionConfig sc;
    sc.target = SessionConfig::Target::Synthetic;
    sc.syntheticWidth = srcW;
    sc.syntheticHeight = srcH;
    sc.width = outW;
    sc.height = outH;
    sc.fps = fps;
    sc.bitrateKbps = 15000;
    sc.replaySeconds = replaySeconds;
    sc.audioEnabled = audio;
    if (audio) {
        sc.audio.synthetic = [](size_t, int64_t f, float* o, size_t n) { BeepGenerator(f, o, n); };
        sc.audio.sources = {{AudioSourceKind::Game, L"Game"}};
    }
    sc.syntheticVideo = [painter](ID3D11DeviceContext* c, ID3D11Texture2D* t, int64_t time) { (*painter)(c, t, time); };
    return sc;
}

struct RunningSession {
    std::unique_ptr<CaptureSession> session;
    std::vector<std::wstring> notices;
    std::vector<std::wstring> errors;
    std::mutex m;
};

bool StartSession(const SessionConfig& sc, RunningSession* rs) {
    const Status st = CaptureSession::Create(
        sc,
        [rs](HRESULT hr, const std::wstring& msg) {
            std::lock_guard l(rs->m);
            rs->errors.push_back(msg + L" " + HrToString(hr));
        },
        [rs](const std::wstring& msg) {
            std::lock_guard l(rs->m);
            rs->notices.push_back(msg);
        },
        [] {}, &rs->session);
    if (!st) {
        std::printf("  session start failed: %s (%s)\n", N(st.message).c_str(), N(HrToString(st.hr)).c_str());
        return false;
    }
    return true;
}

ExportResult ExportNow(CaptureSession& s, double seconds, const std::wstring& dir, const std::wstring& name,
                       ClipSnapshot* snapOut = nullptr) {
    ExportRequest req;
    req.buffer = s.Buffer();
    if (!req.buffer->Snapshot(static_cast<int64_t>(seconds * kTicksPerSecond), &req.snapshot)) {
        ExportResult r;
        r.message = L"snapshot failed";
        return r;
    }
    if (snapOut) *snapOut = req.snapshot;
    req.directory = dir;
    req.baseName = name;
    GetLocalTime(&req.localTime);
    return WriteClip(req);
}

const mp4::InspectTrack* FindTrack(const mp4::InspectResult& r, const char* handler) {
    for (const auto& t : r.tracks)
        if (t.handler == handler) return &t;
    return nullptr;
}

bool Near(int a, int b, int tol) { return std::abs(a - b) <= tol; }
bool ColorNear(const std::array<uint8_t, 3>& c, int r, int g, int b, int tol = 40) {
    return Near(c[0], r, tol) && Near(c[1], g, tol) && Near(c[2], b, tol);
}
std::string ColorStr(const std::array<uint8_t, 3>& c) { return Fmt("(%d,%d,%d)", c[0], c[1], c[2]); }

// ---------------------------------------------------------------------------------------------
// Tests

bool TestEncoderDetect() {
    std::shared_ptr<D3DContext> d3d;
    const Status st = D3DContext::Create(&d3d);
    Check(st.ok(), "D3D11 device created");
    if (!st) return false;
    std::printf("  adapter: %s (vendor 0x%04X)\n", N(d3d->AdapterName()).c_str(), d3d->VendorId());
    const auto encoders = EnumerateH264Encoders(d3d->AdapterLuid());
    bool anyHw = false;
    for (const auto& e : encoders) {
        std::printf("  encoder: %s [%s]\n", N(e.name).c_str(), e.hardware ? "hardware" : "software");
        anyHw |= e.hardware;
    }
    Check(anyHw, "a hardware H.264 encoder is enumerated for the adapter");
    VideoEncoder enc;
    VideoEncoderConfig cfg;  // defaults: 1080p60 15 Mbps, software not allowed
    const Status es = enc.Initialize(d3d, cfg, [](const uint8_t*, size_t, int64_t, int64_t, bool) {});
    Check(es.ok(), "default encoder initializes" + (es.ok() ? std::string() : ": " + N(es.message)));
    if (!es) return false;
    std::printf("  selected: %s\n", N(enc.Name()).c_str());
    Check(enc.IsHardware(), "selected encoder is hardware");
    if (d3d->VendorId() == 0x10DE) Check(IContains(enc.Name(), L"NVIDIA"), "NVIDIA GPU uses the NVIDIA encoder (NVENC)");
    enc.Shutdown();
    return g_failures == 0;
}

bool TestPipeline() {
    const std::wstring dir = TempDir(L"pipeline");
    // A: 1440p synthetic source scaled to 1080p60 with audio.
    {
        auto painter = std::make_shared<SyntheticPainter>();
        SessionConfig sc = SyntheticConfig(2560, 1440, 1920, 1080, 60, 10, true, painter);
        RunningSession rs;
        if (!StartSession(sc, &rs)) return false;
        Sleep(12500);
        const SessionStats st = rs.session->Stats();
        std::printf("  encoder %s, frames %llu, dropped %llu, audio packets %llu\n", N(st.encoderName).c_str(),
                    static_cast<unsigned long long>(st.framesEncoded), static_cast<unsigned long long>(st.framesDropped),
                    static_cast<unsigned long long>(st.audio.packetsEncoded));
        Check(st.hardwareEncoder, "hardware encoder in use");
        Check(st.framesDropped <= st.framesEncoded / 100, "dropped frames under 1%");
        ClipSnapshot snap;
        const ExportResult er = ExportNow(*rs.session, 10.0, dir, L"Pipeline", &snap);
        rs.session->Stop();
        const double span = Sec(snap.presentationEnd - snap.presentationStart);
        std::printf("  clip span %.3f s (10 s requested + %.3f s back to the keyframe), %zu video packets\n", span,
                    span - 10.0, snap.videoPackets.size());
        Check(span >= 10.0 && span < 11.0, "clip covers the request and starts at most one GOP earlier");
        Check(er.ok, "clip exported: " + N(er.ok ? er.path : er.message));
        if (!er.ok) return false;
        std::printf("  export: %.1f MB in %.0f ms\n", er.bytes / 1048576.0, er.elapsedMs);
        const auto info = mp4::InspectMp4File(er.path);
        Check(info.ok && info.moovBeforeMdat, "MP4 structure valid, fast-start layout");
        const auto* v = FindTrack(info, "vide");
        const auto* a = FindTrack(info, "soun");
        Check(v && v->codec == "avc1" && v->firstSampleIsSync, "H.264 track starts with a keyframe");
        Check(v && v->syncSampleCount >= 10, Fmt("keyframe every second (%u sync samples)", v ? v->syncSampleCount : 0));
        Check(a && a->codec == "mp4a" && a->sampleRate == 48000 && a->channels == 2, "AAC 48 kHz stereo track");
        // Audio tracks: the mix first (enabled, played by every player), then each source,
        // disabled, named for the editor.
        std::vector<const mp4::InspectTrack*> audioTracks;
        for (const auto& t : info.tracks)
            if (t.handler == "soun") audioTracks.push_back(&t);
        Check(audioTracks.size() == 2 && audioTracks[0]->name == "Mix" && audioTracks[0]->enabled &&
                  audioTracks[1]->name == "Game" && !audioTracks[1]->enabled,
              Fmt("audio tracks: enabled mix + disabled per-source track (%zu tracks)", audioTracks.size()));
        Check(audioTracks.size() == 2 && audioTracks[0]->sampleCount == audioTracks[1]->sampleCount,
              "source track covers the same time as the mix");
        const int movieMs = static_cast<int>(info.movieDuration * 1000 / std::max(1u, info.movieTimescale));
        Check(Near(movieMs, static_cast<int>(span * 1000 + 0.5), 25), Fmt("movie duration %d ms matches the clip span", movieMs));
        const ProbeResult pr = ProbeMedia(er.path);
        Check(pr.ok, "Media Foundation decodes the clip" + (pr.ok ? std::string() : ": " + N(pr.error)));
        if (!pr.ok) return false;
        size_t shown = 0;
        for (int64_t ts : pr.videoTimestamps)
            if (ts >= 0) ++shown;
        std::printf("  decoded: %ux%u @ %.2f fps, %zu frames (%zu at t>=0), first ts %.3f s, duration %.3f s, audio %llu frames @ %u Hz\n",
                    pr.width, pr.height, pr.frameRate, pr.videoTimestamps.size(), shown,
                    pr.videoTimestamps.empty() ? 0.0 : Sec(pr.videoTimestamps.front()), Sec(pr.durationHns),
                    static_cast<unsigned long long>(pr.audioFrames), pr.sampleRate);
        Check(pr.width == 1920 && pr.height == 1080, "decoded resolution 1920x1080");
        Check(std::fabs(pr.frameRate - 60.0) < 0.5, "frame rate 60");
        Check(std::fabs(Sec(pr.durationHns) - span) < 0.03, "reported duration matches the clip span");
        Check(shown == snap.videoPackets.size(), Fmt("every buffered frame is presented (%zu of %zu)", shown, snap.videoPackets.size()));
        Check(pr.videoTimestamps.size() > 1 && std::fabs(Sec(pr.videoTimestamps.back()) - (span - 1.0 / 60)) < 0.02,
              "last frame presented at the end of the clip");
        Check(pr.hasAudio && std::fabs(pr.audioFrames / 48000.0 - span) < 0.1, "decoded audio covers the clip");
    }
    // B: 4:3 source into a 16:9 frame is pillarboxed, never stretched.
    {
        auto painter = std::make_shared<SyntheticPainter>();
        painter->flashes = false;
        painter->color = [](int64_t) { return std::array<float, 4>{0.1f, 0.8f, 0.2f, 1}; };
        SessionConfig sc = SyntheticConfig(1600, 1200, 1280, 720, 30, 5, false, painter);
        RunningSession rs;
        if (!StartSession(sc, &rs)) return false;
        Sleep(3000);
        const ExportResult er = ExportNow(*rs.session, 2.0, dir, L"Pillarbox");
        rs.session->Stop();
        Check(er.ok, "pillarbox clip exported");
        if (!er.ok) return false;
        ProbeOptions po;
        po.decodeAudio = false;
        po.samplePoints = {{0.5, 0.5}, {0.05, 0.5}, {0.95, 0.5}};
        const ProbeResult pr = ProbeMedia(er.path, po);
        Check(pr.ok && !pr.colors.empty(), "pillarbox clip decodes");
        if (!pr.ok || pr.colors.empty()) return false;
        const auto& last = pr.colors.back();
        std::printf("  center %s, left bar %s, right bar %s\n", ColorStr(last[0]).c_str(), ColorStr(last[1]).c_str(),
                    ColorStr(last[2]).c_str());
        Check(ColorNear(last[0], 26, 204, 51, 45), "content in the center");
        Check(ColorNear(last[1], 0, 0, 0, 24) && ColorNear(last[2], 0, 0, 0, 24), "black bars left and right");
    }
    return g_failures == 0;
}

bool TestAvSync() {
    const std::wstring dir = TempDir(L"avsync");
    auto painter = std::make_shared<SyntheticPainter>();
    SessionConfig sc = SyntheticConfig(1920, 1080, 1920, 1080, 60, 10, true, painter);
    RunningSession rs;
    if (!StartSession(sc, &rs)) return false;
    Sleep(12300);
    const ExportResult er = ExportNow(*rs.session, 10.0, dir, L"AvSync");
    rs.session->Stop();
    Check(er.ok, "clip exported");
    if (!er.ok) return false;
    const ProbeResult pr = ProbeMedia(er.path);
    Check(pr.ok && pr.hasAudio, "clip decodes with audio");
    if (!pr.ok) return false;
    const auto flashes = FlashOnsets(pr);
    const auto beeps = BeepOnsets(pr);
    std::printf("  flashes %zu, beeps %zu, first audio ts %.4f s, first video ts %.4f s\n", flashes.size(), beeps.size(),
                Sec(pr.firstAudioTs), pr.videoTimestamps.empty() ? 0.0 : Sec(pr.videoTimestamps.front()));
    Check(flashes.size() >= 8 && beeps.size() >= 8, "at least 8 flashes and beeps detected");
    std::vector<double> offsets;
    for (int64_t f : flashes) {
        int64_t best = INT64_MAX;
        for (int64_t b : beeps)
            if (std::llabs(b - f) < std::llabs(best)) best = b - f;
        if (std::llabs(best) < kTicksPerSecond / 4) offsets.push_back(best / 10000.0);
    }
    if (offsets.empty()) {
        Check(false, "flash/beep pairs found");
        return false;
    }
    double maxAbs = 0, sum = 0;
    for (double o : offsets) {
        maxAbs = std::max(maxAbs, std::fabs(o));
        sum += o;
    }
    std::printf("  A/V offset (audio minus video) over %zu pairs: mean %+.1f ms, max |offset| %.1f ms\n", offsets.size(),
                sum / offsets.size(), maxAbs);
    for (double o : offsets) std::printf("    %+.1f ms\n", o);
    Check(offsets.size() >= 8, "8 or more matched pairs");
    Check(maxAbs <= 25.0, Fmt("max |offset| %.1f ms <= 25 ms", maxAbs));
    return g_failures == 0;
}

bool TestCaptureReal() {
    const std::wstring dir = TempDir(L"capture");
    // A: window capture is cropped to the client area and follows live content.
    {
        TestWindow w;
        if (!w.Create(120, 120, 854, 480, RGB(220, 30, 30), RGB(30, 60, 220), true)) {
            Check(false, "test window created");
            return false;
        }
        SessionConfig sc;
        sc.target = SessionConfig::Target::Window;
        sc.window = w.Hwnd();
        sc.width = 854;
        sc.height = 480;
        sc.fps = 30;
        sc.bitrateKbps = 8000;
        sc.replaySeconds = 5;
        RunningSession rs;
        if (!StartSession(sc, &rs)) return false;
        Sleep(1800);
        w.SetColors(RGB(30, 200, 60), RGB(230, 210, 40));
        Sleep(1800);
        const SessionStats st = rs.session->Stats();
        std::printf("  window capture: %llu source frames, content %ldx%ld\n",
                    static_cast<unsigned long long>(st.sourceFrames), st.sourceSize.cx, st.sourceSize.cy);
        const ExportResult er = ExportNow(*rs.session, 4.0, dir, L"Window");
        rs.session->Stop();
        w.Close();
        Check(er.ok, "window clip exported");
        if (!er.ok) return false;
        ProbeOptions po;
        po.decodeAudio = false;
        po.samplePoints = {{0.01, 0.01}, {0.25, 0.5}, {0.75, 0.5}, {0.99, 0.99}};
        const ProbeResult pr = ProbeMedia(er.path, po);
        Check(pr.ok && pr.colors.size() > 10, "window clip decodes");
        if (!pr.ok || pr.colors.size() <= 10) return false;
        const auto& first = pr.colors[pr.colors.size() / 6];
        const auto& last = pr.colors.back();
        std::printf("  early: TL %s L %s R %s BR %s\n", ColorStr(first[0]).c_str(), ColorStr(first[1]).c_str(),
                    ColorStr(first[2]).c_str(), ColorStr(first[3]).c_str());
        std::printf("  late:  TL %s L %s R %s BR %s\n", ColorStr(last[0]).c_str(), ColorStr(last[1]).c_str(),
                    ColorStr(last[2]).c_str(), ColorStr(last[3]).c_str());
        Check(ColorNear(first[1], 220, 30, 30) && ColorNear(first[2], 30, 60, 220), "early frames show red|blue client");
        Check(ColorNear(first[0], 220, 30, 30), "top-left pixel is client content (no title bar or border)");
        Check(ColorNear(first[3], 30, 60, 220), "bottom-right pixel is client content (no border)");
        Check(ColorNear(last[1], 30, 200, 60) && ColorNear(last[2], 230, 210, 40), "late frames show the updated colors");
    }
    // B: monitor capture shows what is on screen.
    {
        MONITORINFO mi{sizeof(mi)};
        HMONITOR mon = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
        GetMonitorInfoW(mon, &mi);
        TestWindow w;
        if (!w.Create(mi.rcMonitor.left + 300, mi.rcMonitor.top + 250, 640, 400, RGB(200, 40, 200), RGB(200, 40, 200), true)) {
            Check(false, "test window created");
            return false;
        }
        SessionConfig sc;
        sc.target = SessionConfig::Target::Monitor;
        sc.monitor = mon;
        sc.width = 1280;
        sc.height = 720;
        sc.fps = 30;
        sc.bitrateKbps = 8000;
        sc.replaySeconds = 5;
        RunningSession rs;
        if (!StartSession(sc, &rs)) return false;
        Sleep(3000);
        const ExportResult er = ExportNow(*rs.session, 2.0, dir, L"Monitor");
        rs.session->Stop();
        const RECT client = w.ClientRectOnScreen();
        w.Close();
        Check(er.ok, "monitor clip exported");
        if (!er.ok) return false;
        const int monW = mi.rcMonitor.right - mi.rcMonitor.left, monH = mi.rcMonitor.bottom - mi.rcMonitor.top;
        const RECT fit = VideoScaler::FitRect(static_cast<uint32_t>(monW), static_cast<uint32_t>(monH), 1280, 720);
        const double cx = (client.left + client.right) / 2.0 - mi.rcMonitor.left;
        const double cy = (client.top + client.bottom) / 2.0 - mi.rcMonitor.top;
        const double ox = fit.left + cx * (fit.right - fit.left) / monW;
        const double oy = fit.top + cy * (fit.bottom - fit.top) / monH;
        ProbeOptions po;
        po.decodeAudio = false;
        po.samplePoints = {{ox / 1280.0, oy / 720.0}};
        const ProbeResult pr = ProbeMedia(er.path, po);
        Check(pr.ok && !pr.colors.empty(), "monitor clip decodes");
        if (!pr.ok || pr.colors.empty()) return false;
        std::printf("  monitor %dx%d, window center maps to (%.0f, %.0f) = %s\n", monW, monH, ox, oy,
                    ColorStr(pr.colors.back()[0]).c_str());
        Check(ColorNear(pr.colors.back()[0], 200, 40, 200, 45), "the on-screen window appears at its position");
        std::error_code ec;
        std::filesystem::remove(er.path, ec);  // contains the user's screen: not kept
    }
    // C: a window that excludes itself from capture is respected.
    {
        TestWindow w;
        if (!w.Create(200, 200, 640, 360, RGB(10, 10, 10), RGB(10, 10, 10), false)) return false;
        SetWindowDisplayAffinity(w.Hwnd(), WDA_EXCLUDEFROMCAPTURE);
        SessionConfig sc;
        sc.target = SessionConfig::Target::Window;
        sc.window = w.Hwnd();
        sc.width = 854;
        sc.height = 480;
        sc.fps = 30;
        sc.replaySeconds = 5;
        std::unique_ptr<CaptureSession> s;
        const Status st = CaptureSession::Create(sc, nullptr, nullptr, nullptr, &s);
        w.Close();
        std::printf("  protected window: %s\n", st.ok() ? "capture started" : N(st.message).c_str());
        Check(!st.ok() && IContains(st.message, L"blocks screen capture"), "capture of a protected window is refused");
    }
    return g_failures == 0;
}

std::array<float, 4> SecondColor(int64_t t) {
    // Distinct color per whole second (cycled), used to check which second a frame is from.
    static const std::array<float, 4> kColors[] = {{0.9f, 0.1f, 0.1f, 1}, {0.1f, 0.9f, 0.1f, 1}, {0.1f, 0.1f, 0.9f, 1},
                                                   {0.9f, 0.9f, 0.1f, 1}, {0.1f, 0.9f, 0.9f, 1}, {0.9f, 0.1f, 0.9f, 1}};
    return kColors[(t / kTicksPerSecond) % 6];
}

bool TestExportConcurrent() {
    const std::wstring dir = TempDir(L"concurrent");
    auto painter = std::make_shared<SyntheticPainter>();
    painter->flashes = false;
    painter->color = SecondColor;
    SessionConfig sc = SyntheticConfig(1920, 1080, 1920, 1080, 60, 8, true, painter);
    RunningSession rs;
    if (!StartSession(sc, &rs)) return false;

    std::mutex m;
    std::vector<ExportResult> results;
    ClipExporter exporter([&](const ExportResult& r) {
        std::lock_guard l(m);
        results.push_back(r);
    });
    Sleep(10300);
    const uint64_t droppedBefore = rs.session->Stats().framesDropped;
    std::vector<ClipSnapshot> snaps;
    for (int i = 0; i < 2; ++i) {
        ExportRequest req;
        req.buffer = rs.session->Buffer();
        if (!req.buffer->Snapshot(5 * kTicksPerSecond, &req.snapshot)) {
            Check(false, "snapshot");
            return false;
        }
        snaps.push_back(req.snapshot);
        req.directory = dir;
        req.baseName = L"Concurrent";
        GetLocalTime(&req.localTime);
        Check(exporter.Enqueue(std::move(req)), Fmt("export %d queued while buffering", i + 1));
        Sleep(1300);
    }
    Sleep(3000);
    const SessionStats st = rs.session->Stats();
    ClipSnapshot all;
    const bool haveAll = rs.session->Buffer()->Snapshot(60 * kTicksPerSecond, &all);
    rs.session->Stop();
    exporter.Shutdown(30000);
    std::printf("  frames encoded %llu, dropped before exports %llu, after %llu\n",
                static_cast<unsigned long long>(st.framesEncoded), static_cast<unsigned long long>(droppedBefore),
                static_cast<unsigned long long>(st.framesDropped));
    Check(st.framesDropped <= droppedBefore + 2, "buffering continued during exports (no frame-drop spike)");
    // No PTS gaps: every consecutive video frame is exactly one frame period apart.
    if (haveAll) {
        size_t gaps = 0;
        for (size_t i = 1; i < all.videoPackets.size(); ++i) {
            const int64_t d = all.videoPackets[i].pts - all.videoPackets[i - 1].pts;
            if (d < 166666 || d > 166667) ++gaps;
        }
        std::printf("  buffered frames %zu, timestamp gaps %zu\n", all.videoPackets.size(), gaps);
        Check(gaps == 0, "no timestamp gaps in the buffer");
    }
    Check(results.size() == 2, "both exports completed");
    for (size_t i = 0; i < results.size() && i < snaps.size(); ++i) {
        const auto& r = results[i];
        Check(r.ok, "export " + std::to_string(i + 1) + ": " + N(r.ok ? r.path : r.message));
        if (!r.ok) continue;
        const auto info = mp4::InspectMp4File(r.path);
        const auto* v = FindTrack(info, "vide");
        Check(info.ok && v && v->firstSampleIsSync, "clip starts on a keyframe");
        Check(v && v->editMediaTime == 0, "video is not trimmed by an edit list (plays the same in every player)");
        const double span = Sec(snaps[i].presentationEnd - snaps[i].presentationStart);
        const int movieMs = static_cast<int>(info.movieDuration * 1000 / std::max(1u, info.movieTimescale));
        std::printf("  clip %zu: duration %d ms, span %.3f s (5 s requested)\n", i + 1, movieMs, span);
        Check(span >= 5.0 && span < 6.0, "clip covers the 5 s request plus at most one GOP");
        Check(Near(movieMs, static_cast<int>(span * 1000 + 0.5), 25), "movie duration matches the span");
        // The first presented frame must come from the requested start second.
        ProbeOptions po;
        po.decodeAudio = false;
        const ProbeResult pr = ProbeMedia(r.path, po);
        if (!pr.ok) {
            Check(false, "clip decodes");
            continue;
        }
        size_t firstShown = 0;
        while (firstShown < pr.videoTimestamps.size() && pr.videoTimestamps[firstShown] < 0) ++firstShown;
        if (firstShown < pr.colors.size()) {
            const auto expect = SecondColor(snaps[i].presentationStart);
            const auto& c = pr.colors[firstShown][0];
            std::printf("  clip %zu first presented frame (ts %.3f s) color %s, expected second color (%d,%d,%d)\n", i + 1,
                        Sec(pr.videoTimestamps[firstShown]), ColorStr(c).c_str(), int(expect[0] * 255),
                        int(expect[1] * 255), int(expect[2] * 255));
            Check(ColorNear(c, int(expect[0] * 255), int(expect[1] * 255), int(expect[2] * 255), 50),
                  "first presented frame is the keyframe the clip starts at");
            Check(pr.videoTimestamps[firstShown] < 20000, "first frame presented at time 0");
        }
    }
    return g_failures == 0;
}

bool SoakOne(const wchar_t* label, ResolutionPreset preset, uint32_t kbps) {
    BufferRequest req;
    req.videoKbps = kbps;
    req.replaySeconds = 60;
    req.resolution = preset;
    const BufferPlan plan = PlanBuffer(req);
    auto buffer = ReplayBuffer::Create(MemoryByteStore::Create(plan.ringBytes), plan.maxPackets, 60 * kTicksPerSecond);
    const int64_t dur = FrameTime(1, 60);
    const size_t avg = kbps * 1000 / 8 / 60;
    std::vector<uint8_t> pframe(avg * 9 / 10, 0x33), iframe(avg * 6, 0x44);
    std::vector<uint8_t> apkt(192000 / 8 * 1024 / 48000, 0x55);
    const int64_t total = 8LL * 3600 * 60;  // 8 hours of frames
    uint64_t warm = 0, peakPrivate = 0, maxUsed = 0, maxPackets = 0;
    int64_t audioPts = 0;
    for (int64_t i = 0; i < total; ++i) {
        const bool key = i % 60 == 0;
        const auto& p = key ? iframe : pframe;
        buffer->Append(StreamKind::Video, p.data(), p.size(), FrameTime(i, 60), dur, key);
        while (audioPts < FrameTime(i + 1, 60)) {
            buffer->Append(StreamKind::Audio, apkt.data(), apkt.size(), audioPts, 213333, false);
            audioPts += 213333;
        }
        if (i == 120 * 60) warm = PrivateBytes();
        if (i % 36000 == 0) {
            const auto st = buffer->Stats();
            maxUsed = std::max(maxUsed, st.usedBytes);
            maxPackets = std::max<uint64_t>(maxPackets, st.packets);
            peakPrivate = std::max(peakPrivate, PrivateBytes());
        }
    }
    const auto st = buffer->Stats();
    const uint64_t endPrivate = PrivateBytes();
    std::printf("  %s: ring %llu MB, max used %llu MB, max packets %llu/%u, forced evictions %llu, private after warm-up "
                "%llu MB -> end %llu MB (peak %llu MB), available %.1f s\n",
                N(label).c_str(), static_cast<unsigned long long>(plan.ringBytes >> 20),
                static_cast<unsigned long long>(maxUsed >> 20), static_cast<unsigned long long>(maxPackets), plan.maxPackets,
                static_cast<unsigned long long>(st.forcedEvictions), static_cast<unsigned long long>(warm >> 20),
                static_cast<unsigned long long>(endPrivate >> 20), static_cast<unsigned long long>(peakPrivate >> 20),
                Sec(st.availableDuration));
    Check(maxUsed <= plan.ringBytes, N(label) + ": bytes bounded by the ring");
    Check(maxPackets <= plan.maxPackets, N(label) + ": packet index bounded");
    Check(st.forcedEvictions == 0, N(label) + ": planned capacity holds the full duration (no forced evictions)");
    Check(st.availableDuration == 60 * kTicksPerSecond, N(label) + ": full 60 s available after 8 h");
    Check(endPrivate <= warm + 4 * 1024 * 1024, N(label) + ": private memory flat after warm-up (< 4 MB growth)");
    return true;
}

bool TestBufferSoak() {
    SoakOne(L"1080p60 15 Mbps", ResolutionPreset::P1080, 15000);
    SoakOne(L"2160p60 50 Mbps", ResolutionPreset::P2160, 50000);
    return g_failures == 0;
}

bool WaitFor(const std::function<bool()>& cond, DWORD ms) {
    const ULONGLONG end = GetTickCount64() + ms;
    while (GetTickCount64() < end) {
        if (cond()) return true;
        Sleep(50);
    }
    return cond();
}

size_t CountBufferFiles(const std::wstring& dir) {
    size_t n = 0;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
        const std::wstring name = e.path().filename().wstring();
        if (IStartsWith(name, L"lcb")) ++n;
    }
    return n;
}

bool TestBudgetDiskSoftware() {
    const std::wstring dataDir = TempDir(L"budget-data");
    const std::wstring clips = TempDir(L"budget-clips");
    SetDataDirectoryOverride(dataDir);
    // A: an over-budget memory configuration is refused with an explanation.
    Config cfg;
    cfg.mode = CaptureMode::Desktop;
    cfg.resolution = ResolutionPreset::P2160;
    cfg.replaySeconds = 240;
    cfg.captureAudio = false;
    cfg.outputDirectory = clips;
    const BufferPlan plan = PlanBuffer(cfg.ToBufferRequest());
    std::printf("  4K60 50 Mbps 240 s: ring %llu MB, fits in memory: %s\n",
                static_cast<unsigned long long>(plan.ringBytes >> 20), plan.fitsInMemory ? "yes" : "no");
    Controller controller(nullptr, cfg, dataDir + L"\\config.json");
    controller.Start();
    controller.SetCaptureEnabled(true);
    const bool errored = WaitFor([&] { return controller.GetStatus().state == CaptureState::Error; }, 5000);
    const AppStatus s1 = controller.GetStatus();
    std::printf("  memory mode: state %s, message: %s\n", N(CaptureStateName(s1.state)).c_str(), N(s1.detail).c_str());
    Check(errored && IContains(s1.detail, L"budget") && IContains(s1.detail, L"disk-backed"),
          "refused with a message that names the budget and the disk-backed option");
    // B: the same configuration with the disk-backed buffer runs and exports.
    cfg.diskBackedBuffer = true;
    controller.ApplyConfig(cfg);
    const bool buffering = WaitFor([&] { return controller.GetStatus().state == CaptureState::Buffering; }, 15000);
    Check(buffering, "disk-backed configuration starts buffering");
    Check(CountBufferFiles(BufferDirectory()) == 1, "one temporary buffer file exists while capturing");
    Sleep(4500);
    controller.SaveClip();
    std::wstring clipPath;
    WaitFor([&] {
        for (const auto& n : controller.TakeNotices())
            if (n.kind == Notice::Kind::ClipSaved) clipPath = n.path;
        return !clipPath.empty();
    }, 30000);
    Check(!clipPath.empty(), "clip saved from the disk-backed buffer");
    controller.SetCaptureEnabled(false);
    WaitFor([&] { return controller.GetStatus().state == CaptureState::Disabled; }, 10000);
    controller.Shutdown(10000);
    Check(CountBufferFiles(BufferDirectory()) == 0, "temporary buffer file deleted when capture stops");
    if (!clipPath.empty()) {
        ProbeOptions po;
        po.decodeAudio = false;
        const ProbeResult pr = ProbeMedia(clipPath, po);
        std::printf("  disk clip: %ux%u, %zu frames, %.2f s\n", pr.width, pr.height, pr.videoTimestamps.size(),
                    Sec(pr.durationHns));
        Check(pr.ok && pr.width == 3840 && pr.height == 2160 && pr.videoTimestamps.size() > 100, "disk clip decodes at 4K");
        Check(FileNameOf(clipPath).rfind(L"Desktop_", 0) == 0, "desktop clip named Desktop_...");
        std::error_code ec;
        std::filesystem::remove(clipPath, ec);  // contains the user's screen: not kept
    }
    // C: the opt-in software encoder produces a valid clip.
    {
        const std::wstring dir = TempDir(L"software");
        auto painter = std::make_shared<SyntheticPainter>();
        SessionConfig sc = SyntheticConfig(1280, 720, 1280, 720, 30, 5, false, painter);
        sc.allowSoftwareEncoder = true;
        sc.forceSoftwareEncoder = true;
        RunningSession rs;
        if (!StartSession(sc, &rs)) return false;
        Sleep(4000);
        const SessionStats st = rs.session->Stats();
        const ExportResult er = ExportNow(*rs.session, 3.0, dir, L"Software");
        rs.session->Stop();
        std::printf("  software encoder: %s, frames %llu\n", N(st.encoderName).c_str(),
                    static_cast<unsigned long long>(st.framesEncoded));
        Check(!st.hardwareEncoder, "software encoder in use when forced");
        Check(er.ok, "software clip exported");
        if (er.ok) {
            const ProbeResult pr = ProbeMedia(er.path);
            Check(pr.ok && pr.width == 1280 && pr.videoTimestamps.size() >= 80, "software clip decodes");
        }
    }
    // D: without the opt-in, the software encoder is never used.
    {
        auto painter = std::make_shared<SyntheticPainter>();
        SessionConfig sc = SyntheticConfig(1280, 720, 1280, 720, 30, 5, false, painter);
        sc.allowSoftwareEncoder = false;
        sc.forceSoftwareEncoder = true;
        std::unique_ptr<CaptureSession> s;
        const Status st = CaptureSession::Create(sc, nullptr, nullptr, nullptr, &s);
        std::printf("  forced software without opt-in: %s\n", st.ok() ? "started" : N(st.message).c_str());
        Check(!st.ok(), "software encoding refused without the opt-in");
    }
    return g_failures == 0;
}

// Game audio captured from another process (per-process loopback) must keep flowing after the
// session is paused and resumed (focus loss), and must not be broken by volume changes.
bool TestAudioPauseResume() {
    const std::wstring dir = TempDir(L"audio-resume");
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    const std::wstring game = std::filesystem::path(self).parent_path().wstring() + L"\\liteclip_testgame.exe";
    std::wstring cmd = L"\"" + game + L"\" --audio --minimized --load 1 --size 640x360 --exit-after 60";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(game.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        Check(false, "test game started");
        return false;
    }
    UniqueHandle proc(pi.hProcess);
    CloseHandle(pi.hThread);
    Sleep(1500);  // let it open its audio stream

    auto painter = std::make_shared<SyntheticPainter>();
    painter->flashes = false;
    SessionConfig sc = SyntheticConfig(1280, 720, 1280, 720, 30, 30, true, painter);
    sc.audio.synthetic = nullptr;
    sc.audio.sources = {{AudioSourceKind::Game, L"Game"}};
    sc.audio.processId = pi.dwProcessId;
    RunningSession rs;
    if (!StartSession(sc, &rs)) {
        TerminateProcess(proc.get(), 0);
        return false;
    }
    Sleep(4000);
    rs.session->Pause();
    Sleep(2000);
    rs.session->Resume();
    Sleep(3000);
    // A second pause/resume, as when the volume flyout or another window takes focus repeatedly.
    rs.session->Pause();
    Sleep(1000);
    rs.session->Resume();
    Sleep(5000);
    const SessionStats st = rs.session->Stats();
    const ExportResult er = ExportNow(*rs.session, 30.0, dir, L"AudioResume");
    rs.session->Stop();
    TerminateProcess(proc.get(), 0);
    std::printf("  audio packets %llu, restarts %u\n", static_cast<unsigned long long>(st.audio.packetsEncoded),
                st.audio.restarts);
    Check(er.ok, "clip exported");
    if (!er.ok) return false;
    ProbeOptions po;
    po.decodeVideo = false;
    const ProbeResult pr = ProbeMedia(er.path, po);
    Check(pr.ok && pr.hasAudio, "clip has an audio track");
    if (!pr.ok || !pr.hasAudio) return false;
    // Session time runs 4 s, (paused), 3 s, (paused), 5 s = 12 s of buffered time. Report the
    // loudness of each second of the clip; the beep plays 100 ms of every second.
    const double total = pr.envelope.size() / 1000.0;
    std::printf("  clip audio %.2f s; peak RMS per second:", total);
    std::vector<float> perSecond;
    for (size_t s0 = 0; s0 + 1000 <= pr.envelope.size(); s0 += 1000) {
        float peak = 0;
        for (size_t i = s0; i < s0 + 1000; ++i) peak = std::max(peak, pr.envelope[i]);
        perSecond.push_back(peak);
        std::printf(" %.3f", peak);
    }
    std::printf("\n");
    size_t silentSeconds = 0;
    for (float p : perSecond)
        if (p < 0.005f) ++silentSeconds;
    Check(perSecond.size() >= 10, "about 12 s of audio in the clip");
    Check(silentSeconds == 0, Fmt("game beep present in every second, before and after each resume (%zu silent)", silentSeconds));
    return g_failures == 0;
}


// The clip editor's export: a clip recorded with separate Game / Other apps / Microphone tracks is
// trimmed, has a middle part cut out, the microphone muted and the game turned up. The new file
// must contain exactly the kept video, a mix without the microphone, no microphone track at all,
// and leave the original untouched.
// Records a clip with Game, Other apps and Microphone tracks (see TestEditorExport for the signals).
ExportResult RecordThreeSourceClip(const std::wstring& dir, double seconds) {
    // Video: color changes every second of session time so kept parts can be identified.
    auto painter = std::make_shared<SyntheticPainter>();
    painter->flashes = false;
    painter->color = [](int64_t t) {
        const int s = static_cast<int>(t / kTicksPerSecond);
        return std::array<float, 4>{(s % 10) / 10.0f, ((s * 3) % 10) / 10.0f, 0.5f, 1};
    };
    SessionConfig sc = SyntheticConfig(1280, 720, 1280, 720, 30, 15, true, painter);
    sc.audio.sources = {{AudioSourceKind::Game, L"Game"}, {AudioSourceKind::OtherApps, L"Other apps"},
                        {AudioSourceKind::Microphone, L"Microphone"}};
    // Game: 1 kHz beep at 0.5 s of every second. Other apps: silence. Microphone: 600 Hz at 0.1 s.
    sc.audio.synthetic = [](size_t source, int64_t frame, float* out, size_t n) {
        if (source == 0) { BeepGenerator(frame, out, n); return; }
        for (size_t i = 0; i < n; ++i) {
            const int64_t f = frame + static_cast<int64_t>(i);
            const int64_t inSecond = f % 48000;
            float v = 0;
            if (source == 2 && inSecond >= 4800 && inSecond < 4800 + 4800)
                v = 0.5f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 600.0 * f / 48000.0));
            out[i * 2] = out[i * 2 + 1] = v;
        }
    };
    RunningSession rs;
    if (!StartSession(sc, &rs)) return ExportResult{};
    Sleep(static_cast<DWORD>(seconds * 1000) + 1000);
    const ExportResult er = ExportNow(*rs.session, seconds, dir, L"Source");
    rs.session->Stop();
    return er;
}

// ---------------------------------------------------------------------------------------------
// Clips window, driven off-screen in the liteclip_clipsui host by messages (no focus, no input
// injection): open a 3-track clip in the editor, mute the microphone, trim the start, change and
// undo a volume, export, then go back to the gallery.

namespace ui_driver {

struct FindCtx {
    DWORD pid;
    HWND found;
};

HWND FindClipsWindow(DWORD pid) {
    FindCtx ctx{pid, nullptr};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<FindCtx*>(lp);
            DWORD p = 0;
            GetWindowThreadProcessId(h, &p);
            wchar_t cls[64] = {};
            GetClassNameW(h, cls, 64);
            if (p == c->pid && wcscmp(cls, L"LiteClipClipsWindow") == 0) {  // ui::kClipsWindowClass
                c->found = h;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

std::wstring Text(HWND h) {
    wchar_t buf[1024] = {};
    DWORD_PTR n = 0;
    SendMessageTimeoutW(h, WM_GETTEXT, 1024, reinterpret_cast<LPARAM>(buf), SMTO_ABORTIFHUNG, 5000, &n);
    return buf;
}

std::wstring ItemText(HWND w, int id) { return Text(GetDlgItem(w, id)); }

void Command(HWND w, int id, int code = BN_CLICKED) {
    SendMessageW(w, WM_COMMAND, MAKEWPARAM(id, code), reinterpret_cast<LPARAM>(GetDlgItem(w, id)));
}

// Posted, so it goes through the host's message loop and ClipsWindow::PreTranslate like a real key.
void Key(HWND w, UINT vk) {
    HWND target = GetDlgItem(w, IDC_ED_TIMELINE);
    PostMessageW(target, WM_KEYDOWN, vk, 1);
    PostMessageW(target, WM_KEYUP, vk, 0xC0000001);
}

void Slider(HWND w, HWND slider, int pos) {
    SendMessageW(slider, TBM_SETPOS, TRUE, pos);
    SendMessageW(w, WM_HSCROLL, MAKEWPARAM(TB_THUMBTRACK, pos), reinterpret_cast<LPARAM>(slider));
    SendMessageW(w, WM_HSCROLL, MAKEWPARAM(TB_ENDTRACK, 0), reinterpret_cast<LPARAM>(slider));
}

// The host's message box (a delete confirmation), shown off-screen by the host.
HWND FindMessageBox(DWORD pid) {
    FindCtx ctx{pid, nullptr};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<FindCtx*>(lp);
            DWORD p = 0;
            GetWindowThreadProcessId(h, &p);
            wchar_t cls[16] = {};
            GetClassNameW(h, cls, 16);
            if (p == c->pid && wcscmp(cls, L"#32770") == 0 && IsWindowVisible(h)) {
                c->found = h;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

// Waits for the confirmation and answers it (IDYES / IDNO); returns its text.
std::wstring AnswerMessageBox(DWORD pid, int answer) {
    HWND box = nullptr;
    if (!WaitFor([&] { return (box = FindMessageBox(pid)) != nullptr; }, 10000)) return L"";
    std::wstring text;
    EnumChildWindows(
        box,
        [](HWND h, LPARAM lp) -> BOOL {
            wchar_t cls[16] = {};
            GetClassNameW(h, cls, 16);
            if (_wcsicmp(cls, L"Static") == 0) {
                const std::wstring t = Text(h);
                if (t.size() > reinterpret_cast<std::wstring*>(lp)->size()) *reinterpret_cast<std::wstring*>(lp) = t;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&text));
    PostMessageW(box, WM_COMMAND, MAKEWPARAM(answer, BN_CLICKED), 0);
    WaitFor([&] { return !IsWindow(box); }, 10000);
    return text;
}

void GridKey(HWND w, UINT vk) {
    HWND grid = GetDlgItem(w, IDC_CLIPS_GRID);
    PostMessageW(grid, WM_KEYDOWN, vk, 1);
    PostMessageW(grid, WM_KEYUP, vk, 0xC0000001);
}

}  // namespace ui_driver

// The clip-saved pop-up: a real Toast window, placed in a work area beyond the desktop so nothing
// appears on screen. Samples its position while it animates and checks it never takes focus.
bool TestToast() {
    bool ok = true;
    ok &= Check(ui::Toast::LastDuration(1200) == L"the last 20 minutes", "20:00 -> 'the last 20 minutes'");
    ok &= Check(ui::Toast::LastDuration(83.4) == L"the last 1 minute 23 seconds", "83.4 s -> 'the last 1 minute 23 seconds'");
    ok &= Check(ui::Toast::LastDuration(45) == L"the last 45 seconds", "45 s -> 'the last 45 seconds'");
    ok &= Check(ui::Toast::LastDuration(0.2) == L"the last 1 second", "0.2 s -> 'the last 1 second'");

    std::vector<uint32_t> px;
    int w = 0, h = 0;
    const bool rendered = ui::Toast::Render(144, ui::Toast::Kind::Success, L"Clip saved  \u00B7  Minecraft",
                                            L"LiteClip saved the last 20 minutes of gameplay", &px, &w, &h);
    ok &= Check(rendered && w == 615 && h >= 114, "card renders at 150% scale (" + std::to_string(w) + "x" + std::to_string(h) + ")");
    if (!px.empty()) {
        const uint32_t corner = px[0], middle = px[static_cast<size_t>(h / 2) * w + w / 2];
        ok &= Check((corner >> 24) == 0 && (middle >> 24) > 200, "rounded corners are transparent, the card is opaque");
    }

    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN) + 500;
    const RECT work{vx, 100, vx + 1920, 1100};
    ui::Toast toast;
    toast.SetPlacementForTesting(work, 96);
    const HWND before = GetForegroundWindow();
    toast.Show(ui::Toast::Kind::Success, L"Clip saved  \u00B7  Test Game", L"LiteClip saved " + ui::Toast::LastDuration(83) + L" of gameplay");
    HWND hw = toast.Hwnd();
    if (!Check(hw != nullptr, "pop-up window created")) return false;
    const LONG_PTR ex = GetWindowLongPtrW(hw, GWL_EXSTYLE);
    const LONG_PTR want = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT;
    ok &= Check((ex & want) == want, "topmost, no taskbar button, never activated, click-through");
    DWORD affinity = 0;
    ok &= Check(GetWindowDisplayAffinity(hw, &affinity) && affinity == WDA_EXCLUDEFROMCAPTURE, "excluded from screen capture (never in a clip)");

    struct Sample {
        ULONGLONG t;
        LONG left, right;
        bool visible;
    };
    std::vector<Sample> samples;
    bool tookFocus = false, reshown = false;
    const ULONGLONG start = GetTickCount64();
    const ULONGLONG total = ui::Toast::kInMs + ui::Toast::kHoldMs + ui::Toast::kOutMs;
    while (GetTickCount64() - start < total + 1500) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        RECT r{};
        GetWindowRect(hw, &r);
        const ULONGLONG t = GetTickCount64() - start;
        samples.push_back({t, r.left, r.right, IsWindowVisible(hw) != FALSE});
        if (GetForegroundWindow() == hw || (before && GetForegroundWindow() != before && GetForegroundWindow() == hw)) tookFocus = true;
        // Half-way through the hold a second clip is saved: the text changes, the card stays put.
        if (!reshown && t > ui::Toast::kInMs + 1000) {
            toast.Show(ui::Toast::Kind::Success, L"Clip saved  \u00B7  Test Game", L"LiteClip saved the last 30 seconds of gameplay");
            reshown = true;
        }
        Sleep(5);
    }
    const LONG shownLeft = work.left + ui::Toast::kMarginDip, cardW = ui::Toast::kWidthDip;
    bool neverLeftOfEdge = true, slidIn = true, slidOut = true, sawIn = false, sawPartial = false, heldStill = true;
    LONG prevRight = LONG_MIN;
    for (const auto& s : samples) {
        if (!s.visible) continue;
        neverLeftOfEdge &= s.left >= work.left;
        if (s.right - s.left < cardW) sawPartial = true;
        if (s.t < ui::Toast::kInMs) {
            slidIn &= s.right >= prevRight;
            prevRight = s.right;
        }
        if (s.t >= ui::Toast::kInMs + 50 && s.t < ui::Toast::kInMs + ui::Toast::kHoldMs + 1000 - 50) {
            sawIn = sawIn || s.left == shownLeft;
            heldStill &= s.left == shownLeft;
        }
    }
    prevRight = LONG_MAX;
    for (const auto& s : samples)
        if (s.visible && s.t > ui::Toast::kInMs + 1000 + ui::Toast::kHoldMs) {
            slidOut &= s.right <= prevRight;
            prevRight = s.right;
        }
    const bool hiddenAtEnd = !samples.empty() && !samples.back().visible;
    const auto lastVisible = std::find_if(samples.rbegin(), samples.rend(), [](const Sample& s) { return s.visible; });
    std::printf("  %zu samples; fully shown at x=%ld; last visible at %llu ms\n", samples.size(), shownLeft,
                lastVisible != samples.rend() ? lastVisible->t : 0ULL);
    ok &= Check(sawPartial && slidIn, "slides in from the left edge (only the part right of the edge is shown)");
    ok &= Check(sawIn && heldStill, "stays in place at the top-left margin, also when a second clip is saved");
    ok &= Check(slidOut, "slides back out to the left");
    ok &= Check(neverLeftOfEdge, "never crosses the monitor's left edge (no spill onto a neighbouring monitor)");
    ok &= Check(hiddenAtEnd, "hidden afterwards");
    ok &= Check(lastVisible != samples.rend() && lastVisible->t > ui::Toast::kInMs + 1000 + ui::Toast::kHoldMs &&
                    lastVisible->t < total + 1000 + 400,
                "the second clip restarted the wait (" + std::to_string(lastVisible != samples.rend() ? lastVisible->t : 0) + " ms)");
    ok &= Check(!tookFocus, "never the foreground window");
    return ok;
}

// Deleting clips from the gallery (one, several, cancelled) and from the editor. Runs the clips
// window off-screen; its confirmations are answered by this test and must never take the
// foreground. Deleted test clips go to the Recycle Bin, like the user's would.
bool TestGalleryDelete() {
    using namespace ui_driver;
    const std::wstring dir = TempDir(L"gallery-delete");
    const std::wstring clips = dir + L"\\clips", data = dir + L"\\data";
    std::filesystem::create_directories(clips);
    std::filesystem::create_directories(data);
    const ExportResult er = RecordThreeSourceClip(clips, 3.0);
    if (!Check(er.ok, "source clip recorded")) return false;
    // Five clips, oldest first by name and date: A (newest) ... E.
    std::vector<std::wstring> files;
    for (const wchar_t* name : {L"E", L"D", L"C", L"B", L"A"}) {
        const std::wstring f = clips + L"\\Test Game_" + name + L".mp4";
        std::filesystem::copy_file(er.path, f, std::filesystem::copy_options::overwrite_existing);
        files.push_back(f);
        Sleep(30);  // distinct modified times: A is the newest, shown first
        HANDLE h = CreateFileW(f.c_str(), FILE_WRITE_ATTRIBUTES, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        SetFileTime(h, nullptr, nullptr, &now);
        CloseHandle(h);
    }
    std::filesystem::remove(er.path);
    auto exists = [&](const wchar_t* name) { return std::filesystem::exists(clips + L"\\Test Game_" + name + L".mp4"); };

    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    const std::wstring host = DirectoryOf(self) + L"\\liteclip_clipsui.exe";
    std::wstring cmd = L"\"" + host + L"\" --data \"" + data + L"\" --folder \"" + clips + L"\" --offscreen";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(host.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
        return Check(false, "clips window host started (" + N(host) + ")");
    UniqueHandle process(pi.hProcess), thread(pi.hThread);
    HWND w = nullptr;
    WaitFor([&] { return (w = FindClipsWindow(pi.dwProcessId)) != nullptr; }, 15000);
    bool ok = Check(w != nullptr, "clips window opened");
    std::atomic<bool> watching{true}, tookForeground{false};
    std::thread watcher([&] {
        while (watching) {
            HWND fg = GetForegroundWindow();
            DWORD p = 0;
            if (fg) GetWindowThreadProcessId(fg, &p);
            if (p == pi.dwProcessId) tookForeground = true;  // the window or one of its message boxes
            Sleep(10);
        }
    });
    auto finish = [&](bool result) {
        watching = false;
        if (watcher.joinable()) watcher.join();
        result &= Check(!tookForeground, "no window of the test ever took the foreground (polled every 10 ms)");
        if (w && IsWindow(w)) PostMessageW(w, WM_CLOSE, 0, 0);
        if (WaitForSingleObject(process.get(), 15000) != WAIT_OBJECT_0) {
            Check(false, "clips window host exits");
            TerminateProcess(process.get(), 9);  // the host this test started
            return false;
        }
        DWORD code = 1;
        GetExitCodeProcess(process.get(), &code);
        Check(code == 0, "clips window host exits cleanly");
        return result && code == 0;
    };
    if (!ok) return finish(false);
    auto status = [&] { return ItemText(w, IDC_CLIPS_STATUS); };
    ok &= Check(WaitFor([&] { return status().rfind(L"5 clips", 0) == 0; }, 15000), "gallery lists 5 clips");
    HWND delBtn = GetDlgItem(w, IDC_CLIPS_DELETE);
    ok &= Check(delBtn && IsWindowVisible(delBtn) && IsWindowEnabled(delBtn) && Text(delBtn) == L"Delete",
                "visible Delete button, enabled with the first clip selected");

    // 1. Del on the first clip, answered No: nothing happens.
    GridKey(w, VK_HOME);
    GridKey(w, VK_DELETE);
    std::wstring q = AnswerMessageBox(pi.dwProcessId, IDNO);
    ok &= Check(q.find(L"Test Game_A") != std::wstring::npos, "confirmation names the clip: " + N(q));
    Sleep(300);
    ok &= Check(exists(L"A") && status().rfind(L"5 clips", 0) == 0, "No keeps the clip");

    // 2. The same, answered Yes: A goes, B is selected next.
    GridKey(w, VK_DELETE);
    AnswerMessageBox(pi.dwProcessId, IDYES);
    ok &= Check(WaitFor([&] { return !exists(L"A") && status().rfind(L"4 clips", 0) == 0; }, 10000), "Del deletes the clip");
    ok &= Check(exists(L"B") && exists(L"C") && exists(L"D") && exists(L"E"), "the other clips are untouched");

    // 3. Select all, then the Delete button deletes them all after one confirmation.
    Command(w, ID_CLIP_SELECT_ALL);
    ok &= Check(WaitFor([&] { return Text(delBtn) == L"Delete 4 clips"; }, 5000), "Delete button counts the selection: " + N(Text(delBtn)));
    ok &= Check(!IsWindowEnabled(GetDlgItem(w, IDC_CLIPS_EDIT)), "Edit is off with several clips selected");
    PostMessageW(w, WM_COMMAND, MAKEWPARAM(IDC_CLIPS_DELETE, BN_CLICKED), reinterpret_cast<LPARAM>(delBtn));
    q = AnswerMessageBox(pi.dwProcessId, IDYES);
    ok &= Check(q.find(L"4 clips") != std::wstring::npos, "one confirmation for 4 clips: " + N(q));
    ok &= Check(WaitFor([&] { return status().rfind(L"0 clips", 0) == 0; }, 10000), "gallery is empty: " + N(status()));
    ok &= Check(!exists(L"B") && !exists(L"C") && !exists(L"D") && !exists(L"E"), "all four files deleted");
    ok &= Check(!IsWindowEnabled(delBtn), "Delete is off with nothing selected");

    // 4. From the editor: open a new clip, Delete clip, Yes: back in the gallery, file gone.
    const ExportResult er2 = RecordThreeSourceClip(clips, 3.0);
    ok &= Check(er2.ok, "second source clip recorded");
    ok &= Check(WaitFor([&] { return status().rfind(L"1 clip", 0) == 0; }, 15000), "gallery picks up the new clip");
    GridKey(w, VK_HOME);
    GridKey(w, VK_RETURN);
    ok &= Check(WaitFor([&] { return ItemText(w, IDC_ED_INFO).rfind(L"Export:", 0) == 0; }, 15000), "editor opened");
    PostMessageW(w, WM_COMMAND, MAKEWPARAM(IDC_ED_DELETE_CLIP, BN_CLICKED), reinterpret_cast<LPARAM>(GetDlgItem(w, IDC_ED_DELETE_CLIP)));
    AnswerMessageBox(pi.dwProcessId, IDYES);
    ok &= Check(WaitFor([&] { return !std::filesystem::exists(er2.path) && status().rfind(L"0 clips", 0) == 0; }, 10000),
                "editor Delete clip removes the open clip and returns to the gallery");
    return finish(ok);
}

bool TestEditorUi() {
    using namespace ui_driver;
    const std::wstring dir = TempDir(L"editor-ui");
    const std::wstring clips = dir + L"\\clips", data = dir + L"\\data";
    std::filesystem::create_directories(clips);
    std::filesystem::create_directories(data);
    const ExportResult er = RecordThreeSourceClip(clips, 10.0);
    Check(er.ok, "source clip recorded");
    if (!er.ok) return false;
    const uint64_t sourceBytes = std::filesystem::file_size(er.path);
    edit::ClipInfo sourceInfo;
    Check(edit::ReadClipInfo(er.path, &sourceInfo).ok(), "source clip readable");
    const double sourceSeconds = sourceInfo.duration / 1e7;

    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    const std::wstring host = DirectoryOf(self) + L"\\liteclip_clipsui.exe";
    std::wstring cmd = L"\"" + host + L"\" --data \"" + data + L"\" --folder \"" + clips + L"\" --open \"" + er.path + L"\" --offscreen";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(host.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        Check(false, "clips window host started (" + N(host) + ")");
        return false;
    }
    UniqueHandle process(pi.hProcess), thread(pi.hThread);
    HWND w = nullptr;
    WaitFor([&] { return (w = FindClipsWindow(pi.dwProcessId)) != nullptr; }, 15000);
    Check(w != nullptr, "clips window opened");
    bool ok = w != nullptr;
    // Watch the whole run: the hidden test window must never become the foreground window.
    std::atomic<bool> watching{true}, tookForeground{false};
    std::thread watcher([&] {
        while (watching) {
            if (w && GetForegroundWindow() == w) tookForeground = true;
            Sleep(10);
        }
    });
    auto finish = [&](bool result) {
        watching = false;
        if (watcher.joinable()) watcher.join();
        result &= Check(!tookForeground, "test never took the foreground (polled every 10 ms)");
        if (w && IsWindow(w)) PostMessageW(w, WM_CLOSE, 0, 0);
        if (WaitForSingleObject(process.get(), 15000) != WAIT_OBJECT_0) {
            Check(false, "clips window host exits");
            TerminateProcess(process.get(), 9);  // the host this test started
            return false;
        }
        DWORD code = 1;
        GetExitCodeProcess(process.get(), &code);
        Check(code == 0, "clips window host exits cleanly");
        return result && code == 0;
    };
    if (!ok) return finish(false);

    // Editor loaded: three audio rows named after the sources, all on.
    ok &= Check(WaitFor([&] { return ItemText(w, IDC_ED_INFO).rfind(L"Export:", 0) == 0; }, 15000), "editor shows the clip");
    const wchar_t* names[] = {L"Game", L"Other apps", L"Microphone"};
    for (int i = 0; i < 3; ++i) {
        HWND check = GetDlgItem(w, IDC_ED_TRACK_BASE + 4 * i);
        ok &= Check(check && Text(check) == names[i] && SendMessageW(check, BM_GETCHECK, 0, 0) == BST_CHECKED,
                    "track row " + N(names[i]) + " present and on");
    }
    std::printf("  info: %s\n", N(ItemText(w, IDC_ED_INFO)).c_str());

    // Mute the microphone for this clip.
    HWND mic = GetDlgItem(w, IDC_ED_TRACK_BASE + 8);
    SendMessageW(mic, BM_SETCHECK, BST_UNCHECKED, 0);
    Command(w, IDC_ED_TRACK_BASE + 8);
    ok &= Check(ItemText(w, IDC_ED_INFO).find(L"Muted: Microphone") != std::wstring::npos, "muting the microphone is shown");
    ok &= Check(Text(GetDlgItem(w, IDC_ED_TRACK_BASE + 10)) == L"Off", "microphone row reads Off");

    // L seeks 5 s forward, I keeps from the playhead (trims the start).
    Key(w, 'L');
    Key(w, 'I');
    wchar_t expectEnd[32];  // the clock truncates to tenths, as does this
    swprintf_s(expectEnd, L"/  0:%02d.%d", static_cast<int>(sourceSeconds - 5), static_cast<int>((sourceSeconds - 5) * 10) % 10);
    ok &= Check(WaitFor([&] { return ItemText(w, IDC_ED_TIME).find(expectEnd) != std::wstring::npos; }, 5000),
                "trim start via keys: about " + std::to_string(static_cast<int>(sourceSeconds - 5)) + " s left");
    std::printf("  time: %s\n", N(ItemText(w, IDC_ED_TIME)).c_str());

    // Game volume to 50 %, undo it, redo it, undo it again (export at 100 %).
    HWND gameSlider = GetDlgItem(w, IDC_ED_TRACK_BASE + 1);
    HWND gameLabel = GetDlgItem(w, IDC_ED_TRACK_BASE + 2);
    Slider(w, gameSlider, 50);
    ok &= Check(Text(gameLabel) == L"50%", "volume slider sets 50%");
    Command(w, IDC_ED_UNDO);
    ok &= Check(Text(gameLabel) == L"100%" && SendMessageW(gameSlider, TBM_GETPOS, 0, 0) == 100, "undo restores 100%");
    Command(w, IDC_ED_REDO);
    ok &= Check(Text(gameLabel) == L"50%", "redo sets 50% again");
    Command(w, IDC_ED_UNDO);
    ok &= Check(SendMessageW(mic, BM_GETCHECK, 0, 0) == BST_UNCHECKED, "undoing the volume keeps the microphone muted");

    // Export.
    Command(w, IDC_ED_EXPORT);
    const std::wstring out = clips + L"\\" + FileNameOf(er.path).substr(0, FileNameOf(er.path).size() - 4) + L"_edited.mp4";
    ok &= Check(WaitFor([&] { return ItemText(w, IDC_ED_INFO).rfind(L"Saved ", 0) == 0; }, 60000), "export finishes");
    std::printf("  result: %s\n", N(ItemText(w, IDC_ED_INFO)).c_str());
    ok &= Check(std::filesystem::exists(out), "exported as <name>_edited.mp4 next to the original");
    ok &= Check(std::filesystem::file_size(er.path) == sourceBytes, "original clip untouched");
    if (std::filesystem::exists(out)) {
        const auto boxes = mp4::InspectMp4File(out);
        std::vector<std::string> audio;
        double videoSeconds = 0;
        for (const auto& t : boxes.tracks) {
            if (t.handler == "soun") audio.push_back(t.name);
            if (t.handler == "vide" && t.timescale) videoSeconds = static_cast<double>(t.mediaDuration) / t.timescale;
        }
        std::printf("  exported: %.3f s video, audio:", videoSeconds);
        for (const auto& a : audio) std::printf(" [%s]", a.c_str());
        std::printf("\n");
        ok &= Check(boxes.ok, "exported MP4 valid");
        ok &= Check(audio == std::vector<std::string>{"Mix", "Game", "Other apps"}, "exported audio: Mix, Game, Other apps; no Microphone");
        ok &= Check(std::abs(videoSeconds - (sourceSeconds - 5)) < 0.15, "exported length matches the trim");
    }

    // Back to the gallery: both clips listed.
    Command(w, IDC_ED_BACK);
    ok &= Check(WaitFor([&] { return ItemText(w, IDC_CLIPS_STATUS).rfind(L"2 clips", 0) == 0; }, 10000),
                "gallery lists the original and the edited clip");
    std::printf("  gallery: %s\n", N(ItemText(w, IDC_CLIPS_STATUS)).c_str());
    return finish(ok);
}

bool TestEditorExport() {
    const std::wstring dir = TempDir(L"editor");
    const ExportResult er = RecordThreeSourceClip(dir, 12.0);
    Check(er.ok, "source clip recorded");
    if (!er.ok) return false;
    const uint64_t sourceBytes = std::filesystem::file_size(er.path);

    edit::ClipInfo info;
    const Status is = edit::ReadClipInfo(er.path, &info);
    Check(is.ok(), "clip info read" + (is.ok() ? std::string() : ": " + N(is.message)));
    if (!is) return false;
    std::printf("  source: %ux%u @ %.2f fps, %.3f s, %u kbps, tracks:", info.width, info.height, info.fps, info.duration / 1e7,
                info.videoKbps);
    for (const auto& t : info.tracks) std::printf(" [%s]", N(t.name).c_str());
    std::printf("\n");
    Check(info.perSourceTracks && info.tracks.size() == 3 && info.tracks[0].name == L"Game" &&
              info.tracks[1].name == L"Other apps" && info.tracks[2].name == L"Microphone",
          "editor sees the three source tracks by name");
    if (info.tracks.size() != 3) return false;

    // Edit: trim to 1 s .. 10 s, cut 4 s .. 6 s, mute the microphone, game at 150%.
    edit::EditModel model;
    model.Reset(info.duration, info.tracks.size());
    const int64_t S = kTicksPerSecond;
    model.SetTrimIn(1 * S);
    model.SetTrimOut(10 * S);
    model.Split(4 * S);
    model.Split(6 * S);
    model.RemoveSegment(1);
    model.SetTrack(0, edit::TrackMix{1.5f, false});
    model.SetTrack(2, edit::TrackMix{1.0f, true});
    Check(model.OutputDuration() == 7 * S, "edit keeps 7 s");

    edit::RenderRequest req;
    req.info = info;
    req.kept = model.Segments();
    req.mix = {model.Track(0), model.Track(1), model.Track(2)};
    req.outputPath = edit::SuggestEditedPath(er.path);
    double lastProgress = 0;
    bool monotonic = true;
    const int64_t t0 = QpcNow100ns();
    const edit::RenderResult rr = edit::RenderClip(req, nullptr, [&](double p) {
        if (p + 1e-9 < lastProgress) monotonic = false;
        lastProgress = p;
    });
    const double ms = (QpcNow100ns() - t0) / 1e4;
    std::printf("  export: %s (%s, %ux%u, %u kbps, %zu audio tracks) in %.0f ms\n", N(rr.message).c_str(), N(rr.encoder).c_str(),
                rr.width, rr.height, rr.videoKbps, rr.audioTracks, ms);
    Check(rr.ok, "edited clip exported");
    if (!rr.ok) return false;
    Check(monotonic && lastProgress == 1.0, "progress rises to 100%");
    Check(std::filesystem::file_size(er.path) == sourceBytes, "original clip untouched");
    Check(FileNameOf(rr.path) == FileNameOf(er.path).substr(0, FileNameOf(er.path).size() - 4) + L"_edited.mp4",
          "saved next to the original as <name>_edited.mp4");

    const auto boxes = mp4::InspectMp4File(rr.path);
    std::vector<const mp4::InspectTrack*> audio;
    for (const auto& t : boxes.tracks)
        if (t.handler == "soun") audio.push_back(&t);
    std::printf("  output tracks:");
    for (const auto& t : boxes.tracks) std::printf(" %s:'%s'%s", t.handler.c_str(), t.name.c_str(), t.enabled ? "" : "(disabled)");
    std::printf("\n");
    Check(boxes.ok && boxes.moovBeforeMdat, "output MP4 valid, fast start");
    Check(audio.size() == 3 && audio[0]->name == "Mix" && audio[0]->enabled && audio[1]->name == "Game" &&
              !audio[1]->enabled && audio[2]->name == "Other apps" && !audio[2]->enabled,
          "output audio: playable mix + Game + Other apps tracks");
    bool micTrack = false;
    for (const auto* t : audio) micTrack |= t->name == "Microphone";
    Check(!micTrack, "the muted microphone track is not in the new file");

    // Video content: every output frame shows the source frame at the mapped source time.
    ProbeOptions po;
    const ProbeResult src = ProbeMedia(er.path, po);
    const ProbeResult out = ProbeMedia(rr.path, po);
    Check(src.ok && out.ok, "source and output decode");
    if (!src.ok || !out.ok) return false;
    std::printf("  output: %ux%u, %zu frames, duration %.3f s, audio %.3f s\n", out.width, out.height, out.videoTimestamps.size(),
                out.durationHns / 1e7, out.audioFrames / 48000.0);
    Check(out.width == 1280 && out.height == 720, "original quality keeps 1280x720");
    Check(std::fabs(out.durationHns / 1e7 - 7.0) < 0.05, Fmt("duration 7 s (%.3f s)", out.durationHns / 1e7));
    Check(std::fabs(out.videoTimestamps.size() - 7.0 * 30) <= 2, Fmt("7 s of frames at 30 fps (%zu)", out.videoTimestamps.size()));
    Check(out.hasAudio && std::fabs(out.audioFrames / 48000.0 - 7.0) < 0.06, "mix covers the edited length");
    size_t compared = 0, matching = 0;
    for (size_t i = 0; i < out.videoTimestamps.size() && i < out.colors.size(); i += 7) {
        const int64_t s = edit::OutputToSource(req.kept, out.videoTimestamps[i] + 10'000);
        // Source frame shown at s.
        size_t j = 0;
        while (j + 1 < src.videoTimestamps.size() && src.videoTimestamps[j + 1] <= s) ++j;
        if (j >= src.colors.size()) continue;
        ++compared;
        if (ColorNear(out.colors[i][0], src.colors[j][0][0], src.colors[j][0][1], src.colors[j][0][2], 20)) ++matching;
        else
            std::printf("  mismatch at out %.3f s (src %.3f s): %s vs %s\n", out.videoTimestamps[i] / 1e7, s / 1e7,
                        ColorStr(out.colors[i][0]).c_str(), ColorStr(src.colors[j][0]).c_str());
    }
    Check(compared >= 25 && matching == compared, Fmt("output frames match the kept source frames (%zu of %zu)", matching, compared));

    // Audio: the source mix beeps twice a second (game + microphone); the edited mix only once
    // (game), louder.
    const auto srcBeeps = BeepOnsets(src, 0.05f);
    const auto outBeeps = BeepOnsets(out, 0.05f);
    float outPeak = 0, srcPeak = 0;
    for (float v : out.envelope) outPeak = std::max(outPeak, v);
    for (float v : src.envelope) srcPeak = std::max(srcPeak, v);
    std::printf("  beeps: source %zu (%.1f s), output %zu (%.1f s); peak RMS source %.3f, output %.3f\n", srcBeeps.size(),
                src.audioFrames / 48000.0, outBeeps.size(), out.audioFrames / 48000.0, srcPeak, outPeak);
    Check(srcBeeps.size() >= 22, "source mix has game and microphone sounds (about 2 per second)");
    Check(outBeeps.size() >= 6 && outBeeps.size() <= 8, "edited mix has only the game beep (about 1 per second)");
    Check(std::fabs(outPeak - 1.5f * 0.354f) < 0.07f, Fmt("game at 150%% volume (RMS %.3f, expected about 0.53)", outPeak));

    // The edited clip opens in the editor again with its remaining tracks.
    edit::ClipInfo again;
    Check(edit::ReadClipInfo(rr.path, &again).ok() && again.tracks.size() == 2 && again.tracks[0].name == L"Game",
          "the edited clip can be edited again (Game + Other apps tracks)");

    // Small file preset: under 10 MB, one audio track.
    req.quality = edit::ExportQuality::Small;
    req.outputPath = edit::SuggestEditedPath(er.path);
    const edit::RenderResult smallClip = edit::RenderClip(req, nullptr, {});
    Check(smallClip.ok, "small-file export: " + N(smallClip.message));
    if (smallClip.ok) {
        const auto sb = mp4::InspectMp4File(smallClip.path);
        size_t n = 0;
        for (const auto& t : sb.tracks) n += t.handler == "soun";
        std::printf("  small file: %.2f MB, %u kbps video, %zu audio track(s)\n", smallClip.bytes / 1e6, smallClip.videoKbps, n);
        Check(smallClip.bytes < 10'000'000 && n == 1, "small file is under 10 MB with only the mix");
    }

    // Cancel half way: nothing is left behind.
    std::atomic<bool> cancel{false};
    req.quality = edit::ExportQuality::Original;
    req.outputPath = dir + L"\\cancelled.mp4";
    const edit::RenderResult cr = edit::RenderClip(req, &cancel, [&](double p) {
        if (p > 0.3) cancel = true;
    });
    size_t leftovers = 0;
    for (const auto& e : std::filesystem::directory_iterator(dir)) {
        const std::wstring n = e.path().filename().wstring();
        if (n.find(L"cancelled") != std::wstring::npos || n.find(L"liteclip-partial") != std::wstring::npos) ++leftovers;
    }
    Check(!cr.ok && cr.cancelled && leftovers == 0, "cancelled export leaves no files");
    // Refuses to overwrite the original.
    req.outputPath = er.path;
    req.replaceExisting = true;
    const edit::RenderResult same = edit::RenderClip(req, nullptr, {});
    Check(!same.ok && std::filesystem::file_size(er.path) == sourceBytes, "export never replaces the original clip");
    return g_failures == 0;
}

// ---------------------------------------------------------------------------------------------
// Per-app tracks: synthetic apps play tones at saved volumes (Spotify 50%, Discord 150%, Firefox
// muted). Each app gets its own full-volume track named after it; the playable mix applies the
// saved volumes; an app that never makes a sound gets no track; an app that starts late gets a
// track that starts late; a volume changed while recording applies from then on.

// Decodes one audio track (by MP4 track id) to mono.
std::vector<float> DecodeTrackMono(const std::wstring& path, uint32_t trackId, int64_t duration) {
    edit::ClipAudioTrack t;
    t.trackId = trackId;
    edit::AudioDecoder d;
    std::vector<float> mono;
    if (!d.Open(path, t) || FAILED(d.Seek(0))) return mono;
    const size_t total = static_cast<size_t>(duration * 48000 / kTicksPerSecond);
    std::vector<float> stereo(4800 * 2);
    for (size_t done = 0; done + 4800 <= total; done += 4800) {
        if (FAILED(d.Read(4800, stereo.data()))) break;
        for (size_t i = 0; i < 4800; ++i) mono.push_back(0.5f * (stereo[i * 2] + stereo[i * 2 + 1]));
    }
    return mono;
}

// Amplitude of a `hz` sine in x[from, to) seconds (Goertzel).
double ToneAmplitude(const std::vector<float>& x, double hz, double from, double to) {
    const size_t a = std::min(x.size(), static_cast<size_t>(from * 48000));
    const size_t b = std::min(x.size(), static_cast<size_t>(to * 48000));
    if (b <= a) return 0;
    const double w = 2 * 3.14159265358979 * hz / 48000.0, c = 2 * std::cos(w);
    double s1 = 0, s2 = 0;
    for (size_t i = a; i < b; ++i) {
        const double s0 = x[i] + c * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    return 2 * std::sqrt(std::max(s1 * s1 + s2 * s2 - c * s1 * s2, 0.0)) / static_cast<double>(b - a);
}

bool TestAppTracks() {
    const std::wstring dir = TempDir(L"apps");
    auto painter = std::make_shared<SyntheticPainter>();
    SessionConfig sc = SyntheticConfig(640, 360, 640, 360, 30, 12, true, painter);
    sc.audio.sources = {{AudioSourceKind::Game, L"Game"}};
    sc.audio.recordApps = true;
    sc.audio.syntheticApps = {{L"spotify.exe", L"Spotify"}, {L"discord.exe", L"Discord"}, {L"firefox.exe", L"Firefox"},
                              {L"quiet.exe", L"Quiet"},     {L"late.exe", L"Late"}};
    sc.audio.appVolumes = {{L"spotify.exe", L"Spotify", 0.5f, false}, {L"discord.exe", L"Discord", 1.5f, false},
                           {L"firefox.exe", L"Firefox", 1.0f, true}};
    // Input order: Game, Spotify, Discord, Firefox, Quiet (silent), Late (from session second 4).
    static constexpr double kHz[] = {300, 500, 700, 900, 0, 1100};
    sc.audio.synthetic = [](size_t source, int64_t frame, float* out, size_t n) {
        for (size_t i = 0; i < n; ++i) {
            const int64_t f = frame + static_cast<int64_t>(i);
            float v = 0;
            if (source < 6 && kHz[source] > 0 && (source != 5 || f >= 4 * 48000))
                v = 0.2f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * kHz[source] * f / 48000.0));
            out[i * 2] = out[i * 2 + 1] = v;
        }
    };
    RunningSession rs;
    if (!StartSession(sc, &rs)) return false;
    // Session seconds 0-6 at the saved volumes, then Spotify is muted while recording.
    Sleep(6000);
    rs.session->SetAppVolumes({{L"spotify.exe", L"Spotify", 0.5f, true}, {L"discord.exe", L"Discord", 1.5f, false},
                               {L"firefox.exe", L"Firefox", 1.0f, true}});
    Sleep(5000);
    const SessionStats stats = rs.session->Stats();
    const ExportResult er = ExportNow(*rs.session, 10.0, dir, L"Apps");
    rs.session->Stop();
    Check(er.ok, "clip exported");
    if (!er.ok) return false;
    std::printf("  audio: %u app tracks\n", stats.audio.appTracks);

    const auto boxes = mp4::InspectMp4File(er.path);
    std::map<std::string, const mp4::InspectTrack*> audio;
    std::printf("  tracks:");
    for (const auto& t : boxes.tracks) {
        if (t.handler != "soun") continue;
        audio[t.name] = &t;
        std::printf(" '%s'%s%s", t.name.c_str(), t.enabled ? "" : "(disabled)",
                    t.editLeadingEmpty ? Fmt(" starts %.2f s late", t.editLeadingEmpty / 1000.0).c_str() : "");
    }
    std::printf("\n");
    Check(boxes.ok, "clip MP4 valid");
    Check(audio.size() == 6 && audio.count("Mix") && audio.count("Game") && audio.count("Spotify") && audio.count("Discord") &&
              audio.count("Firefox") && audio.count("Late"),
          "tracks: Mix, Game and one per app that played (Spotify, Discord, Firefox, Late)");
    Check(!audio.count("Quiet"), "an app that never made a sound has no track");
    if (audio.size() != 6 || !audio.count("Mix") || !audio.count("Late")) return false;
    Check(audio["Mix"]->enabled && !audio["Spotify"]->enabled && !audio["Discord"]->enabled, "only the mix plays by default");

    // Clip time 0 is about session second 1 (10 s of an 11 s recording).
    edit::ClipInfo info;
    Check(edit::ReadClipInfo(er.path, &info).ok(), "clip info read");
    const double clipStart = 11.0 - info.duration / 1e7;
    const auto mix = DecodeTrackMono(er.path, audio["Mix"]->trackId, info.duration);
    auto at = [&](const char* track, double hz, double s0, double s1) {
        const auto x = std::string(track) == "Mix" ? mix : DecodeTrackMono(er.path, audio[track]->trackId, info.duration);
        return ToneAmplitude(x, hz, s0 - clipStart, s1 - clipStart);
    };
    // Session-time windows: early = 1.5-3.5 s (before Late starts, before the change), late = 7.5-9.5 s.
    const double mGame = at("Mix", 300, 1.5, 3.5), mSpotify = at("Mix", 500, 1.5, 3.5), mDiscord = at("Mix", 700, 1.5, 3.5),
                 mFirefox = at("Mix", 900, 1.5, 3.5), mLateEarly = at("Mix", 1100, 1.5, 3.5);
    const double mSpotifyAfter = at("Mix", 500, 7.5, 9.5), mLate = at("Mix", 1100, 7.5, 9.5), mDiscordAfter = at("Mix", 700, 7.5, 9.5);
    std::printf("  mix (tone amplitude, each app plays at 0.200): game %.3f, spotify %.3f -> %.3f after muting live, "
                "discord %.3f / %.3f, firefox %.3f, late %.3f -> %.3f\n",
                mGame, mSpotify, mSpotifyAfter, mDiscord, mDiscordAfter, mFirefox, mLateEarly, mLate);
    Check(std::fabs(mGame - 0.2) < 0.03, "game at 100% in the mix");
    Check(std::fabs(mSpotify - 0.1) < 0.02, "Spotify at its saved 50% in the mix");
    Check(std::fabs(mDiscord - 0.3) < 0.04 && std::fabs(mDiscordAfter - 0.3) < 0.04, "Discord boosted to its saved 150% in the mix");
    Check(mFirefox < 0.005, "muted Firefox is not in the mix");
    Check(mSpotifyAfter < 0.005, "muting Spotify while recording takes effect in the mix");
    Check(mLateEarly < 0.005 && std::fabs(mLate - 0.2) < 0.03, "an app that starts later joins the mix when it starts");

    const double tSpotify = at("Spotify", 500, 7.5, 9.5), tDiscord = at("Discord", 700, 1.5, 3.5), tFirefox = at("Firefox", 900, 1.5, 3.5),
                 tLate = at("Late", 1100, 7.5, 9.5), tLateLeak = at("Late", 500, 7.5, 9.5), tSpotifyLeak = at("Spotify", 700, 1.5, 3.5);
    std::printf("  own tracks: spotify %.3f (after muting), discord %.3f, firefox %.3f, late %.3f; cross-talk %.4f / %.4f\n", tSpotify,
                tDiscord, tFirefox, tLate, tSpotifyLeak, tLateLeak);
    Check(std::fabs(tSpotify - 0.2) < 0.03 && std::fabs(tDiscord - 0.2) < 0.03 && std::fabs(tFirefox - 0.2) < 0.03 &&
              std::fabs(tLate - 0.2) < 0.03,
          "every app's own track is at full volume (muted or not), so the editor can still change it");
    Check(tSpotifyLeak < 0.005 && tLateLeak < 0.005, "each app's track holds only that app");
    const auto* late = audio["Late"];
    const double lateStart = late->editLeadingEmpty / 1000.0;  // movie timescale is 1000
    Check(std::fabs(clipStart + lateStart - 4.0) < 0.35 || (late->editLeadingEmpty == 0 && clipStart > 4.0),
          Fmt("the Late app's track starts when it first played (session %.2f s)", clipStart + lateStart));
    return g_failures == 0;
}

// Real devices, nothing played: the apps that have audio sessions on this PC are found, LiteClip
// itself is not among them, and a per-process loopback client opens for each. Nothing is exported.
bool TestAppCaptureReal() {
    if (!IsProcessLoopbackSupported()) {
        std::printf("  per-process loopback not supported on this Windows build; skipped\n");
        return true;
    }
    const int64_t t0 = QpcNow100ns();
    const std::vector<AudioApp> apps = FindAudioApps(0);
    std::printf("  found %zu app(s) with audio sessions in %.1f ms:", apps.size(), (QpcNow100ns() - t0) / 1e4);
    bool self = false, keyed = true;
    for (const auto& a : apps) {
        std::printf(" [%s %s%s]", N(a.name).c_str(), N(a.key).c_str(), a.playing ? " playing" : "");
        self |= a.pid == GetCurrentProcessId();
        keyed &= !a.key.empty() && !a.name.empty() && a.key == ToLower(a.key);
    }
    std::printf("\n");
    std::set<DWORD> seen;
    FindAudioApps(0, &seen);
    const int64_t t1 = QpcNow100ns();
    const size_t again = FindAudioApps(0, &seen).size();
    std::printf("  a repeated scan with nothing new: %.1f ms, %zu new app(s)\n", (QpcNow100ns() - t1) / 1e4, again);
    Check(!self, "LiteClip's own process is never an app source");
    Check(keyed, "every app has a lower-case key and a display name");

    auto painter = std::make_shared<SyntheticPainter>();
    SessionConfig sc = SyntheticConfig(640, 360, 640, 360, 30, 5, true, painter);
    sc.audio.synthetic = nullptr;
    sc.audio.sources = {};
    sc.audio.recordApps = true;
    RunningSession rs;
    if (!StartSession(sc, &rs)) return false;
    Sleep(6000);
    const SessionStats st = rs.session->Stats();
    // Level of each track (temporary clip, deleted at once: it holds whatever this PC was playing).
    const std::wstring dir = TempDir(L"apps-real");
    const ExportResult er = ExportNow(*rs.session, 4.0, dir, L"Real");
    rs.session->Stop();
    if (er.ok) {
        edit::ClipInfo info;
        if (edit::ReadClipInfo(er.path, &info).ok()) {
            const auto boxes = mp4::InspectMp4File(er.path);
            std::printf("  track levels (RMS):");
            for (const auto& t : boxes.tracks) {
                if (t.handler != "soun") continue;
                const auto x = DecodeTrackMono(er.path, t.trackId, info.duration);
                double sum = 0;
                for (float v : x) sum += static_cast<double>(v) * v;
                std::printf(" [%s %.4f]", t.name.c_str(), x.empty() ? 0.0 : std::sqrt(sum / x.size()));
            }
            std::printf("\n");
        }
    }
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::printf("  session: %u app client(s) open, %u app track(s) (apps that made a sound), %llu frames mixed\n",
                st.audio.appsCapturing, st.audio.appTracks, static_cast<unsigned long long>(st.audio.framesMixed));
    Check(st.audio.framesMixed > 3 * 48000, "the mix runs with only app sources");
    Check(st.audio.appsCapturing >= std::min<size_t>(apps.size(), 1) || apps.empty(),
          "a capture client opens for the apps that were found");
    return g_failures == 0;
}

}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 2) {
        std::printf("usage: liteclip_integration <encoder_detect|pipeline|av_sync|capture_real|export_concurrent|"
                    "buffer_soak|budget_disk_software>\n");
        return 2;
    }
    ComInit com(COINIT_MULTITHREADED);
    MfInit mf;
    const std::wstring logDir = TempDir(L"logs");
    log::Init(logDir);
    const std::string name = argv[1];
    std::printf("integration test: %s\n", name.c_str());
    const std::map<std::string, std::function<bool()>> tests = {
        {"encoder_detect", TestEncoderDetect},       {"pipeline", TestPipeline}, {"editor_export", TestEditorExport}, {"editor_ui", TestEditorUi},
        {"gallery_delete", TestGalleryDelete},       {"toast", TestToast},
        {"app_tracks", TestAppTracks},               {"app_capture_real", TestAppCaptureReal},
        {"av_sync", TestAvSync},                     {"capture_real", TestCaptureReal},
        {"export_concurrent", TestExportConcurrent}, {"buffer_soak", TestBufferSoak},
        {"budget_disk_software", TestBudgetDiskSoftware},
        {"audio_pause_resume", TestAudioPauseResume},
    };
    auto it = tests.find(name);
    if (it == tests.end()) {
        std::printf("unknown test\n");
        return 2;
    }
    bool ok = false;
    try {
        ok = it->second();
    } catch (const std::exception& e) {
        std::printf("  exception: %s\n", e.what());
    } catch (const winrt::hresult_error& e) {
        std::printf("  WinRT exception: %s\n", N(std::wstring(e.message())).c_str());
    }
    ok = ok && g_failures == 0;
    log::Shutdown();
    std::printf("RESULT %s (%d failed checks)\n", ok ? "PASS" : "FAIL", g_failures);
    return ok ? 0 : 1;
}
