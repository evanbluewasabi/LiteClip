#include "edit/ClipLibrary.h"

#include "core/ConfigStore.h"
#include "core/FileNaming.h"
#include "core/Json.h"
#include "media/Mp4Inspect.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <algorithm>
#include <cwctype>
#include <fstream>
#include <sstream>

namespace lc::edit {
namespace {

bool IsDigits(const std::wstring& s, size_t at, size_t n) {
    if (at + n > s.size()) return false;
    for (size_t i = at; i < at + n; ++i)
        if (!iswdigit(s[i])) return false;
    return true;
}

// "YYYY-MM-DD_HH-MM-SS" at position `at`.
bool IsStamp(const std::wstring& s, size_t at) {
    return IsDigits(s, at, 4) && s[at + 4] == L'-' && IsDigits(s, at + 5, 2) && s[at + 7] == L'-' && IsDigits(s, at + 8, 2) &&
           s[at + 10] == L'_' && IsDigits(s, at + 11, 2) && s[at + 13] == L'-' && IsDigits(s, at + 14, 2) &&
           s[at + 16] == L'-' && IsDigits(s, at + 17, 2);
}

int64_t ToInt(const FILETIME& f) { return (static_cast<int64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; }

std::wstring SanitizeTitle(const std::wstring& title) {
    std::wstring out;
    for (wchar_t c : title) {
        if (c < 32 || wcschr(L"<>:\"/\\|?*", c)) out += L'_';
        else out += c;
    }
    while (!out.empty() && (out.back() == L' ' || out.back() == L'.')) out.pop_back();
    size_t start = 0;
    while (start < out.size() && out[start] == L' ') ++start;
    out.erase(0, start);
    if (out.size() > 120) out.resize(120);
    static const wchar_t* reserved[] = {L"CON", L"PRN", L"AUX", L"NUL", L"COM1", L"COM2", L"COM3", L"COM4", L"COM5",
                                        L"COM6", L"COM7", L"COM8", L"COM9", L"LPT1", L"LPT2", L"LPT3", L"LPT4", L"LPT5",
                                        L"LPT6", L"LPT7", L"LPT8", L"LPT9"};
    for (const wchar_t* r : reserved)
        if (IEquals(out, r)) out += L"_";
    return out;
}

}  // namespace

std::wstring GameFromFileName(const std::wstring& fileName) {
    // <Game>_YYYY-MM-DD_HH-MM-SS[ (n)][_edited...].mp4: the last "_<stamp>" ends the game name.
    for (size_t i = fileName.size(); i-- > 0;) {
        if (fileName[i] == L'_' && IsStamp(fileName, i + 1)) return i > 0 ? fileName.substr(0, i) : std::wstring();
    }
    return {};
}

std::vector<ClipEntry> ScanClips(const std::wstring& directory) {
    std::vector<ClipEntry> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((directory + L"\\*.mp4").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN)) continue;
        const std::wstring name = fd.cFileName;
        if (!IEndsWith(name, L".mp4")) continue;  // *.mp4 also matches *.mp4x on 8.3 names
        ClipEntry e;
        e.fileName = name;
        e.path = directory + L"\\" + name;
        e.title = name.substr(0, name.size() - 4);
        e.game = GameFromFileName(name);
        e.modified = fd.ftLastWriteTime;
        e.bytes = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
        e.edited = ToLower(e.title).find(L"_edited") != std::wstring::npos;
        out.push_back(std::move(e));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}

HBITMAP MakeClipThumbnail(const std::wstring& path, int maxWidth, int maxHeight) {
    if (maxWidth <= 0 || maxHeight <= 0) return nullptr;
    ComPtr<IMFAttributes> attrs;
    if (FAILED(MFCreateAttributes(&attrs, 2))) return nullptr;
    attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);  // decoder output -> RGB32
    attrs->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, FALSE);
    ComPtr<IMFSourceReader> reader;
    if (FAILED(MFCreateSourceReaderFromURL(path.c_str(), attrs.Get(), &reader))) return nullptr;
    const DWORD video = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    if (FAILED(reader->SetStreamSelection(video, TRUE))) return nullptr;
    ComPtr<IMFMediaType> want;
    if (FAILED(MFCreateMediaType(&want))) return nullptr;
    want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    want->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    if (FAILED(reader->SetCurrentMediaType(video, nullptr, want.Get()))) return nullptr;

    // About 2 s in skips a black first frame or a fade; short clips use their middle.
    PROPVARIANT dur;
    PropVariantInit(&dur);
    int64_t at = 20'000'000;
    if (SUCCEEDED(reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &dur)) &&
        dur.vt == VT_UI8)
        at = std::min<int64_t>(at, static_cast<int64_t>(dur.uhVal.QuadPart) / 2);
    PropVariantClear(&dur);
    PROPVARIANT pos;
    PropVariantInit(&pos);
    pos.vt = VT_I8;
    pos.hVal.QuadPart = at;
    reader->SetCurrentPosition(GUID_NULL, pos);  // seeks to the key frame before it; close enough for a thumbnail

    ComPtr<IMFSample> sample;
    for (int tries = 0; tries < 300 && !sample; ++tries) {
        DWORD flags = 0;
        LONGLONG ts = 0;
        if (FAILED(reader->ReadSample(video, 0, nullptr, &flags, &ts, &sample))) return nullptr;
        if (flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR)) break;
    }
    if (!sample) return nullptr;
    ComPtr<IMFMediaType> type;
    UINT32 fw = 0, fh = 0;
    if (FAILED(reader->GetCurrentMediaType(video, &type)) || FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &fw, &fh)) ||
        fw == 0 || fh == 0)
        return nullptr;
    // The coded frame may be padded (1080 -> 1088): show only the display aperture.
    RECT crop{0, 0, static_cast<LONG>(fw), static_cast<LONG>(fh)};
    MFVideoArea area{};
    if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), nullptr)) &&
        area.Area.cx > 0 && area.Area.cy > 0) {
        crop.left = area.OffsetX.value;
        crop.top = area.OffsetY.value;
        crop.right = std::min<LONG>(crop.left + area.Area.cx, static_cast<LONG>(fw));
        crop.bottom = std::min<LONG>(crop.top + area.Area.cy, static_cast<LONG>(fh));
    }
    const LONG cw = crop.right - crop.left, ch = crop.bottom - crop.top;
    if (cw <= 0 || ch <= 0) return nullptr;

    ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) return nullptr;
    BYTE* data = nullptr;
    LONG pitch = 0;
    ComPtr<IMF2DBuffer> buffer2d;
    DWORD length = 0;
    bool locked2d = false;
    if (SUCCEEDED(buffer.As(&buffer2d)) && SUCCEEDED(buffer2d->Lock2D(&data, &pitch))) {
        locked2d = true;
    } else {
        if (FAILED(buffer->Lock(&data, nullptr, &length))) return nullptr;
        UINT32 stride = 0;
        pitch = SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride)) ? static_cast<LONG>(static_cast<INT32>(stride))
                                                                          : static_cast<LONG>(fw * 4);
        if (pitch < 0) data += static_cast<size_t>(-pitch) * (fh - 1);  // bottom-up: start at the top row
        if (length < static_cast<DWORD>(std::abs(pitch)) * fh) {
            buffer->Unlock();
            return nullptr;
        }
    }

    // Copy the aperture into a DIB, then scale it down with HALFTONE into the result.
    HBITMAP result = nullptr;
    HDC screen = GetDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), cw, -ch, 1, 32, BI_RGB};
    void* srcBits = nullptr;
    HBITMAP src = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &srcBits, nullptr, 0);
    if (src) {
        for (LONG y = 0; y < ch; ++y)
            memcpy(static_cast<BYTE*>(srcBits) + static_cast<size_t>(y) * cw * 4,
                   data + static_cast<ptrdiff_t>(crop.top + y) * pitch + static_cast<ptrdiff_t>(crop.left) * 4,
                   static_cast<size_t>(cw) * 4);
        const double scale = std::min({1.0, static_cast<double>(maxWidth) / cw, static_cast<double>(maxHeight) / ch});
        const int tw = std::max(1, static_cast<int>(cw * scale + 0.5)), th = std::max(1, static_cast<int>(ch * scale + 0.5));
        BITMAPINFO bo{};
        bo.bmiHeader = {sizeof(BITMAPINFOHEADER), tw, -th, 1, 32, BI_RGB};
        void* dstBits = nullptr;
        result = CreateDIBSection(screen, &bo, DIB_RGB_COLORS, &dstBits, nullptr, 0);
        if (result) {
            HDC a = CreateCompatibleDC(screen), b = CreateCompatibleDC(screen);
            HGDIOBJ oa = SelectObject(a, src), ob = SelectObject(b, result);
            SetStretchBltMode(b, HALFTONE);
            SetBrushOrgEx(b, 0, 0, nullptr);
            StretchBlt(b, 0, 0, tw, th, a, 0, 0, cw, ch, SRCCOPY);
            SelectObject(a, oa);
            SelectObject(b, ob);
            DeleteDC(a);
            DeleteDC(b);
        }
        DeleteObject(src);
    }
    ReleaseDC(nullptr, screen);
    if (locked2d) buffer2d->Unlock2D();
    else buffer->Unlock();
    return result;
}

