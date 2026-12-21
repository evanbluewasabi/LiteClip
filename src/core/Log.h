#pragma once
// Local, size-bounded diagnostic log. Never records captured pixels/audio, window titles of
// non-game applications, or anything sent over a network (nothing is).

#include <string>
#include <string_view>

namespace lc::log {

enum class Level { Debug, Info, Warn, Error };

// Opens <directory>\liteclip.log. Rotates to liteclip.1.log when the file passes maxBytes;
// at most two files are kept. Safe to call once at startup; logging before Init goes to the
// debugger output only.
void Init(const std::wstring& directory, size_t maxBytes = 1024 * 1024);
void Shutdown();
void Write(Level level, std::wstring_view message);
std::wstring CurrentPath();

inline void Debug(std::wstring_view m) { Write(Level::Debug, m); }
inline void Info(std::wstring_view m) { Write(Level::Info, m); }
inline void Warn(std::wstring_view m) { Write(Level::Warn, m); }
inline void Error(std::wstring_view m) { Write(Level::Error, m); }

}  // namespace lc::log
