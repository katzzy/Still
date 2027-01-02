#include "graphics.h"
#include "ui_metrics.h"
#include "benchmark.h"
#include "diagnostics.h"
#include "resource.h"

#include <algorithm>
#include <utility>
#include <cmath>
#include <dwrite_3.h>
#include <limits>
#include <wrl/implements.h>

using Microsoft::WRL::ComPtr;

namespace {
DWRITE_FONT_WEIGHT terminalWeight(unsigned style) {
    return (style & 1) ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
}

DWRITE_FONT_STYLE terminalStyle(unsigned style) {
    return (style & 2) ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL;
}

class BundledTerminalFonts {
public:
    explicit BundledTerminalFonts(IDWriteFactory* factory) {
        if (FAILED(factory->QueryInterface(IID_PPV_ARGS(&factory_))) ||
            FAILED(factory_->CreateInMemoryFontFileLoader(&loader_))) return;
        if (FAILED(factory_->RegisterFontFileLoader(loader_.Get()))) {
            loader_.Reset();
            return;
        }

        ComPtr<IDWriteFontSetBuilder1> builder;
        if (FAILED(factory_->CreateFontSetBuilder(&builder))) return;
        for (int id = 301; id < 301 + STILL_FONT_COUNT; ++id) {
            const auto resource = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
            if (!resource) return;
            const auto bytes = LoadResource(nullptr, resource);
            if (!bytes) return;
            const auto data = LockResource(bytes);
            const auto size = SizeofResource(nullptr, resource);
            ComPtr<IDWriteFontFile> file;
            if (!data || !size || FAILED(loader_->CreateInMemoryFontFileReference(factory_.Get(), data, size, nullptr,
                                                                                  &file)) ||
                FAILED(builder->AddFontFile(file.Get()))) return;
        }
        ComPtr<IDWriteFontSet> set;
        if (SUCCEEDED(builder->CreateFontSet(&set))) factory_->CreateFontCollectionFromFontSet(set.Get(), &fonts_);
    }

    ~BundledTerminalFonts() {
        fonts_.Reset();
        if (loader_) factory_->UnregisterFontFileLoader(loader_.Get());
    }

    IDWriteFontCollection* get() const { return fonts_.Get(); }

private:
    ComPtr<IDWriteFactory5> factory_;
    ComPtr<IDWriteInMemoryFontFileLoader> loader_;
    ComPtr<IDWriteFontCollection1> fonts_;
};

IDWriteFontCollection* bundledTerminalFonts(IDWriteFactory* factory) {
    // All windows use the shared DirectWrite factory. Keep the loader registered for the life of its font files.
    static const BundledTerminalFonts bundled(factory);
    return bundled.get();
}

ComPtr<IDWriteFontCollection1> privateFonts(IDWriteFactory* factory, const FontCatalog& catalog) {
    ComPtr<IDWriteFactory5> modern;
    ComPtr<IDWriteFontSetBuilder1> builder;
    if (catalog.files.empty() || FAILED(factory->QueryInterface(IID_PPV_ARGS(&modern))) ||
        FAILED(modern->CreateFontSetBuilder(&builder))) return {};
    for (const auto& file : catalog.files) {
        ComPtr<IDWriteFontFile> reference;
        if (SUCCEEDED(factory->CreateFontFileReference(file.first.c_str(), nullptr, &reference)))
            builder->AddFontFile(reference.Get());
    }
    ComPtr<IDWriteFontSet> set;
    ComPtr<IDWriteFontCollection1> collection;
    if (SUCCEEDED(builder->CreateFontSet(&set))) modern->CreateFontCollectionFromFontSet(set.Get(), &collection);
    return collection;
}

HRESULT terminalFontAdvance(IDWriteFontCollection* fonts, const wchar_t* name, double& advance) {
    if (!fonts) return DWRITE_E_NOFONT;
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

std::vector<std::wstring> terminalFamilies(const FontCatalog& catalog) {
    ComPtr<IDWriteFactory> factory;
    std::vector<std::wstring> names;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                    reinterpret_cast<IUnknown**>(factory.GetAddressOf())))) return names;
    ComPtr<IDWriteFontCollection> system;
    factory->GetSystemFontCollection(&system, TRUE);
    const auto local = privateFonts(factory.Get(), catalog);
    for (auto* fonts : {bundledTerminalFonts(factory.Get()), static_cast<IDWriteFontCollection*>(local.Get()), system.Get()}) {
        if (!fonts) continue;
        for (UINT32 i = 0; i < fonts->GetFontFamilyCount(); ++i) {
            ComPtr<IDWriteFontFamily> family;
            ComPtr<IDWriteLocalizedStrings> labels;
            UINT32 length{}, index{};
            BOOL exists{};
            if (FAILED(fonts->GetFontFamily(i, &family)) || FAILED(family->GetFamilyNames(&labels))) continue;
            if (FAILED(labels->FindLocaleName(L"en-us", &index, &exists)) || !exists) index = 0;
            if (FAILED(labels->GetStringLength(index, &length)) || length > 256) continue;
            std::wstring name(length + 1, L'\0');
            if (FAILED(labels->GetString(index, name.data(), length + 1))) continue;
            name.resize(length);
            double advance{};
            if (SUCCEEDED(terminalFontAdvance(fonts, name.c_str(), advance))) names.push_back(std::move(name));
        }
    }
    std::ranges::sort(names);
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}

