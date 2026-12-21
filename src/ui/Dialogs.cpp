#include "ui/Dialogs.h"

#include "audio/AudioApps.h"
#include "core/Util.h"
#include "res/resource.h"

#include <commctrl.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>

using Microsoft::WRL::ComPtr;

namespace lc::ui {
namespace {

void ThemeDialog(HWND dlg) {
    EnableDarkTitleBar(dlg);
    for (HWND c = GetWindow(dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        wchar_t cls[32] = {};
        GetClassNameW(c, cls, 32);
        if (_wcsicmp(cls, L"Button") == 0 || _wcsicmp(cls, WC_LISTVIEWW) == 0) ApplyDarkControl(c);
    }
}

// ---------------------------------------------------------------------------------------------
// Hotkey dialog

struct HotkeyCtx {
    const Theme* theme;
    Hotkey current;
    const std::function<bool(const Hotkey&, std::wstring*)>* apply;
    bool applied = false;
    bool error = false;
};

INT_PTR CALLBACK HotkeyProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    auto* ctx = reinterpret_cast<HotkeyCtx*>(GetWindowLongPtrW(dlg, DWLP_USER));
    switch (msg) {
        case WM_INITDIALOG: {
            ctx = reinterpret_cast<HotkeyCtx*>(lp);
            SetWindowLongPtrW(dlg, DWLP_USER, reinterpret_cast<LONG_PTR>(ctx));
            ThemeDialog(dlg);
            HWND hk = GetDlgItem(dlg, IDC_HK_CONTROL);
            // Plain letters/digits without modifiers would fire while typing in games/chat.
            SendMessageW(hk, HKM_SETRULES, HKCOMB_NONE | HKCOMB_S, MAKELPARAM(HOTKEYF_CONTROL, 0));
            SendMessageW(hk, HKM_SETHOTKEY, ToHotkeyControl(ctx->current), 0);
            SetDlgItemTextW(dlg, IDC_HK_MESSAGE, (L"Current: " + FormatHotkey(ctx->current)).c_str());
            SetFocus(hk);
            return FALSE;
        }
        case WM_CTLCOLORDLG:
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
        case WM_CTLCOLOREDIT: {
            const bool isMsg = reinterpret_cast<HWND>(lp) == GetDlgItem(dlg, IDC_HK_MESSAGE);
            return reinterpret_cast<INT_PTR>(HandleCtlColor(msg, reinterpret_cast<HDC>(wp), reinterpret_cast<HWND>(lp),
                                                            *ctx->theme,
                                                            isMsg && ctx->error ? Colors().danger : CLR_INVALID));
        }
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IDC_HK_DEFAULT:
                    SendDlgItemMessageW(dlg, IDC_HK_CONTROL, HKM_SETHOTKEY, ToHotkeyControl(Hotkey{}), 0);
                    SetFocus(GetDlgItem(dlg, IDC_HK_CONTROL));
                    return TRUE;
                case IDOK: {
                    const Hotkey hk = FromHotkeyControl(LOWORD(SendDlgItemMessageW(dlg, IDC_HK_CONTROL, HKM_GETHOTKEY, 0, 0)));
                    std::wstring err;
                    if (hk.vk == 0) {
                        err = L"Press a key combination first.";
                    } else if (hk.modifiers == ctx->current.modifiers && hk.vk == ctx->current.vk) {
                        EndDialog(dlg, IDCANCEL);
                        return TRUE;
                    } else if ((*ctx->apply)(hk, &err)) {
                        ctx->applied = true;
                        EndDialog(dlg, IDOK);
                        return TRUE;
                    }
                    ctx->error = true;
                    SetDlgItemTextW(dlg, IDC_HK_MESSAGE, err.c_str());
                    SetFocus(GetDlgItem(dlg, IDC_HK_CONTROL));
                    return TRUE;
                }
                case IDCANCEL:
                    EndDialog(dlg, IDCANCEL);
                    return TRUE;
            }
            break;
    }
    return FALSE;
}

// ---------------------------------------------------------------------------------------------
// Games dialog

struct GamesCtx {
    const Theme* theme;
    std::vector<std::wstring> games, ignored;
    bool changed = false;
};

void FillGames(HWND dlg, GamesCtx* ctx) {
    HWND lv = GetDlgItem(dlg, IDC_GAMES_LIST);
    ListView_DeleteAllItems(lv);
    int row = 0;
    auto add = [&](const std::wstring& name, const wchar_t* kind, LPARAM tag) {
        LVITEMW it{};
        it.mask = LVIF_TEXT | LVIF_PARAM;
        it.iItem = row;
        it.pszText = const_cast<wchar_t*>(name.c_str());
        it.lParam = tag;
        const int idx = ListView_InsertItem(lv, &it);
        ListView_SetItemText(lv, idx, 1, const_cast<wchar_t*>(kind));
        ++row;
    };
    for (size_t i = 0; i < ctx->games.size(); ++i) add(ctx->games[i], L"Game", static_cast<LPARAM>(i));
    for (size_t i = 0; i < ctx->ignored.size(); ++i) add(ctx->ignored[i], L"Ignored", static_cast<LPARAM>(0x10000 + i));
    EnableWindow(GetDlgItem(dlg, IDC_GAMES_REMOVE), FALSE);
}

bool ContainsI(const std::vector<std::wstring>& v, const std::wstring& s) {
    return std::any_of(v.begin(), v.end(), [&](const std::wstring& x) { return IEquals(x, s); });
}

INT_PTR CALLBACK GamesProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    auto* ctx = reinterpret_cast<GamesCtx*>(GetWindowLongPtrW(dlg, DWLP_USER));
    switch (msg) {
        case WM_INITDIALOG: {
            ctx = reinterpret_cast<GamesCtx*>(lp);
            SetWindowLongPtrW(dlg, DWLP_USER, reinterpret_cast<LONG_PTR>(ctx));
            HWND lv = GetDlgItem(dlg, IDC_GAMES_LIST);
            ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
            RECT rc;
            GetClientRect(lv, &rc);
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH;
            col.pszText = const_cast<wchar_t*>(L"Program");
            col.cx = (rc.right - rc.left) * 72 / 100;
            ListView_InsertColumn(lv, 0, &col);
            col.pszText = const_cast<wchar_t*>(L"Rule");
            col.cx = (rc.right - rc.left) * 28 / 100 - GetSystemMetricsForDpi(SM_CXVSCROLL, GetDpiForWindow(dlg));
            ListView_InsertColumn(lv, 1, &col);
            ThemeDialog(dlg);
            FillGames(dlg, ctx);
            return TRUE;
        }
        case WM_CTLCOLORDLG:
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
            return reinterpret_cast<INT_PTR>(
                HandleCtlColor(msg, reinterpret_cast<HDC>(wp), reinterpret_cast<HWND>(lp), *ctx->theme));
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lp);
            if (nm->idFrom == IDC_GAMES_LIST && nm->code == LVN_ITEMCHANGED) {
                const int sel = ListView_GetNextItem(nm->hwndFrom, -1, LVNI_SELECTED);
                EnableWindow(GetDlgItem(dlg, IDC_GAMES_REMOVE), sel >= 0);
            }
            break;
        }
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IDC_GAMES_ADD: {
                    std::wstring path;
                    if (PickExecutable(dlg, L"Choose a game executable", &path) && !ContainsI(ctx->games, path)) {
                        ctx->games.push_back(path);
                        // A program cannot be both.
                        std::erase_if(ctx->ignored, [&](const std::wstring& x) {
                            return IEquals(x, path) || IEquals(x, FileNameOf(path));
                        });
                        ctx->changed = true;
                        FillGames(dlg, ctx);
                    }
                    return TRUE;
                }
                case IDC_GAMES_IGNORE: {
                    std::wstring path;
                    if (PickExecutable(dlg, L"Choose a program LiteClip should never capture", &path)) {
                        const std::wstring name = FileNameOf(path);
                        if (!ContainsI(ctx->ignored, name)) {
                            ctx->ignored.push_back(name);
                            std::erase_if(ctx->games, [&](const std::wstring& x) {
                                return IEquals(x, path) || IEquals(FileNameOf(x), name);
                            });
                            ctx->changed = true;
                            FillGames(dlg, ctx);
                        }
                    }
                    return TRUE;
                }
                case IDC_GAMES_REMOVE: {
                    HWND lv = GetDlgItem(dlg, IDC_GAMES_LIST);
                    const int sel = ListView_GetNextItem(lv, -1, LVNI_SELECTED);
                    if (sel < 0) return TRUE;
                    LVITEMW it{};
                    it.mask = LVIF_PARAM;
                    it.iItem = sel;
                    ListView_GetItem(lv, &it);
                    if (it.lParam >= 0x10000) {
                        const size_t i = static_cast<size_t>(it.lParam - 0x10000);
                        if (i < ctx->ignored.size()) ctx->ignored.erase(ctx->ignored.begin() + static_cast<ptrdiff_t>(i));
                    } else {
                        const size_t i = static_cast<size_t>(it.lParam);
                        if (i < ctx->games.size()) ctx->games.erase(ctx->games.begin() + static_cast<ptrdiff_t>(i));
                    }
                    ctx->changed = true;
                    FillGames(dlg, ctx);
                    SetFocus(lv);
                    return TRUE;
                }
                case IDOK:
                case IDCANCEL:
                    EndDialog(dlg, IDOK);
                    return TRUE;
            }
            break;
    }
    return FALSE;
}

