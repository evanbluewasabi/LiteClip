#include "audio/AudioApps.h"

#include "core/Util.h"

#include <audioclient.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <tlhelp32.h>

#include <map>
#include <mutex>
#include <unordered_map>

namespace lc {
namespace {

const ProcessEntry* Find(const std::vector<ProcessEntry>& procs, DWORD pid) {
    for (const auto& p : procs)
        if (p.pid == pid) return &p;
    return nullptr;
}

std::vector<ProcessEntry> SnapshotProcesses() {
    std::vector<ProcessEntry> out;
    UniqueHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snap.valid()) return out;
    PROCESSENTRY32W pe{sizeof(pe)};
    for (BOOL ok = Process32FirstW(snap.get(), &pe); ok; ok = Process32NextW(snap.get(), &pe))
        out.push_back({pe.th32ProcessID, pe.th32ParentProcessID, ToLower(pe.szExeFile)});
    return out;
}

std::wstring ImagePath(DWORD pid) {
    UniqueHandle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!h.valid()) return {};
    wchar_t buf[MAX_PATH * 2];
    DWORD n = static_cast<DWORD>(std::size(buf));
    return QueryFullProcessImageNameW(h.get(), 0, buf, &n) ? std::wstring(buf, n) : std::wstring();
}

std::wstring FileDescription(const std::wstring& path) {
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    if (size == 0 || size > (1u << 20)) return {};
    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return {};
    struct Translation {
        WORD language, codePage;
    };
    Translation* tr = nullptr;
    UINT trLen = 0;
    std::vector<Translation> tries;
    if (VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&tr), &trLen) && tr)
        for (UINT i = 0; i < trLen / sizeof(Translation); ++i) tries.push_back(tr[i]);
    tries.push_back({0x0409, 0x04B0});  // English (US), Unicode
    tries.push_back({0x0409, 0x04E4});
    for (const auto& t : tries) {
        wchar_t key[64];
        swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\FileDescription", t.language, t.codePage);
        wchar_t* value = nullptr;
        UINT len = 0;
        if (VerQueryValueW(data.data(), key, reinterpret_cast<void**>(&value), &len) && value && len > 1) {
            std::wstring s = Trim(std::wstring(value, wcsnlen(value, len)));
            if (!s.empty()) return s;
        }
    }
    return {};
}

// Names LiteClip already uses for its own tracks: an app with such a name gets " (app)" added.
bool IsReservedTrackName(const std::wstring& n) {
    for (const wchar_t* r : {L"Mix", L"Game", L"Microphone", L"Other apps", L"All audio", L"System audio", L"Audio"})
        if (IEquals(n, r)) return true;
    return false;
}

}  // namespace

bool IsAudioRouter(const std::wstring& exe) {
    const std::wstring e = ToLower(exe);
    return e.starts_with(L"voicemeeter") || e.starts_with(L"audiorepeater") || e == L"audiorouter.exe";
}

bool IsInTree(const std::vector<ProcessEntry>& procs, DWORD pid, DWORD ancestor) {
    if (ancestor == 0) return false;
    // Walk up from pid; a bounded walk guards against parent-id cycles (ids are reused).
    for (int depth = 0; pid != 0 && depth < 64; ++depth) {
        if (pid == ancestor) return true;
        const ProcessEntry* p = Find(procs, pid);
        if (!p || p->parent == pid) return false;
        pid = p->parent;
    }
    return false;
}

DWORD CaptureRoot(const std::vector<ProcessEntry>& procs, DWORD pid, DWORD excludeTree) {
    if (excludeTree && (IsInTree(procs, pid, excludeTree) || IsInTree(procs, excludeTree, pid))) return 0;
    const ProcessEntry* self = Find(procs, pid);
    if (!self) return pid;
    // A capture root must not contain the game: INCLUDE_TARGET_PROCESS_TREE would record it twice.
    auto usable = [&](DWORD candidate) { return !excludeTree || !IsInTree(procs, excludeTree, candidate); };
    DWORD root = pid;
    const ProcessEntry* cur = self;
    for (int depth = 0; depth < 64; ++depth) {
        const ProcessEntry* parent = Find(procs, cur->parent);
        if (!parent || parent->pid == cur->pid || parent->exe != self->exe || !usable(parent->pid)) break;
        root = parent->pid;
        cur = parent;
    }
    // Apps built on WebView2 (Teams, Widgets, ...) play sound from msedgewebview2.exe children:
    // name and capture the app that hosts them.
    if (cur->exe == L"msedgewebview2.exe") {
        const ProcessEntry* host = Find(procs, cur->parent);
        if (host && host->exe != L"explorer.exe" && host->exe != L"svchost.exe" && usable(host->pid)) root = host->pid;
    }
    return root;
}

