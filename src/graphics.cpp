#include "graphics.h"
#include "diagnostics.h"

#include <algorithm>
#include <utility>
#include <cmath>
#include <dwrite_2.h>
#include <limits>
#include <utility>

using Microsoft::WRL::ComPtr;

namespace {
DWRITE_FONT_WEIGHT terminalWeight(unsigned style) {
    return (style & 1) ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
}

DWRITE_FONT_STYLE terminalStyle(unsigned style) {
    return (style & 2) ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL;
}

HRESULT terminalFontAdvance(IDWriteFontCollection* fonts, const wchar_t* name, double& advance) {
    UINT32 index{};
    BOOL exists{};
    auto hr = fonts->FindFamilyName(name, &index, &exists);
    if (FAILED(hr)) return hr;
    if (!exists) return DWRITE_E_NOFONT;
    ComPtr<IDWriteFontFamily> family;
    if (FAILED(hr = fonts->GetFontFamily(index, &family))) return hr;

    // The VT grid assigns one column to printable ASCII in all four styles.
    std::array<UINT32, 95> characters{};
    for (UINT32 i = 0; i < characters.size(); ++i) characters[i] = 0x20 + i;
    UINT32 cellAdvance = 0;
    UINT16 unitsPerEm = 0;
    for (unsigned style = 0; style < 4; ++style) {
        ComPtr<IDWriteFont> font;
        ComPtr<IDWriteFontFace> face;
        ComPtr<IDWriteFontFace1> face1;
        if (FAILED(hr = family->GetFirstMatchingFont(terminalWeight(style), DWRITE_FONT_STRETCH_NORMAL,
                                                     terminalStyle(style), &font)) ||
            FAILED(hr = font->CreateFontFace(&face)) || FAILED(hr = face.As(&face1))) return hr;
        if (!face1->IsMonospacedFont()) return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);

        constexpr auto count = static_cast<UINT32>(characters.size());
        std::array<UINT16, count> glyphs{};
        std::array<DWRITE_GLYPH_METRICS, count> metrics{};
        DWRITE_FONT_METRICS fontMetrics{};
        face->GetMetrics(&fontMetrics);
        if (FAILED(hr = face->GetGlyphIndices(characters.data(), count, glyphs.data())) ||
            FAILED(hr = face->GetDesignGlyphMetrics(glyphs.data(), count, metrics.data()))) return hr;
        const auto width = metrics.front().advanceWidth;
        if (!width || !fontMetrics.designUnitsPerEm ||
            std::find(glyphs.begin(), glyphs.end(), 0) != glyphs.end() ||
            std::any_of(metrics.begin(), metrics.end(), [width](const auto& glyph) { return glyph.advanceWidth != width; }))
            return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
        if (!style) {
            cellAdvance = width;
            unitsPerEm = fontMetrics.designUnitsPerEm;
        } else if (uint64_t{width} * unitsPerEm != uint64_t{cellAdvance} * fontMetrics.designUnitsPerEm) {
            return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
        }
    }
    advance = static_cast<double>(cellAdvance) / unitsPerEm;
    return S_OK;
}
}

bool Graphics::initialize(HWND window, const Config& config) {
#ifdef STILL_WINDOW_TESTS
    if (std::exchange(failInitialize_, false)) return false;
#endif
    window_ = window;
    font_ = config.font;
    forceSoftware_ |= GetEnvironmentVariableW(L"STILL_FORCE_WARP", nullptr, 0) != 0;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                    reinterpret_cast<IUnknown**>(write_.ReleaseAndGetAddressOf()))) ||
        FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.ReleaseAndGetAddressOf())))
        return false;
    ComPtr<IDWriteFontCollection> fonts;
    if (FAILED(write_->GetSystemFontCollection(&fonts))) return false;
    const auto hr = terminalFontAdvance(fonts.Get(), font_.c_str(), fontAdvance_);
    if (FAILED(hr)) {
        const auto requested = font_;
        font_ = DefaultTerminalFont;
        if (FAILED(terminalFontAdvance(fonts.Get(), font_.c_str(), fontAdvance_))) {
            font_ = L"Courier New";
            if (FAILED(terminalFontAdvance(fonts.Get(), font_.c_str(), fontAdvance_))) return false;
        }
        const auto reason = hr == DWRITE_E_NOFONT ? L" is not installed" :
                            hr == HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED) ? L" has incompatible glyph advances" :
                            L" could not be loaded";
        diagnose(DiagnosticOperation::TerminalFont, DiagnosticDomain::HResult, static_cast<uint32_t>(hr), 0,
                 L"\"" + requested.substr(0, 72) + L"\"" + reason + L". Using " + font_ + L".");
    }
    return setFont(config.points, GetDpiForWindow(window));
}

