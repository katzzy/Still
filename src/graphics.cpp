#include "graphics.h"

#include <algorithm>
#include <cmath>
#include <dwrite_2.h>
#include <limits>
#include <utility>

using Microsoft::WRL::ComPtr;

bool Graphics::initialize(HWND window, const Config& config) {
    window_ = window;
    font_ = config.font;
    forceSoftware_ = GetEnvironmentVariableW(L"STILL_FORCE_WARP", nullptr, 0) != 0;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                    reinterpret_cast<IUnknown**>(write_.ReleaseAndGetAddressOf()))) ||
        FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.ReleaseAndGetAddressOf())))
        return false;
    return setFont(config.points, GetDpiForWindow(window));
}

bool Graphics::setFont(float points, UINT dpi) {
    const float size = points * dpi / 72.f;
    if (!write_ || !std::isfinite(size) || size <= 0) return false;
    decltype(mono_) mono;
    ComPtr<IDWriteTextFormat> ui;
    for (unsigned i = 0; i != mono.size(); ++i) {
        if (FAILED(write_->CreateTextFormat(font_.c_str(), nullptr,
                   (i & 1) ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                   (i & 2) ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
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
    const double width = std::round(static_cast<double>(metrics.width));
    const double height = std::ceil(metrics.height + dpi / 96.0);
    constexpr auto limit = std::numeric_limits<int>::max();
    if (!(width >= 0 && width <= limit && height >= 0 && height <= limit)) return false;

    mono_ = std::move(mono);
    ui_ = std::move(ui);
    dpi_ = dpi;
    cellWidth_ = std::max(1, static_cast<int>(width));
    cellHeight_ = std::max(1, static_cast<int>(height));
    glyphs_.clear();
    return true;
}

void Graphics::resetDevice() {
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
        if (FAILED(D3D11CreateDevice(nullptr, driver, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                    nullptr, 0, D3D11_SDK_VERSION, &d3d_, nullptr, nullptr)) ||
            FAILED(d3d_.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) ||
            FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))) ||
            FAILED(factory_->CreateDevice(dxgi.Get(), &d2d)) ||
            FAILED(d2d->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context_)) ||
            FAILED(factory->CreateSwapChainForHwnd(d3d_.Get(), window_, &description, nullptr, nullptr, &swap_)) ||
            FAILED(context_->CreateSolidColorBrush(D2D1::ColorF(0), &brush_))) {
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
    if (!width || !height || !factory_ || (!swap_ && !createDevice())) return false;
    if (width_ != width || height_ != height || !target_) {
        context_->SetTarget(nullptr);
        target_.Reset();
        if (FAILED(swap_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0))) {
            resetDevice();
            return false;
        }
        ComPtr<IDXGISurface> surface;
        D2D1_BITMAP_PROPERTIES1 properties = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
        if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&surface))) ||
            FAILED(context_->CreateBitmapFromDxgiSurface(surface.Get(), &properties, &target_))) {
            resetDevice();
            return false;
        }
        width_ = width;
        height_ = height;
        context_->SetTarget(target_.Get());
    }
    context_->BeginDraw();
    context_->Clear(D2D1::ColorF(background));
    return true;
}

bool Graphics::end() {
    if (FAILED(context_->EndDraw()) || FAILED(swap_->Present(1, 0))) {
        resetDevice();
        return false;
    }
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
    unsigned format = ((cell.flags & GHOSTTY_STYLE_FLAG_BOLD) ? 1u : 0u) |
                      ((cell.flags & GHOSTTY_STYLE_FLAG_ITALIC) ? 2u : 0u);
    std::wstring key(1, static_cast<wchar_t>(format * 2 + cell.width));
    key += cell.text;
    if (auto existing = glyphs_.find(key); existing != glyphs_.end()) return existing->second;
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(write_->CreateTextLayout(cell.text.data(), static_cast<UINT32>(cell.text.size()),
                                        mono_[format].Get(), static_cast<float>(cellWidth_ * cell.width),
                                        static_cast<float>(cellHeight_), &layout))) return {};
    if (glyphs_.size() >= 4096) glyphs_.clear();
    glyphs_.emplace(std::move(key), layout);
    return layout;
}

void Graphics::terminal(const Frame& frame, RECT area, int padding, bool active, bool cursorBlinkOn, bool textBlinkOn) {
    auto bounds = D2D1::RectF(static_cast<float>(area.left), static_cast<float>(area.top),
                              static_cast<float>(area.right), static_cast<float>(area.bottom));
    clip(bounds);
    fill(bounds, frame.background);
    float left = bounds.left + padding;
    float top = bounds.top + padding;
    for (const auto& row : frame.rows) {
        for (size_t first = 0; first < row.size();) {
            size_t end = first + 1;
            while (end < row.size() && row[end].background == row[first].background) ++end;
            if (row[first].background != frame.background)
                fill(D2D1::RectF(left + first * cellWidth_, top, left + end * cellWidth_, top + cellHeight_),
                     row[first].background);
            first = end;
        }
        float x = left;
        for (const auto& cell : row) {
            if ((cell.flags & GHOSTTY_STYLE_FLAG_INVISIBLE) ||
                (!textBlinkOn && (cell.flags & GHOSTTY_STYLE_FLAG_BLINK))) {
                x += cellWidth_;
                continue;
            }
            if (!cell.text.empty() && cell.text != L" ") {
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
            x += cellWidth_;
        }
        top += cellHeight_;
    }
    const auto& cursor = frame.cursor;
    if (cursor.visible && cursor.viewport_has_value && (!active || !cursor.blinking || cursorBlinkOn)) {
        float x = left + cursor.viewport_x * cellWidth_;
        float y = bounds.top + padding + cursor.viewport_y * cellHeight_;
        auto box = D2D1::RectF(x + 0.5f, y + 0.5f, x + cellWidth_ - 0.5f, y + cellHeight_ - 0.5f);
        if (!active || cursor.visual_style == GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW) outline(box, frame.cursorColor);
        else if (cursor.visual_style == GHOSTTY_CURSOR_STYLE_BAR)
            fill(D2D1::RectF(x, y, x + std::max(1.f, dpi_ / 96.f), y + cellHeight_), frame.cursorColor);
        else if (cursor.visual_style == GHOSTTY_CURSOR_STYLE_UNDERLINE)
            fill(D2D1::RectF(x, y + cellHeight_ - 2, x + cellWidth_, y + cellHeight_), frame.cursorColor);
        else {
            fill(box, frame.cursorColor);
            if (cursor.viewport_y < frame.rows.size() && cursor.viewport_x < frame.rows[cursor.viewport_y].size()) {
                const auto& cell = frame.rows[cursor.viewport_y][cursor.viewport_x];
                if (!cell.text.empty() && (textBlinkOn || !(cell.flags & GHOSTTY_STYLE_FLAG_BLINK))) {
                    if (auto text = glyph(cell)) {
                        color(frame.background);
                        context_->DrawTextLayout(D2D1::Point2F(x, y), text.Get(), brush_.Get(),
                                                 D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    }
                }
            }
        }
    }
    unclip();
}
