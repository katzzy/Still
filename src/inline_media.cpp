#include "inline_media.h"
#include "diagnostics.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <windows.h>
#include <objbase.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <winrt/Windows.Data.Pdf.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Storage.Streams.h>

namespace still {
namespace {

struct Apartment {
    const HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
};

struct MediaFoundation {
    HMODULE platform = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE source = LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    bool ready = platform && source && SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET));
    ~MediaFoundation() {
        if (ready) MFShutdown();
        if (source) FreeLibrary(source);
        if (platform) FreeLibrary(platform);
    }
};

using Microsoft::WRL::ComPtr;

bool mediaResult(HRESULT result, [[maybe_unused]] const char* step) {
#ifdef STILL_SMOKE_TESTS
    if (FAILED(result)) std::fprintf(stderr, "Media Foundation %s failed (0x%08lx).\n", step, result);
#endif
    return SUCCEEDED(result);
}

RasterImage videoFrame(IMFSample* sample, UINT width, UINT height, UINT outputWidth, UINT outputHeight, LONG stride) {
    ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) return {};
    ComPtr<IMF2DBuffer> plane;
    BYTE* row = nullptr;
    DWORD length = 0;
    const bool lock2d = SUCCEEDED(buffer.As(&plane)) && SUCCEEDED(plane->Lock2D(&row, &stride));
    if (!lock2d && FAILED(buffer->Lock(&row, nullptr, &length))) return {};
    struct Unlock {
        IMF2DBuffer* plane;
        IMFMediaBuffer* buffer;
        ~Unlock() { if (plane) plane->Unlock2D(); else buffer->Unlock(); }
    } unlock{lock2d ? plane.Get() : nullptr, buffer.Get()};
    const auto strideBytes = static_cast<size_t>(std::abs(int64_t{stride}));
    if (!row || strideBytes < size_t{width} * 4 ||
        (!lock2d && strideBytes * (height - 1) + size_t{width} * 4 > length)) return {};
    if (!lock2d && stride < 0) row += strideBytes * (height - 1);
    RasterImage image{outputWidth, outputHeight, std::vector<uint8_t>(size_t{outputWidth} * outputHeight * 4)};
    for (UINT y = 0; y < outputHeight; ++y) {
        const auto* scanline = row + static_cast<int64_t>(y * height / outputHeight) * stride;
        auto* out = image.bgra.data() + size_t{y} * outputWidth * 4;
        for (UINT x = 0; x < outputWidth; ++x, out += 4) {
            std::memcpy(out, scanline + x * width / outputWidth * 4, 3);
            out[3] = 255;
        }
    }
    return image;
}

}

RasterImage decodePdf(std::span<const uint8_t> bytes, const std::atomic_bool& cancelled, std::uintptr_t session) {
    if (cancelled) return {};
    const Apartment apartment;
    if (FAILED(apartment.result)) {
        diagnose(DiagnosticOperation::DecodeInlineMedia, DiagnosticDomain::HResult, static_cast<uint32_t>(apartment.result),
                 session, L"Initialize PDF decoder COM");
        return {};
    }
    try {
        using namespace winrt::Windows::Data::Pdf;
        using namespace winrt::Windows::Storage::Streams;
        InMemoryRandomAccessStream input;
        DataWriter writer(input);
        writer.WriteBytes(winrt::array_view<const uint8_t>{bytes.data(), bytes.data() + bytes.size()});
        writer.StoreAsync().get();
        if (cancelled) return {};
        writer.DetachStream();
        input.Seek(0);
        const auto document = PdfDocument::LoadFromStreamAsync(input).get();
        if (cancelled || !document.PageCount()) return {};
        const auto page = document.GetPage(0);
        const auto size = page.Size();
        if (!std::isfinite(size.Width) || !std::isfinite(size.Height) || size.Width <= 0 || size.Height <= 0)
            return {};
        const auto scale = std::min({1.f, 2048.f / size.Width, 2048.f / size.Height});
        PdfPageRenderOptions options;
        options.DestinationWidth(std::max(1u, static_cast<uint32_t>(size.Width * scale)));
        options.DestinationHeight(std::max(1u, static_cast<uint32_t>(size.Height * scale)));
        options.BitmapEncoderId(winrt::Windows::Graphics::Imaging::BitmapEncoder::PngEncoderId());
        InMemoryRandomAccessStream output;
        page.RenderToStreamAsync(output, options).get();
        if (cancelled || !output.Size() || output.Size() > ImageBytesPerSession) return {};
        const auto length = static_cast<uint32_t>(output.Size());
        DataReader reader(output.GetInputStreamAt(0));
        if (reader.LoadAsync(length).get() != length || cancelled) return {};
        std::vector<uint8_t> png(length);
        reader.ReadBytes(png);
        return decodeRaster(png);
    } catch (const winrt::hresult_error& error) {
        if (!cancelled)
            diagnose(DiagnosticOperation::DecodeInlineMedia, DiagnosticDomain::HResult, static_cast<uint32_t>(error.code()),
                     session, L"Windows PDF renderer");
        return {};
    }
}

