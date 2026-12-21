#include "Test.h"
#include "edit/ClipLibrary.h"

#include <filesystem>
#include <fstream>

using namespace lc::edit;

namespace {

std::wstring LibTempDir(const wchar_t* name) {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring dir = std::wstring(tmp) + L"liteclip-unit-lib-" + name + L"-" + std::to_wstring(GetCurrentProcessId());
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

void Touch(const std::wstring& path, size_t bytes) {
    std::ofstream f(path, std::ios::binary);
    f << std::string(bytes, 'x');
}

ClipEntry Entry(const wchar_t* title, const wchar_t* game, uint64_t bytes, int64_t duration, uint64_t time) {
    ClipEntry e;
    e.title = title;
    e.fileName = std::wstring(title) + L".mp4";
    e.game = game;
    e.bytes = bytes;
    e.duration = duration;
    e.modified.dwLowDateTime = static_cast<DWORD>(time);
    e.modified.dwHighDateTime = static_cast<DWORD>(time >> 32);
    return e;
}

}  // namespace

TEST(library_game_from_file_name) {
    CHECK(GameFromFileName(L"Minecraft_2026-12-21_01-20-46.mp4") == L"Minecraft");
    CHECK(GameFromFileName(L"Lumen Rally_2026-12-20_21-14-03.mp4") == L"Lumen Rally");
    CHECK(GameFromFileName(L"Some_Game_Name_2026-01-02_03-04-05.mp4") == L"Some_Game_Name");
    CHECK(GameFromFileName(L"Minecraft_2026-12-21_01-20-46_edited.mp4") == L"Minecraft");
    CHECK(GameFromFileName(L"Minecraft_2026-12-21_01-20-46_edited (2).mp4") == L"Minecraft");
    CHECK(GameFromFileName(L"holiday.mp4").empty());
    CHECK(GameFromFileName(L"_2026-12-21_01-20-46.mp4").empty());
}

TEST(library_query_matches_every_word) {
    const ClipEntry e = Entry(L"Minecraft_2026-12-21_01-20-46", L"Minecraft", 1, 1, 1);
    CHECK(MatchesQuery(e, L""));
    CHECK(MatchesQuery(e, L"mine"));
    CHECK(MatchesQuery(e, L"MINECRAFT 2026-12"));
    CHECK(!MatchesQuery(e, L"minecraft roblox"));
}

TEST(library_sorting) {
    std::vector<ClipEntry> v = {Entry(L"b", L"", 30, 5, 200), Entry(L"a", L"", 10, 50, 100), Entry(L"c", L"", 20, 20, 300)};
    SortClips(v, ClipSort::Newest);
    CHECK(v[0].title == L"c" && v[2].title == L"a");
    SortClips(v, ClipSort::Oldest);
    CHECK(v[0].title == L"a" && v[2].title == L"c");
    SortClips(v, ClipSort::Longest);
    CHECK(v[0].title == L"a" && v[2].title == L"b");
    SortClips(v, ClipSort::Largest);
    CHECK(v[0].title == L"b" && v[2].title == L"a");
    SortClips(v, ClipSort::Name);
    CHECK(v[0].title == L"a" && v[1].title == L"b" && v[2].title == L"c");
}

TEST(library_scan_skips_partial_and_other_files) {
    const std::wstring dir = LibTempDir(L"scan");
    Touch(dir + L"\\Roblox_2026-12-20_14-03-09.mp4", 100);
    Touch(dir + L"\\Roblox_2026-12-20_14-03-09_edited.mp4", 50);
    Touch(dir + L"\\Roblox_2026-12-20_15-00-00.mp4.liteclip-partial", 10);
    Touch(dir + L"\\notes.txt", 10);
    const std::vector<ClipEntry> clips = ScanClips(dir);
    CHECK_EQ(clips.size(), 2u);
    size_t edited = 0;
    for (const auto& c : clips) {
        CHECK(c.game == L"Roblox");
        CHECK(c.duration == -1);
        if (c.edited) ++edited;
    }
    CHECK_EQ(edited, 1u);
    // A file that is not an MP4 has no duration.
    CHECK(ReadClipDuration(dir + L"\\Roblox_2026-12-20_14-03-09.mp4") < 0);
    CHECK(ScanClips(dir + L"\\missing").empty());
    std::filesystem::remove_all(dir);
}

TEST(library_favorites_persist_and_follow_renames) {
    const std::wstring dir = LibTempDir(L"fav");
    {
        Favorites f(dir + L"\\favorites.json");
        CHECK(!f.Contains(L"a.mp4"));
        f.Set(L"A.mp4", true);
        f.Set(L"b.mp4", true);
        f.Set(L"b.mp4", false);
        f.Rename(L"a.mp4", L"best play.mp4");
        CHECK(f.Save());
    }
    Favorites g(dir + L"\\favorites.json");
    CHECK(g.Contains(L"Best Play.mp4"));
    CHECK(!g.Contains(L"a.mp4"));
    CHECK(!g.Contains(L"b.mp4"));
    // A corrupt store loads as empty rather than failing.
    Touch(dir + L"\\bad.json", 0);
    { std::ofstream(dir + L"\\bad.json") << "{not json"; }
    Favorites bad(dir + L"\\bad.json");
    CHECK(!bad.Contains(L"a.mp4"));
    std::filesystem::remove_all(dir);
}

TEST(library_rename_never_overwrites) {
    const std::wstring dir = LibTempDir(L"rename");
    const std::wstring a = dir + L"\\Roblox_2026-12-20_14-03-09.mp4", b = dir + L"\\taken.mp4";
    Touch(a, 10);
    Touch(b, 20);
    std::wstring out;
    CHECK(!RenameClip(a, L"taken", &out));
    CHECK(std::filesystem::exists(a));
    CHECK_EQ(std::filesystem::file_size(b), 20u);
    CHECK(RenameClip(a, L"best: clip?", &out));  // characters Windows forbids are replaced
    CHECK(std::filesystem::exists(out));
    CHECK(!std::filesystem::exists(a));
    CHECK(out.find(L':', 3) == std::wstring::npos && out.find(L'?') == std::wstring::npos);
    CHECK(out.size() > 4 && out.substr(out.size() - 4) == L".mp4");
    CHECK(!RenameClip(out, L"   ", &out));  // empty after trimming
    std::filesystem::remove_all(dir);
}