int64_t ReadClipDuration(const std::wstring& path) {
    const mp4::InspectResult r = mp4::InspectMp4File(path);
    if (!r.ok || r.movieTimescale == 0) return -1;
    return static_cast<int64_t>(r.movieDuration * 10'000'000 / r.movieTimescale);
}

void SortClips(std::vector<ClipEntry>& clips, ClipSort sort) {
    auto newest = [](const ClipEntry& a, const ClipEntry& b) { return ToInt(a.modified) > ToInt(b.modified); };
    switch (sort) {
        case ClipSort::Newest: std::stable_sort(clips.begin(), clips.end(), newest); break;
        case ClipSort::Oldest:
            std::stable_sort(clips.begin(), clips.end(), [&](const ClipEntry& a, const ClipEntry& b) { return newest(b, a); });
            break;
        case ClipSort::Longest:
            std::stable_sort(clips.begin(), clips.end(), [](const ClipEntry& a, const ClipEntry& b) { return a.duration > b.duration; });
            break;
        case ClipSort::Largest:
            std::stable_sort(clips.begin(), clips.end(), [](const ClipEntry& a, const ClipEntry& b) { return a.bytes > b.bytes; });
            break;
        case ClipSort::Name:
            std::stable_sort(clips.begin(), clips.end(), [](const ClipEntry& a, const ClipEntry& b) {
                return CompareStringOrdinal(a.title.c_str(), -1, b.title.c_str(), -1, TRUE) == CSTR_LESS_THAN;
            });
            break;
    }
}