// ---------------------------------------------------------------------------------------------
// App volumes dialog

struct AppVolumesCtx {
    const Theme* theme;
    std::vector<AppVolume> rows;     // saved apps first, then apps playing now (at 100%)
    std::vector<bool> playing;
    bool updating = false;
};

std::wstring VolumeText(const AppVolume& a) {
    if (a.muted) return L"Muted";
    return std::to_wstring(static_cast<int>(std::lround(a.volume * 100))) + L"%";
}

int SelectedApp(HWND dlg) { return ListView_GetNextItem(GetDlgItem(dlg, IDC_AV_LIST), -1, LVNI_SELECTED); }

void ShowSelectedApp(HWND dlg, AppVolumesCtx* ctx) {
    const int sel = SelectedApp(dlg);
    const bool has = sel >= 0 && static_cast<size_t>(sel) < ctx->rows.size();
    for (int id : {IDC_AV_SLIDER, IDC_AV_MUTE, IDC_AV_RESET, IDC_AV_VOL_LABEL, IDC_AV_PCT}) EnableWindow(GetDlgItem(dlg, id), has);
    ctx->updating = true;
    const AppVolume a = has ? ctx->rows[static_cast<size_t>(sel)] : AppVolume{};
    SendDlgItemMessageW(dlg, IDC_AV_SLIDER, TBM_SETPOS, TRUE, std::lround(a.volume * 100));
    CheckDlgButton(dlg, IDC_AV_MUTE, a.muted ? BST_CHECKED : BST_UNCHECKED);
    SetDlgItemTextW(dlg, IDC_AV_PCT, (std::to_wstring(static_cast<int>(std::lround(a.volume * 100))) + L"%").c_str());
    // The slider's accessible name says which app it controls.
    SetDlgItemTextW(dlg, IDC_AV_SLIDER, has ? (a.name + L" volume").c_str() : L"Volume");
    ctx->updating = false;
}

