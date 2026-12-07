#pragma once

#include "terminal.h"

#include <d2d1_3.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <array>
#include <list>
#include <optional>
#include <span>
#include <unordered_map>

struct TextRow {
    const std::vector<Cell>* cells;
    float top;
    std::optional<size_t> cursorColumn{};
    std::span<const uint8_t> shaped{};
};

inline unsigned fontFormat(const Cell& cell) {
    return ((cell.flags & GHOSTTY_STYLE_FLAG_BOLD) ? 1u : 0u) |
           ((cell.flags & GHOSTTY_STYLE_FLAG_ITALIC) ? 2u : 0u);
}

template <typename Draw>
void forEachRowBackground(const TextRow& row, float left, int cellWidth, int cellHeight,
                          uint32_t background, const Draw& draw) {
    const auto& cells = *row.cells;
    for (size_t first = 0; first < cells.size();) {
        const auto color = cells[first].background;
        size_t end = first + 1;
        while (end < cells.size() && cells[end].background == color) ++end;
        if (color != background)
            draw(D2D1::RectF(left + first * cellWidth, row.top, left + end * cellWidth, row.top + cellHeight), color);
        first = end;
    }
}

class TextAtlas {
public:
#ifdef STILL_WINDOW_TESTS
    struct Counters {
        size_t hits = 0, rasters = 0, batches = 0, shapedRuns = 0;
    };
    const Counters& counters() const { return counters_; }
#endif

    void reset();
    bool draw(ID2D1DeviceContext* context, IDWriteFactory* factory,
              const std::array<Microsoft::WRL::ComPtr<IDWriteTextFormat>, 4>& fonts,
              std::span<const TextRow> rows, D2D1_RECT_F clip, float left, int cellWidth, int cellHeight,
              std::optional<uint32_t> background, bool textBlinkOn);
    const std::vector<uint8_t>& drawn() const { return drawn_; }
    size_t pageCount() const { return pages_.size(); }

private:
    static constexpr UINT PageSize = 1024;
    static constexpr size_t MaxPages = 8;
    struct AtlasGlyph {
        uint32_t key;
        UINT page;
        D2D1_RECT_U source;
        uint64_t used;
    };
    struct Sprite {
        D2D1_RECT_F target;
        D2D1_RECT_U source;
        D2D1_COLOR_F color;
    };
    struct Batch {
        Microsoft::WRL::ComPtr<ID2D1SpriteBatch> commands;
        std::vector<Sprite> sprites;
    };
    struct Page {
        Microsoft::WRL::ComPtr<ID2D1Bitmap1> bitmap;
        Batch batch;
        UINT used = 0;
    };

    bool initialize(ID2D1DeviceContext* context, IDWriteFactory* factory);
    AtlasGlyph* allocate(uint32_t key, UINT slotWidth, UINT slotHeight);
    bool prepareBatch(Batch& batch) const;
    void drawBatch(const Batch& batch, ID2D1Bitmap1* bitmap);

    Microsoft::WRL::ComPtr<ID2D1DeviceContext3> context_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> whiteBrush_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> whitePixel_;
    Microsoft::WRL::ComPtr<IDWriteTypography> typography_;
    HRESULT initializationFailure_ = S_OK;
    std::vector<Page> pages_;
    std::list<AtlasGlyph> lru_;
    std::unordered_map<uint32_t, std::list<AtlasGlyph>::iterator> glyphs_;
    Batch backgrounds_;
    std::vector<uint8_t> drawn_;
    uint64_t pass_ = 0;
#ifdef STILL_WINDOW_TESTS
    Counters counters_;
#endif
};
