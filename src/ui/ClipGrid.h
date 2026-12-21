#pragma once
// The clip gallery grid: one card per clip with its thumbnail, length, name, game, date and size.
// Cards reflow to the window width. Mouse: click selects, Ctrl+click adds or removes a card,
// Shift+click selects a range, double-click opens, right-click opens the context menu, the star
// toggles the favorite and the bin (shown on hover) deletes. Keyboard: arrows, Home/End, Page
// Up/Down, Enter opens, Ctrl+A selects all; other keys (Delete, F2, Ctrl+C) are passed to onKey.

#include "edit/ClipLibrary.h"
#include "ui/Theme.h"

#include <functional>
#include <string>
#include <vector>

namespace lc::ui {

class ClipGrid {
public:
    ClipGrid() = default;
    ~ClipGrid();
    ClipGrid(const ClipGrid&) = delete;
    ClipGrid& operator=(const ClipGrid&) = delete;

    HWND Create(HWND parent, int id, const Theme* theme);
    HWND Hwnd() const { return hwnd_; }

    // The grid shows *items (owned by the parent); call Reset after the vector changes.
    // `marked`: extra selected cards to keep (indexes into *items), besides `select`.
    void Reset(const std::vector<edit::ClipEntry>* items, int select, const std::vector<size_t>& marked = {});
    void Redraw() const;
    void RedrawItem(size_t index) const;
    int Selected() const { return selected_; }
    // Selects only this card (it also becomes the focused card).
    void Select(int index, bool scrollIntoView = true);
    void SelectAll();
    // Every selected card, in order (a plain click or arrow key selects exactly one).
    std::vector<size_t> SelectedItems() const;
    bool IsSelected(size_t index) const { return index < marked_.size() && marked_[index]; }
    void SetEmptyText(std::wstring text);
    // Where a card's name is drawn (client coordinates), for in-place renaming.
    RECT TitleRect(size_t index) const;

    std::function<HBITMAP(size_t index)> thumbnail;   // nullptr while loading
    std::function<void(size_t index)> onOpen;
    std::function<void(int index)> onSelect;
    std::function<void(size_t index, POINT screen)> onContextMenu;
    std::function<void(size_t index)> onToggleFavorite;
    std::function<void(size_t index)> onDelete;  // the card's bin button
    std::function<void(UINT vk)> onKey;
    std::function<void(size_t first, size_t last)> onVisible;  // cards on screen (to prioritize loading)

private:
    struct Metrics {
        int cols = 1, cardW = 0, cardH = 0, thumbH = 0, gap = 0, pad = 0;
    };
    static LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Handle(UINT msg, WPARAM wp, LPARAM lp);
    Metrics Measure() const;
    RECT CardRect(size_t index) const;  // client coordinates (scroll applied)
    RECT StarRect(const RECT& card) const;
    RECT BinRect(const RECT& card) const;
    void SetMarks(int focus, size_t from, size_t to, bool keepOthers);  // marks [from, to]
    void Notify() { if (onSelect) onSelect(selected_); }
    int HitTest(int x, int y) const;
    void UpdateScroll();
    void ScrollTo(int y);
    void PaintCard(HDC dc, size_t index, const RECT& card) const;
    int Dip(int v) const { return theme_ ? theme_->Scale(v) : v; }
    size_t Count() const { return items_ ? items_->size() : 0; }

    HWND hwnd_ = nullptr;
    const Theme* theme_ = nullptr;
    const std::vector<edit::ClipEntry>* items_ = nullptr;
    int selected_ = -1;           // the focused card (keyboard, context menu, editor)
    int anchor_ = -1;             // Shift+click range start
    std::vector<char> marked_;    // selected cards
    int hover_ = -1;
    bool hoverStar_ = false;
    bool hoverBin_ = false;
    int scrollY_ = 0;
    std::wstring emptyText_;
    HFONT symbolFont_ = nullptr;
    HFONT iconFont_ = nullptr;
    UINT symbolDpi_ = 0;
};

}  // namespace lc::ui
