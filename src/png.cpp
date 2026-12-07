#include "png.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <cstring>

bool decodePng(void*, const GhosttyAllocator* allocator, const uint8_t* bytes,
               size_t length, GhosttySysImage* image) {
    constexpr uint8_t signature[]{137, 80, 78, 71, 13, 10, 26, 10};
    if (length < sizeof(signature) || length > MAXDWORD ||
        std::memcmp(bytes, signature, sizeof(signature))) return false;

    const auto apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE) return false;
    struct Apartment {
        bool initialized;
        ~Apartment() { if (initialized) CoUninitialize(); }
    } cleanup{SUCCEEDED(apartment)};

    using Microsoft::WRL::ComPtr;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> rgba;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes), static_cast<DWORD>(length))) ||
        FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame))) return false;

    UINT width = 0, height = 0;
    if (FAILED(frame->GetSize(&width, &height)) || !width || !height ||
        width > 8192 || height > 8192 || size_t{width} * height > still::ImageBytesPerSession / 4 ||
        FAILED(factory->CreateFormatConverter(&rgba)) ||
        FAILED(rgba->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
                                nullptr, 0, WICBitmapPaletteTypeCustom))) return false;
    const UINT stride = width * 4;
    const UINT size = stride * height;
    auto* pixels = ghostty_alloc(allocator, size);
    if (!pixels) return false;
    if (FAILED(rgba->CopyPixels(nullptr, stride, size, pixels))) {
        ghostty_free(allocator, pixels, size);
        return false;
    }
    *image = {width, height, pixels, size};
    return true;
}
