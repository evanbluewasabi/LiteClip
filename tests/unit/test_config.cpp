#include "Test.h"
#include "core/Config.h"
#include "core/ConfigStore.h"
#include "core/Util.h"

#include <filesystem>

using namespace lc;

TEST(config_defaults_match_spec) {
    Config c;
    CHECK(c.mode == CaptureMode::Game);
    CHECK(c.gameCaptureEnabled);
    CHECK(c.resolution == ResolutionPreset::P1080);
    CHECK_EQ(c.fps, 60u);
    CHECK_EQ(c.replaySeconds, 60u);
    CHECK_EQ(c.EffectiveVideoBitrateKbps(), 15000u);
    CHECK(c.microphoneEnabled);   // always recorded on its own track since version 2
    CHECK(c.captureOtherAudio);
    CHECK(!c.launchAtStartup);
    CHECK(!c.allowSoftwareEncoder);
    CHECK(!c.diskBackedBuffer);
    CHECK_EQ(FormatHotkey(c.hotkey), std::wstring(L"Ctrl+Shift+F10"));
}

TEST(config_json_roundtrip) {
    Config c;
    c.mode = CaptureMode::Desktop;
    c.displayDevice = L"\\\\.\\DISPLAY2";
    c.resolution = ResolutionPreset::P1440;
    c.fps = 30;
    c.autoBitrate = false;
    c.manualBitrateKbps = 25000;
    c.replaySeconds = 300;
    c.outputDirectory = L"D:\\Clips \u00e9";
    c.hotkey = {MOD_ALT, VK_F9};
    c.microphoneEnabled = true;
    c.userGames = {L"C:\\Games\\a.exe"};
    c.ignoredApps = {L"b.exe"};
    std::vector<std::wstring> warnings;
    const Config back = ConfigFromJson(ConfigToJson(c), &warnings);
    CHECK(warnings.empty());
    CHECK(back.mode == CaptureMode::Desktop);
    CHECK_EQ(back.displayDevice, c.displayDevice);
    CHECK(back.resolution == ResolutionPreset::P1440);
    CHECK_EQ(back.fps, 30u);
    CHECK(!back.autoBitrate);
    CHECK_EQ(back.manualBitrateKbps, 25000u);
    CHECK_EQ(back.replaySeconds, 300u);
    CHECK_EQ(back.outputDirectory, c.outputDirectory);
    CHECK(back.hotkey == c.hotkey);
    CHECK(back.microphoneEnabled);
    CHECK_EQ(back.userGames.size(), size_t(1));
    CHECK_EQ(back.ignoredApps.size(), size_t(1));
}

TEST(config_invalid_values_fall_back_with_warnings) {
    auto v = json::Parse(R"({"version":1,"captureMode":"weird","resolution":"999p","fps":144,
        "replaySeconds":0,"bitrateKbps":5,"hotkey":"Shift+A","autoBitrate":"yes"})");
    REQUIRE(v.has_value());
    std::vector<std::wstring> warnings;
    const Config c = ConfigFromJson(*v, &warnings);
    const Config d;
    CHECK(c.mode == d.mode);
    CHECK(c.resolution == d.resolution);
    CHECK_EQ(c.fps, d.fps);
    CHECK_EQ(c.replaySeconds, d.replaySeconds);
    CHECK_EQ(c.manualBitrateKbps, d.manualBitrateKbps);
    CHECK(c.hotkey == d.hotkey);
    CHECK(warnings.size() >= 6);
}

TEST(config_accepts_4k_alias_and_custom_duration) {
    auto v = json::Parse(R"({"version":1,"resolution":"4k","replaySeconds":75})");
    REQUIRE(v.has_value());
    std::vector<std::wstring> warnings;
    const Config c = ConfigFromJson(*v, &warnings);
    CHECK(c.resolution == ResolutionPreset::P2160);
    CHECK_EQ(c.replaySeconds, 75u);
    CHECK(warnings.empty());
}

TEST(config_migrates_version_0) {
    auto v = json::Parse(R"({"bufferSeconds":120,"mode":"desktop"})");
    REQUIRE(v.has_value());
    std::vector<std::wstring> notes;
    CHECK(MigrateConfigJson(*v, &notes));
    CHECK_EQ(v->find("version")->asNumber(), 2.0);
    std::vector<std::wstring> warnings;
    const Config c = ConfigFromJson(*v, &warnings);
    CHECK_EQ(c.replaySeconds, 120u);
    CHECK(c.mode == CaptureMode::Desktop);
}

