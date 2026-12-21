#include "detect/GameClassifier.h"

#include "core/Util.h"

namespace lc {
namespace {

const wchar_t* const kDenied[] = {
    // Windows shell and system utilities
    L"explorer.exe", L"dwm.exe", L"taskmgr.exe", L"searchhost.exe", L"searchapp.exe", L"startmenuexperiencehost.exe",
    L"shellexperiencehost.exe", L"applicationframehost.exe", L"textinputhost.exe", L"lockapp.exe",
    L"systemsettings.exe", L"cmd.exe", L"powershell.exe", L"pwsh.exe", L"windowsterminal.exe", L"conhost.exe",
    L"openconsole.exe", L"notepad.exe", L"mspaint.exe", L"mmc.exe", L"regedit.exe", L"control.exe", L"rundll32.exe",
    L"snippingtool.exe", L"screenclippinghost.exe", L"photos.exe", L"microsoft.photos.exe", L"vlc.exe",
    L"wmplayer.exe", L"msiexec.exe", L"consent.exe", L"winword.exe", L"excel.exe", L"powerpnt.exe", L"outlook.exe",
    L"olk.exe", L"onenote.exe",
    // Browsers
    L"chrome.exe", L"msedge.exe", L"msedgewebview2.exe", L"firefox.exe", L"opera.exe", L"brave.exe", L"vivaldi.exe",
    L"iexplore.exe", L"arc.exe", L"librewolf.exe", L"waterfox.exe", L"zen.exe", L"thorium.exe", L"chromium.exe",
    // Chat, media and social
    L"discord.exe", L"discordptb.exe", L"discordcanary.exe", L"slack.exe", L"teams.exe", L"ms-teams.exe", L"zoom.exe",
    L"telegram.exe", L"whatsapp.exe", L"skype.exe", L"spotify.exe", L"signal.exe",
    // Game launchers and stores
    L"steam.exe", L"steamwebhelper.exe", L"steamservice.exe", L"gameoverlayui.exe", L"epicgameslauncher.exe",
    L"epicwebhelper.exe", L"riotclientservices.exe", L"riotclientux.exe", L"riotclientuxrender.exe",
    L"riot client.exe", L"leagueclient.exe", L"leagueclientux.exe", L"leagueclientuxrender.exe", L"battle.net.exe",
    L"agent.exe", L"eadesktop.exe", L"eabackgroundservice.exe", L"origin.exe", L"ubisoftconnect.exe", L"upc.exe",
    L"galaxyclient.exe", L"minecraftlauncher.exe", L"minecraft.exe", L"robloxplayerlauncher.exe",
    L"xboxpcapp.exe", L"xboxapp.exe", L"gamebar.exe", L"gamebarftserver.exe", L"playnite.desktopapp.exe",
    L"playnite.fullscreenapp.exe", L"heroicgameslauncher.exe", L"itch.exe", L"overwolf.exe", L"curseforge.exe",
    L"prismlauncher.exe", L"multimc.exe", L"tlauncher.exe",
    // Development tools (Roblox Studio is not the game)
    L"robloxstudiobeta.exe", L"robloxstudiolauncherbeta.exe", L"robloxstudio.exe", L"devenv.exe", L"code.exe",
    L"code - insiders.exe", L"cursor.exe", L"windsurf.exe", L"rider64.exe", L"idea64.exe", L"clion64.exe",
    L"pycharm64.exe", L"webstorm64.exe", L"studio64.exe", L"blender.exe", L"unity.exe", L"unity hub.exe",
    L"unrealeditor.exe", L"ue4editor.exe", L"godot.exe", L"renderdoc.exe", L"qrenderdoc.exe", L"windbg.exe",
    L"windbgx.exe", L"sublime_text.exe", L"notepad++.exe",
    // Recording / overlay software
    L"obs64.exe", L"obs32.exe", L"liteclip.exe", L"medal.exe", L"nvidia share.exe", L"nvidia app.exe",
    L"radeonsoftware.exe", L"streamlabs obs.exe", L"xsplit.core.exe",
};

struct KnownGame {
    const wchar_t* exe;
    const wchar_t* name;
};

const KnownGame kKnownGames[] = {
    {L"robloxplayerbeta.exe", L"Roblox"},
    {L"minecraft.windows.exe", L"Minecraft"},  // Bedrock Edition (Microsoft Store / XboxGames)
    {L"valorant-win64-shipping.exe", L"VALORANT"},
    {L"league of legends.exe", L"League of Legends"},
    {L"lor.exe", L"Legends of Runeterra"},
    {L"fortniteclient-win64-shipping.exe", L"Fortnite"},
    {L"overwatch.exe", L"Overwatch"},
    {L"cs2.exe", L"Counter-Strike 2"},
    {L"r5apex.exe", L"Apex Legends"},
    {L"r5apex_dx12.exe", L"Apex Legends"},
    {L"rocketleague.exe", L"Rocket League"},
    {L"genshinimpact.exe", L"Genshin Impact"},
};

// Executables inside game libraries that are not the game itself.
bool IsLibraryHelper(const std::wstring& exeLower) {
    static const wchar_t* kParts[] = {L"launcher", L"crash", L"setup", L"install", L"redist", L"updater",
                                      L"vc_redist", L"dxsetup", L"easyanticheat", L"battleye", L"benchmark",
                                      L"uninst", L"helper", L"reporter", L"cefprocess", L"webhelper"};
    for (const wchar_t* p : kParts)
        if (exeLower.find(p) != std::wstring::npos) return true;
    static const wchar_t* kExact[] = {L"wallpaper32.exe", L"wallpaper64.exe", L"ui32.exe", L"vrmonitor.exe",
                                      L"vrserver.exe", L"vrcompositor.exe", L"vrdashboard.exe", L"vrwebhelper.exe"};
    for (const wchar_t* e : kExact)
        if (exeLower == e) return true;
    return false;
}

bool MatchesEntry(const std::wstring& exePath, const std::wstring& exeName, const std::wstring& entry) {
    const std::wstring e = Trim(entry);
    if (e.empty()) return false;
    if (e.find_first_of(L"\\/") != std::wstring::npos) return IEquals(e, exePath);
    return IEquals(e, exeName);
}

// Returns the path components (directories) of a file path.
std::vector<std::wstring> Components(const std::wstring& path) {
    std::vector<std::wstring> parts;
    std::wstring cur;
    for (wchar_t c : path) {
        if (c == L'\\' || c == L'/') {
            if (!cur.empty()) parts.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) parts.push_back(cur);
    return parts;
}

// Walks up from the executable's directory (at most `levels` directories) looking for a marker.
// Returns the directory containing it, or empty.
std::wstring FindMarkerDir(const std::wstring& exePath, const wchar_t* marker, int levels, const PathProbe& probe) {
    std::wstring dir = DirectoryOf(exePath);
    for (int i = 0; i < levels && !dir.empty(); ++i) {
        if (dir.size() <= 3) break;  // stop at the drive root
        if (probe(dir + L"\\" + marker)) return dir;
        dir = DirectoryOf(dir);
    }
    return {};
}

std::wstring NameAfter(const std::vector<std::wstring>& parts, const wchar_t* anchorLower) {
    for (size_t i = 0; i + 1 < parts.size(); ++i)
        if (IEquals(parts[i], anchorLower)) return parts[i + 1];
    return {};
}

}  // namespace

bool IsDeniedExecutable(const std::wstring& exeName) {
    for (const wchar_t* d : kDenied)
        if (IEquals(exeName, d)) return true;
    return false;
}

Classification ClassifyProcess(const ProcessFacts& f, const ClassifierRules& rules, const PathProbe& probe) {
    Classification c;
    c.rule = L"none";
    if (f.exePath.empty()) return c;
    const std::wstring exeName = FileNameOf(f.exePath);
    const std::wstring exeLower = ToLower(exeName);
    const std::wstring stem = StemOf(f.exePath);
    const std::wstring pathLower = ToLower(f.exePath);

    for (const auto& e : rules.ignoredApps)
        if (MatchesEntry(f.exePath, exeName, e)) { c.rule = L"ignored"; return c; }
    for (const auto& e : rules.userGames) {
        if (MatchesEntry(f.exePath, exeName, e)) {
            c.isGame = true;
            c.rule = L"user";
            c.displayName = !f.productName.empty() ? f.productName : stem;
            return c;
        }
    }
    if (IsDeniedExecutable(exeName)) { c.rule = L"denied"; return c; }

    for (const auto& k : kKnownGames) {
        if (exeLower == k.exe) {
            c.isGame = true;
            c.rule = L"known";
            c.displayName = k.name;
            return c;
        }
    }
    // Minecraft: Java Edition runs inside a generic Java runtime; require its GLFW game window.
    if (exeLower == L"javaw.exe" || exeLower == L"java.exe") {
        if (f.windowClass == L"GLFW30" && IStartsWith(f.windowTitle, L"Minecraft")) {
            c.isGame = true;
            c.rule = L"known";
            c.displayName = L"Minecraft";
        }
        return c;  // other Java applications are not games
    }

    if (IsLibraryHelper(exeLower)) { c.rule = L"denied"; return c; }
    const auto parts = Components(f.exePath);

    // Steam library: <library>\steamapps\common\<Game>\...
    if (pathLower.find(L"\\steamapps\\common\\") != std::wstring::npos) {
        const std::wstring game = NameAfter(parts, L"common");
        if (!game.empty() && !IEquals(game, L"Steamworks Shared") && !IEquals(game, L"SteamVR")) {
            c.isGame = true;
            c.rule = L"steam";
            c.displayName = game;
        }
        return c;
    }
    // Epic Games Store installs carry an .egstore folder in the game's root.
    if (pathLower.find(L"\\epic games\\launcher\\") == std::wstring::npos) {
        const std::wstring root = FindMarkerDir(f.exePath, L".egstore", 5, probe);
        if (!root.empty()) {
            c.isGame = true;
            c.rule = L"epic";
            c.displayName = FileNameOf(root);
            return c;
        }
    }
    // Battle.net games carry a .build.info file in the install root.
    if (pathLower.find(L"\\battle.net\\") == std::wstring::npos) {
        const std::wstring root = FindMarkerDir(f.exePath, L".build.info", 4, probe);
        if (!root.empty()) {
            c.isGame = true;
            c.rule = L"battlenet";
            c.displayName = FileNameOf(root);
            return c;
        }
    }
    // Xbox app / Microsoft Store PC games: <drive>\XboxGames\<Game>\Content\...
    if (pathLower.find(L"\\xboxgames\\") != std::wstring::npos && pathLower.find(L"\\content\\") != std::wstring::npos) {
        const std::wstring game = NameAfter(parts, L"XboxGames");
        if (!game.empty()) {
            c.isGame = true;
            c.rule = L"xbox";
            c.displayName = game;
        }
        return c;
    }
    return c;
}

}  // namespace lc
