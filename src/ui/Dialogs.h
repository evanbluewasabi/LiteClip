#pragma once
// Modal dialogs: hotkey picker, games list editor, folder and executable pickers.

#include "core/AppVolume.h"
#include "core/Hotkey.h"
#include "ui/Theme.h"

#include <windows.h>

#include <functional>
#include <string>
#include <vector>

namespace lc::ui {

// Shows the hotkey picker. `apply` validates and registers a candidate; on failure it returns
// false with a message and the dialog stays open. Returns true when a new hotkey was applied.
bool ShowHotkeyDialog(HWND owner, const Theme& theme, const Hotkey& current,
                      const std::function<bool(const Hotkey&, std::wstring* error)>& apply);

// Edits the user's game and ignore lists. Returns true if anything changed.
bool ShowGamesDialog(HWND owner, const Theme& theme, std::vector<std::wstring>* games, std::vector<std::wstring>* ignored);

// Edits the saved per-app volumes; lists the saved apps and every app with an audio session now.
// Returns true if anything changed.
bool ShowAppVolumesDialog(HWND owner, const Theme& theme, std::vector<AppVolume>* volumes);

// Native folder picker (IFileOpenDialog, FOS_PICKFOLDERS).
bool PickFolder(HWND owner, const std::wstring& initial, std::wstring* out);
// Native file picker for an .exe.
// A sound file (MP3, WAV, M4A, WMA, FLAC) for the clip-saved sound.
bool PickSoundFile(HWND owner, std::wstring* out);
bool PickExecutable(HWND owner, const wchar_t* title, std::wstring* out);

}  // namespace lc::ui
