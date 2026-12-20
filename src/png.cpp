#include "png.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cstring>

namespace {
using Microsoft::WRL::ComPtr;

template<typename Decode>
bool withDecoder(std::span<const uint8_t> bytes, Decode decode) {
    if (bytes.empty() || bytes.size() > still::ImageBytesPerSession) return false;
    const auto apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE) return false;
    struct Apartment {
        bool initialized;
        ~Apartment() { if (initialized) CoUninitialize(); }
    } cleanup{SUCCEEDED(apartment)};

    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size()))) ||
        FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)))
        return false;
    return decode(factory.Get(), decoder.Get());
}

template<typename Copy>
bool decodeFrame(IWICImagingFactory* factory, IWICBitmapFrameDecode* frame,
                 REFWICPixelFormatGUID format, Copy copy, size_t pixelBudget = still::ImageBytesPerSession) {
    ComPtr<IWICFormatConverter> rgba;
    UINT width = 0, height = 0;
    if (FAILED(frame->GetSize(&width, &height)) || !width || !height ||
        width > 8192 || height > 8192 || size_t{width} * height > pixelBudget / 4 ||
        FAILED(factory->CreateFormatConverter(&rgba)) ||
        FAILED(rgba->Initialize(frame, format, WICBitmapDitherTypeNone,
                                nullptr, 0, WICBitmapPaletteTypeCustom))) return false;
    const UINT stride = width * 4;
    const UINT size = stride * height;
    return copy(rgba.Get(), width, height, stride, size);
}

template<typename Copy>
bool decodeBitmap(std::span<const uint8_t> bytes, REFWICPixelFormatGUID format, Copy copy,
                  size_t pixelBudget = still::ImageBytesPerSession) {
    return withDecoder(bytes, [&](IWICImagingFactory* factory, IWICBitmapDecoder* decoder) {
        ComPtr<IWICBitmapFrameDecode> frame;
        return SUCCEEDED(decoder->GetFrame(0, &frame)) && decodeFrame(factory, frame.Get(), format, copy, pixelBudget);
    });
}

struct Metadata : PROPVARIANT {
    Metadata() { PropVariantInit(this); }
    ~Metadata() { PropVariantClear(this); }
};

UINT metadataNumber(IWICMetadataQueryReader* reader, const wchar_t* property) {
    Metadata value;
    if (!reader || FAILED(reader->GetMetadataByName(property, &value))) return 0;
    if (value.vt == VT_UI1) return value.bVal;
    if (value.vt == VT_UI2) return value.uiVal;
    if (value.vt == VT_UI4) return value.ulVal;
    if (value.vt == VT_BOOL) return value.boolVal != VARIANT_FALSE;
    return 0;
}

void gifLoopCount(IWICMetadataQueryReader* reader, still::AnimatedRaster& result) {
    if (!reader) return;
    Metadata application, value;
    if (FAILED(reader->GetMetadataByName(L"/appext/application", &application)) ||
        application.vt != (VT_UI1 | VT_VECTOR) || application.caub.cElems != 11 ||
        (std::memcmp(application.caub.pElems, "NETSCAPE2.0", 11) &&
         std::memcmp(application.caub.pElems, "ANIMEXTS1.0", 11))) return;
    if (SUCCEEDED(reader->GetMetadataByName(L"/appext/data", &value)) &&
        value.vt == (VT_UI1 | VT_VECTOR) && value.caub.cElems >= 4 && value.caub.pElems[1] == 1) {
        const unsigned repeats = value.caub.pElems[2] | (unsigned{value.caub.pElems[3]} << 8);
        result.loops = repeats ? repeats + 1 : 0;
    }
}
}

still::RasterImage still::decodeRaster(std::span<const uint8_t> bytes, size_t pixelBudget) {
    RasterImage result;
    decodeBitmap(bytes, GUID_WICPixelFormat32bppPBGRA,
                 [&](IWICBitmapSource* bitmap, UINT width, UINT height, UINT stride, UINT size) {
        result = {width, height, std::vector<uint8_t>(size)};
        if (SUCCEEDED(bitmap->CopyPixels(nullptr, stride, size, result.bgra.data()))) return true;
        result = {};
        return false;
    }, pixelBudget);
    return result;
}