void FillAppVolumes(HWND dlg, AppVolumesCtx* ctx, int select) {
    HWND lv = GetDlgItem(dlg, IDC_AV_LIST);
    ListView_DeleteAllItems(lv);
    for (size_t i = 0; i < ctx->rows.size(); ++i) {
        LVITEMW it{};
        it.mask = LVIF_TEXT;
        it.iItem = static_cast<int>(i);
        std::wstring name = ctx->rows[i].name.empty() ? ctx->rows[i].app : ctx->rows[i].name;
        if (ctx->playing[i]) name += L"  (playing)";
        it.pszText = name.data();
        const int idx = ListView_InsertItem(lv, &it);
        std::wstring vol = VolumeText(ctx->rows[i]);
        ListView_SetItemText(lv, idx, 1, vol.data());
    }
    if (select >= 0 && select < static_cast<int>(ctx->rows.size())) {
        ListView_SetItemState(lv, select, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(lv, select, FALSE);
    }
    ShowSelectedApp(dlg, ctx);
}

void UpdateSelectedApp(HWND dlg, AppVolumesCtx* ctx, const AppVolume& a) {
    const int sel = SelectedApp(dlg);
    if (sel < 0 || static_cast<size_t>(sel) >= ctx->rows.size()) return;
    ctx->rows[static_cast<size_t>(sel)].volume = a.volume;
    ctx->rows[static_cast<size_t>(sel)].muted = a.muted;
    std::wstring vol = VolumeText(a);
    ListView_SetItemText(GetDlgItem(dlg, IDC_AV_LIST), sel, 1, vol.data());
    SetDlgItemTextW(dlg, IDC_AV_PCT, (std::to_wstring(static_cast<int>(std::lround(a.volume * 100))) + L"%").c_str());
}

INT_PTR CALLBACK AppVolumesProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    auto* ctx = reinterpret_cast<AppVolumesCtx*>(GetWindowLongPtrW(dlg, DWLP_USER));
    switch (msg) {
        case WM_INITDIALOG: {
            ctx = reinterpret_cast<AppVolumesCtx*>(lp);
            SetWindowLongPtrW(dlg, DWLP_USER, reinterpret_cast<LONG_PTR>(ctx));
            HWND lv = GetDlgItem(dlg, IDC_AV_LIST);
            ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
            RECT rc;
            GetClientRect(lv, &rc);
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH;
            col.pszText = const_cast<wchar_t*>(L"App");
            col.cx = (rc.right - rc.left) * 70 / 100;
            ListView_InsertColumn(lv, 0, &col);
            col.pszText = const_cast<wchar_t*>(L"Volume");
            col.cx = (rc.right - rc.left) * 30 / 100 - GetSystemMetricsForDpi(SM_CXVSCROLL, GetDpiForWindow(dlg));
            ListView_InsertColumn(lv, 1, &col);
            HWND slider = GetDlgItem(dlg, IDC_AV_SLIDER);
            SendMessageW(slider, TBM_SETRANGE, FALSE, MAKELPARAM(0, static_cast<int>(kMaxAppVolume * 100)));
            SendMessageW(slider, TBM_SETPAGESIZE, 0, 10);
            SendMessageW(slider, TBM_SETLINESIZE, 0, 5);
            ThemeDialog(dlg);
            ApplyDarkControl(slider);
            // Centered over LiteClip's window (kept on that window's monitor when it is on one).
            if (HWND owner = GetWindow(dlg, GW_OWNER)) {
                RECT o, d;
                GetWindowRect(owner, &o);
                GetWindowRect(dlg, &d);
                int x = (o.left + o.right - (d.right - d.left)) / 2, y = (o.top + o.bottom - (d.bottom - d.top)) / 2;
                if (HMONITOR mon = MonitorFromWindow(owner, MONITOR_DEFAULTTONULL)) {
                    MONITORINFO mi{sizeof(mi)};
                    GetMonitorInfoW(mon, &mi);
                    x = std::clamp<int>(x, mi.rcWork.left, std::max<int>(mi.rcWork.left, mi.rcWork.right - (d.right - d.left)));
                    y = std::clamp<int>(y, mi.rcWork.top, std::max<int>(mi.rcWork.top, mi.rcWork.bottom - (d.bottom - d.top)));
                }
                SetWindowPos(dlg, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            FillAppVolumes(dlg, ctx, ctx->rows.empty() ? -1 : 0);
            return TRUE;
        }
        case WM_CTLCOLORDLG:
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
            return reinterpret_cast<INT_PTR>(
                HandleCtlColor(msg, reinterpret_cast<HDC>(wp), reinterpret_cast<HWND>(lp), *ctx->theme));
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lp);
            if (nm->idFrom == IDC_AV_LIST && nm->code == LVN_ITEMCHANGED && !ctx->updating) ShowSelectedApp(dlg, ctx);
            break;
        }
        case WM_HSCROLL:
            if (reinterpret_cast<HWND>(lp) == GetDlgItem(dlg, IDC_AV_SLIDER) && !ctx->updating) {
                const int sel = SelectedApp(dlg);
                if (sel < 0) break;
                AppVolume a = ctx->rows[static_cast<size_t>(sel)];
                a.volume = static_cast<float>(SendDlgItemMessageW(dlg, IDC_AV_SLIDER, TBM_GETPOS, 0, 0)) / 100.0f;
                UpdateSelectedApp(dlg, ctx, a);
                return TRUE;
            }
            break;
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IDC_AV_MUTE:
                case IDC_AV_RESET: {
                    const int sel = SelectedApp(dlg);
                    if (sel < 0 || ctx->updating) return TRUE;
                    AppVolume a = ctx->rows[static_cast<size_t>(sel)];
                    if (LOWORD(wp) == IDC_AV_MUTE) {
                        a.muted = IsDlgButtonChecked(dlg, IDC_AV_MUTE) == BST_CHECKED;
                    } else {
                        a.volume = 1.0f;
                        a.muted = false;
                    }
                    UpdateSelectedApp(dlg, ctx, a);
                    ShowSelectedApp(dlg, ctx);
                    return TRUE;
                }
                case IDC_AV_ADD: {
                    std::wstring path;
                    if (!PickExecutable(dlg, L"Choose an app", &path)) return TRUE;
                    const std::wstring key = ToLower(FileNameOf(path));
                    int index = -1;
                    for (size_t i = 0; i < ctx->rows.size(); ++i)
                        if (IEquals(ctx->rows[i].app, key)) index = static_cast<int>(i);
                    if (index < 0) {
                        ctx->rows.push_back({key, AppDisplayNameForPath(path), 1.0f, false});
                        ctx->playing.push_back(false);
                        index = static_cast<int>(ctx->rows.size()) - 1;
                    }
                    FillAppVolumes(dlg, ctx, index);
                    SetFocus(GetDlgItem(dlg, IDC_AV_SLIDER));
                    return TRUE;
                }
                case IDOK:
                case IDCANCEL:
                    EndDialog(dlg, IDOK);
                    return TRUE;
            }
            break;
    }
    return FALSE;
}

}  // namespace