namespace {
std::wstring NameFor(const std::wstring& path, const std::wstring& exeName) {
    static std::mutex m;
    static std::unordered_map<std::wstring, std::wstring> cache;  // lower-case path -> name
    const std::wstring key = ToLower(path.empty() ? exeName : path);
    {
        std::lock_guard lock(m);
        if (auto it = cache.find(key); it != cache.end()) return it->second;
    }
    std::wstring name = path.empty() ? std::wstring() : FileDescription(path);
    if (name.empty()) {
        name = exeName;
        if (name.size() > 4 && IEquals(name.substr(name.size() - 4), L".exe")) name.resize(name.size() - 4);
        if (!name.empty()) name[0] = static_cast<wchar_t>(towupper(name[0]));
    }
    if (name.size() > 64) name.resize(64);
    if (IsReservedTrackName(name)) name += L" (app)";
    std::lock_guard lock(m);
    if (cache.size() > 512) cache.clear();
    cache.emplace(key, name);
    return name;
}
}  // namespace

std::wstring AppDisplayName(DWORD pid, const std::wstring& exeName) { return NameFor(ImagePath(pid), exeName); }

std::wstring AppDisplayNameForPath(const std::wstring& path) { return NameFor(path, ToLower(FileNameOf(path))); }

std::vector<AudioApp> FindAudioApps(DWORD excludeTree, std::set<DWORD>* seen) {
    // Session owners on every active playback device.
    std::map<DWORD, bool> owners;  // pid -> playing
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return {};
    ComPtr<IMMDeviceCollection> devices;
    if (FAILED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices))) return {};
    UINT count = 0;
    devices->GetCount(&count);
    for (UINT d = 0; d < count; ++d) {
        ComPtr<IMMDevice> dev;
        ComPtr<IAudioSessionManager2> mgr;
        ComPtr<IAudioSessionEnumerator> sessions;
        if (FAILED(devices->Item(d, &dev)) ||
            FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(mgr.GetAddressOf()))) ||
            FAILED(mgr->GetSessionEnumerator(&sessions)))
            continue;
        int n = 0;
        sessions->GetCount(&n);
        for (int i = 0; i < n; ++i) {
            ComPtr<IAudioSessionControl> ctl;
            ComPtr<IAudioSessionControl2> ctl2;
            if (FAILED(sessions->GetSession(i, &ctl)) || FAILED(ctl.As(&ctl2))) continue;
            if (ctl2->IsSystemSoundsSession() == S_OK) continue;
            AudioSessionState state = AudioSessionStateExpired;
            if (FAILED(ctl2->GetState(&state)) || state == AudioSessionStateExpired) continue;
            DWORD pid = 0;
            const HRESULT hr = ctl2->GetProcessId(&pid);
            // Anything but S_OK (e.g. the documented AUDCLNT_S_NO_SINGLE_PROCESS) has no single owner.
            if (hr != S_OK || pid == 0) continue;
            owners[pid] = owners[pid] || state == AudioSessionStateActive;
        }
    }
    if (seen) {
        std::erase_if(owners, [&](const auto& o) { return seen->contains(o.first); });
        for (const auto& o : owners) seen->insert(o.first);
    }
    if (owners.empty()) return {};

    const std::vector<ProcessEntry> procs = SnapshotProcesses();
    const DWORD self = GetCurrentProcessId();
    std::vector<AudioApp> apps;
    for (const auto& [pid, playing] : owners) {
        if (IsInTree(procs, pid, self)) continue;  // LiteClip's own clip preview
        const DWORD root = CaptureRoot(procs, pid, excludeTree);
        if (root == 0 || root == self) continue;
        bool merged = false;
        for (auto& a : apps)
            if (a.pid == root) {
                a.playing = a.playing || playing;
                merged = true;
            }
        if (merged) continue;
        const ProcessEntry* p = Find(procs, root);
        AudioApp a;
        a.pid = root;
        a.key = p ? p->exe : L"";
        if (a.key.empty() || IsAudioRouter(a.key)) continue;  // exited, or re-plays other apps
        a.name = AppDisplayName(root, a.key);
        a.playing = playing;
        apps.push_back(std::move(a));
    }
    return apps;
}

}  // namespace lc