AnimatedRaster decodeVideo(std::span<const uint8_t> bytes, const std::atomic_bool& cancelled) {
    if (cancelled || bytes.size() < 12 || bytes.size() > ImageBytesPerSession) return {};
    const auto* file = reinterpret_cast<const char*>(bytes.data());
    const bool mp4 = std::string_view(file + 4, 4) == "ftyp";
    const bool avi = std::string_view(file, 4) == "RIFF" && std::string_view(file + 8, 4) == "AVI ";
    const bool matroska = std::string_view(file, 4) == "\x1a\x45\xdf\xa3";
    if (!mp4 && !avi && !matroska) return {};
    const Apartment apartment;
    if (!mediaResult(apartment.result, "initialize video COM")) return {};
    const MediaFoundation media;
    if (!media.ready) {
#ifdef STILL_SMOKE_TESTS
        std::fprintf(stderr, "Media Foundation could not start the video engine.\n");
#endif
        return {};
    }
    if (cancelled) return {};
    ComPtr<IStream> stream;
    ULONG written = 0;
    LARGE_INTEGER start{};
    ComPtr<IMFByteStream> byteStream;
    ComPtr<IMFAttributes> byteAttributes, options;
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> desired, type;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) ||
        FAILED(stream->Write(bytes.data(), static_cast<ULONG>(bytes.size()), &written)) || written != bytes.size() ||
        FAILED(stream->Seek(start, STREAM_SEEK_SET, nullptr)) ||
        !mediaResult(MFCreateMFByteStreamOnStream(stream.Get(), &byteStream), "wrap video bytes")) return {};
    if (SUCCEEDED(byteStream.As(&byteAttributes))) {
        byteAttributes->SetString(MF_BYTESTREAM_CONTENT_TYPE,
                                  mp4 ? L"video/mp4" : avi ? L"video/avi" : L"video/webm");
        byteAttributes->SetString(MF_BYTESTREAM_ORIGIN_NAME,
                                  mp4 ? L"inline.mp4" : avi ? L"inline.avi" : L"inline.webm");
    }
    if (cancelled || FAILED(MFCreateAttributes(&options, 2)) ||
        FAILED(options->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE)) ||
        !mediaResult(MFCreateSourceReaderFromByteStream(byteStream.Get(), options.Get(), &reader), "open video stream"))
        return {};
    constexpr auto video = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    if (cancelled || !mediaResult(reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE),
                     "clear stream selection") ||
        !mediaResult(reader->SetStreamSelection(video, TRUE), "select video stream") || FAILED(MFCreateMediaType(&desired)) ||
        FAILED(desired->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
        FAILED(desired->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32)) ||
        !mediaResult(reader->SetCurrentMediaType(video, nullptr, desired.Get()), "decode RGB32") ||
        FAILED(reader->GetCurrentMediaType(video, &type))) return {};
    UINT width = 0, height = 0;
    UINT32 stride = 0;
    const auto readFormat = [&] {
        if (FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height)) ||
            !width || !height || width > 4096 || height > 2304) return false;
        if (FAILED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride))) stride = width * 4;
        return true;
    };
    if (!readFormat()) return {};
    const double scale = std::min({1., 480. / width, 270. / height});
    const auto outputWidth = std::max(1u, static_cast<UINT>(width * scale));
    const auto outputHeight = std::max(1u, static_cast<UINT>(height * scale));
    const auto maxFrames = std::min<size_t>(512, ImageBytesPerSession / (size_t{outputWidth} * outputHeight * 4));
    PROPVARIANT durationValue{};
    reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &durationValue);
    const auto duration = durationValue.vt == VT_UI8 ? durationValue.uhVal.QuadPart : 0;
    PropVariantClear(&durationValue);
    constexpr LONGLONG TicksPerMillisecond = 10000;
    if (duration > 60000 * TicksPerMillisecond) return {};
    const auto interval = std::max<LONGLONG>(33 * TicksPerMillisecond, static_cast<LONGLONG>(duration / maxFrames + 1));
    AnimatedRaster result;
    const auto timeout = GetTickCount64() + 3000;
    LONGLONG last = -interval;
    for (;;) {
        if (cancelled || GetTickCount64() > timeout) return {};
        ComPtr<IMFSample> sample;
        DWORD flags = 0;
        LONGLONG timestamp = 0;
        if (!mediaResult(reader->ReadSample(video, 0, nullptr, &flags, &timestamp, &sample), "read video frame") ||
            (flags & MF_SOURCE_READERF_ERROR) || cancelled) return {};
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            if (FAILED(reader->GetCurrentMediaType(video, &type)) || !readFormat()) return {};
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (!sample || timestamp < last + interval) continue;
        auto image = videoFrame(sample.Get(), width, height, outputWidth, outputHeight, static_cast<LONG>(stride));
        if (image.bgra.empty()) {
#ifdef STILL_SMOKE_TESTS
            std::fprintf(stderr, "No pixels in decoded video sample.\n");
#endif
            return {};
        }
        if (!result.frames.empty())
            result.frames.back().delay = static_cast<uint32_t>(std::max<LONGLONG>(1, (timestamp - last) / TicksPerMillisecond));
        if (result.frames.size() == maxFrames) break;
        result.frames.push_back({std::move(image), static_cast<uint32_t>(interval / TicksPerMillisecond)});
        last = timestamp;
    }
    return result;
}

}