bool ShowAppVolumesDialog(HWND owner, const Theme& theme, std::vector<AppVolume>* volumes) {
    AppVolumesCtx ctx{&theme};
    ctx.rows = *volumes;
    ctx.playing.assign(ctx.rows.size(), false);
    for (const AudioApp& a : FindAudioApps(0)) {
        bool known = false;
        for (size_t i = 0; i < ctx.rows.size(); ++i)
            if (IEquals(ctx.rows[i].app, a.key)) {
                known = true;
                ctx.playing[i] = ctx.playing[i] || a.playing;
                if (ctx.rows[i].name.empty()) ctx.rows[i].name = a.name;
            }
        if (known) continue;
        ctx.rows.push_back({a.key, a.name, 1.0f, false});
        ctx.playing.push_back(a.playing);
    }
    DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_APPVOLUMES), owner, AppVolumesProc,
                    reinterpret_cast<LPARAM>(&ctx));
    // Apps at 100% need no entry.
    std::vector<AppVolume> next;
    for (const auto& a : ctx.rows)
        if (!a.IsDefault()) next.push_back(a);
    if (next == *volumes) return false;
    *volumes = std::move(next);
    return true;
}

bool ShowHotkeyDialog(HWND owner, const Theme& theme, const Hotkey& current,
                      const std::function<bool(const Hotkey&, std::wstring*)>& apply) {
    HotkeyCtx ctx{&theme, current, &apply};
    DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_HOTKEY), owner, HotkeyProc,
                    reinterpret_cast<LPARAM>(&ctx));
    return ctx.applied;
}

