#pragma once
// Tray status icons generated at the exact pixel size Windows asks for (crisp at any DPI):
// a filled dot in the status color with a dark rim so it reads on light and dark taskbars.

#include <windows.h>

namespace lc::ui {

enum class StatusColor { Gray, Yellow, Green, Red };

HICON CreateStatusIcon(StatusColor color, int size);
COLORREF StatusColorRgb(StatusColor color);

}  // namespace lc::ui
