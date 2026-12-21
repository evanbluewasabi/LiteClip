#include "ui/Icons.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace lc::ui {

COLORREF StatusColorRgb(StatusColor c) {
    switch (c) {
        case StatusColor::Gray: return RGB(0x9a, 0xa1, 0xac);
        case StatusColor::Yellow: return RGB(0xf0, 0xb4, 0x29);
        case StatusColor::Green: return RGB(0x3f, 0xc1, 0x6b);
        case StatusColor::Red: return RGB(0xef, 0x5a, 0x5a);
    }
    return RGB(128, 128, 128);
}

HICON CreateStatusIcon(StatusColor color, int size) {
    size = std::clamp(size, 8, 256);
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = size;
    bi.bV5Height = -size;  // top-down
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;
    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP color32 = CreateDIBSection(screen, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!color32 || !bits) return nullptr;

    const COLORREF fill = StatusColorRgb(color);
    const double c = size / 2.0;
    const double outer = size * 0.42;
    const double rim = std::max(1.0, size / 16.0);
    auto* px = static_cast<uint32_t*>(bits);
    // 4x4 supersampling: coverage of the rim (dark) and the fill.
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            int inFill = 0, inRim = 0;
            for (int sy = 0; sy < 4; ++sy) {
                for (int sx = 0; sx < 4; ++sx) {
                    const double dx = x + (sx + 0.5) / 4.0 - c;
                    const double dy = y + (sy + 0.5) / 4.0 - c;
                    const double d = std::sqrt(dx * dx + dy * dy);
                    if (d <= outer - rim) ++inFill;
                    else if (d <= outer) ++inRim;
                }
            }
            const double a = (inFill + inRim) / 16.0;
            if (a <= 0) {
                px[y * size + x] = 0;
                continue;
            }
            const double wf = inFill / 16.0, wr = inRim / 16.0;
            const double rimShade = 0.45;  // rim = darker fill
            const double r = GetRValue(fill) * (wf + wr * rimShade);
            const double g = GetGValue(fill) * (wf + wr * rimShade);
            const double b = GetBValue(fill) * (wf + wr * rimShade);
            // Premultiplied BGRA.
            px[y * size + x] = (static_cast<uint32_t>(a * 255 + 0.5) << 24) | (static_cast<uint32_t>(r + 0.5) << 16) |
                               (static_cast<uint32_t>(g + 0.5) << 8) | static_cast<uint32_t>(b + 0.5);
        }
    }
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = color32;
    ii.hbmMask = mask;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color32);
    DeleteObject(mask);
    return icon;
}

}  // namespace lc::ui
