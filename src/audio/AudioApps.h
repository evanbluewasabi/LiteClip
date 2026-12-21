#pragma once
// Which apps play sound: every audio session on every active playback device, grouped by app.
// Each app maps to the process tree LiteClip captures with per-process loopback, so an app made of
// several processes (Discord, browsers) is one source and one clip track.

#include <windows.h>

#include <set>
#include <string>
#include <vector>

namespace lc {

struct AudioApp {
    DWORD pid = 0;          // root of the process tree to capture (INCLUDE_TARGET_PROCESS_TREE)
    std::wstring key;       // lower-case executable name, "spotify.exe"
    std::wstring name;      // display name from the executable's version info, "Spotify"
    bool playing = false;   // a session of this app is active right now
};

// Apps with an audio session (active or idle) on an active playback device. Never includes
// LiteClip itself, Windows system sounds, or `excludeTree` (the game) and its child processes; an
// app is also never mapped to a process tree that contains the game. Call with COM initialized.
// seen (optional): session owners handled by an earlier call are skipped, and new ones are added,
// so a repeated scan with nothing new costs only the session enumeration (no process snapshot).
std::vector<AudioApp> FindAudioApps(DWORD excludeTree, std::set<DWORD>* seen = nullptr);

// The display name for a process: FileDescription from its executable's version resource,
// otherwise the executable name without ".exe". Cached by executable path.
std::wstring AppDisplayName(DWORD pid, const std::wstring& exeName);

// Audio routers (Voicemeeter, Virtual Audio Cable's Audio Repeater, Audio Router) play other apps'
// sound again: recording them would put those apps in a clip twice. Each app is recorded itself.
bool IsAudioRouter(const std::wstring& exe);

// The same display name for an executable file (an app added by hand in settings).
std::wstring AppDisplayNameForPath(const std::wstring& path);

// Process-tree logic, separated for unit tests. parentOf/exeOf describe a process snapshot.
struct ProcessEntry {
    DWORD pid = 0;
    DWORD parent = 0;
    std::wstring exe;  // lower-case executable name
};
// True when `pid` is `ancestor` or one of its descendants.
bool IsInTree(const std::vector<ProcessEntry>& procs, DWORD pid, DWORD ancestor);
// The process tree to capture for a session owned by `pid`: climbs to the outermost parent with
// the same executable name, then out of a WebView2 host into the app that embeds it, never to a
// process whose tree contains `excludeTree`. Returns 0 when `pid` itself is the game, inside the
// game's tree, or an ancestor of it.
DWORD CaptureRoot(const std::vector<ProcessEntry>& procs, DWORD pid, DWORD excludeTree);

}  // namespace lc
