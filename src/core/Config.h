#pragma once
// User preferences, their JSON schema (versioned), validation and migration.

#include "core/AppVolume.h"
#include "core/Budget.h"
#include "core/Hotkey.h"
#include "core/Json.h"

#include <string>
#include <vector>

namespace lc {

enum class CaptureMode : uint8_t { Game, Desktop };

constexpr int kConfigVersion = 2;

// Replay-duration presets offered by the UI (seconds). "Custom" is any other valid value.
inline constexpr uint32_t kReplayPresets[] = {15, 30, 45, 60, 90, 120, 180, 300, 600};

struct Config {
    int version = kConfigVersion;

    CaptureMode mode = CaptureMode::Game;
    // Game mode only: whether detection is armed. Desktop capture is never re-enabled on launch.
    bool gameCaptureEnabled = true;
    // Game mode only: pause while another window has focus. Off by default: window capture records
    // only the game's own window, even when other windows cover it. A minimized game always pauses.
    bool pauseWhenUnfocused = false;
    std::wstring displayDevice;  // "\\.\DISPLAY1"; empty = primary

    ResolutionPreset resolution = ResolutionPreset::P1080;
    uint32_t fps = 60;
    bool autoBitrate = true;
    uint32_t manualBitrateKbps = 15000;
    uint32_t replaySeconds = 60;

    std::wstring outputDirectory;  // empty = %USERPROFILE%\Videos\Clips
    Hotkey hotkey{};
    // Sound played when a clip is saved. The file is remembered while the sound is off; files
    // chosen in the UI are copied into <data>\sounds so they keep working if the original moves.
    bool saveSoundEnabled = false;
    std::wstring saveSoundFile;

    bool captureAudio = true;               // game audio (game mode) / system audio (desktop mode)
    bool captureOtherAudio = true;          // game mode: every other app's audio as well, each app on its own track
    bool allowSystemAudioFallback = false;  // unused since version 2 (other apps are recorded instead)
    bool microphoneEnabled = true;          // recorded on its own track; muted per clip in the editor
    std::wstring microphoneDeviceId;        // empty = default capture device
    std::vector<AppVolume> appVolumes;      // saved per-app volumes (playable mix + editor defaults)

    std::vector<std::wstring> userGames;    // executable paths or names always treated as games
    std::vector<std::wstring> ignoredApps;  // executable names never treated as games

    bool launchAtStartup = false;
    bool closeToTray = false;
    bool diskBackedBuffer = false;
    bool allowSoftwareEncoder = false;

    uint32_t EffectiveVideoBitrateKbps() const {
        return autoBitrate ? DefaultVideoBitrateKbps(resolution, fps) : manualBitrateKbps;
    }
    BufferRequest ToBufferRequest() const;
    // Fixed audio sources this configuration records in its capture mode (game, microphone; each a
    // clip track), and whether other apps are recorded (each app its own track, up to kAppTrackSlots).
    uint32_t AudioSourceCount() const;
    bool RecordsApps() const;
};

// Serialization. FromJson validates every field; invalid or missing values fall back to the
// default and a human-readable note is appended to warnings.
json::Value ConfigToJson(const Config& c);
Config ConfigFromJson(const json::Value& v, std::vector<std::wstring>* warnings);

// Migrates an older document in place to kConfigVersion. Returns false when the version is
// newer than this build understands (the caller then keeps defaults and the file untouched).
bool MigrateConfigJson(json::Value& v, std::vector<std::wstring>* notes);

// True when changing from a to b requires tearing down and rebuilding the capture pipeline
// (and therefore clears the replay buffer).
bool RequiresPipelineRestart(const Config& a, const Config& b);

}  // namespace lc
