#include "core/Config.h"

#include "core/Util.h"

#include <cmath>

namespace lc {

BufferRequest Config::ToBufferRequest() const {
    BufferRequest r;
    r.videoKbps = EffectiveVideoBitrateKbps();
    SetAudioSources(r, AudioSourceCount(), RecordsApps() ? kAppTrackSlots : 0);
    r.replaySeconds = replaySeconds;
    r.fps = fps;
    r.resolution = resolution;
    r.diskBacked = diskBackedBuffer;
    return r;
}

uint32_t Config::AudioSourceCount() const {
    const bool game = mode == CaptureMode::Game;
    return static_cast<uint32_t>(game && captureAudio) + static_cast<uint32_t>(microphoneEnabled);
}

bool Config::RecordsApps() const { return mode == CaptureMode::Game ? captureOtherAudio : captureAudio; }

json::Value ConfigToJson(const Config& c) {
    json::Value v;
    v.set("version", kConfigVersion);
    v.set("captureMode", c.mode == CaptureMode::Game ? "game" : "desktop");
    v.set("gameCaptureEnabled", c.gameCaptureEnabled);
    v.set("pauseWhenUnfocused", c.pauseWhenUnfocused);
    v.set("display", WideToUtf8(c.displayDevice));
    v.set("resolution", PresetKey(c.resolution));
    v.set("fps", static_cast<int>(c.fps));
    v.set("autoBitrate", c.autoBitrate);
    v.set("bitrateKbps", static_cast<int>(c.manualBitrateKbps));
    v.set("replaySeconds", static_cast<double>(c.replaySeconds));
    v.set("outputDirectory", WideToUtf8(c.outputDirectory));
    v.set("hotkey", WideToUtf8(FormatHotkey(c.hotkey)));
    v.set("saveSound", c.saveSoundEnabled);
    v.set("saveSoundFile", WideToUtf8(c.saveSoundFile));
    v.set("captureAudio", c.captureAudio);
    v.set("captureOtherAudio", c.captureOtherAudio);
    v.set("microphoneEnabled", c.microphoneEnabled);
    v.set("microphoneDevice", WideToUtf8(c.microphoneDeviceId));
    json::Array apps;
    for (const auto& a : c.appVolumes) {
        json::Value e;
        e.set("app", WideToUtf8(a.app));
        e.set("name", WideToUtf8(a.name));
        e.set("volume", std::round(static_cast<double>(a.volume) * 100) / 100);
        e.set("muted", a.muted);
        apps.push_back(std::move(e));
    }
    v.set("appVolumes", json::Value(std::move(apps)));
    json::Array games, ignored;
    for (const auto& g : c.userGames) games.emplace_back(WideToUtf8(g));
    for (const auto& g : c.ignoredApps) ignored.emplace_back(WideToUtf8(g));
    v.set("userGames", json::Value(std::move(games)));
    v.set("ignoredApps", json::Value(std::move(ignored)));
    v.set("launchAtStartup", c.launchAtStartup);
    v.set("closeToTray", c.closeToTray);
    v.set("diskBackedBuffer", c.diskBackedBuffer);
    v.set("allowSoftwareEncoder", c.allowSoftwareEncoder);
    return v;
}

namespace {

class Reader {
public:
    Reader(const json::Value& v, std::vector<std::wstring>* warnings) : v_(v), w_(warnings) {}

    void Warn(const char* key, const wchar_t* what) {
        if (w_) w_->push_back(Utf8ToWide(key) + L": " + what);
    }

    bool Bool(const char* key, bool def) {
        const json::Value* x = v_.find(key);
        if (!x) return def;
        if (!x->isBool()) { Warn(key, L"expected true/false; using default"); return def; }
        return x->asBool();
    }

    uint32_t UInt(const char* key, uint32_t def, uint32_t lo, uint32_t hi) {
        const json::Value* x = v_.find(key);
        if (!x) return def;
        const double d = x->asNumber(-1);
        if (!x->isNumber() || d != std::floor(d) || d < lo || d > hi) {
            Warn(key, L"out of range; using default");
            return def;
        }
        return static_cast<uint32_t>(d);
    }

    std::wstring String(const char* key, const std::wstring& def, size_t maxLen = 1024) {
        const json::Value* x = v_.find(key);
        if (!x) return def;
        if (!x->isString()) { Warn(key, L"expected text; using default"); return def; }
        std::wstring s = Utf8ToWide(x->asString());
        if (s.size() > maxLen) { Warn(key, L"too long; using default"); return def; }
        for (wchar_t c : s)
            if (c < 0x20) { Warn(key, L"contains control characters; using default"); return def; }
        return s;
    }