class Graphics::ShapingRenderer final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
    Microsoft::WRL::ChainInterfaces<IDWriteTextRenderer, IDWritePixelSnapping>> {
public:
    explicit ShapingRenderer(std::span<const UINT32> text) : text_(text) {}

    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* disabled) override {
        *disabled = FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* scale) override {
        *scale = 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* transform) override {
        *transform = {1, 0, 0, 1, 0, 0};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT, FLOAT baseline, DWRITE_MEASURING_MODE,
                                           const DWRITE_GLYPH_RUN* run, const DWRITE_GLYPH_RUN_DESCRIPTION* source,
                                           IUnknown*) override {
        if (!source || !source->clusterMap || !source->stringLength || run->bidiLevel || run->isSideways ||
            !run->glyphAdvances || !run->glyphOffsets || source->textPosition > text_.size() ||
            source->stringLength > text_.size() - source->textPosition || source->clusterMap[0] != 0) return S_OK;
        ComPtr<IDWriteFontFace2> colorFace;
        if (SUCCEEDED(run->fontFace->QueryInterface(IID_PPV_ARGS(&colorFace))) && colorFace->IsColorFont()) return S_OK;

        nominal_.resize(source->stringLength);
        if (FAILED(run->fontFace->GetGlyphIndices(text_.data() + source->textPosition, source->stringLength,
                                                 nominal_.data()))) return S_OK;
        for (UINT32 first = 0; first < source->stringLength;) {
            const UINT32 firstGlyph = source->clusterMap[first];
            UINT32 end = first + 1;
            while (end < source->stringLength && source->clusterMap[end] == firstGlyph) ++end;
            const UINT32 endGlyph = end < source->stringLength ? source->clusterMap[end] : run->glyphCount;
            if (endGlyph <= firstGlyph || endGlyph > run->glyphCount) return E_FAIL;

            // Compare with the face's unshaped glyphs as calt can keep the glyph count unchanged.
            if (end - first != 1 || endGlyph - firstGlyph != 1 || nominal_[first] != run->glyphIndices[firstGlyph]) {
                clusters.push_back({source->textPosition + first, end - first, run->fontFace, run->fontEmSize,
                    baseline, {run->glyphIndices + firstGlyph, run->glyphIndices + endGlyph},
                    {run->glyphAdvances + firstGlyph, run->glyphAdvances + endGlyph},
                    {run->glyphOffsets + firstGlyph, run->glyphOffsets + endGlyph}});
            }
            first = end;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL,
                                               IUnknown*) override { return S_OK; }

    ShapedRun clusters;

private:
    std::span<const UINT32> text_;
    std::vector<UINT16> nominal_;
};

bool Graphics::initialize(HWND window, const Config& config, bool allowFontFallback) {
    window_ = window;
    wchar_t mode[2]{};
    experimentalLayers_ = GetEnvironmentVariableW(L"STILL_EXPERIMENTAL_LAYERS", mode, 2) == 1 && mode[0] == L'1';
    forceSoftware_ |= GetEnvironmentVariableW(L"STILL_FORCE_WARP", nullptr, 0) != 0;
    return prepareFont(config, GetDpiForWindow(window), allowFontFallback);
}

bool Graphics::createTypography(IDWriteTypography** typography, bool ligatures) {
    if (FAILED(write_->CreateTypography(typography))) return false;
    const UINT32 enabled = ligatures ? 1 : 0;
    for (const DWRITE_FONT_FEATURE feature : {
             DWRITE_FONT_FEATURE{DWRITE_FONT_FEATURE_TAG_CONTEXTUAL_ALTERNATES, enabled},
             DWRITE_FONT_FEATURE{DWRITE_FONT_FEATURE_TAG_STANDARD_LIGATURES, enabled},
             DWRITE_FONT_FEATURE{DWRITE_FONT_FEATURE_TAG_CONTEXTUAL_LIGATURES, enabled},
             DWRITE_FONT_FEATURE{DWRITE_FONT_FEATURE_TAG_KERNING, 0},
             DWRITE_FONT_FEATURE{DWRITE_FONT_FEATURE_TAG_DISCRETIONARY_LIGATURES, 0}}) {
        if (FAILED((*typography)->AddFontFeature(feature))) return false;
    }
    return true;
}

bool Graphics::prepareFont(const Config& config, UINT dpi, bool allowFontFallback) {
#ifdef STILL_WINDOW_TESTS
    if (std::exchange(failInitialize_, false)) return false;
#endif
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                    reinterpret_cast<IUnknown**>(write_.ReleaseAndGetAddressOf())))) return false;
    ligatureTypography_.Reset();
    if (config.fontLigatures && !createTypography(&ligatureTypography_, true)) return false;
    ComPtr<IDWriteFontCollection> systemFonts;
    if (FAILED(write_->GetSystemFontCollection(&systemFonts))) return false;
    const auto local = privateFonts(write_.Get(), *config.fonts);
    const auto selectFont = [&](const wchar_t* name) {
        auto* fonts = bundledTerminalFonts(write_.Get());
        const auto contains = [&](IDWriteFontCollection* collection) {
            UINT32 index{};
            BOOL exists{};
            return collection && SUCCEEDED(collection->FindFamilyName(name, &index, &exists)) && exists;
        };
        if (!contains(fonts)) fonts = contains(local.Get()) ? local.Get() : systemFonts.Get();
        const auto result = terminalFontAdvance(fonts, name, fontAdvance_);
        if (SUCCEEDED(result)) {
            font_ = name;
            terminalFonts_ = fonts;
        }
        return result;
    };
    const auto hr = selectFont(config.font.c_str());
    if (FAILED(hr)) {
        if (!allowFontFallback) return false;
        if (std::ranges::none_of(config.fontFallback, [&](const auto& name) {
                return _wcsicmp(config.font.c_str(), name.c_str()) != 0 && SUCCEEDED(selectFont(name.c_str()));
            })) return false;
        const auto reason = hr == DWRITE_E_NOFONT && _wcsicmp(config.font.c_str(), DefaultTerminalFont) != 0 ?
                                L" is not installed" :
                            hr == HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED) ? L" has incompatible glyph advances" :
                            L" could not be loaded";
        diagnose(DiagnosticOperation::TerminalFont, DiagnosticDomain::HResult, static_cast<uint32_t>(hr), 0,
                 L"\"" + config.font.substr(0, 72) + L"\"" + reason + L". Using " + font_ + L".");
    }
    fontScale_ = {};
    return setFont(config.points, dpi);
}

