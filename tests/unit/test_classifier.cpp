#include "Test.h"
#include "detect/GameClassifier.h"

#include <set>

using namespace lc;

namespace {
PathProbe Probe(std::set<std::wstring> paths) {
    return [paths](const std::wstring& p) {
        for (const auto& x : paths)
            if (_wcsicmp(x.c_str(), p.c_str()) == 0) return true;
        return false;
    };
}
const PathProbe kNothing = [](const std::wstring&) { return false; };

Classification Classify(const std::wstring& exe, const ClassifierRules& rules = {}, const PathProbe& probe = kNothing,
                        const std::wstring& cls = L"", const std::wstring& title = L"") {
    ProcessFacts f;
    f.exePath = exe;
    f.windowClass = cls;
    f.windowTitle = title;
    return ClassifyProcess(f, rules, probe);
}
}  // namespace

TEST(classifier_roblox_player_is_game_studio_is_not) {
    auto c = Classify(L"C:\\Users\\u\\AppData\\Local\\Roblox\\Versions\\version-1\\RobloxPlayerBeta.exe");
    CHECK(c.isGame);
    CHECK_EQ(c.displayName, std::wstring(L"Roblox"));
    CHECK(!Classify(L"C:\\Users\\u\\AppData\\Local\\Roblox\\Versions\\version-1\\RobloxStudioBeta.exe").isGame);
    CHECK(!Classify(L"C:\\Users\\u\\AppData\\Local\\Roblox\\Versions\\version-1\\RobloxPlayerLauncher.exe").isGame);
}

TEST(classifier_minecraft_bedrock_and_java) {
    CHECK(Classify(L"C:\\XboxGames\\Minecraft for Windows\\Content\\Minecraft.Windows.exe").isGame);
    auto java = Classify(L"C:\\Program Files\\Java\\bin\\javaw.exe", {}, kNothing, L"GLFW30", L"Minecraft 1.21.4");
    CHECK(java.isGame);
    CHECK_EQ(java.displayName, std::wstring(L"Minecraft"));
    CHECK(!Classify(L"C:\\Program Files\\Java\\bin\\javaw.exe", {}, kNothing, L"SunAwtFrame", L"IntelliJ").isGame);
    CHECK(!Classify(L"C:\\Program Files\\Java\\bin\\javaw.exe", {}, kNothing, L"GLFW30", L"Some tool").isGame);
    CHECK(!Classify(L"C:\\Users\\u\\AppData\\Local\\Packages\\Microsoft.4297127D64EC6\\MinecraftLauncher.exe").isGame);
}