bool Graphics::setFont(float points, UINT dpi) {
    const float size = points * dpi / 72.f;
    if (!write_ || !std::isfinite(size) || size <= 0) return false;
    decltype(mono_) mono;
    ComPtr<IDWriteTextFormat> ui;
    for (unsigned i = 0; i != mono.size(); ++i) {
        if (FAILED(write_->CreateTextFormat(font_.c_str(), nullptr,
                   terminalWeight(i), terminalStyle(i),
                   DWRITE_FONT_STRETCH_NORMAL, size, L"", &mono[i])) ||
            FAILED(mono[i]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP))) return false;
    }
    if (FAILED(write_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13.f * dpi / 96,
                                        L"", &ui)) ||
        FAILED(ui->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER)) ||
        FAILED(ui->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP))) return false;
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    ComPtr<IDWriteInlineObject> ellipsis;
    if (FAILED(write_->CreateEllipsisTrimmingSign(ui.Get(), &ellipsis)) ||
        FAILED(ui->SetTrimming(&trim, ellipsis.Get()))) return false;
    ComPtr<IDWriteTextLayout> sample;
    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(write_->CreateTextLayout(L"M", 1, mono[0].Get(), 500, 500, &sample)) ||
        FAILED(sample->GetMetrics(&metrics))) return false;
    const double width = std::round(size * fontAdvance_);
    const double height = std::ceil(metrics.height + dpi / 96.0);
    constexpr auto limit = std::numeric_limits<int>::max();
    if (!(width >= 0 && width <= limit && height >= 0 && height <= limit)) return false;

    mono_ = std::move(mono);
    ui_ = std::move(ui);
    dpi_ = dpi;
    cellWidth_ = std::max(1, static_cast<int>(width));
    cellHeight_ = std::max(1, static_cast<int>(height));
    glyphIndex_.clear();
    glyphs_.clear();
    paneSurfaces_.clear();
    textAtlas_.reset();
    return true;
}

void Graphics::resetDevice() {
    textAtlas_.reset();
    paneSurfaces_.clear();
    imageBitmaps_.clear();
    target_.Reset();
    brush_.Reset();
    context_.Reset();
    swap_.Reset();
    d3d_.Reset();
    width_ = height_ = 0;
}

bool Graphics::createDevice() {
    auto create = [&](D3D_DRIVER_TYPE driver) {
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        ComPtr<ID2D1Device> d2d;
        DXGI_SWAP_CHAIN_DESC1 description{};
        description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        description.SampleDesc.Count = 1;
        description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        description.BufferCount = 2;
        description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        HRESULT result;
        if (FAILED(result = D3D11CreateDevice(nullptr, driver, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                              nullptr, 0, D3D11_SDK_VERSION, &d3d_, nullptr, nullptr)) ||
            FAILED(result = d3d_.As(&dxgi)) || FAILED(result = dxgi->GetAdapter(&adapter)) ||
            FAILED(result = adapter->GetParent(IID_PPV_ARGS(&factory))) ||
            FAILED(result = factory_->CreateDevice(dxgi.Get(), &d2d)) ||
            FAILED(result = d2d->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context_)) ||
            FAILED(result = factory->CreateSwapChainForHwnd(d3d_.Get(), window_, &description, nullptr, nullptr, &swap_)) ||
            FAILED(result = context_->CreateSolidColorBrush(D2D1::ColorF(0), &brush_))) {
            diagnose(DiagnosticOperation::GraphicsDevice, DiagnosticDomain::HResult, result);
            resetDevice();
            return false;
        }
        factory->MakeWindowAssociation(window_, DXGI_MWA_NO_ALT_ENTER);
        context_->SetDpi(96, 96);
        return true;
    };
    software_ = forceSoftware_ || !create(D3D_DRIVER_TYPE_HARDWARE);
    return !software_ || create(D3D_DRIVER_TYPE_WARP);
}

