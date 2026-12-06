#pragma once

#include "terminal.h"
#include <d2d1_1.h>
#include <d3d11.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <array>
#include <unordered_map>

class Graphics {
public:
    bool initialize(HWND window, const Config& config);
    bool setFont(float points, UINT dpi);
    bool begin(UINT width, UINT height, uint32_t background);
    bool end();
    void resetDevice();
    bool software() const { return software_; }
    int cellWidth() const { return cellWidth_; }
    int cellHeight() const { return cellHeight_; }
    UINT fontDpi() const { return dpi_; }

    void fill(D2D1_RECT_F rectangle, uint32_t color);
    void round(D2D1_RECT_F rectangle, float radius, uint32_t color);
    void roundOutline(D2D1_RECT_F rectangle, float radius, uint32_t color);
    void outline(D2D1_RECT_F rectangle, uint32_t color);
    void line(float x, float y, float x2, float y2, uint32_t color, float width = 1);
    void label(std::wstring_view value, D2D1_RECT_F rectangle, uint32_t color, bool centered = false);
    int labelWidth(std::wstring_view value) const;
    void clip(D2D1_RECT_F rectangle);
    void unclip();
    void terminal(const Frame& frame, RECT area, int padding, bool active, bool cursorBlinkOn, bool textBlinkOn);

private:
    bool createDevice();
    void color(uint32_t value);
    Microsoft::WRL::ComPtr<IDWriteTextLayout> glyph(const Cell& cell);

    HWND window_{};
    std::wstring font_;
    UINT dpi_ = 96, width_ = 0, height_ = 0;
    int cellWidth_ = 10, cellHeight_ = 20;
    bool software_ = false;
    bool forceSoftware_ = false;
    Microsoft::WRL::ComPtr<IDWriteFactory> write_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> ui_;
    std::array<Microsoft::WRL::ComPtr<IDWriteTextFormat>, 4> mono_;
    Microsoft::WRL::ComPtr<ID2D1Factory1> factory_;
    Microsoft::WRL::ComPtr<ID3D11Device> d3d_;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> context_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> target_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    std::unordered_map<std::wstring, Microsoft::WRL::ComPtr<IDWriteTextLayout>> glyphs_;
};