bool Graphics::setFont(float points, UINT dpi) {
    const float size = points * dpi / 72.f;
    if (!write_ || !std::isfinite(size) || size <= 0) return false;
    const FontScale scale{points, dpi};
    if (fontScale_ == scale) return true;
    decltype(mono_) mono;
    ComPtr<IDWriteTextFormat> ui, icons;
    for (unsigned i = 0; i != mono.size(); ++i) {
        if (FAILED(write_->CreateTextFormat(font_.c_str(), terminalFonts_.Get(),
                   terminalWeight(i), terminalStyle(i),
                   DWRITE_FONT_STRETCH_NORMAL, size, L"", &mono[i])) ||
            FAILED(mono[i]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP))) return false;
    }
    const float textSize = still::ChromeMetrics::textSize * dpi / 96.f;
    if (FAILED(write_->CreateTextFormat(still::ChromeMetrics::textFace, nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, textSize,
                                        L"", &ui)) ||
        FAILED(write_->CreateTextFormat(still::ChromeMetrics::iconFace, nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, textSize, L"", &icons)) ||
        FAILED(icons->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER)) ||
        FAILED(icons->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER)) ||
        FAILED(icons->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP)) ||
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

    fontScale_ = scale;
    mono_ = std::move(mono);
    ui_ = std::move(ui);
    icons_ = std::move(icons);
    dpi_ = dpi;
    cellWidth_ = std::max(1, static_cast<int>(width));
    cellHeight_ = std::max(1, static_cast<int>(height));
    clearFontCaches();
    return true;
}

void Graphics::adoptFont(Graphics& prepared) noexcept {
    fontScale_ = std::exchange(prepared.fontScale_, {});
    font_ = std::move(prepared.font_);
    fontAdvance_ = prepared.fontAdvance_;
    dpi_ = prepared.dpi_;
    cellWidth_ = prepared.cellWidth_;
    cellHeight_ = prepared.cellHeight_;
    write_ = std::move(prepared.write_);
    terminalFonts_ = std::move(prepared.terminalFonts_);
    ui_ = std::move(prepared.ui_);
    icons_ = std::move(prepared.icons_);
    ligatureTypography_ = std::move(prepared.ligatureTypography_);
    mono_ = std::move(prepared.mono_);
    clearFontCaches();
}

ComPtr<IDWriteTextLayout> Graphics::previewLayout(std::wstring_view text) {
    ComPtr<IDWriteTextLayout> layout;
    ComPtr<IDWriteTypography> typography = ligatureTypography_;
    const auto length = static_cast<UINT32>(text.size());
    if ((!typography && !createTypography(&typography, false)) ||
        FAILED(write_->CreateTextLayout(text.data(), length, mono_[0].Get(), 65536.f, 65536.f, &layout)) ||
        FAILED(layout->SetTypography(typography.Get(), {0, length}))) return {};
    return layout;
}

void Graphics::drawPreview(HDC dc, RECT area, int inset, uint32_t background, uint32_t foreground,
                           IDWriteTextLayout* layout) {
    const auto previous = SetDCBrushColor(dc, RGB((background >> 16) & 255, (background >> 8) & 255, background & 255));
    FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    SetDCBrushColor(dc, previous);
    const auto width = area.right - area.left, height = area.bottom - area.top;
    if (!layout || width <= 0 || height <= 0) return;
    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(layout->GetMetrics(&metrics)) || metrics.height <= 0 || metrics.width <= 0) return;
    // Keep the complete sample visible even at maximum padding and font size.
    const float margin = std::min({static_cast<float>(inset), width / 8.f, height / 6.f});
    const float fit = std::min({1.f, (width - 2 * margin) / metrics.width, (height - 2 * margin) / metrics.height});
    if (!previewTarget_) {
        if (!factory_ && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.ReleaseAndGetAddressOf()))) return;
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96.f, 96.f);
        if (FAILED(factory_->CreateDCRenderTarget(&props, &previewTarget_))) return;
    }
    if (FAILED(previewTarget_->BindDC(dc, &area))) return;
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(previewTarget_->CreateSolidColorBrush(D2D1::ColorF(foreground), &brush))) return;
    previewTarget_->BeginDraw();
    previewTarget_->Clear(D2D1::ColorF(background));
    previewTarget_->SetTransform(D2D1::Matrix3x2F::Scale(fit, fit) *
        D2D1::Matrix3x2F::Translation(margin, (height - metrics.height * fit) / 2));
    previewTarget_->DrawTextLayout(D2D1::Point2F(), layout, brush.Get());
    previewTarget_->SetTransform(D2D1::Matrix3x2F::Identity());
    if (FAILED(previewTarget_->EndDraw())) previewTarget_.Reset();
}

void Graphics::clearFontCaches() noexcept {
    header_.Reset();
    labels_.clear();
    glyphIndex_.clear();
    glyphs_.clear();
    shapingCache_.clear();
    paneSurfaces_.clear();
    textAtlas_.reset();
}

void Graphics::resetDevice() {
    header_.Reset();
    textAtlas_.reset();
    paneSurfaces_.clear();
    imageBitmaps_.clear();
    target_.Reset();
    brush_.Reset();
    context_.Reset();
    layers_ = {};
    compositionTarget_.Reset();
    composition_.Reset();
    swap_.Reset();
    device_.reset();
    width_ = height_ = 0;
}

void Graphics::enableBackdrop(bool enable) {
    if (backdrop_ == enable) return;
    backdrop_ = enable;
    if (swap_) resetDevice();
}

HRESULT Graphics::createSwapChain(IDXGIFactory2* factory, IDXGIDevice* dxgi) {
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (backdrop_) {
        // A single premultiplied surface above the DWM frame, below HWND controls.
        // The ordinary HWND flip chain ignores alpha, even with an extended frame.
        auto alpha = desc;
        alpha.Width = alpha.Height = 1;
        alpha.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        alpha.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        ComPtr<IDCompositionVisual> visual;
        if (SUCCEEDED(DCompositionCreateDevice(dxgi, IID_PPV_ARGS(&composition_))) &&
            SUCCEEDED(composition_->CreateTargetForHwnd(window_, FALSE, &compositionTarget_)) &&
            SUCCEEDED(composition_->CreateVisual(&visual)) &&
            SUCCEEDED(factory->CreateSwapChainForComposition(device_->d3d.Get(), &alpha, nullptr, &swap_)) &&
            SUCCEEDED(visual->SetContent(swap_.Get())) && SUCCEEDED(compositionTarget_->SetRoot(visual.Get())) &&
            (!experimentalLayers_ || SUCCEEDED(attachLayers(visual.Get()))) &&
            SUCCEEDED(composition_->Commit())) return S_OK;
        layers_ = {};
        experimentalLayers_ = false;
        compositionTarget_.Reset();
        composition_.Reset();
        swap_.Reset();
    }
    return factory->CreateSwapChainForHwnd(device_->d3d.Get(), window_, &desc, nullptr, nullptr, &swap_);
}