bool Graphics::begin(UINT width, UINT height, uint32_t background) {
#ifdef STILL_WINDOW_TESTS
    if (std::exchange(failBegin_, false)) return false;
#endif
    if (!width || !height || !factory_ || (!swap_ && !createDevice())) return false;
    if (width_ != width || height_ != height || !target_) {
        context_->SetTarget(nullptr);
        target_.Reset();
        auto result = swap_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(result)) {
            diagnose(DiagnosticOperation::ResizeSwapChain, DiagnosticDomain::HResult, result);
            resetDevice();
            return false;
        }
        ComPtr<IDXGISurface> surface;
        D2D1_BITMAP_PROPERTIES1 properties = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
        if (FAILED(result = swap_->GetBuffer(0, IID_PPV_ARGS(&surface))) ||
            FAILED(result = context_->CreateBitmapFromDxgiSurface(surface.Get(), &properties, &target_))) {
            diagnose(DiagnosticOperation::ResizeSwapChain, DiagnosticDomain::HResult, result);
            resetDevice();
            return false;
        }
        width_ = width;
        height_ = height;
        context_->SetTarget(target_.Get());
    }
    context_->BeginDraw();
    context_->Clear(D2D1::ColorF(background));
    for (auto& [session, pane] : paneSurfaces_) pane.seen = false;
    for (auto& [generation, image] : imageBitmaps_) image.seen = false;
#ifdef STILL_WINDOW_TESTS
    paintedRows_ = 0;
#endif
    return true;
}

bool Graphics::end() {
    const auto drawn = context_->EndDraw();
#ifdef STILL_WINDOW_TESTS
    const bool failPresent = std::exchange(failPresent_, false);
#else
    constexpr bool failPresent = false;
#endif
    const auto result = FAILED(drawn) ? drawn : failPresent ? E_FAIL : swap_->Present(1, 0);
    if (FAILED(result)) {
        diagnose(FAILED(drawn) ? DiagnosticOperation::Draw : DiagnosticOperation::Present,
                 DiagnosticDomain::HResult, result);
        const auto removed = d3d_->GetDeviceRemovedReason();
        if (FAILED(removed) && removed != result)
            diagnose(DiagnosticOperation::GraphicsDevice, DiagnosticDomain::HResult, removed);
        resetDevice();
        return false;
    }
    std::erase_if(paneSurfaces_, [](const auto& entry) { return !entry.second.seen; });
    std::erase_if(imageBitmaps_, [](const auto& entry) { return !entry.second.seen; });
    return true;
}

