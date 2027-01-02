#pragma once

#include "config.h"
#include "frame.h"
#include "render/render_device.h"
#include "text_atlas.h"
#include <d2d1_1.h>
#include <d3d11.h>
#include <dwrite.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <array>
#include <list>
#include <unordered_map>

class Graphics {
public:
    Graphics() = default;
    explicit Graphics(still::RenderDevicePool& devices) : devices_(devices) {}
    Graphics(const Graphics&) = delete;
    Graphics& operator=(const Graphics&) = delete;
    bool initialize(HWND window, const Config& config, bool allowFontFallback = true);
    bool prepareFont(const Config& config, UINT dpi, bool allowFontFallback);
    void adoptFont(Graphics& prepared) noexcept;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> previewLayout(std::wstring_view text);
    void drawPreview(HDC dc, RECT area, int inset, uint32_t background, uint32_t foreground, IDWriteTextLayout* layout);
    bool setFont(float points, UINT dpi);
    bool begin(UINT width, UINT height, uint32_t background);
    bool end(LONGLONG* presentStart = nullptr);
    void resetDevice();
    void displayChanged(bool topology = false);
    void preferSoftware() { forceSoftware_ = true; }
    bool software() const { return software_; }
    size_t paintedRows() const { return paintedRows_; }
    int cellWidth() const { return cellWidth_; }
    int cellHeight() const { return cellHeight_; }
    UINT fontDpi() const { return dpi_; }
    const std::wstring& fontFamily() const { return font_; }

    void enableBackdrop(bool enable);
    bool composed() const { return compositionTarget_ != nullptr; }
    enum class Layer { Chrome, Dividers, Overlay };
    bool layered() const { return layers_[0].visual != nullptr; }
    bool beginLayer(Layer layer, UINT height);
    void endLayer(Layer layer);
    void clearHeader(UINT width, UINT height);
    bool beginHeader(UINT width, UINT height, bool dirty);
    void endHeader();
    void fill(D2D1_RECT_F rectangle, uint32_t color);
    void round(D2D1_RECT_F rectangle, float radius, uint32_t color);
    void roundOutline(D2D1_RECT_F rectangle, float radius, uint32_t color);
    void outline(D2D1_RECT_F rectangle, uint32_t color);
    void line(float x, float y, float x2, float y2, uint32_t color, float width = 1);
    void icon(wchar_t glyph, D2D1_RECT_F rectangle, uint32_t ink);
    void label(std::wstring_view value, D2D1_RECT_F rectangle, uint32_t color, bool centered = false);
    int labelWidth(std::wstring_view value);
    void clip(D2D1_RECT_F rectangle);
    void unclip();
    unsigned imageRetryDelay() const { return imageRetryDelay_; }
    bool raster(const std::shared_ptr<const still::RasterImage>& pixels, D2D1_RECT_F destination,
                D2D1_RECT_F source, D2D1_INTERPOLATION_MODE filter);
    std::shared_ptr<const still::RasterImage> imageAt(const Frame& frame, RECT area, int padding, POINT point) const;
    void terminal(UINT_PTR session, const Frame& frame, RECT area, int padding, bool active, bool cursorBlinkOn,
                  bool textBlinkOn, std::optional<uint32_t> systemLinkColor = std::nullopt);

private:
    struct Label {
        std::wstring text;
        float width, height;
        bool centered;
        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    };
    std::list<Label> labels_;
    IDWriteTextLayout* labelLayout(std::wstring_view value, float width, float height, bool centered);
    void clearFontCaches() noexcept;
    bool createTypography(IDWriteTypography** typography, bool ligatures);
#ifdef STILL_WINDOW_TESTS
    friend struct GraphicsTestAccess;
#endif
    struct PaneSurface {
        Microsoft::WRL::ComPtr<ID2D1Bitmap1> bitmap;
        D2D1_SIZE_U size{};
        std::vector<uint64_t> revisions;
        std::optional<std::pair<size_t, size_t>> shapingCursor;
        uint32_t background = 0;
        size_t firstRow = 0;
        int padding = 0;
        bool seen = false;
        bool valid = false;
        bool textBlinkOn = true;
    };
    struct Glyph {
        std::wstring key;
        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    };
    struct ShapedCluster {
        size_t column;
        size_t columns;
        Microsoft::WRL::ComPtr<IDWriteFontFace> face;
        float emSize;
        float baseline;
        std::vector<UINT16> indices;
        std::vector<float> advances;
        std::vector<DWRITE_GLYPH_OFFSET> offsets;
    };
    using ShapedRun = std::vector<ShapedCluster>;
    struct ShapedSpan {
        size_t row;
        size_t column;
        std::shared_ptr<const ShapedRun> run;
    };
    class ShapingRenderer;
    struct ImageBitmap {
        Microsoft::WRL::ComPtr<ID2D1Bitmap1> bitmap;
        bool seen = false;
    };
    bool createDevice();
    HRESULT createSwapChain(IDXGIFactory2* factory, IDXGIDevice* dxgi);
    void compositeCachedHeader();
    void color(uint32_t value);
    Microsoft::WRL::ComPtr<IDWriteTextLayout> glyph(const Cell& cell);
    std::optional<std::pair<size_t, size_t>> shapingCursor(const Frame& frame) const;
    std::shared_ptr<const ShapedRun> shape(const std::wstring& key);
    void shapeRows(bool textBlinkOn);
    void drawShapedSpan(const TextRow& row, const ShapedSpan& span, float left);
    bool drawPaneSurface(UINT_PTR session, const Frame& frame, D2D1_RECT_F bounds, int padding, bool textBlinkOn);
    void drawRows(D2D1_RECT_F bounds, float left, std::optional<uint32_t> background, bool textBlinkOn);
    void drawRowBackground(const TextRow& row, float left, uint32_t background);
    void drawRow(const TextRow& row, float left, bool textBlinkOn, std::span<const uint8_t> atlasDrawn);
    HRESULT uploadError_ = S_OK;
    unsigned uploadFailures_ = 0, imageRetryDelay_ = 0;
    void drawImages(const Frame& frame, GhosttyImageLayer layer, float left, float top);
    D2D1_RECT_F imageBounds(const Frame::Image& image, float left, float top) const;
    void drawCursor(const Frame& frame, float left, float top, bool active, bool cursorBlinkOn, bool textBlinkOn);