bool MatchesQuery(const ClipEntry& clip, const std::wstring& query) {
    const std::wstring hay = ToLower(clip.title + L" " + clip.game);
    std::wistringstream words(ToLower(query));
    std::wstring w;
    while (words >> w)
        if (hay.find(w) == std::wstring::npos) return false;
    return true;
}

Favorites::Favorites(std::wstring storePath) : path_(std::move(storePath)) {
    std::ifstream f(path_, std::ios::binary);
    if (!f) return;
    std::ostringstream ss;
    ss << f.rdbuf();
    const auto v = json::Parse(ss.str());
    if (!v) return;
    if (const json::Value* list = v->find("favorites"))
        for (const auto& item : list->asArray())
            if (item.isString()) names_.insert(ToLower(Utf8ToWide(item.asString())));
}

bool Favorites::Contains(const std::wstring& fileName) const { return names_.count(ToLower(fileName)) > 0; }

void Favorites::Set(const std::wstring& fileName, bool favorite) {
    if (favorite) names_.insert(ToLower(fileName));
    else names_.erase(ToLower(fileName));
}

void Favorites::Rename(const std::wstring& from, const std::wstring& to) {
    if (names_.erase(ToLower(from))) names_.insert(ToLower(to));
}

bool Favorites::Save() const {
    json::Value root;
    root.set("version", 1);
    json::Array list;
    for (const auto& n : names_) list.push_back(WideToUtf8(n));
    root.set("favorites", json::Value(std::move(list)));
    return WriteFileAtomic(path_, json::Serialize(root));
}