void Graphics::color(uint32_t value) { brush_->SetColor(D2D1::ColorF(value)); }
void Graphics::fill(D2D1_RECT_F rectangle, uint32_t value) {
    color(value);
    context_->FillRectangle(rectangle, brush_.Get());
}
void Graphics::round(D2D1_RECT_F rectangle, float radius, uint32_t value) {
    color(value);
    context_->FillRoundedRectangle(D2D1::RoundedRect(rectangle, radius, radius), brush_.Get());
}
void Graphics::roundOutline(D2D1_RECT_F rectangle, float radius, uint32_t value) {
    color(value);
    context_->DrawRoundedRectangle(D2D1::RoundedRect(rectangle, radius, radius), brush_.Get());
}
void Graphics::outline(D2D1_RECT_F rectangle, uint32_t value) {
    color(value);
    context_->DrawRectangle(rectangle, brush_.Get());
}
void Graphics::line(float x, float y, float x2, float y2, uint32_t value, float width) {
    color(value);
    context_->DrawLine(D2D1::Point2F(x, y), D2D1::Point2F(x2, y2), brush_.Get(), width);
}
void Graphics::label(std::wstring_view value, D2D1_RECT_F rectangle, uint32_t ink, bool centered) {
    if (value.empty() || rectangle.right <= rectangle.left || rectangle.bottom <= rectangle.top) return;
    color(ink);
    if (centered) ui_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    context_->DrawText(value.data(), static_cast<UINT32>(value.size()), ui_.Get(), rectangle, brush_.Get(),
                       D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    if (centered) ui_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
}
int Graphics::labelWidth(std::wstring_view value) const {
    ComPtr<IDWriteTextLayout> layout;
    DWRITE_TEXT_METRICS metrics{};
    if (!ui_ || value.empty() ||
        FAILED(write_->CreateTextLayout(value.data(), static_cast<UINT32>(value.size()), ui_.Get(),
                                        32768.f, 1024.f, &layout)) || FAILED(layout->GetMetrics(&metrics))) return 0;
    return static_cast<int>(std::ceil(metrics.width));
}
void Graphics::clip(D2D1_RECT_F rect) { context_->PushAxisAlignedClip(rect, D2D1_ANTIALIAS_MODE_ALIASED); }
void Graphics::unclip() { context_->PopAxisAlignedClip(); }

ComPtr<IDWriteTextLayout> Graphics::glyph(const Cell& cell) {
    constexpr size_t MaxCachedGlyphs = 4096;
    constexpr size_t MaxCachedTextLength = 128;
    unsigned format = ((cell.flags & GHOSTTY_STYLE_FLAG_BOLD) ? 1u : 0u) |
                      ((cell.flags & GHOSTTY_STYLE_FLAG_ITALIC) ? 2u : 0u);
    std::wstring key;
    const bool cacheable = cell.text.size() <= MaxCachedTextLength;
    if (cacheable) {
        key.push_back(static_cast<wchar_t>(format * 2 + cell.width));
        key += cell.text;
        if (const auto found = glyphIndex_.find(key); found != glyphIndex_.end()) {
            glyphs_.splice(glyphs_.begin(), glyphs_, found->second);
            return found->second->layout;
        }
    }
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(write_->CreateTextLayout(cell.text.data(), static_cast<UINT32>(cell.text.size()),
                                        mono_[format].Get(), static_cast<float>(cellWidth_ * cell.width),
                                        static_cast<float>(cellHeight_), &layout))) return {};
    if (cacheable) {
        glyphs_.push_front({std::move(key), layout});
        try {
            glyphIndex_.emplace(glyphs_.front().key, glyphs_.begin());
        } catch (...) {
            glyphs_.pop_front();
            throw;
        }
        if (glyphs_.size() > MaxCachedGlyphs) {
            glyphIndex_.erase(glyphs_.back().key);
            glyphs_.pop_back();
        }
    }
    return layout;
}

