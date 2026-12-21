#pragma once
// What the editor needs to know about a clip file: duration, picture, and which audio tracks it
// can mix. LiteClip clips carry a mixed track plus one disabled track per source ("Game",
// "Other apps", "Microphone"); the editor mixes the source tracks. Other MP4 files (and clips
// from before per-source tracks) expose their audio as one editable track.

#include "core/Util.h"

#include <cstdint>
#include <string>
#include <vector>

namespace lc::edit {

struct ClipAudioTrack {
    // LiteClip source tracks are read by MP4 track id (Media Foundation numbers streams in its own
    // order and does not expose track names); other audio by Media Foundation stream index.
    uint32_t trackId = 0;     // 0: use `stream`
    DWORD stream = 0;
    std::wstring name;        // "Game", "Microphone", ... or "Audio"
};

struct ClipInfo {
    std::wstring path;
    int64_t duration = 0;     // 100 ns
    DWORD videoStream = 0;
    uint32_t width = 0, height = 0;  // visible picture
    double fps = 0;
    uint32_t videoKbps = 0;   // average video bitrate
    std::vector<ClipAudioTrack> tracks;  // editable audio tracks, in clip order
    bool perSourceTracks = false;        // the tracks are separate sources (not one mixed track)
    uint64_t fileBytes = 0;
};

Status ReadClipInfo(const std::wstring& path, ClipInfo* out);

// Lower-cased track name to a stable kind used for icons/colors: "game", "other", "mic", "audio".
std::wstring TrackKind(const std::wstring& name);

}  // namespace lc::edit