Status RenameClip(const std::wstring& path, const std::wstring& newTitle, std::wstring* newPath) {
    const std::wstring title = SanitizeTitle(newTitle);
    if (title.empty()) return Status::Fail(E_INVALIDARG, L"Enter a name for the clip.");
    const std::wstring target = DirectoryOf(path) + L"\\" + title + L".mp4";
    if (IEquals(target, path)) {
        *newPath = path;
        return Status::Ok();
    }
    // Case-only renames are allowed; anything else must not exist yet.
    if (!IEquals(FileNameOf(target), FileNameOf(path)) && GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES)
        return Status::Fail(HRESULT_FROM_WIN32(ERROR_FILE_EXISTS), L"A clip named \"" + title + L"\" already exists.");
    if (!MoveFileExW(path.c_str(), target.c_str(), 0)) {
        const DWORD err = GetLastError();
        if (err == ERROR_SHARING_VIOLATION)
            return Status::Fail(HRESULT_FROM_WIN32(err), L"The clip is open in another program. Close it and try again.");
        return Status::Fail(HRESULT_FROM_WIN32(err), L"Renaming failed: " + FormatWin32Error(err));
    }
    *newPath = target;
    return Status::Ok();
}

Status RecycleFiles(HWND owner, const std::vector<std::wstring>& paths) {
    ComPtr<IFileOperation> op;
    HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op));
    if (FAILED(hr)) return Status::Fail(hr, L"Cannot reach the Recycle Bin (" + HrToString(hr) + L").");
    op->SetOwnerWindow(owner);
    // Recycle Bin only (never a permanent delete), no shell prompts: the gallery already asked.
    hr = op->SetOperationFlags(FOFX_RECYCLEONDELETE | FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT |
                               FOFX_EARLYFAILURE);
    if (FAILED(hr)) return Status::Fail(hr, L"Cannot delete the clip (" + HrToString(hr) + L").");
    for (const auto& p : paths) {
        ComPtr<IShellItem> item;
        hr = SHCreateItemFromParsingName(p.c_str(), nullptr, IID_PPV_ARGS(&item));
        if (FAILED(hr)) return Status::Fail(hr, L"Cannot find " + FileNameOf(p) + L".");
        hr = op->DeleteItem(item.Get(), nullptr);
        if (FAILED(hr)) return Status::Fail(hr, L"Cannot delete " + FileNameOf(p) + L".");
    }
    hr = op->PerformOperations();
    BOOL aborted = FALSE;
    op->GetAnyOperationsAborted(&aborted);
    if (FAILED(hr) || aborted) {
        const HRESULT code = FAILED(hr) ? hr : E_ABORT;
        if (code == HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION) || code == 0x80270022 /* COPYENGINE_E_SHARING_VIOLATION_SRC */)
            return Status::Fail(code, L"The clip is open in another program. Close it and try again.");
        return Status::Fail(code, L"The clip could not be moved to the Recycle Bin (" + HrToString(code) + L").");
    }
    return Status::Ok();
}

}  // namespace lc::edit
