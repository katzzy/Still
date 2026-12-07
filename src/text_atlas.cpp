#include "text_atlas.h"
#include "diagnostics.h"

#include <algorithm>
#include <dwrite_2.h>
#include <cmath>
#include <unordered_set>

using Microsoft::WRL::ComPtr;

namespace {
constexpr size_t ShapeBatchSize = 512;

uint32_t glyphKey(const Cell& cell) {
    if (cell.text.size() != 1 || cell.width < 1 || cell.width > 2) return 0;
    const auto ch = cell.text.front();
    const bool ascii = ch >= L'!' && ch <= L'~';
    const bool han = (ch >= 0x3400 && ch <= 0x4dbf) || (ch >= 0x4e00 && ch <= 0x9fff);
    const bool kana = ch >= 0x3041 && ch <= 0x30fa && ch != 0x3099 && ch != 0x309a;
    const bool hangul = ch >= 0xac00 && ch <= 0xd7a3;
    if (!ascii && !han && !kana && !hangul) return 0;
    const unsigned format = ((cell.flags & GHOSTTY_STYLE_FLAG_BOLD) ? 1u : 0u) |
                            ((cell.flags & GHOSTTY_STYLE_FLAG_ITALIC) ? 2u : 0u);
    return static_cast<uint32_t>(ch) | (format << 16) | (static_cast<uint32_t>(cell.width) << 18);
}

struct ShapedGlyph {
    ComPtr<IDWriteFontFace> face;
    UINT16 index = 0;
    float size = 0;
    float baseline = 0;
    DWRITE_GLYPH_OFFSET offset{};
    D2D1_RECT_F ink{1, 1, 0, 0};
};

class LayoutGlyphs : public IDWriteTextRenderer {
public:
    explicit LayoutGlyphs(size_t length) : glyphs(length) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IDWritePixelSnapping) &&
            iid != __uuidof(IDWriteTextRenderer)) return E_NOINTERFACE;
        *object = static_cast<IDWriteTextRenderer*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override { return --references_; }
    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* disabled) override { *disabled = FALSE; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* scale) override { *scale = 1; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* transform) override {
        *transform = {1, 0, 0, 1, 0, 0};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT, FLOAT baseline, DWRITE_MEASURING_MODE,
                                           const DWRITE_GLYPH_RUN* run, const DWRITE_GLYPH_RUN_DESCRIPTION* source,
                                           IUnknown*) override {
        if (!source || !source->clusterMap || run->bidiLevel || run->isSideways ||
            source->textPosition + source->stringLength > glyphs.size() || run->glyphCount != source->stringLength)
            return S_OK;
        ComPtr<IDWriteFontFace2> color;
        if (SUCCEEDED(run->fontFace->QueryInterface(IID_PPV_ARGS(&color))) && color->IsColorFont()) return S_OK;
        std::array<DWRITE_GLYPH_METRICS, ShapeBatchSize> ink;
        DWRITE_FONT_METRICS font{};
        run->fontFace->GetMetrics(&font);
        const bool measured = font.designUnitsPerEm &&
            SUCCEEDED(run->fontFace->GetDesignGlyphMetrics(run->glyphIndices, run->glyphCount, ink.data()));
        const float scale = measured ? run->fontEmSize / font.designUnitsPerEm : 0;
        for (UINT32 i = 0; i < source->stringLength; ++i) {
            if (source->clusterMap[i] != i || !run->glyphIndices[i]) continue;
            auto& glyph = glyphs[source->textPosition + i];
            glyph = {run->fontFace, run->glyphIndices[i], run->fontEmSize, baseline,
                     run->glyphOffsets ? run->glyphOffsets[i] : DWRITE_GLYPH_OFFSET{}};
            if (measured) {
                const auto& metrics = ink[i];
                const float top = baseline - glyph.offset.ascenderOffset +
                                  (static_cast<float>(metrics.topSideBearing) - metrics.verticalOriginY) * scale;
                glyph.ink = {metrics.leftSideBearing * scale + glyph.offset.advanceOffset, top,
                             (static_cast<float>(metrics.advanceWidth) - metrics.rightSideBearing) * scale +
                                 glyph.offset.advanceOffset,
                             top + (static_cast<float>(metrics.advanceHeight) - metrics.topSideBearing -
                                    metrics.bottomSideBearing) * scale};
            }
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL,
                                               IUnknown*) override { return S_OK; }

    std::vector<ShapedGlyph> glyphs;
private:
    // The renderer is borrowed by the synchronous IDWriteTextLayout::Draw call.
    ULONG references_ = 1;
};

constexpr UINT AtlasGutter = 1;

struct AtlasRaster {
    D2D1_RECT_U tile;
    ShapedGlyph glyph;
};