void Graphics::displayChanged(bool topology) {
    const auto monitor = MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST);
    if (topology || monitor != monitor_) recheckAdapter_ = true;
}

bool Graphics::createDevice() {
    monitor_ = MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST);
    const auto create = [&](bool software) {
        HRESULT result;
        if (FAILED(result = still::RenderDevice::acquire(monitor_, software, device_)) ||
            FAILED(result = device_->d2d->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context_)) ||
            FAILED(result = createSwapChain(device_->factory.Get(), device_->dxgi.Get())) ||
            FAILED(result = context_->CreateSolidColorBrush(D2D1::ColorF(0), &brush_))) {
            diagnose(DiagnosticOperation::GraphicsDevice, DiagnosticDomain::HResult, result);
            resetDevice();
            return false;
        }
        device_->factory->MakeWindowAssociation(window_, DXGI_MWA_NO_ALT_ENTER);
        context_->SetDpi(96, 96);
        return true;
    };
    software_ = forceSoftware_ || !create(false);
    return !software_ || create(true);
}

bool Graphics::begin(UINT width, UINT height, uint32_t background) {
    layerResult_ = S_OK;
    uploadError_ = S_OK;
    imageRetryDelay_ = 0;
#ifdef STILL_WINDOW_TESTS
    if (std::exchange(failBegin_, false)) return false;
#endif
    if (!width || !height || !window_) return false;
    std::shared_ptr<still::RenderDevice> next;
    if (std::exchange(recheckAdapter_, false) && device_) {
        monitor_ = MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST);
        if (FAILED(still::RenderDevice::acquire(monitor_, forceSoftware_, next)) || next != device_) resetDevice();
    }
    if (!swap_ && !createDevice()) return false;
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
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                              composed() ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE), 96, 96);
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
    for (auto& [pixels, image] : imageBitmaps_) image.seen = false;
    paintedRows_ = 0;
    return true;
}

bool Graphics::end(LONGLONG* presentStart) {
    auto drawn = context_->EndDraw();
    if (layered() && SUCCEEDED(drawn)) {
        drawn = FAILED(layerResult_) ? layerResult_ : commitLayers();
        if (FAILED(drawn)) experimentalLayers_ = false;
    }
#ifdef STILL_WINDOW_TESTS
    const bool failPresent = std::exchange(failPresent_, false);
#else
    constexpr bool failPresent = false;
#endif
    if (presentStart) *presentStart = benchmarkTick();
    const bool lost = uploadError_ == D2DERR_RECREATE_TARGET || uploadError_ == DXGI_ERROR_DEVICE_REMOVED ||
                      uploadError_ == DXGI_ERROR_DEVICE_RESET;
    const auto result = FAILED(drawn) ? drawn : lost ? uploadError_ : failPresent ? E_FAIL : swap_->Present(1, 0);
    if (FAILED(result)) {
        diagnose(FAILED(drawn) || lost ? DiagnosticOperation::Draw : DiagnosticOperation::Present,
                 DiagnosticDomain::HResult, result);
        const auto removed = device_->d3d->GetDeviceRemovedReason();
        if (FAILED(removed) && removed != result)
            diagnose(DiagnosticOperation::GraphicsDevice, DiagnosticDomain::HResult, removed);
        resetDevice();
        return false;
    }
    if (SUCCEEDED(uploadError_)) {
        uploadFailures_ = 0;
    } else {
        if (!uploadFailures_) diagnose(DiagnosticOperation::Draw, DiagnosticDomain::HResult, uploadError_, 0,
                                       L"Upload terminal image");
        if (uploadFailures_ < 3) imageRetryDelay_ = 100u << uploadFailures_++;
    }
    std::erase_if(paneSurfaces_, [](const auto& entry) { return !entry.second.seen; });
    std::erase_if(imageBitmaps_, [](const auto& entry) { return !entry.second.seen; });
    return true;
}

void Graphics::color(uint32_t value) { brush_->SetColor(D2D1::ColorF(value)); }
void Graphics::clearHeader(UINT width, UINT height) {
    clip({0, 0, static_cast<float>(width), static_cast<float>(height)});
    context_->Clear(D2D1::ColorF(0, 0.f));
    unclip();
}

void Graphics::compositeCachedHeader() {
    // Replace the opaque frame background, including transparent pixels in the strip.
    if (composed()) context_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
    context_->DrawBitmap(header_.Get());
    if (composed()) context_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
}

bool Graphics::beginHeader(UINT width, UINT height, bool dirty) {
    if (header_) {
        const auto size = header_->GetPixelSize();
        if (size.width != width || size.height != height) header_.Reset();
    }
    if (!header_) {
        constexpr UINT MaxPixels = 1024 * 1024;
        if (!height || width > MaxPixels / height) return true;
        const auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                              composed() ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE), 96, 96);
        if (FAILED(context_->CreateBitmap(D2D1::SizeU(width, height), nullptr, 0, &props, &header_))) return true;
    } else if (!dirty) {
        compositeCachedHeader();
        return false;
    }
    context_->SetTarget(header_.Get());
    return true;
}