TEST(config_migrates_version_1_turns_on_all_audio) {
    auto v = json::Parse(R"({"version":1,"microphoneEnabled":false,"captureAudio":true,"replaySeconds":30})");
    REQUIRE(v.has_value());
    std::vector<std::wstring> notes;
    CHECK(MigrateConfigJson(*v, &notes));
    CHECK_EQ(v->find("version")->asNumber(), 2.0);
    CHECK(!notes.empty());
    const Config c = ConfigFromJson(*v, nullptr);
    CHECK(c.microphoneEnabled);
    CHECK(c.captureOtherAudio);
    CHECK_EQ(c.replaySeconds, 30u);
    CHECK_EQ(c.AudioSourceCount(), 2u);  // game, microphone
    CHECK(c.RecordsApps());              // plus one track per app that plays sound
    BufferRequest r = c.ToBufferRequest();
    CHECK_EQ(r.audioTracks, 2u + kAppTrackSlots + 1);  // plus the mix
    CHECK_EQ(r.audioKbps, kAudioBitrateKbps + 2 * kAudioSourceTrackKbps + kAppTrackSlots * kAppTrackKbps);
}

TEST(config_app_volumes_round_trip) {
    Config c;
    c.appVolumes = {{L"spotify.exe", L"Spotify", 0.5f, false},
                    {L"discord.exe", L"Discord", 1.5f, false},
                    {L"firefox.exe", L"Firefox", 1.0f, true}};
    std::vector<std::wstring> warnings;
    const Config back = ConfigFromJson(json::Parse(json::Serialize(ConfigToJson(c))).value(), &warnings);
    CHECK(warnings.empty());
    REQUIRE(back.appVolumes.size() == 3);
    CHECK(back.appVolumes == c.appVolumes);
    CHECK_EQ(AppGain(back.appVolumes, L"SPOTIFY.EXE"), 0.5f);  // keys are case-insensitive
    CHECK_EQ(AppGain(back.appVolumes, L"discord.exe"), 1.5f);
    CHECK_EQ(AppGain(back.appVolumes, L"firefox.exe"), 0.0f);  // muted
    CHECK_EQ(AppGain(back.appVolumes, L"chrome.exe"), 1.0f);   // not listed: 100%
    CHECK(FindAppVolumeByName(back.appVolumes, L"discord") != nullptr);
}

TEST(config_app_volumes_are_validated) {
    auto v = json::Parse(R"({"version":2,"appVolumes":[
        {"app":"Spotify.exe","name":"Spotify","volume":0.25},
        {"app":"spotify.exe","name":"Duplicate","volume":2},
        {"app":"loud.exe","volume":9},
        {"app":"","volume":1},
        {"name":"no key"},
        {"app":"bad.exe","volume":"high"},
        {"app":"quiet.exe","muted":true}
    ]})");
    REQUIRE(v.has_value());
    std::vector<std::wstring> warnings;
    const Config c = ConfigFromJson(*v, &warnings);
    REQUIRE(c.appVolumes.size() == 3);
    CHECK(c.appVolumes[0].app == L"spotify.exe");  // lower-cased, first entry wins
    CHECK_EQ(c.appVolumes[0].volume, 0.25f);
    CHECK(c.appVolumes[1].app == L"loud.exe");
    CHECK_EQ(c.appVolumes[1].volume, 1.0f);         // out of range: 100%
    CHECK(c.appVolumes[2].muted);
    CHECK(warnings.size() >= 4);
    auto notList = json::Parse(R"({"version":2,"appVolumes":5})");
    warnings.clear();
    CHECK(ConfigFromJson(*notList, &warnings).appVolumes.empty());
    CHECK(!warnings.empty());
}

TEST(config_refuses_newer_version) {
    auto v = json::Parse(R"({"version":99})");
    REQUIRE(v.has_value());
    std::vector<std::wstring> notes;
    CHECK(!MigrateConfigJson(*v, &notes));
}