TEST(classifier_steam_library_games) {
    auto c = Classify(L"D:\\SteamLibrary\\steamapps\\common\\Hollow Knight\\hollow_knight.exe");
    CHECK(c.isGame);
    CHECK_EQ(c.rule, std::wstring(L"steam"));
    CHECK_EQ(c.displayName, std::wstring(L"Hollow Knight"));
    CHECK(Classify(L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Counter-Strike Global Offensive\\game\\bin\\win64\\cs2.exe").isGame);
}

TEST(classifier_steam_helpers_and_client_excluded) {
    CHECK(!Classify(L"C:\\Program Files (x86)\\Steam\\steam.exe").isGame);
    CHECK(!Classify(L"C:\\Program Files (x86)\\Steam\\bin\\cef\\cef.win7x64\\steamwebhelper.exe").isGame);
    CHECK(!Classify(L"D:\\SteamLibrary\\steamapps\\common\\wallpaper_engine\\wallpaper64.exe").isGame);
    CHECK(!Classify(L"D:\\SteamLibrary\\steamapps\\common\\Some Game\\UnityCrashHandler64.exe").isGame);
    CHECK(!Classify(L"D:\\SteamLibrary\\steamapps\\common\\Some Game\\_CommonRedist\\vcredist\\vc_redist.x64.exe").isGame);
    CHECK(!Classify(L"D:\\SteamLibrary\\steamapps\\common\\Steamworks Shared\\x.exe").isGame);
    CHECK(!Classify(L"D:\\SteamLibrary\\steamapps\\common\\Some Game\\EasyAntiCheat_EOS_Setup.exe").isGame);
}

TEST(classifier_epic_games_via_egstore_marker) {
    const std::wstring exe = L"C:\\Program Files\\Epic Games\\Rocket Ballers\\Binaries\\Win64\\RB-Win64-Shipping.exe";
    auto c = Classify(exe, {}, Probe({L"C:\\Program Files\\Epic Games\\Rocket Ballers\\.egstore"}));
    CHECK(c.isGame);
    CHECK_EQ(c.rule, std::wstring(L"epic"));
    CHECK_EQ(c.displayName, std::wstring(L"Rocket Ballers"));
    CHECK(!Classify(exe).isGame);  // no marker, no guess
    CHECK(!Classify(L"C:\\Program Files (x86)\\Epic Games\\Launcher\\Portal\\Binaries\\Win64\\EpicGamesLauncher.exe",
                    {}, Probe({L"C:\\Program Files (x86)\\Epic Games\\Launcher\\.egstore"})).isGame);
}

TEST(classifier_battlenet_via_build_info) {
    const std::wstring exe = L"C:\\Program Files (x86)\\Diablo IV\\Diablo IV.exe";
    auto c = Classify(exe, {}, Probe({L"C:\\Program Files (x86)\\Diablo IV\\.build.info"}));
    CHECK(c.isGame);
    CHECK_EQ(c.displayName, std::wstring(L"Diablo IV"));
    CHECK(!Classify(L"C:\\Program Files (x86)\\Battle.net\\Battle.net.exe", {},
                    Probe({L"C:\\Program Files (x86)\\Battle.net\\.build.info"})).isGame);
}

TEST(classifier_riot_games) {
    CHECK(Classify(L"C:\\Riot Games\\VALORANT\\live\\ShooterGame\\Binaries\\Win64\\VALORANT-Win64-Shipping.exe").isGame);
    CHECK(Classify(L"C:\\Riot Games\\League of Legends\\Game\\League of Legends.exe").isGame);
    CHECK(!Classify(L"C:\\Riot Games\\Riot Client\\RiotClientServices.exe").isGame);
    CHECK(!Classify(L"C:\\Riot Games\\League of Legends\\LeagueClientUxRender.exe").isGame);
}

TEST(classifier_xbox_app_games) {
    auto c = Classify(L"E:\\XboxGames\\Forza Horizon 5\\Content\\ForzaHorizon5.exe");
    CHECK(c.isGame);
    CHECK_EQ(c.displayName, std::wstring(L"Forza Horizon 5"));
    CHECK(!Classify(L"E:\\XboxGames\\GameSave\\tool.exe").isGame);
}

TEST(classifier_browsers_chat_tools_never_games) {
    const wchar_t* never[] = {L"C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe",
                              L"C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe",
                              L"C:\\Program Files\\Mozilla Firefox\\firefox.exe",
                              L"C:\\Users\\u\\AppData\\Local\\Discord\\app-1.0\\Discord.exe",
                              L"C:\\Windows\\explorer.exe",
                              L"C:\\Program Files\\Microsoft VS Code\\Code.exe",
                              L"C:\\Program Files\\Microsoft Visual Studio\\IDE\\devenv.exe",
                              L"C:\\Windows\\System32\\Taskmgr.exe",
                              L"C:\\Program Files\\obs-studio\\bin\\64bit\\obs64.exe",
                              L"C:\\Tools\\random.exe"};
    for (const wchar_t* p : never) CHECK(!Classify(p).isGame);
}

TEST(classifier_denylist_wins_even_inside_game_library) {
    CHECK(!Classify(L"D:\\SteamLibrary\\steamapps\\common\\Tool\\chrome.exe").isGame);
}

TEST(classifier_user_rules) {
    ClassifierRules rules;
    rules.userGames = {L"C:\\Indie\\MyGame.exe", L"emulator.exe"};
    rules.ignoredApps = {L"hollow_knight.exe"};
    CHECK(Classify(L"C:\\Indie\\MyGame.exe", rules).isGame);
    CHECK_EQ(Classify(L"C:\\Indie\\MyGame.exe", rules).rule, std::wstring(L"user"));
    CHECK(Classify(L"D:\\Emu\\EMULATOR.EXE", rules).isGame);         // bare name, case-insensitive
    CHECK(!Classify(L"C:\\Other\\MyGame.exe", rules).isGame);        // full path must match exactly
    auto ignored = Classify(L"D:\\SteamLibrary\\steamapps\\common\\Hollow Knight\\hollow_knight.exe", rules);
    CHECK(!ignored.isGame);
    CHECK_EQ(ignored.rule, std::wstring(L"ignored"));
}

TEST(classifier_user_rule_overrides_denylist) {
    ClassifierRules rules;
    rules.userGames = {L"javaw.exe"};
    CHECK(Classify(L"C:\\Java\\bin\\javaw.exe", rules).isGame);
}

TEST(classifier_denied_helper) {
    CHECK(IsDeniedExecutable(L"Discord.exe"));
    CHECK(IsDeniedExecutable(L"ROBLOXSTUDIOBETA.EXE"));
    CHECK(!IsDeniedExecutable(L"RobloxPlayerBeta.exe"));
}