void rasterizeTiles(ID2D1DeviceContext3* context, ID2D1SolidColorBrush* brush,
                    std::vector<AtlasRaster>& tiles, int cellWidth, int cellHeight) {
    std::sort(tiles.begin(), tiles.end(), [](const AtlasRaster& a, const AtlasRaster& b) {
        return a.tile.top == b.tile.top ? a.tile.left < b.tile.left : a.tile.top < b.tile.top;
    });
    const auto primitive = context->GetPrimitiveBlend();
    context->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
    brush->SetColor(D2D1::ColorF(0, 0.f));
    for (size_t first = 0; first < tiles.size();) {
        const auto& tile = tiles[first].tile;
        UINT right = tile.right;
        size_t next = first + 1;
        while (next < tiles.size() && tiles[next].tile.top == tile.top && tiles[next].tile.left == right)
            right = tiles[next++].tile.right;
        context->FillRectangle(D2D1::RectF(static_cast<float>(tile.left), static_cast<float>(tile.top),
                                          static_cast<float>(right), static_cast<float>(tile.bottom)), brush);
        first = next;
    }
    context->SetPrimitiveBlend(primitive);
    brush->SetColor(D2D1::ColorF(D2D1::ColorF::White));

    const auto fits = [cellWidth, cellHeight](const ShapedGlyph& glyph) {
        const auto& ink = glyph.ink;
        return ink.left <= ink.right && ink.top <= ink.bottom && ink.left >= 0 && ink.top >= 0 &&
               ink.right <= cellWidth * 2 && ink.bottom <= cellHeight;
    };
    std::vector<UINT16> indices;
    std::vector<float> advances;
    std::vector<DWRITE_GLYPH_OFFSET> offsets;
    for (size_t first = 0; first < tiles.size();) {
        const auto& state = tiles[first];
        const auto& glyph = state.glyph;
        const float x = static_cast<float>(state.tile.left + AtlasGutter);
        const float y = static_cast<float>(state.tile.top + AtlasGutter);
        if (!fits(glyph)) {
            context->PushAxisAlignedClip(D2D1::RectF(x, y, x + cellWidth * 2, y + cellHeight),
                                         D2D1_ANTIALIAS_MODE_ALIASED);
            const DWRITE_GLYPH_RUN run{glyph.face.Get(), glyph.size, 1, &glyph.index, nullptr, &glyph.offset, FALSE, 0};
            context->DrawGlyphRun(D2D1::Point2F(x, y + glyph.baseline), &run, brush, DWRITE_MEASURING_MODE_NATURAL);
            context->PopAxisAlignedClip();
            ++first;
            continue;
        }
        size_t end = first + 1;
        while (end < tiles.size()) {
            const auto& other = tiles[end];
            if (other.tile.top != state.tile.top || other.glyph.face.Get() != glyph.face.Get() ||
                other.glyph.size != glyph.size || other.glyph.baseline != glyph.baseline || !fits(other.glyph)) break;
            ++end;
        }
        indices.clear();
        advances.clear();
        offsets.clear();
        for (size_t i = first; i < end; ++i) {
            indices.push_back(tiles[i].glyph.index);
            offsets.push_back(tiles[i].glyph.offset);
            advances.push_back(i + 1 < end ? static_cast<float>(tiles[i + 1].tile.left - tiles[i].tile.left) : 0.f);
        }
        const DWRITE_GLYPH_RUN run{glyph.face.Get(), glyph.size, static_cast<UINT32>(indices.size()), indices.data(),
                                   advances.data(), offsets.data(), FALSE, 0};
        context->DrawGlyphRun(D2D1::Point2F(x, y + glyph.baseline), &run, brush, DWRITE_MEASURING_MODE_NATURAL);
        first = end;
    }
}

int64_t ticks() {
#ifdef STILL_WINDOW_TESTS
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return now.QuadPart;
#else
    return 0;
#endif
}
}

void TextAtlas::reset() {
    glyphs_.clear();
    lru_.clear();
    pages_.clear();
    backgrounds_ = {};
    whitePixel_.Reset();
    whiteBrush_.Reset();
    typography_.Reset();
    context_.Reset();
    initializationFailure_ = S_OK;
}

