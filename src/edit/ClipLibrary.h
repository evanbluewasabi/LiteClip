#pragma once
// The clip gallery's view of the clips folder: every .mp4 in it with name, game, date, size,
// duration and favorite flag. Scanning is cheap (directory listing); durations come from the MP4
// header and are filled in by the caller's background worker. Favorites are stored in the data
// directory (favorites.json), keyed by file name. Deleting moves files to the Recycle Bin.

#include "core/Util.h"

#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace lc::edit {

struct ClipEntry {
    std::wstring path;
    std::wstring fileName;   // "Minecraft_2026-12-21_01-20-46.mp4"
    std::wstring title;      // file name without extension
    std::wstring game;       // "Minecraft" (part before the date), or "" if the name has no date
    FILETIME modified{};
    uint64_t bytes = 0;
    int64_t duration = -1;   // 100 ns; -1 until known
    bool favorite = false;
    bool edited = false;     // "..._edited" files made by the editor
};

enum class ClipSort { Newest, Oldest, Longest, Largest, Name };

// Game name from a LiteClip file name: "Roblox_2026-12-20_14-03-09.mp4" -> "Roblox". Returns an
// empty string for names that do not follow the pattern.
std::wstring GameFromFileName(const std::wstring& fileName);

// Lists the .mp4 files in directory (not recursive). Partial files are skipped.
std::vector<ClipEntry> ScanClips(const std::wstring& directory);

// Duration of an MP4 file from its header (fast: reads only the moov box). -1 if unreadable.
int64_t ReadClipDuration(const std::wstring& path);

// A gallery thumbnail: one decoded frame (about 2 s in, or the middle of a shorter clip), scaled
// to fit maxWidth x maxHeight with its aspect kept, as a 32-bit top-down DIB section. Decoded with
// Media Foundation (call with COM and MF started), so it does not depend on the shell's video
// thumbnailer. nullptr if the clip has no readable video. The caller deletes the bitmap.
HBITMAP MakeClipThumbnail(const std::wstring& path, int maxWidth, int maxHeight);

void SortClips(std::vector<ClipEntry>& clips, ClipSort sort);
// Case-insensitive match of every space-separated word of query against title and game.
bool MatchesQuery(const ClipEntry& clip, const std::wstring& query);

class Favorites {
public:
    explicit Favorites(std::wstring storePath);
    bool Contains(const std::wstring& fileName) const;
    void Set(const std::wstring& fileName, bool favorite);
    void Rename(const std::wstring& from, const std::wstring& to);
    bool Save() const;

private:
    std::wstring path_;
    std::set<std::wstring> names_;  // lower-case file names
};

// Renames a clip within its folder. newTitle is the name without extension; it is sanitized for
// the file system. Never overwrites: fails if the name is taken. Returns the new path.
Status RenameClip(const std::wstring& path, const std::wstring& newTitle, std::wstring* newPath);

// Moves the files to the Recycle Bin (no shell confirmation; the caller asks first).
Status RecycleFiles(HWND owner, const std::vector<std::wstring>& paths);

}  // namespace lc::edit