bool Graphics::drawPaneSurface(UINT_PTR session, const Frame& frame, D2D1_RECT_F bounds, int padding, bool textBlinkOn) {
    if (frame.rowStates.size() != frame.rows.size()) return false;
    const auto size = D2D1::SizeU(static_cast<UINT>(bounds.right - bounds.left),
                                 static_cast<UINT>(bounds.bottom - bounds.top));
    auto& pane = paneSurfaces_[session];
    const bool sizeChanged = pane.size.width != size.width || pane.size.height != size.height;
    const bool full = !pane.bitmap || sizeChanged || pane.background != frame.background || pane.padding != padding ||
                      pane.revisions.size() != frame.rows.size();
    const bool blinkChanged = pane.textBlinkOn != textBlinkOn;
    pane.size = size;
    pane.background = frame.background;
    pane.padding = padding;
    pane.textBlinkOn = textBlinkOn;
    pane.seen = true;

    const auto needsPaint = [blinkChanged](uint64_t revision, const Frame::RowState& row) {
        return revision != row.revision || (blinkChanged && row.blinking);
    };
    // A fully changed grid gains no reuse from an intermediate bitmap. Keep its row revisions so a later
    // sparse update can rebuild the surface and resume incremental painting.
    if (frame.rows.size() > 1 && pane.revisions.size() == frame.rowStates.size() &&
        std::equal(pane.revisions.begin(), pane.revisions.end(), frame.rowStates.begin(), needsPaint)) {
        std::transform(frame.rowStates.begin(), frame.rowStates.end(), pane.revisions.begin(),
                       [](const Frame::RowState& row) { return row.revision; });
        pane.bitmap.Reset();
        return false;
    }
    if (!pane.bitmap || sizeChanged) {
        pane.bitmap.Reset();
        const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
        if (FAILED(context_->CreateBitmap(size, nullptr, 0, &properties, &pane.bitmap))) return false;
    }
    pane.revisions.resize(frame.rows.size());
    bool drawing = full;
    if (full) {
        context_->SetTarget(pane.bitmap.Get());
        context_->Clear(D2D1::ColorF(frame.background));
    }
    paintRows_.clear();
    for (size_t row = 0; row < frame.rows.size(); ++row) {
        const auto& state = frame.rowStates[row];
        if (!full && !needsPaint(pane.revisions[row], state)) continue;
        if (!drawing) {
            context_->SetTarget(pane.bitmap.Get());
            drawing = true;
        }
        const float top = static_cast<float>(padding) + row * cellHeight_;
        if (!full) fill(D2D1::RectF(0, top, static_cast<float>(size.width), top + cellHeight_), frame.background);
        paintRows_.push_back({&frame.rows[row], top});
        pane.revisions[row] = state.revision;
    }
    if (drawing) {
        drawRows(D2D1::RectF(0, 0, static_cast<float>(size.width), static_cast<float>(size.height)),
                 static_cast<float>(padding), frame.background, textBlinkOn);
        context_->SetTarget(target_.Get());
    }
    context_->DrawBitmap(pane.bitmap.Get(), bounds, 1.f, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    return true;
}

void Graphics::terminal(UINT_PTR session, const Frame& frame, RECT area, int padding, bool active, bool cursorBlinkOn,
                        bool textBlinkOn) {
    if (IsRectEmpty(&area)) return;
    const auto bounds = D2D1::RectF(static_cast<float>(area.left), static_cast<float>(area.top),
                                   static_cast<float>(area.right), static_cast<float>(area.bottom));
    const float left = bounds.left + padding, top = bounds.top + padding;
    auto grid = bounds;
    if (!frame.images.empty()) {
        const auto columns = frame.rows.empty() ? 0 : frame.rows.front().size();
        const auto right = std::min(bounds.right, left + columns * cellWidth_);
        const auto bottom = std::min(bounds.bottom, top + frame.rows.size() * cellHeight_);
        if (left >= right || top >= bottom) {
            fill(bounds, frame.background);
            return;
        }
        grid = D2D1::RectF(left, top, right, bottom);
    }
    const bool imagesUnderText = std::any_of(frame.images.begin(), frame.images.end(), [](const Frame::Image& image) {
        return image.layer != GHOSTTY_IMAGE_LAYER_ABOVE_TEXT;
    });
    if (imagesUnderText) {
        fill(bounds, frame.background);
        clip(grid);
        drawImages(frame, GHOSTTY_IMAGE_LAYER_BELOW_BACKGROUND, left, top);
        float y = top;
        paintRows_.clear();
        for (const auto& row : frame.rows) {
            const TextRow run{&row, y};
            drawRowBackground(run, left, frame.background);
            paintRows_.push_back(run);
            y += cellHeight_;
        }
        drawImages(frame, GHOSTTY_IMAGE_LAYER_BELOW_TEXT, left, top);
        // Release the clip before the atlas switches render targets to rasterize new glyphs.
        unclip();
        drawRows(grid, left, std::nullopt, textBlinkOn);
    } else if (!drawPaneSurface(session, frame, bounds, padding, textBlinkOn)) {
        fill(bounds, frame.background);
        float y = top;
        paintRows_.clear();
        for (const auto& row : frame.rows) {
            paintRows_.push_back({&row, y});
            y += cellHeight_;
        }
        drawRows(bounds, left, frame.background, textBlinkOn);
    }
    clip(grid);
    drawCursor(frame, left, top, active, cursorBlinkOn, textBlinkOn);
    drawImages(frame, GHOSTTY_IMAGE_LAYER_ABOVE_TEXT, left, top);
    unclip();
}

void Graphics::drawImages(const Frame& frame, GhosttyImageLayer layer, float left, float top) {
    for (const auto& image : frame.images) {
        if (image.layer != layer || !image.pixels || !image.width || !image.height ||
            !image.sourceWidth || !image.sourceHeight) continue;
        auto& entry = imageBitmaps_[image.generation];
        if (!entry.bitmap) {
            const auto& pixels = *image.pixels;
            const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
            if (FAILED(context_->CreateBitmap(D2D1::SizeU(pixels.width, pixels.height), pixels.bgra.data(),
                                              pixels.width * 4, &properties, &entry.bitmap))) continue;
        }
        entry.seen = true;
        const float x = left + static_cast<float>(image.column) * cellWidth_ + image.offsetX;
        const float y = top + static_cast<float>(image.row) * cellHeight_ + image.offsetY;
        const auto destination = D2D1::RectF(x, y, x + image.width, y + image.height);
        const auto source = D2D1::RectF(static_cast<float>(image.sourceX), static_cast<float>(image.sourceY),
            static_cast<float>(image.sourceX) + image.sourceWidth, static_cast<float>(image.sourceY) + image.sourceHeight);
        context_->DrawBitmap(entry.bitmap.Get(), destination, 1.f, D2D1_INTERPOLATION_MODE_LINEAR, source);
    }
}

void Graphics::drawRows(D2D1_RECT_F bounds, float left, std::optional<uint32_t> background, bool textBlinkOn) {
    if (paintRows_.empty()) return;
    const bool batched =
#ifdef STILL_WINDOW_TESTS
        !forceDirectText_ &&
#endif
        textAtlas_.draw(context_.Get(), write_.Get(), mono_, paintRows_, bounds, left, cellWidth_, cellHeight_,
                        background, textBlinkOn);
    auto drawn = std::span<const uint8_t>(textAtlas_.drawn());
    clip(bounds);
    for (const auto& row : paintRows_) {
        const size_t length = row.cells->size();
        if (!batched && background) drawRowBackground(row, left, *background);
        drawRow(row, left, textBlinkOn, batched ? drawn.first(length) : std::span<const uint8_t>{});
        if (batched) drawn = drawn.subspan(length);
    }
    unclip();
}

void Graphics::drawRowBackground(const TextRow& run, float left, uint32_t background) {
    const auto& row = *run.cells;
    const float top = run.top;
    for (size_t first = 0; first < row.size();) {
        size_t end = first + 1;
        while (end < row.size() && row[end].background == row[first].background) ++end;
        if (row[first].background != background)
            fill(D2D1::RectF(left + first * cellWidth_, top, left + end * cellWidth_, top + cellHeight_),
                 row[first].background);
        first = end;
    }
}

void Graphics::drawRow(const TextRow& run, float left, bool textBlinkOn,
                       std::span<const uint8_t> atlasDrawn) {
#ifdef STILL_WINDOW_TESTS
    ++paintedRows_;
#endif
    const auto& row = *run.cells;
    const float top = run.top;
    for (size_t column = 0; column < row.size(); ++column) {
        const auto& cell = row[column];
        const float x = left + column * cellWidth_;
        if ((cell.flags & GHOSTTY_STYLE_FLAG_INVISIBLE) ||
            (!textBlinkOn && (cell.flags & GHOSTTY_STYLE_FLAG_BLINK))) continue;
        if ((atlasDrawn.empty() || !atlasDrawn[column]) && !cell.text.empty() && cell.text != L" ") {
            if (auto text = glyph(cell)) {
                color(cell.foreground);
                if (cell.flags & GHOSTTY_STYLE_FLAG_FAINT) brush_->SetOpacity(0.58f);
                context_->DrawTextLayout(D2D1::Point2F(x, top), text.Get(), brush_.Get(),
                                         D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT | D2D1_DRAW_TEXT_OPTIONS_CLIP);
                brush_->SetOpacity(1);
            }
        }
        const float end = x + cell.width * cellWidth_;
        const float underlineY = top + cellHeight_ - 2.f;
        if (cell.underline && cell.width) {
            switch (cell.underline) {
            case GHOSTTY_SGR_UNDERLINE_CURLY:
                for (float offset = x; offset < end; offset += 2.f) {
                    const bool down = (static_cast<int>((offset - x) / 2) % 2) != 0;
                    const float y = down ? underlineY + 1 : underlineY - 1;
                    line(offset, y, std::min(end, offset + 2), 2 * underlineY - y, cell.underlineColor);
                }
                break;
            case GHOSTTY_SGR_UNDERLINE_DOTTED:
            case GHOSTTY_SGR_UNDERLINE_DASHED: {
                const float length = cell.underline == GHOSTTY_SGR_UNDERLINE_DOTTED ? 1.f : 4.f;
                for (float offset = x; offset < end; offset += length + 2)
                    line(offset, underlineY, std::min(end, offset + length), underlineY, cell.underlineColor);
                break;
            }
            case GHOSTTY_SGR_UNDERLINE_DOUBLE:
                line(x, underlineY - 2, end, underlineY - 2, cell.underlineColor);
                [[fallthrough]];
            default:
                line(x, underlineY, end, underlineY, cell.underlineColor);
            }
        }
        if (cell.width && (cell.flags & GHOSTTY_STYLE_FLAG_STRIKETHROUGH))
            line(x, top + cellHeight_ * 0.53f, end, top + cellHeight_ * 0.53f, cell.foreground);
    }
}

void Graphics::drawCursor(const Frame& frame, float left, float top, bool active, bool cursorBlinkOn, bool textBlinkOn) {
    const auto& cursor = frame.cursor;
    if (!cursor.visible || !cursor.viewport_has_value || (active && cursor.blinking && !cursorBlinkOn)) return;
    const auto column = cursor.viewport_x - (cursor.wide_tail && cursor.viewport_x > 0 ? 1u : 0u);
    const auto row = cursor.viewport_y;
    const Cell* cell = row < frame.rows.size() && column < frame.rows[row].size() ? &frame.rows[row][column] : nullptr;
    const float x = left + column * cellWidth_;
    const float y = top + row * cellHeight_;
    const float right = x + (cell && cell->width == 2 ? 2 : 1) * cellWidth_;
    const float bottom = y + cellHeight_;
    const float stroke = std::max(1.f, std::round(dpi_ / 96.f));
    const auto style = active ? cursor.visual_style : GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW;
    switch (style) {
    case GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW:
        fill(D2D1::RectF(x, y, right, y + stroke), frame.cursorColor);
        fill(D2D1::RectF(x, bottom - stroke, right, bottom), frame.cursorColor);
        fill(D2D1::RectF(x, y + stroke, x + stroke, bottom - stroke), frame.cursorColor);
        fill(D2D1::RectF(right - stroke, y + stroke, right, bottom - stroke), frame.cursorColor);
        return;
    case GHOSTTY_CURSOR_STYLE_BAR:
        fill(D2D1::RectF(x, y, x + stroke, bottom), frame.cursorColor);
        return;
    case GHOSTTY_CURSOR_STYLE_UNDERLINE:
        fill(D2D1::RectF(x, bottom - stroke, right, bottom), frame.cursorColor);
        return;
    default:
        fill(D2D1::RectF(x, y, right, bottom), frame.cursorColor);
    }
    if (!cell || cell->text.empty() || (cell->flags & GHOSTTY_STYLE_FLAG_INVISIBLE) ||
        (!textBlinkOn && (cell->flags & GHOSTTY_STYLE_FLAG_BLINK))) return;
    if (auto text = glyph(*cell)) {
        color(frame.background);
        context_->DrawTextLayout(D2D1::Point2F(x, y), text.Get(), brush_.Get(),
                                 D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT | D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
}