TEST(config_restart_detection) {
    Config a, b;
    CHECK(!RequiresPipelineRestart(a, b));
    b.launchAtStartup = true;
    CHECK(!RequiresPipelineRestart(a, b));
    b.outputDirectory = L"X:\\y";
    CHECK(!RequiresPipelineRestart(a, b));
    b.fps = 30;
    CHECK(RequiresPipelineRestart(a, b));
    Config c;
    c.replaySeconds = 90;
    CHECK(RequiresPipelineRestart(a, c));
    Config d;
    d.microphoneEnabled = false;
    CHECK(RequiresPipelineRestart(a, d));
    // App volumes change the running recording's mix; they never restart it.
    Config e;
    e.appVolumes = {{L"spotify.exe", L"Spotify", 0.5f, false}};
    CHECK(!RequiresPipelineRestart(a, e));
}

static std::wstring TempDir(const wchar_t* name) {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring dir = std::wstring(tmp) + L"liteclip-unit-" + name + L"-" + std::to_wstring(GetCurrentProcessId());
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

TEST(configstore_save_and_load) {
    const std::wstring dir = TempDir(L"cfg");
    Config c;
    c.replaySeconds = 45;
    c.mode = CaptureMode::Desktop;
    std::wstring err;
    CHECK(SaveConfig(dir + L"\\config.json", c, &err));
    const ConfigLoadResult r = LoadConfig(dir + L"\\config.json");
    CHECK(r.fileExisted);
    CHECK(!r.corrupted);
    CHECK_EQ(r.config.replaySeconds, 45u);
    CHECK(r.config.mode == CaptureMode::Desktop);
    CHECK(!std::filesystem::exists(dir + L"\\config.json.tmp"));
    std::filesystem::remove_all(dir);
}

TEST(configstore_corrupt_file_is_backed_up) {
    const std::wstring dir = TempDir(L"corrupt");
    const std::wstring path = dir + L"\\config.json";
    CHECK(WriteFileAtomic(path, "{ this is not json"));
    const ConfigLoadResult r = LoadConfig(path);
    CHECK(r.corrupted);
    CHECK(!r.backupPath.empty());
    CHECK(std::filesystem::exists(r.backupPath));
    CHECK(!std::filesystem::exists(path));
    CHECK_EQ(r.config.replaySeconds, Config{}.replaySeconds);
    std::filesystem::remove_all(dir);
}

TEST(configstore_missing_file_gives_defaults) {
    const std::wstring dir = TempDir(L"missing");
    const ConfigLoadResult r = LoadConfig(dir + L"\\config.json");
    CHECK(!r.fileExisted);
    CHECK(!r.corrupted);
    CHECK(r.config.mode == CaptureMode::Game);
    std::filesystem::remove_all(dir);
}

TEST(configstore_newer_version_left_untouched) {
    const std::wstring dir = TempDir(L"newer");
    const std::wstring path = dir + L"\\config.json";
    CHECK(WriteFileAtomic(path, "{\"version\": 7, \"replaySeconds\": 30}"));
    const ConfigLoadResult r = LoadConfig(path);
    CHECK(r.newerVersion);
    CHECK(std::filesystem::exists(path));
    std::filesystem::remove_all(dir);
}

TEST(configstore_locked_file_is_left_alone) {
    const std::wstring dir = TempDir(L"locked");
    const std::wstring path = dir + L"\\config.json";
    Config c;
    c.replaySeconds = 45;
    REQUIRE(SaveConfig(path, c));
    HANDLE lock = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(lock != INVALID_HANDLE_VALUE);
    const ConfigLoadResult locked = LoadConfig(path);
    CloseHandle(lock);
    CHECK(locked.fileExisted);
    CHECK(locked.unreadable);
    CHECK(!locked.corrupted);
    CHECK(!locked.SafeToSave());
    const ConfigLoadResult again = LoadConfig(path);
    CHECK(again.SafeToSave());
    CHECK_EQ(again.config.replaySeconds, 45u);
    std::filesystem::remove_all(dir);
}

TEST(configstore_corrupt_file_without_backup_is_not_overwritten) {
    const std::wstring dir = TempDir(L"nobackup");
    const std::wstring path = dir + L"\\config.json";
    REQUIRE(WriteFileAtomic(path, "{ this is not json"));
    // Readable, but cannot be renamed while this handle is open (no FILE_SHARE_DELETE).
    HANDLE hold = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(hold != INVALID_HANDLE_VALUE);
    const ConfigLoadResult r = LoadConfig(path);
    CloseHandle(hold);
    CHECK(r.corrupted);
    CHECK(r.backupPath.empty());
    CHECK(!r.SafeToSave());
    CHECK(std::filesystem::exists(path));
    std::filesystem::remove_all(dir);
}
