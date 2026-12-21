#pragma once
// Conservative game classification (pure logic, unit tested). A process is a game only when a
// positive rule matches: a user registration, a known game executable, or a game-library layout
// (Steam library, Epic .egstore, Battle.net .build.info, Xbox/Microsoft Store XboxGames). GPU use,
// fullscreen or a graphics API alone never qualify. Launchers, browsers, chat apps, development
// tools (including Roblox Studio) and system utilities are always excluded.

#include <functional>
#include <string>
#include <vector>

namespace lc {

struct ProcessFacts {
    std::wstring exePath;      // full image path
    std::wstring windowClass;  // class of the foreground window
    std::wstring windowTitle;  // used only for the Minecraft Java rule; never logged
    std::wstring productName;  // from version resources, may be empty
};

struct ClassifierRules {
    std::vector<std::wstring> userGames;    // full paths or bare executable names
    std::vector<std::wstring> ignoredApps;  // full paths or bare executable names
};

struct Classification {
    bool isGame = false;
    std::wstring displayName;  // used for clip file names
    std::wstring rule;         // "user", "known", "steam", "epic", "battlenet", "xbox", "ignored", "denied", "none"
};

// probe(path) returns true when a file or directory exists (injectable for tests).
using PathProbe = std::function<bool(const std::wstring& path)>;

Classification ClassifyProcess(const ProcessFacts& facts, const ClassifierRules& rules, const PathProbe& probe);

// True for executables that are never games (launchers, browsers, tools, system processes).
bool IsDeniedExecutable(const std::wstring& exeName);

}  // namespace lc
