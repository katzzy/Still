#include "graphics.h"

using Microsoft::WRL::ComPtr;

HRESULT Graphics::attachLayers(IDCompositionVisual* root) {
    for (auto& layer : layers_) {
        HRESULT hr;
        if (FAILED(hr = composition_->CreateVisual(&layer.visual)) ||
            FAILED(hr = root->AddVisual(layer.visual.Get(), TRUE, nullptr))) return hr;
    }
    return S_OK;
}

bool Graphics::beginLayer(Layer id, UINT height) {
    if (!layered() || FAILED(layerResult_) || !height) return false;
    auto& layer = layers_[static_cast<size_t>(id)];
    if (!layer.surface || layer.width != width_ || layer.height != height) {
        layer.surface.Reset();
        layer.width = width_;
        layer.height = height;
        if (FAILED(layerResult_ = composition_->CreateSurface(width_, height, DXGI_FORMAT_B8G8R8A8_UNORM,
                DXGI_ALPHA_MODE_PREMULTIPLIED, &layer.surface)) ||
            FAILED(layerResult_ = layer.visual->SetContent(layer.surface.Get()))) return false;
    }
    ComPtr<IDXGISurface> surface;
    POINT origin{};
    if (FAILED(layerResult_ = layer.surface->BeginDraw(nullptr, IID_PPV_ARGS(&surface), &origin))) return false;
    const auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    ComPtr<ID2D1Bitmap1> bitmap;
    if (FAILED(layerResult_ = context_->CreateBitmapFromDxgiSurface(surface.Get(), &props, &bitmap))) {
        layer.surface->EndDraw();
        return false;
    }
    layer.seen = true;
    context_->SetTarget(bitmap.Get());
    // DirectComposition can allocate a subrectangle of a larger backing surface.
    context_->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(origin.x), static_cast<float>(origin.y)));
    clip({0, 0, static_cast<float>(width_), static_cast<float>(height)});
    context_->Clear(D2D1::ColorF(0, 0.f));
    return true;
}

void Graphics::endLayer(Layer id) {
    unclip();
    context_->SetTransform(D2D1::Matrix3x2F::Identity());
    context_->SetTarget(target_.Get());
    layerResult_ = context_->Flush();
    const auto hr = layers_[static_cast<size_t>(id)].surface->EndDraw();
    if (FAILED(hr)) layerResult_ = hr;
}

HRESULT Graphics::commitLayers() {
    for (auto& layer : layers_) {
        if (!layer.seen && layer.surface) {
            const auto hr = layer.visual->SetContent(nullptr);
            if (FAILED(hr)) return hr;
            layer.surface.Reset();
        }
        layer.seen = false;
    }
    return composition_->Commit();
}
