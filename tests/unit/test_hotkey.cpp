#include "Test.h"
#include "core/Hotkey.h"

#include <commctrl.h>

using namespace lc;

TEST(hotkey_format_default) { CHECK_EQ(FormatHotkey(Hotkey{}), std::wstring(L"Ctrl+Shift+F10")); }

TEST(hotkey_parse_roundtrip) {
    const Hotkey cases[] = {{MOD_CONTROL | MOD_SHIFT, VK_F10}, {MOD_ALT, 'C'}, {MOD_CONTROL | MOD_ALT, VK_NUMPAD5},
                            {0, VK_F9}, {MOD_WIN | MOD_CONTROL, VK_HOME}, {MOD_CONTROL, VK_OEM_3}};
    for (const Hotkey& h : cases) {
        auto p = ParseHotkey(FormatHotkey(h));
        REQUIRE(p.has_value());
        CHECK(*p == h);
    }
}

TEST(hotkey_parse_is_case_and_space_tolerant) {
    auto p = ParseHotkey(L" ctrl + SHIFT + f10 ");
    REQUIRE(p.has_value());
    CHECK(*p == Hotkey{});
}

TEST(hotkey_parse_rejects_garbage) {
    CHECK(!ParseHotkey(L"").has_value());
    CHECK(!ParseHotkey(L"Ctrl+").has_value());
    CHECK(!ParseHotkey(L"Ctrl+Shift").has_value());
    CHECK(!ParseHotkey(L"Hyper+F1").has_value());
    CHECK(!ParseHotkey(L"Ctrl+F10+F11").has_value());
}

TEST(hotkey_validation_rules) {
    CHECK(ValidateHotkey(Hotkey{}));
    CHECK(ValidateHotkey({0, VK_F9}));             // non-typing key alone
    CHECK(ValidateHotkey({MOD_ALT, 'C'}));
    CHECK(!ValidateHotkey({MOD_SHIFT, 'A'}));      // would fire while typing
    CHECK(!ValidateHotkey({0, 'A'}));
    CHECK(!ValidateHotkey({MOD_CONTROL, VK_SHIFT})); // modifier only
    CHECK(!ValidateHotkey({MOD_CONTROL | MOD_ALT, VK_DELETE}));
    CHECK(!ValidateHotkey({0, 0}));
    CHECK(!ValidateHotkey({0x100, VK_F1}));
}

TEST(hotkey_control_conversion) {
    const Hotkey h{MOD_CONTROL | MOD_ALT | MOD_SHIFT, 'K'};
    const WORD w = ToHotkeyControl(h);
    CHECK_EQ(LOBYTE(w), BYTE('K'));
    CHECK((HIBYTE(w) & HOTKEYF_CONTROL) != 0);
    CHECK((HIBYTE(w) & HOTKEYF_ALT) != 0);
    CHECK((HIBYTE(w) & HOTKEYF_SHIFT) != 0);
    CHECK(FromHotkeyControl(w) == h);
}
