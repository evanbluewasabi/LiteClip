#include "Test.h"
#include "audio/AudioApps.h"

using namespace lc;

namespace {
// explorer(1) -> discord(10) -> discord(11) -> discord(12 plays sound)
//             -> game launcher(20) -> game(21) -> crash helper(22)
//             -> teams(30) -> msedgewebview2(31) -> msedgewebview2(32 plays sound)
//             -> firefox(40) -> firefox(41)
const std::vector<ProcessEntry> kProcs = {
    {1, 0, L"explorer.exe"},
    {10, 1, L"discord.exe"},  {11, 10, L"discord.exe"},  {12, 11, L"discord.exe"},
    {20, 1, L"launcher.exe"}, {21, 20, L"game.exe"},      {22, 21, L"crashhelper.exe"},
    {30, 1, L"ms-teams.exe"}, {31, 30, L"msedgewebview2.exe"}, {32, 31, L"msedgewebview2.exe"},
    {40, 1, L"firefox.exe"},  {41, 40, L"firefox.exe"},
};
}

TEST(audioapps_tree_membership) {
    CHECK(IsInTree(kProcs, 12, 10));
    CHECK(IsInTree(kProcs, 12, 12));
    CHECK(!IsInTree(kProcs, 10, 12));
    CHECK(IsInTree(kProcs, 22, 21));
    CHECK(!IsInTree(kProcs, 40, 21));
    CHECK(!IsInTree(kProcs, 99, 1));  // unknown process
    // A parent-id cycle (reused ids) ends the walk.
    const std::vector<ProcessEntry> cycle = {{5, 6, L"a.exe"}, {6, 5, L"a.exe"}};
    CHECK(!IsInTree(cycle, 5, 7));
}

TEST(audioapps_groups_an_app_into_one_tree) {
    CHECK_EQ(CaptureRoot(kProcs, 12, 21), DWORD(10));  // Discord's renderer -> the outer Discord
    CHECK_EQ(CaptureRoot(kProcs, 41, 21), DWORD(40));
    CHECK_EQ(CaptureRoot(kProcs, 32, 21), DWORD(30));  // WebView2 sound belongs to the app hosting it
}

TEST(audioapps_skips_audio_routers) {
    CHECK(IsAudioRouter(L"voicemeeter.exe"));
    CHECK(IsAudioRouter(L"VoicemeeterPro_x64.exe"));
    CHECK(IsAudioRouter(L"voicemeeter8x64.exe"));
    CHECK(IsAudioRouter(L"audiorepeater_ks.exe"));
    CHECK(IsAudioRouter(L"AudioRouter.exe"));
    CHECK(!IsAudioRouter(L"spotify.exe"));
    CHECK(!IsAudioRouter(L"discord.exe"));
}

TEST(audioapps_never_captures_the_game_twice) {
    CHECK_EQ(CaptureRoot(kProcs, 21, 21), DWORD(0));   // the game itself
    CHECK_EQ(CaptureRoot(kProcs, 22, 21), DWORD(0));   // its child
    CHECK_EQ(CaptureRoot(kProcs, 20, 21), DWORD(0));   // its launcher (its tree holds the game)
    // A game that is a child of an app with the same executable: the app's root stops below it.
    const std::vector<ProcessEntry> nested = {{1, 0, L"explorer.exe"}, {2, 1, L"java.exe"}, {3, 2, L"java.exe"}, {4, 2, L"java.exe"}};
    CHECK_EQ(CaptureRoot(nested, 4, 3), DWORD(4));
    CHECK_EQ(CaptureRoot(nested, 4, 0), DWORD(2));     // no game: the whole app
}