bool TextAtlas::initialize(ID2D1DeviceContext* context, IDWriteFactory* factory) {
    if (context_) return true;
    if (initializationFailure_ == E_NOINTERFACE) return false;
    ComPtr<ID2D1DeviceContext3> batches;
    ComPtr<IDWriteTypography> typography;
    ComPtr<ID2D1Bitmap1> white;
    ComPtr<ID2D1SolidColorBrush> brush;
    constexpr uint32_t pixel = 0xffffffff;
    const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    auto result = context->QueryInterface(IID_PPV_ARGS(&batches));
    if (SUCCEEDED(result)) result = factory->CreateTypography(&typography);
    if (SUCCEEDED(result)) result = context->CreateBitmap(D2D1::SizeU(1, 1), &pixel, sizeof(pixel), &properties, &white);
    if (SUCCEEDED(result)) result = context->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &brush);
    for (const auto feature : {DWRITE_FONT_FEATURE_TAG_KERNING, DWRITE_FONT_FEATURE_TAG_STANDARD_LIGATURES,
                               DWRITE_FONT_FEATURE_TAG_CONTEXTUAL_LIGATURES, DWRITE_FONT_FEATURE_TAG_CONTEXTUAL_ALTERNATES,
                               DWRITE_FONT_FEATURE_TAG_DISCRETIONARY_LIGATURES}) {
        if (FAILED(result)) break;
        result = typography->AddFontFeature({feature, 0});
    }
    if (FAILED(result)) {
        if (result != initializationFailure_) {
            diagnose(DiagnosticOperation::TextAtlas, DiagnosticDomain::HResult, static_cast<uint32_t>(result));
            initializationFailure_ = result;
        }
        return false;
    }
    initializationFailure_ = S_OK;
    context_ = std::move(batches);
    typography_ = std::move(typography);
    whitePixel_ = std::move(white);
    whiteBrush_ = std::move(brush);
    return true;
}

TextAtlas::AtlasGlyph* TextAtlas::allocate(uint32_t key, UINT slotWidth, UINT slotHeight) {
    const UINT across = PageSize / slotWidth, down = PageSize / slotHeight;
    if (!across || !down) return nullptr;
    size_t page = 0;
    while (page < pages_.size() && pages_[page].used == across * down) ++page;
    if (page == pages_.size() && pages_.size() < MaxPages) {
        Page added;
        const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        if (SUCCEEDED(context_->CreateBitmap(D2D1::SizeU(PageSize, PageSize), nullptr, 0, &properties, &added.bitmap)))
            pages_.push_back(std::move(added));
    }
    if (page == pages_.size()) {
        if (lru_.empty() || lru_.back().used == pass_) return nullptr;
        auto last = std::prev(lru_.end());
        glyphs_.erase(last->key);
        last->key = key;
        last->used = pass_;
        lru_.splice(lru_.begin(), lru_, last);
    } else {
        const auto index = pages_[page].used++;
        const auto x = (index % across) * slotWidth, y = (index / across) * slotHeight;
        lru_.push_front({key, static_cast<UINT>(page), {x, y, x + slotWidth, y + slotHeight}, pass_});
    }
    glyphs_.emplace(key, lru_.begin());
    return &lru_.front();
}

bool TextAtlas::prepareBatch(Batch& batch) const {
    batch.commands.Reset();
    if (batch.sprites.empty()) return true;
    const auto& first = batch.sprites.front();
    return SUCCEEDED(context_->CreateSpriteBatch(&batch.commands)) &&
           SUCCEEDED(batch.commands->AddSprites(static_cast<UINT32>(batch.sprites.size()),
               &first.target, &first.source, &first.color, nullptr, sizeof(Sprite), sizeof(Sprite), sizeof(Sprite), 0));
}

void TextAtlas::drawBatch(const Batch& batch, ID2D1Bitmap1* bitmap) {
    if (!batch.commands) return;
    context_->DrawSpriteBatch(batch.commands.Get(), bitmap, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
                              D2D1_SPRITE_OPTIONS_CLAMP_TO_SOURCE_RECTANGLE);
    ++counters_.batches;
}

