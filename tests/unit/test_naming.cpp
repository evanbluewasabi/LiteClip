#include "Test.h"
#include "core/FileNaming.h"

#include <set>

using namespace lc;

static SYSTEMTIME Time(WORD y, WORD mo, WORD d, WORD h, WORD mi, WORD s) {
    SYSTEMTIME t{};
    t.wYear = y; t.wMonth = mo; t.wDay = d; t.wHour = h; t.wMinute = mi; t.wSecond = s;
    return t;
}

TEST(naming_format_matches_spec) {
    CHECK_EQ(BuildClipFileName(L"Roblox", Time(2026, 3, 7, 9, 5, 2)), std::wstring(L"Roblox_2026-03-07_09-05-02.mp4"));
    CHECK_EQ(BuildClipFileName(L"Desktop", Time(2025, 12, 31, 23, 59, 59)),
             std::wstring(L"Desktop_2025-12-31_23-59-59.mp4"));
}

TEST(naming_sanitizes_invalid_characters) {
    CHECK_EQ(SanitizeFileComponent(L"Half-Life: Alyx"), std::wstring(L"Half-Life_Alyx"));
    CHECK_EQ(SanitizeFileComponent(L"a<b>c\"d/e\\f|g?h*i"), std::wstring(L"a_b_c_d_e_f_g_h_i"));
    CHECK_EQ(SanitizeFileComponent(L"  Counter   Strike  2 "), std::wstring(L"Counter_Strike_2"));
    CHECK_EQ(SanitizeFileComponent(L"tab\there"), std::wstring(L"tab_here"));
}

TEST(naming_handles_reserved_and_empty_names) {
    CHECK_EQ(SanitizeFileComponent(L"CON"), std::wstring(L"_CON"));
    CHECK_EQ(SanitizeFileComponent(L"nul.game"), std::wstring(L"_nul.game"));
    CHECK_EQ(SanitizeFileComponent(L"..."), std::wstring(L"Clip"));
    CHECK_EQ(SanitizeFileComponent(L""), std::wstring(L"Clip"));
    CHECK_EQ(SanitizeFileComponent(L"***", L"Game"), std::wstring(L"Game"));
    CHECK_EQ(SanitizeFileComponent(L"name."), std::wstring(L"name"));
}

TEST(naming_truncates_long_names) {
    const std::wstring longName(200, L'x');
    CHECK_EQ(SanitizeFileComponent(longName).size(), size_t(64));
}

TEST(naming_keeps_unicode) {
    CHECK_EQ(SanitizeFileComponent(L"P\u00f3k\u00e9mon \u4e16\u754c"), std::wstring(L"P\u00f3k\u00e9mon_\u4e16\u754c"));
}

TEST(naming_unique_paths_never_overwrite) {
    std::set<std::wstring> existing = {L"C:\\Clips\\Game_2026-01-01_00-00-00.mp4",
                                       L"C:\\Clips\\Game_2026-01-01_00-00-00 (2).mp4"};
    auto exists = [&](const std::wstring& p) { return existing.count(p) > 0; };
    CHECK_EQ(UniqueClipPath(L"C:\\Clips\\", L"Game_2026-01-01_00-00-00.mp4", exists),
             std::wstring(L"C:\\Clips\\Game_2026-01-01_00-00-00 (3).mp4"));
    CHECK_EQ(UniqueClipPath(L"C:\\Clips", L"Other.mp4", exists), std::wstring(L"C:\\Clips\\Other.mp4"));
}

TEST(naming_unique_path_skips_inflight_partial) {
    auto exists = [](const std::wstring& p) { return p == L"D:\\c\\a.mp4.liteclip-partial"; };
    CHECK_EQ(UniqueClipPath(L"D:\\c", L"a.mp4", exists), std::wstring(L"D:\\c\\a (2).mp4"));
}

TEST(naming_unique_path_gives_up_after_999) {
    auto always = [](const std::wstring&) { return true; };
    CHECK(UniqueClipPath(L"C:\\x", L"a.mp4", always).empty());
}

TEST(naming_partial_suffix) {
    CHECK_EQ(PartialPathFor(L"C:\\a\\b.mp4"), std::wstring(L"C:\\a\\b.mp4.liteclip-partial"));
}