void Graphics::endHeader() {
    if (!header_) return;
    context_->SetTarget(target_.Get());
    compositeCachedHeader();
}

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
IDWriteTextLayout* Graphics::labelLayout(std::wstring_view value, float width, float height, bool centered) {
    constexpr size_t MaxLabels = 128, MaxLength = 256;
    if (!ui_ || value.empty() || value.size() > MaxLength) return nullptr;
    for (auto it = labels_.begin(); it != labels_.end(); ++it) {
        if (it->width == width && it->height == height && it->centered == centered && it->text == value) {
            labels_.splice(labels_.begin(), labels_, it);
            return labels_.front().layout.Get();
        }
    }
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(write_->CreateTextLayout(value.data(), static_cast<UINT32>(value.size()), ui_.Get(),
                                        width, height, &layout))) return nullptr;
    if (centered && FAILED(layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER))) return nullptr;
    labels_.push_front({std::wstring(value), width, height, centered, std::move(layout)});
    if (labels_.size() > MaxLabels) labels_.pop_back();
    return labels_.front().layout.Get();
}

void Graphics::icon(wchar_t glyph, D2D1_RECT_F rectangle, uint32_t ink) {
    if (!icons_ || rectangle.right <= rectangle.left || rectangle.bottom <= rectangle.top) return;
    color(ink);
    context_->DrawText(&glyph, 1, icons_.Get(), rectangle, brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void Graphics::label(std::wstring_view value, D2D1_RECT_F rectangle, uint32_t ink, bool centered) {
    if (value.empty() || rectangle.right <= rectangle.left || rectangle.bottom <= rectangle.top) return;
    color(ink);
    const auto options = D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT;
    if (auto* layout = labelLayout(value, rectangle.right - rectangle.left, rectangle.bottom - rectangle.top, centered)) {
        context_->DrawTextLayout({rectangle.left, rectangle.top}, layout, brush_.Get(), options);
        return;
    }
    if (centered) ui_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    context_->DrawText(value.data(), static_cast<UINT32>(value.size()), ui_.Get(), rectangle, brush_.Get(), options);
    if (centered) ui_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
}

int Graphics::labelWidth(std::wstring_view value) {
    if (!ui_ || value.empty()) return 0;
    auto* layout = labelLayout(value, 32768.f, 1024.f, false);
    ComPtr<IDWriteTextLayout> transient;
    if (!layout) {
        if (FAILED(write_->CreateTextLayout(value.data(), static_cast<UINT32>(value.size()), ui_.Get(),
                                            32768.f, 1024.f, &transient))) return 0;
        layout = transient.Get();
    }
    DWRITE_TEXT_METRICS metrics{};
    return SUCCEEDED(layout->GetMetrics(&metrics)) ? static_cast<int>(std::ceil(metrics.width)) : 0;
}
void Graphics::clip(D2D1_RECT_F rect) { context_->PushAxisAlignedClip(rect, D2D1_ANTIALIAS_MODE_ALIASED); }
void Graphics::unclip() { context_->PopAxisAlignedClip(); }

ComPtr<IDWriteTextLayout> Graphics::glyph(const Cell& cell) {
    constexpr size_t MaxCachedGlyphs = 4096;
    constexpr size_t MaxCachedTextLength = 128;
    const auto format = fontFormat(cell);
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

std::optional<std::pair<size_t, size_t>> Graphics::shapingCursor(const Frame& frame) const {
    const auto& cursor = frame.cursor;
    if (!ligatureTypography_ || !cursor.visible || !cursor.viewport_has_value) return std::nullopt;
    const auto column = cursor.viewport_x - (cursor.wide_tail && cursor.viewport_x > 0 ? 1u : 0u);
    return std::pair<size_t, size_t>{cursor.viewport_y, column};
}

std::shared_ptr<const Graphics::ShapedRun> Graphics::shape(const std::wstring& key) {
    constexpr size_t MaxCachedRuns = 512;
    constexpr size_t MaxCachedColumns = 512;
    const std::wstring_view text(key.data() + 1, key.size() - 1);
    const bool cacheable = text.size() <= MaxCachedColumns;
    if (cacheable) {
        if (const auto found = shapingCache_.find(key); found != shapingCache_.end()) return found->second;
    }

    ComPtr<IDWriteTextLayout> layout;
    const auto length = static_cast<UINT32>(text.size());
    if (FAILED(write_->CreateTextLayout(text.data(), length, mono_[key.front()].Get(),
                                       static_cast<float>(cellWidth_) * length, static_cast<float>(cellHeight_),
                                       &layout)) || FAILED(layout->SetTypography(ligatureTypography_.Get(), {0, length})))
        return {};
    const std::vector<UINT32> codepoints(text.begin(), text.end());
    const auto renderer = Microsoft::WRL::Make<ShapingRenderer>(std::span<const UINT32>(codepoints));
    if (!renderer || FAILED(layout->Draw(nullptr, renderer.Get(), 0, 0))) return {};
    std::shared_ptr<const ShapedRun> shaped;
    if (!renderer->clusters.empty()) shaped = std::make_shared<ShapedRun>(std::move(renderer->clusters));
    if (cacheable) {
        if (shapingCache_.size() == MaxCachedRuns) shapingCache_.clear();
        shapingCache_.emplace(key, shaped);
    }
    return shaped;
}

void Graphics::shapeRows(bool textBlinkOn) {
    shapedSpans_.clear();
    if (!ligatureTypography_) return;
    size_t columns = 0;
    for (const auto& row : paintRows_) columns += row.cells->size();
    shapedCells_.assign(columns, 0);
    auto masks = std::span(shapedCells_);
    std::wstring key;
    for (size_t i = 0; i < paintRows_.size(); ++i) {
        auto& row = paintRows_[i];
        const auto& cells = *row.cells;
        auto mask = masks.first(cells.size());
        row.shaped = mask;
        masks = masks.subspan(cells.size());
        const auto eligible = [&](size_t column) {
            const auto& cell = cells[column];
            return column != row.cursorColumn && cell.width == 1 && cell.text.size() == 1 &&
                   cell.text.front() >= L' ' && cell.text.front() <= L'~' &&
                   !(cell.flags & GHOSTTY_STYLE_FLAG_INVISIBLE) &&
                   (textBlinkOn || !(cell.flags & GHOSTTY_STYLE_FLAG_BLINK));
        };
        for (size_t column = 0; column < cells.size();) {
            const size_t first = column++;
            if (!eligible(first)) continue;
            const auto& cell = cells[first];
            key.assign(1, static_cast<wchar_t>(fontFormat(cell)));
            key.push_back(cell.text.front());
            while (column < cells.size() && eligible(column)) {
                const auto& next = cells[column];
                if (next.flags != cell.flags || next.foreground != cell.foreground || next.selected != cell.selected ||
                    next.underline != cell.underline || next.underlineColor != cell.underlineColor) break;
                const auto previous = key.back(), current = next.text.front();
                // As in Ghostty, leave common prose ligatures visible as individual characters.
                if ((previous == L'f' && (current == L'i' || current == L'l')) ||
                    (previous == L's' && current == L't')) break;
                key.push_back(current);
                ++column;
            }
            if (column - first < 2) continue;
            if (auto run = shape(key)) {
                for (const auto& cluster : *run)
                    std::ranges::fill(mask.subspan(first + cluster.column, cluster.columns), uint8_t{1});
                shapedSpans_.push_back({i, first, std::move(run)});
            }
        }
    }
}

void Graphics::drawShapedSpan(const TextRow& row, const ShapedSpan& span, float left) {
    const auto& cell = (*row.cells)[span.column];
    const float x = left + span.column * cellWidth_;
    color(cell.foreground);
    if (cell.flags & GHOSTTY_STYLE_FLAG_FAINT) brush_->SetOpacity(0.58f);
    const auto& clusters = *span.run;
    for (size_t first = 0; first < clusters.size();) {
        size_t end = first + 1;
        while (end < clusters.size() && clusters[end - 1].column + clusters[end - 1].columns == clusters[end].column)
            ++end;
        // Contextual substitutions can draw a single symbol across several adjacent clusters.
        const auto& last = clusters[end - 1];
        clip(D2D1::RectF(x + clusters[first].column * cellWidth_, row.top,
                        x + (last.column + last.columns) * cellWidth_, row.top + cellHeight_));
        for (size_t i = first; i < end; ++i) {
            const auto& cluster = clusters[i];
            const DWRITE_GLYPH_RUN run{cluster.face.Get(), cluster.emSize, static_cast<UINT32>(cluster.indices.size()),
                                       cluster.indices.data(), cluster.advances.data(), cluster.offsets.data(), FALSE, 0};
            context_->DrawGlyphRun(D2D1::Point2F(x + cluster.column * cellWidth_, row.top + cluster.baseline),
                                   &run, brush_.Get(), DWRITE_MEASURING_MODE_NATURAL);
        }
        unclip();
        first = end;
    }
    brush_->SetOpacity(1);
}

bool Graphics::drawPaneSurface(UINT_PTR session, const Frame& frame, D2D1_RECT_F bounds, int padding, bool textBlinkOn) {
    if (frame.rowStates.size() != frame.rows.size()) return false;
    const auto size = D2D1::SizeU(static_cast<UINT>(bounds.right - bounds.left),
                                 static_cast<UINT>(bounds.bottom - bounds.top));
    auto& pane = paneSurfaces_[session];
    const bool sizeChanged = pane.size.width != size.width || pane.size.height != size.height;
    const auto rows = static_cast<int>(frame.rows.size());
    const bool hardware = !software_;
    const bool sameGrid = !sizeChanged && pane.background == frame.background && pane.padding == padding &&
                          pane.revisions.size() == frame.rows.size();
    const bool full = !pane.bitmap || !pane.valid || !sameGrid;
    const bool blinkChanged = pane.textBlinkOn != textBlinkOn;
    const auto cursor = shapingCursor(frame);
    const auto previousCursor = std::exchange(pane.shapingCursor, cursor);
    pane.size = size;
    pane.background = frame.background;
    pane.padding = padding;
    pane.textBlinkOn = textBlinkOn;
    pane.seen = true;

    const auto cursorColumn = [](const auto& position, int row) -> std::optional<size_t> {
        return position && position->first == static_cast<size_t>(row) ? std::optional{position->second} : std::nullopt;
    };
    const auto needsPaint = [&](int row, int previous) {
        const auto& state = frame.rowStates[row];
        return previous < 0 || previous >= rows || pane.revisions[previous] != state.revision ||
               (blinkChanged && state.blinking) || cursorColumn(cursor, row) != cursorColumn(previousCursor, previous);
    };
    const auto countChanges = [&](int shift) {
        int count = 0;
        for (int row = 0; row < rows; ++row) count += needsPaint(row, row + shift);
        return count;
    };
    int changed = sameGrid || (!hardware && pane.revisions.size() == frame.rows.size()) ? countChanges(0) : 0;
    int shift = 0;
    if (sameGrid && changed > rows / 2 && padding + rows * cellHeight_ <= static_cast<int>(size.height)) {
        // Enough matching rows justify keeping the surface, even when the last frame drew directly.
        for (int delta = 1; delta <= std::min(5, rows - 1); ++delta) {
            for (int candidate : {delta, -delta}) {
                const int changes = countChanges(candidate);
                if (changes <= rows / 2 && changes < changed) {
                    changed = changes;
                    shift = candidate;
                }
            }
        }
    }
    // Near-full updates cost less when drawn straight into the back buffer.
    // Keep hardware textures so a later sparse update can repopulate them.
    if (rows > 1 && changed * 10 >= rows * 9) {
        if (!hardware || sizeChanged) pane.bitmap.Reset();
        pane.valid = false;
        pane.firstRow = 0;
        pane.revisions.resize(rows);
        std::transform(frame.rowStates.begin(), frame.rowStates.end(), pane.revisions.begin(),
                       [](const Frame::RowState& row) { return row.revision; });
        return false;
    }
    if (!pane.bitmap || sizeChanged) {
        pane.bitmap.Reset();
        pane.valid = false;
        const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
        if (FAILED(context_->CreateBitmap(size, nullptr, 0, &properties, &pane.bitmap))) return false;
    }
    pane.revisions.resize(frame.rows.size());
    if (full) pane.firstRow = 0;
    else if (shift) pane.firstRow = (static_cast<int>(pane.firstRow) + shift + rows) % rows;
    bool drawing = full;
    if (full) {
        context_->SetTarget(pane.bitmap.Get());
        context_->Clear(D2D1::ColorF(frame.background));
    }
    paintRows_.clear();
    for (int row = 0; row < rows; ++row) {
        if (!full && !needsPaint(row, row + shift)) continue;
        if (!drawing) {
            context_->SetTarget(pane.bitmap.Get());
            drawing = true;
        }
        const size_t slot = (pane.firstRow + row) % rows;
        const float top = static_cast<float>(padding) + slot * cellHeight_;
        if (!full) fill(D2D1::RectF(0, top, static_cast<float>(size.width), top + cellHeight_), frame.background);
        paintRows_.push_back({&frame.rows[row], top, cursorColumn(cursor, row)});
    }
    std::transform(frame.rowStates.begin(), frame.rowStates.end(), pane.revisions.begin(),
                   [](const Frame::RowState& row) { return row.revision; });
    if (drawing) {
        drawRows(D2D1::RectF(0, 0, static_cast<float>(size.width), static_cast<float>(size.height)),
                 static_cast<float>(padding), frame.background, textBlinkOn);
        context_->SetTarget(target_.Get());
    }
    pane.valid = true;
    if (pane.firstRow) {
        const auto y = [&](size_t row) { return static_cast<float>(padding + row * cellHeight_); };
        const auto copy = [&](float from, float to, float height) {
            if (height <= 0) return;
            context_->DrawBitmap(pane.bitmap.Get(), {bounds.left, bounds.top + to, bounds.right, bounds.top + to + height},
                                 1.f, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
                                 {0, from, static_cast<float>(size.width), from + height});
        };
        const float upper = static_cast<float>((rows - pane.firstRow) * cellHeight_);
        copy(0, 0, y(0));
        copy(y(pane.firstRow), y(0), upper);
        copy(y(0), y(0) + upper, static_cast<float>(pane.firstRow * cellHeight_));
        copy(y(rows), y(rows), static_cast<float>(size.height) - y(rows));
    } else {
        context_->DrawBitmap(pane.bitmap.Get(), bounds, 1.f, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    }
    return true;
}

void Graphics::terminal(UINT_PTR session, const Frame& frame, RECT area, int padding, bool active, bool cursorBlinkOn,
                        bool textBlinkOn, std::optional<uint32_t> systemLinkColor) {
    if (IsRectEmpty(&area)) return;
    const auto bounds = D2D1::RectF(static_cast<float>(area.left), static_cast<float>(area.top),
                                   static_cast<float>(area.right), static_cast<float>(area.bottom));
    const float left = bounds.left + padding, top = bounds.top + padding;
    const auto cursor = shapingCursor(frame);
    const auto columns = frame.rows.empty() ? 0 : frame.rows.front().size();
    const auto link = frame.hoveredLink;
    const bool highlight = link && columns && link->last < columns * frame.rows.size();
    std::vector<std::vector<Cell>> linkRows;
    if (highlight) linkRows.reserve(link->last / columns - link->first / columns + 1);
    const auto gatherRows = [&] {
        paintRows_.clear();
        for (size_t row = 0; row < frame.rows.size(); ++row) {
            const auto* cells = &frame.rows[row];
            if (highlight && row >= link->first / columns && row <= link->last / columns) {
                auto& colored = linkRows.emplace_back(*cells);
                const size_t first = row == link->first / columns ? link->first % columns : 0;
                const size_t last = row == link->last / columns ? link->last % columns + 1 : columns;
                for (size_t i = first; i < last; ++i) {
                    auto& cell = colored[i];
                    if (cell.selected || cell.flags & GHOSTTY_STYLE_FLAG_INVISIBLE) continue;
                    const auto bg = cell.background;
                    const auto brightness = 299 * ((bg >> 16) & 255) + 587 * ((bg >> 8) & 255) + 114 * (bg & 255);
                    cell.foreground = systemLinkColor.value_or(brightness < 128000 ? SemanticPalette::linkOnDark : SemanticPalette::linkOnLight);
                    if (systemLinkColor && !cell.underline) cell.underline = GHOSTTY_SGR_UNDERLINE_SINGLE;
                    cell.underlineColor = cell.foreground;
                }
                cells = &colored;
            }
            paintRows_.push_back({cells, top + row * cellHeight_, cursor && cursor->first == row ?
                                  std::optional{cursor->second} : std::nullopt});
        }
    };
    auto grid = bounds;
    if (!frame.images().empty()) {
        const auto right = std::min(bounds.right, left + columns * cellWidth_);
        const auto bottom = std::min(bounds.bottom, top + frame.rows.size() * cellHeight_);
        if (left >= right || top >= bottom) {
            fill(bounds, frame.background);
            return;
        }
        grid = D2D1::RectF(left, top, right, bottom);
    }
    const bool imagesUnderText = std::any_of(frame.images().begin(), frame.images().end(), [](const Frame::Image& image) {
        return image.layer != GHOSTTY_IMAGE_LAYER_ABOVE_TEXT;
    });
    if (imagesUnderText) {
        fill(bounds, frame.background);
        clip(grid);
        drawImages(frame, GHOSTTY_IMAGE_LAYER_BELOW_BACKGROUND, left, top);
        gatherRows();
        for (const auto& row : paintRows_) drawRowBackground(row, left, frame.background);
        drawImages(frame, GHOSTTY_IMAGE_LAYER_BELOW_TEXT, left, top);
        // Release the clip before the atlas switches render targets to rasterize new glyphs.
        unclip();
        drawRows(grid, left, std::nullopt, textBlinkOn);
    } else if (highlight || !drawPaneSurface(session, frame, bounds, padding, textBlinkOn)) {
        fill(bounds, frame.background);
        gatherRows();
        drawRows(bounds, left, frame.background, textBlinkOn);
    }
    clip(grid);
    drawCursor(frame, left, top, active, cursorBlinkOn, textBlinkOn);
    drawImages(frame, GHOSTTY_IMAGE_LAYER_ABOVE_TEXT, left, top);
    unclip();
}

void Graphics::drawImages(const Frame& frame, GhosttyImageLayer layer, float left, float top) {
    for (const auto& image : frame.images()) {
        if (image.layer != layer || !image.pixels || !image.width || !image.height ||
            !image.sourceWidth || !image.sourceHeight) continue;
        const auto source = D2D1::RectF(image.sourceX, image.sourceY,
                                      image.sourceX + image.sourceWidth, image.sourceY + image.sourceHeight);
        raster(image.pixels, imageBounds(image, left, top), source, D2D1_INTERPOLATION_MODE_LINEAR);
    }
}

bool Graphics::raster(const std::shared_ptr<const still::RasterImage>& pixels, D2D1_RECT_F destination,
                      D2D1_RECT_F source, D2D1_INTERPOLATION_MODE filter) {
    auto& entry = imageBitmaps_[pixels];
    if (!entry.bitmap) {
        const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        // Several visible strips can share one failed upload in this frame.
        if (entry.seen) return false;
        entry.seen = true;
#ifdef STILL_WINDOW_TESTS
        const auto result = failUpload_ ? E_OUTOFMEMORY :
#else
        const auto result =
#endif
            context_->CreateBitmap(D2D1::SizeU(pixels->width, pixels->height), pixels->bgra.data(),
                                   pixels->width * 4, &properties, &entry.bitmap);
        if (FAILED(result)) {
            if (SUCCEEDED(uploadError_)) uploadError_ = result;
            return false;
        }
    }
    entry.seen = true;
    context_->DrawBitmap(entry.bitmap.Get(), destination, 1.f, filter, source);
    return true;
}

D2D1_RECT_F Graphics::imageBounds(const Frame::Image& image, float left, float top) const {
    const float x = left + static_cast<float>(image.column) * cellWidth_ + image.offsetX;
    const float y = top + static_cast<float>(image.row) * cellHeight_ + image.offsetY;
    return D2D1::RectF(x, y, x + image.width, y + image.height);
}

std::shared_ptr<const still::RasterImage> Graphics::imageAt(const Frame& frame, RECT area, int padding,
                                                           POINT point) const {
    if (!PtInRect(&area, point) || frame.rows.empty()) return {};
    const LONG left = area.left + padding, top = area.top + padding;
    const auto x = point.x - left, y = point.y - top;
    if (x < 0 || y < 0 || static_cast<size_t>(y / cellHeight_) >= frame.rows.size() ||
        static_cast<size_t>(x / cellWidth_) >= frame.rows[y / cellHeight_].size()) return {};
    const auto& cell = frame.rows[y / cellHeight_][x / cellWidth_];
    const Frame::Image* hit = nullptr;
    for (const auto& image : frame.images()) {
        if (!image.pixels || !image.width || !image.height || !image.sourceWidth || !image.sourceHeight ||
            (hit && image.layer < hit->layer) ||
            (image.layer == GHOSTTY_IMAGE_LAYER_BELOW_BACKGROUND && (cell.selected || cell.background != frame.background)))
            continue;
        const auto rect = imageBounds(image, static_cast<float>(left), static_cast<float>(top));
        if (point.x < rect.left || point.x >= rect.right || point.y < rect.top || point.y >= rect.bottom) continue;
        const auto sx = static_cast<size_t>(image.sourceX + (point.x - rect.left) * image.sourceWidth / image.width);
        const auto sy = static_cast<size_t>(image.sourceY + (point.y - rect.top) * image.sourceHeight / image.height);
        const auto& pixels = *image.pixels;
        if (sx < pixels.width && sy < pixels.height && pixels.bgra[(sy * pixels.width + sx) * 4 + 3]) hit = &image;
    }
    return hit ? hit->pixels : nullptr;
}

void Graphics::drawRows(D2D1_RECT_F bounds, float left, std::optional<uint32_t> background, bool textBlinkOn) {
    if (paintRows_.empty()) return;
    // The terminal has an opaque backing on both the retained and direct paths.
    // Keep the same text rasterization when the frame itself carries header alpha.
    const auto previous = context_->GetTextAntialiasMode();
    if (composed()) context_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
    paintedRows_ += paintRows_.size();
    shapeRows(textBlinkOn);
    const bool batched =
#ifdef STILL_WINDOW_TESTS
        !forceDirectText_ &&
#endif
        textAtlas_.draw(context_.Get(), write_.Get(), mono_, paintRows_, bounds, left, cellWidth_, cellHeight_,
                        background, textBlinkOn);
    auto drawn = std::span<const uint8_t>(textAtlas_.drawn());
    auto shaped = shapedSpans_.begin();
    clip(bounds);
    for (size_t i = 0; i < paintRows_.size(); ++i) {
        const auto& row = paintRows_[i];
        const size_t length = row.cells->size();
        if (!batched && background) drawRowBackground(row, left, *background);
        while (shaped != shapedSpans_.end() && shaped->row == i) drawShapedSpan(row, *shaped++, left);
        drawRow(row, left, textBlinkOn, batched ? drawn.first(length) : std::span<const uint8_t>{});
        if (batched) drawn = drawn.subspan(length);
    }
    unclip();
    if (composed()) context_->SetTextAntialiasMode(previous);
}

void Graphics::drawRowBackground(const TextRow& run, float left, uint32_t background) {
    forEachRowBackground(run, left, cellWidth_, cellHeight_, background,
                         [this](D2D1_RECT_F rect, uint32_t color) { fill(rect, color); });
}

void Graphics::drawRow(const TextRow& run, float left, bool textBlinkOn,
                       std::span<const uint8_t> atlasDrawn) {
    const auto& row = *run.cells;
    const float top = run.top;
    for (size_t column = 0; column < row.size(); ++column) {
        const auto& cell = row[column];
        const float x = left + column * cellWidth_;
        if ((cell.flags & GHOSTTY_STYLE_FLAG_INVISIBLE) ||
            (!textBlinkOn && (cell.flags & GHOSTTY_STYLE_FLAG_BLINK))) continue;
        if ((run.shaped.empty() || !run.shaped[column]) && (atlasDrawn.empty() || !atlasDrawn[column]) &&
            !cell.text.empty() && cell.text != L" ") {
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
        color(frame.cursorText == DefaultThemeColor ? frame.background : frame.cursorText);
        context_->DrawTextLayout(D2D1::Point2F(x, y), text.Get(), brush_.Get(),
                                 D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT | D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
}