bool ShowGamesDialog(HWND owner, const Theme& theme, std::vector<std::wstring>* games, std::vector<std::wstring>* ignored) {
    GamesCtx ctx{&theme, *games, *ignored};
    DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_GAMES), owner, GamesProc,
                    reinterpret_cast<LPARAM>(&ctx));
    if (!ctx.changed) return false;
    *games = std::move(ctx.games);
    *ignored = std::move(ctx.ignored);
    return true;
}

bool PickFolder(HWND owner, const std::wstring& initial, std::wstring* out) {
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    FILEOPENDIALOGOPTIONS opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dlg->SetTitle(L"Choose where clips are saved");
    ComPtr<IShellItem> folder;
    if (!initial.empty() && SUCCEEDED(SHCreateItemFromParsingName(initial.c_str(), nullptr, IID_PPV_ARGS(&folder))))
        dlg->SetFolder(folder.Get());
    if (dlg->Show(owner) != S_OK) return false;
    ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(&item))) return false;
    PWSTR path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return false;
    *out = path;
    CoTaskMemFree(path);
    return true;
}

bool PickSoundFile(HWND owner, std::wstring* out) {
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    FILEOPENDIALOGOPTIONS opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
    const COMDLG_FILTERSPEC filter[] = {{L"Sounds (*.mp3; *.wav; *.m4a; *.wma; *.flac)", L"*.mp3;*.wav;*.m4a;*.aac;*.wma;*.flac"},
                                        {L"All files (*.*)", L"*.*"}};
    dlg->SetFileTypes(2, filter);
    dlg->SetTitle(L"Choose the sound played when a clip is saved");
    if (dlg->Show(owner) != S_OK) return false;
    ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(&item))) return false;
    PWSTR path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return false;
    *out = path;
    CoTaskMemFree(path);
    return true;
}

bool PickExecutable(HWND owner, const wchar_t* title, std::wstring* out) {
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    FILEOPENDIALOGOPTIONS opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_NODEREFERENCELINKS);
    const COMDLG_FILTERSPEC filter[] = {{L"Programs (*.exe)", L"*.exe"}};
    dlg->SetFileTypes(1, filter);
    dlg->SetTitle(title);
    if (dlg->Show(owner) != S_OK) return false;
    ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(&item))) return false;
    PWSTR path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return false;
    *out = path;
    CoTaskMemFree(path);
    return true;
}

}  // namespace lc::ui