    std::vector<std::wstring> StringList(const char* key, size_t maxItems = 256) {
        std::vector<std::wstring> out;
        const json::Value* x = v_.find(key);
        if (!x) return out;
        if (!x->isArray()) { Warn(key, L"expected a list; ignoring"); return out; }
        for (const auto& item : x->asArray()) {
            if (out.size() >= maxItems) { Warn(key, L"too many entries; extra entries ignored"); break; }
            if (!item.isString()) continue;
            std::wstring s = Trim(Utf8ToWide(item.asString()));
            bool ok = !s.empty() && s.size() <= MAX_PATH * 2;
            for (wchar_t c : s) ok = ok && c >= 0x20;
            if (!ok) { Warn(key, L"invalid entry ignored"); continue; }
            bool dup = false;
            for (const auto& e : out) dup = dup || IEquals(e, s);
            if (!dup) out.push_back(std::move(s));
        }
        return out;
    }

private:
    const json::Value& v_;
    std::vector<std::wstring>* w_;
};

bool IsValidDirectoryText(const std::wstring& p) {
    if (p.empty()) return true;
    // Must be an absolute local or UNC path without wildcard or device-namespace tricks.
    if (p.size() > 32000) return false;
    if (p.find_first_of(L"<>\"|?*") != std::wstring::npos) return false;
    if (p.rfind(L"\\\\?\\", 0) == 0 || p.rfind(L"\\\\.\\", 0) == 0) return false;
    const bool drive = p.size() >= 3 && iswalpha(p[0]) && p[1] == L':' && (p[2] == L'\\' || p[2] == L'/');
    const bool unc = p.size() >= 3 && p[0] == L'\\' && p[1] == L'\\';
    if (!drive && !unc) return false;
    // Colons are only allowed as the drive separator.
    return p.find(L':', 2) == std::wstring::npos;
}

// "appVolumes": [{"app": "spotify.exe", "name": "Spotify", "volume": 0.5, "muted": false}, ...]
std::vector<AppVolume> ReadAppVolumes(const json::Value* x, std::vector<std::wstring>* warnings) {
    std::vector<AppVolume> out;
    if (!x) return out;
    auto warn = [&](const wchar_t* what) {
        if (warnings) warnings->push_back(std::wstring(L"appVolumes: ") + what);
    };
    if (!x->isArray()) {
        warn(L"expected a list; ignoring");
        return out;
    }
    auto text = [](const json::Value* s, size_t maxLen, std::wstring* t) {
        if (!s || !s->isString()) return false;
        *t = Trim(Utf8ToWide(s->asString()));
        if (t->empty() || t->size() > maxLen) return false;
        for (wchar_t c : *t)
            if (c < 0x20) return false;
        return true;
    };
    for (const auto& item : x->asArray()) {
        if (out.size() >= 200) {
            warn(L"too many entries; extra entries ignored");
            break;
        }
        AppVolume a;
        const json::Value* vol = item.find("volume");
        const json::Value* muted = item.find("muted");
        if (!text(item.find("app"), MAX_PATH, &a.app) || (vol && !vol->isNumber()) || (muted && !muted->isBool())) {
            warn(L"invalid entry ignored");
            continue;
        }
        a.app = ToLower(a.app);
        std::wstring name;
        a.name = text(item.find("name"), 128, &name) ? name : std::wstring();
        const double v = vol ? vol->asNumber() : 1.0;
        if (!std::isfinite(v) || v < 0 || v > kMaxAppVolume) {
            warn(L"volume out of range; using 100%");
            a.volume = 1.0f;
        } else {
            a.volume = static_cast<float>(v);
        }
        a.muted = muted && muted->asBool();
        if (FindAppVolume(out, a.app)) continue;  // first entry wins
        out.push_back(std::move(a));
    }
    return out;
}

}  // namespace

bool MigrateConfigJson(json::Value& v, std::vector<std::wstring>* notes) {
    const json::Value* ver = v.find("version");
    const int version = ver && ver->isNumber() ? static_cast<int>(ver->asNumber()) : 0;
    if (version > kConfigVersion) return false;
    if (version < 1) {
        // Version 0 (pre-release drafts) used "bufferSeconds" and "mode"; rename them.
        if (const json::Value* old = v.find("bufferSeconds"); old && !v.find("replaySeconds")) {
            v.set("replaySeconds", *old);
            if (notes) notes->push_back(L"Migrated bufferSeconds to replaySeconds.");
        }
        if (const json::Value* old = v.find("mode"); old && !v.find("captureMode")) {
            v.set("captureMode", *old);
            if (notes) notes->push_back(L"Migrated mode to captureMode.");
        }
        v.set("version", 1);
    }
    if (version < 2) {
        // Version 2 records every app's audio and the microphone (each on its own track, muted per
        // clip in the editor). Turn both on once for existing settings.
        v.set("captureOtherAudio", true);
        v.set("microphoneEnabled", true);
        if (notes) notes->push_back(L"Settings updated: other apps' audio and the microphone are now recorded on their own tracks.");
        v.set("version", 2);
    }
    return true;
}

Config ConfigFromJson(const json::Value& v, std::vector<std::wstring>* warnings) {
    Config c;  // defaults
    if (!v.isObject()) {
        if (warnings) warnings->push_back(L"configuration is not a JSON object; using defaults");
        return c;
    }
    Reader r(v, warnings);

    const std::wstring mode = r.String("captureMode", L"game", 16);
    if (mode == L"game") c.mode = CaptureMode::Game;
    else if (mode == L"desktop") c.mode = CaptureMode::Desktop;
    else r.Warn("captureMode", L"unknown mode; using game detection");

    c.gameCaptureEnabled = r.Bool("gameCaptureEnabled", c.gameCaptureEnabled);
    c.pauseWhenUnfocused = r.Bool("pauseWhenUnfocused", false);
    c.displayDevice = r.String("display", L"", 64);
    if (!c.displayDevice.empty() && c.displayDevice.rfind(L"\\\\.\\DISPLAY", 0) != 0) {
        r.Warn("display", L"not a display device name; using the primary display");
        c.displayDevice.clear();
    }

    const std::wstring res = r.String("resolution", L"1080p", 16);
    if (!PresetFromKey(WideToUtf8(res), &c.resolution)) {
        r.Warn("resolution", L"unknown resolution; using 1080p");
        c.resolution = ResolutionPreset::P1080;
    }
    const uint32_t fps = r.UInt("fps", 60, 1, 1000);
    if (fps == 30 || fps == 60) c.fps = fps;
    else r.Warn("fps", L"only 30 or 60 are supported; using 60");

    c.autoBitrate = r.Bool("autoBitrate", true);
    c.manualBitrateKbps = r.UInt("bitrateKbps", 15000, kMinBitrateKbps, kMaxBitrateKbps);
    c.replaySeconds = r.UInt("replaySeconds", 60, kMinReplaySeconds, UINT32_MAX);

    c.outputDirectory = r.String("outputDirectory", L"", 32000);
    if (!IsValidDirectoryText(c.outputDirectory)) {
        r.Warn("outputDirectory", L"not a valid absolute folder path; using the default folder");
        c.outputDirectory.clear();
    }

    const std::wstring hk = r.String("hotkey", L"Ctrl+Shift+F10", 64);
    if (auto parsed = ParseHotkey(hk); parsed && ValidateHotkey(*parsed)) c.hotkey = *parsed;
    else r.Warn("hotkey", L"invalid hotkey; using Ctrl+Shift+F10");
    c.saveSoundFile = r.String("saveSoundFile", L"", 32000);
    if (!c.saveSoundFile.empty() && !IsValidDirectoryText(c.saveSoundFile)) {
        r.Warn("saveSoundFile", L"not an absolute file path; no clip-saved sound");
        c.saveSoundFile.clear();
    }
    c.saveSoundEnabled = r.Bool("saveSound", false) && !c.saveSoundFile.empty();

    c.captureAudio = r.Bool("captureAudio", true);
    c.captureOtherAudio = r.Bool("captureOtherAudio", true);
    c.microphoneEnabled = r.Bool("microphoneEnabled", true);
    c.microphoneDeviceId = r.String("microphoneDevice", L"", 512);
    c.appVolumes = ReadAppVolumes(v.find("appVolumes"), warnings);

    c.userGames = r.StringList("userGames");
    c.ignoredApps = r.StringList("ignoredApps");

    c.launchAtStartup = r.Bool("launchAtStartup", false);
    c.closeToTray = r.Bool("closeToTray", false);
    c.diskBackedBuffer = r.Bool("diskBackedBuffer", false);
    c.allowSoftwareEncoder = r.Bool("allowSoftwareEncoder", false);
    return c;
}

bool RequiresPipelineRestart(const Config& a, const Config& b) {
    return a.mode != b.mode || a.displayDevice != b.displayDevice || a.resolution != b.resolution || a.fps != b.fps ||
           a.EffectiveVideoBitrateKbps() != b.EffectiveVideoBitrateKbps() || a.replaySeconds != b.replaySeconds ||
           a.captureAudio != b.captureAudio || a.captureOtherAudio != b.captureOtherAudio ||
           a.microphoneEnabled != b.microphoneEnabled || a.microphoneDeviceId != b.microphoneDeviceId ||
           a.diskBackedBuffer != b.diskBackedBuffer || a.allowSoftwareEncoder != b.allowSoftwareEncoder;
}

}  // namespace lc
