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
};

class TextAtlas {
public:
    struct Counters {
        size_t hits = 0, misses = 0, rasters = 0, batches = 0, shapedRuns = 0;
        int64_t shapeTicks = 0, rasterTicks = 0, batchTicks = 0;
    };

    void reset();
    bool draw(ID2D1DeviceContext* context, IDWriteFactory* factory,
              const std::array<Microsoft::WRL::ComPtr<IDWriteTextFormat>, 4>& fonts,
              std::span<const TextRow> rows, D2D1_RECT_F clip, float left, int cellWidth, int cellHeight,
              std::optional<uint32_t> background, bool textBlinkOn);
    const std::vector<uint8_t>& drawn() const { return drawn_; }
    const Counters& counters() const { return counters_; }
    size_t resident() const { return glyphs_.size(); }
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
    Counters counters_;
};