still::AnimatedRaster still::decodeAnimation(std::span<const uint8_t> bytes) {
    AnimatedRaster result;
    if (!withDecoder(bytes, [&](IWICImagingFactory* factory, IWICBitmapDecoder* decoder) {
        GUID format{};
        UINT count = 0;
        if (FAILED(decoder->GetContainerFormat(&format)) || format != GUID_ContainerFormatGif ||
            FAILED(decoder->GetFrameCount(&count)) || count <= 1 || count > 512) return false;
        ComPtr<IWICMetadataQueryReader> metadata;
        if (FAILED(decoder->GetMetadataQueryReader(&metadata))) return false;
        const auto width = metadataNumber(metadata.Get(), L"/logscrdesc/Width");
        const auto height = metadataNumber(metadata.Get(), L"/logscrdesc/Height");
        const auto frameBytes = size_t{width} * height * 4;
        if (!frameBytes || width > 8192 || height > 8192 || frameBytes > ImageBytesPerSession / count) return false;
        gifLoopCount(metadata.Get(), result);
        std::array<uint8_t, 4> background{};
        ComPtr<IWICPalette> palette;
        std::array<WICColor, 256> colors{};
        UINT used = 0;
        const auto backgroundIndex = metadataNumber(metadata.Get(), L"/logscrdesc/BackgroundColorIndex");
        if (SUCCEEDED(factory->CreatePalette(&palette)) && SUCCEEDED(decoder->CopyPalette(palette.Get())) &&
            SUCCEEDED(palette->GetColors(static_cast<UINT>(colors.size()), colors.data(), &used)) &&
            backgroundIndex < used) {
            const auto rgb = colors[backgroundIndex];
            background = {static_cast<uint8_t>(rgb), static_cast<uint8_t>(rgb >> 8),
                          static_cast<uint8_t>(rgb >> 16), 255};
        }
        std::vector<uint8_t> canvas(frameBytes);
        for (UINT i = 0; i < count; ++i) {
            ComPtr<IWICBitmapFrameDecode> frame;
            ComPtr<IWICMetadataQueryReader> info;
            if (FAILED(decoder->GetFrame(i, &frame)) || FAILED(frame->GetMetadataQueryReader(&info))) return false;
            const auto x = metadataNumber(info.Get(), L"/imgdesc/Left");
            const auto y = metadataNumber(info.Get(), L"/imgdesc/Top");
            const auto disposal = metadataNumber(info.Get(), L"/grctlext/Disposal");
            const auto delay = std::max(20u, metadataNumber(info.Get(), L"/grctlext/Delay") * 10);
            const auto clear = metadataNumber(info.Get(), L"/grctlext/TransparencyFlag") != 0
                ? std::array<uint8_t, 4>{} : background;
            if (!i && clear[3]) {
                for (size_t pixel = 0; pixel < canvas.size(); pixel += 4)
                    std::memcpy(canvas.data() + pixel, clear.data(), 4);
            }
            auto previous = disposal == 3 ? canvas : std::vector<uint8_t>{};
            if (!decodeFrame(factory, frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                             [&](IWICBitmapSource* bitmap, UINT w, UINT h, UINT stride, UINT size) {
                if (x > width || w > width - x || y > height || h > height - y) return false;
                std::vector<uint8_t> region(size);
                if (FAILED(bitmap->CopyPixels(nullptr, stride, size, region.data()))) return false;
                for (UINT row = 0; row < h; ++row) {
                    auto* destination = canvas.data() + (size_t{y + row} * width + x) * 4;
                    const auto* source = region.data() + size_t{row} * stride;
                    for (UINT column = 0; column < w; ++column, destination += 4, source += 4) {
                        if (source[3]) std::memcpy(destination, source, 4);
                    }
                }
                result.frames.push_back({{width, height, canvas}, delay});
                if (disposal == 2) {
                    for (UINT row = 0; row < h; ++row) {
                        auto* destination = canvas.data() + (size_t{y + row} * width + x) * 4;
                        for (UINT column = 0; column < w; ++column, destination += 4)
                            std::memcpy(destination, clear.data(), 4);
                    }
                } else if (disposal == 3) canvas = std::move(previous);
                return true;
            })) return false;
        }
        return true;
    })) return {};
    return result;
}

bool decodePng(void*, const GhosttyAllocator* allocator, const uint8_t* bytes,
               size_t length, GhosttySysImage* image) {
    constexpr uint8_t signature[]{137, 80, 78, 71, 13, 10, 26, 10};
    if (length < sizeof(signature) || std::memcmp(bytes, signature, sizeof(signature))) return false;
    return decodeBitmap({bytes, length}, GUID_WICPixelFormat32bppRGBA,
                        [&](IWICBitmapSource* bitmap, UINT width, UINT height, UINT stride, UINT size) {
        auto* pixels = ghostty_alloc(allocator, size);
        if (!pixels) return false;
        if (FAILED(bitmap->CopyPixels(nullptr, stride, size, pixels))) {
            ghostty_free(allocator, pixels, size);
            return false;
        }
        *image = {width, height, pixels, size};
        return true;
    });
}
