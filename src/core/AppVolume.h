#pragma once
// Saved per-app audio volumes ("Spotify 50%, Discord 150%, Firefox muted"). They set each app's
// level in a new clip's playable mix and the editor's starting values; every app is still
// recorded at full volume on its own track, so a clip can always be remixed in the editor.

#include "core/Util.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace lc {

constexpr float kMaxAppVolume = 2.0f;  // 200 %

struct AppVolume {
    std::wstring app;    // lower-case executable name, e.g. "spotify.exe" (the key)
    std::wstring name;   // display name, e.g. "Spotify" (also the clip track's name)
    float volume = 1.0f; // 0 .. kMaxAppVolume
    bool muted = false;

    float Gain() const { return muted ? 0.0f : std::clamp(volume, 0.0f, kMaxAppVolume); }
    bool IsDefault() const { return !muted && std::abs(volume - 1.0f) < 0.005f; }
    bool operator==(const AppVolume& o) const {
        return IEquals(app, o.app) && name == o.name && volume == o.volume && muted == o.muted;
    }
};

// The saved entry for an executable (case-insensitive), or nullptr.
inline const AppVolume* FindAppVolume(const std::vector<AppVolume>& list, const std::wstring& app) {
    for (const auto& v : list)
        if (IEquals(v.app, app)) return &v;
    return nullptr;
}

// The saved entry for a clip track name (case-insensitive), or nullptr. Clips store only track
// names, so the editor matches its starting values by name.
inline const AppVolume* FindAppVolumeByName(const std::vector<AppVolume>& list, const std::wstring& name) {
    for (const auto& v : list)
        if (!v.name.empty() && IEquals(v.name, name)) return &v;
    return nullptr;
}

inline float AppGain(const std::vector<AppVolume>& list, const std::wstring& app) {
    const AppVolume* v = FindAppVolume(list, app);
    return v ? v->Gain() : 1.0f;
}

}  // namespace lc