bool TextAtlas::draw(ID2D1DeviceContext* context, IDWriteFactory* factory,
                     const std::array<ComPtr<IDWriteTextFormat>, 4>& fonts, std::span<const TextRow> rows,
                     D2D1_RECT_F clip, float left, int cellWidth, int cellHeight,
                     std::optional<uint32_t> background, bool textBlinkOn) {
    counters_ = {};
    if (rows.empty() || !initialize(context, factory)) return false;
    ++pass_;
    backgrounds_.sprites.clear();
    for (auto& page : pages_) page.batch.sprites.clear();

    const auto visibleText = [textBlinkOn](const Cell& cell) {
        return !(cell.flags & GHOSTTY_STYLE_FLAG_INVISIBLE) &&
               (textBlinkOn || !(cell.flags & GHOSTTY_STYLE_FLAG_BLINK));
    };
    std::array<std::vector<uint32_t>, 16> missing;
    std::unordered_set<uint32_t> uniqueMissing;
    size_t cells = 0;
    for (const auto& row : rows) {
        cells += row.cells->size();
        for (const auto& cell : *row.cells) {
            const auto key = visibleText(cell) ? glyphKey(cell) : 0;
            if (!key) continue;
            if (const auto found = glyphs_.find(key); found != glyphs_.end()) {
                ++counters_.hits;
                if (found->second->used != pass_) {
                    found->second->used = pass_;
                    lru_.splice(lru_.begin(), lru_, found->second);
                }
            } else {
                ++counters_.misses;
                if (!uniqueMissing.insert(key).second) continue;
                const auto ch = key & 0xffff;
                const auto script = ch < 0x80 ? 0 : ch < 0x3400 ? 1 : ch < 0xa000 ? 2 : 3;
                missing[((key >> 16) & 3) * 4 + script].push_back(key);
            }
        }
    }

    std::array<std::vector<AtlasRaster>, MaxPages> rasters;
    const auto shapeStart = ticks();
    for (size_t group = 0; group < missing.size(); ++group) {
        const auto& keys = missing[group];
        for (size_t start = 0; start < keys.size(); start += ShapeBatchSize) {
            const auto length = std::min(ShapeBatchSize, keys.size() - start);
            std::wstring text;
            text.reserve(length);
            for (size_t i = 0; i < length; ++i) text.push_back(static_cast<wchar_t>(keys[start + i] & 0xffff));
            ComPtr<IDWriteTextLayout> layout;
            LayoutGlyphs shaped(length);
            if (FAILED(factory->CreateTextLayout(text.data(), static_cast<UINT32>(length), fonts[group / 4].Get(),
                                                 65536.f, static_cast<float>(cellHeight), &layout)) ||
                FAILED(layout->SetTypography(typography_.Get(), {0, static_cast<UINT32>(length)})) ||
                FAILED(layout->Draw(nullptr, &shaped, 0, 0))) continue;
            ++counters_.shapedRuns;
            for (size_t i = 0; i < length; ++i) {
                if (!shaped.glyphs[i].face) continue;
                auto* entry = allocate(keys[start + i], cellWidth * 2 + AtlasGutter * 2,
                                       cellHeight + AtlasGutter * 2);
                if (entry) rasters[entry->page].push_back({entry->source, std::move(shaped.glyphs[i])});
            }
        }
    }
    counters_.shapeTicks = ticks() - shapeStart;

    const auto rasterStart = ticks();
    if (!uniqueMissing.empty()) {
        ComPtr<ID2D1Image> destination;
        context_->GetTarget(&destination);
        const auto antialias = context_->GetTextAntialiasMode();
        for (size_t page = 0; page < pages_.size(); ++page) {
            if (rasters[page].empty()) continue;
            context_->SetTarget(pages_[page].bitmap.Get());
            context_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
            rasterizeTiles(context_.Get(), whiteBrush_.Get(), rasters[page], cellWidth, cellHeight);
            counters_.rasters += rasters[page].size();
        }
        context_->SetTarget(destination.Get());
        context_->SetTextAntialiasMode(antialias);
    }
    counters_.rasterTicks = ticks() - rasterStart;

    const auto batchStart = ticks();
    drawn_.clear();
    drawn_.reserve(cells);
    for (const auto& row : rows) {
        const auto& line = *row.cells;
        for (size_t first = 0; background && first < line.size();) {
            size_t end = first + 1;
            while (end < line.size() && line[end].background == line[first].background) ++end;
            if (line[first].background != *background) {
                backgrounds_.sprites.push_back({D2D1::RectF(left + first * cellWidth, row.top,
                    left + end * cellWidth, row.top + cellHeight), {0, 0, 1, 1}, D2D1::ColorF(line[first].background)});
            }
            first = end;
        }
        for (size_t column = 0; column < line.size(); ++column) {
            const auto& cell = line[column];
            const auto key = visibleText(cell) ? glyphKey(cell) : 0;
            const auto found = key ? glyphs_.find(key) : glyphs_.end();
            drawn_.push_back(found != glyphs_.end());
            if (found == glyphs_.end()) continue;
            const auto& entry = *found->second;
            auto source = entry.source;
            source.left += AtlasGutter;
            source.top += AtlasGutter;
            source.right = source.left + cell.width * cellWidth;
            source.bottom = source.top + cellHeight;
            const float x = left + column * cellWidth;
            const float opacity = (cell.flags & GHOSTTY_STYLE_FLAG_FAINT) ? 0.58f : 1.f;
            pages_[entry.page].batch.sprites.push_back({D2D1::RectF(x, row.top, x + cell.width * cellWidth,
                row.top + cellHeight), source, D2D1::ColorF(cell.foreground, opacity)});
        }
    }
    if (!prepareBatch(backgrounds_)) return false;
    for (auto& page : pages_) if (!prepareBatch(page.batch)) return false;
    const auto antialias = context_->GetAntialiasMode();
    context_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    context_->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_ALIASED);
    drawBatch(backgrounds_, whitePixel_.Get());
    for (const auto& page : pages_) drawBatch(page.batch, page.bitmap.Get());
    context_->PopAxisAlignedClip();
    context_->SetAntialiasMode(antialias);
    counters_.batchTicks = ticks() - batchStart;
    return true;
}