    HWND window_{};
    std::wstring font_;
    double fontAdvance_ = 0;
    // Each resolved face, collection and ligature policy starts a new cache scope.
    struct FontScale {
        float points;
        UINT dpi;
        bool operator==(const FontScale&) const = default;
    };
    FontScale fontScale_{};
    UINT dpi_ = 96, width_ = 0, height_ = 0;
    int cellWidth_ = 10, cellHeight_ = 20;
    bool software_ = false;
    bool forceSoftware_ = false, backdrop_ = false;
    struct Plane {
        Microsoft::WRL::ComPtr<IDCompositionVisual> visual;
        Microsoft::WRL::ComPtr<IDCompositionSurface> surface;
        UINT width{}, height{};
        bool seen{};
    };
    std::array<Plane, 3> layers_{};
    bool experimentalLayers_ = false;
    HRESULT layerResult_ = S_OK;
    HRESULT attachLayers(IDCompositionVisual* root);
    HRESULT commitLayers();
    Microsoft::WRL::ComPtr<IDCompositionDevice> composition_;
    Microsoft::WRL::ComPtr<IDCompositionTarget> compositionTarget_;
    Microsoft::WRL::ComPtr<IDWriteFactory> write_;
    Microsoft::WRL::ComPtr<IDWriteFontCollection> terminalFonts_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> ui_, icons_;
    Microsoft::WRL::ComPtr<IDWriteTypography> ligatureTypography_;
    std::array<Microsoft::WRL::ComPtr<IDWriteTextFormat>, 4> mono_;
    Microsoft::WRL::ComPtr<ID2D1Factory1> factory_;
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> previewTarget_;
    still::RenderDevicePool localDevices_;
    still::RenderDevicePool& devices_ = localDevices_;
    std::shared_ptr<still::RenderDevice> device_;
    HMONITOR monitor_{};
    bool recheckAdapter_ = false;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> context_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> target_, header_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    std::list<Glyph> glyphs_;
    // Keys are views into list nodes. Remove the view before releasing its node.
    std::unordered_map<std::wstring_view, std::list<Glyph>::iterator> glyphIndex_;
    std::unordered_map<UINT_PTR, PaneSurface> paneSurfaces_;
    std::unordered_map<std::shared_ptr<const Frame::Image::Pixels>, ImageBitmap> imageBitmaps_;
    TextAtlas textAtlas_;
    std::vector<TextRow> paintRows_;
    std::unordered_map<std::wstring, std::shared_ptr<const ShapedRun>> shapingCache_;
    std::vector<uint8_t> shapedCells_;
    std::vector<ShapedSpan> shapedSpans_;
    size_t paintedRows_ = 0;
#ifdef STILL_WINDOW_TESTS
    bool forceDirectText_ = false;
    bool failUpload_ = false;
    bool failInitialize_ = false, failBegin_ = false, failPresent_ = false;
#endif
};
