#include "image_command.h"

#include <windows.h>
#include <wincrypt.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace {
using Microsoft::WRL::ComPtr;

struct Placement {
    unsigned columns = 0;
    unsigned rows = 0;
    bool heightLimited = false;
};

Placement fitImage(HANDLE output, int requestedColumns, UINT width, UINT height) {
    int columns = 80, rows = 24;
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (GetConsoleScreenBufferInfo(output, &info)) {
        columns = info.srWindow.Right - info.srWindow.Left + 1;
        rows = info.srWindow.Bottom - info.srWindow.Top + 1;
    }
    const auto maxColumns = static_cast<unsigned>(requestedColumns ? std::min(columns, requestedColumns) : columns);
    const auto maxRows = static_cast<unsigned>(std::max(1, rows - 2));
    // Leave room for the prompt and use a conservative ratio for terminal cells.
    const double rowsPerColumn = 0.6 * height / width;
    const auto fittedColumns = static_cast<unsigned>(std::min(double(maxColumns), std::floor(maxRows / rowsPerColumn)));
    if (!fittedColumns) return {maxColumns, maxRows, true};
    return {fittedColumns, std::clamp(static_cast<unsigned>(std::ceil(fittedColumns * rowsPerColumn)), 1u, maxRows)};
}

bool encodePng(IWICImagingFactory& factory, IWICBitmapSource& source, UINT width, UINT height, std::string& base64) {
    ComPtr<IWICFormatConverter> converter;
    ComPtr<IStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(factory.CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(&source, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0, WICBitmapPaletteTypeCustom)) ||
        FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) ||
        FAILED(factory.CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&frame, nullptr)) ||
        FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(width, height))) return false;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&format)) || FAILED(frame->WriteSource(converter.Get(), nullptr)) ||
        FAILED(frame->Commit()) || FAILED(encoder->Commit())) return false;

    HGLOBAL memory = nullptr;
    STATSTG state{};
    if (FAILED(GetHGlobalFromStream(stream.Get(), &memory)) || FAILED(stream->Stat(&state, STATFLAG_NONAME)) ||
        state.cbSize.HighPart || !state.cbSize.LowPart) return false;
    const auto* png = static_cast<const BYTE*>(GlobalLock(memory));
    if (!png) return false;
    struct Unlock {
        HGLOBAL memory;
        ~Unlock() { GlobalUnlock(memory); }
    } unlock{memory};
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    DWORD length = 0;
    if (!CryptBinaryToStringA(png, state.cbSize.LowPart, flags, nullptr, &length)) return false;
    base64.resize(length);
    if (!CryptBinaryToStringA(png, state.cbSize.LowPart, flags, base64.data(), &length)) return false;
    base64.resize(length);
    if (!base64.empty() && base64.back() == '\0') base64.pop_back();
    return !base64.empty();
}

bool writeBytes(HANDLE output, std::string_view bytes) {
    while (!bytes.empty()) {
        DWORD written = 0;
        if (!WriteFile(output, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) || !written)
            return false;
        bytes.remove_prefix(written);
    }
    return true;
}

bool writeImage(HANDLE output, const std::string& base64, const Placement& placement) {
    DWORD mode = 0;
    const bool console = GetConsoleMode(output, &mode) != FALSE;
    if (console && !SetConsoleMode(output, mode | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) return false;
    struct RestoreMode {
        HANDLE output;
        DWORD mode;
        bool console;
        ~RestoreMode() { if (console) SetConsoleMode(output, mode); }
    } restore{output, mode, console};

    // Reserve blank rows through ConPTY before placing pixels, so the shell prompt stays below the image.
    std::string space;
    for (unsigned row = 0; row < placement.rows; ++row) space += "\r\n";
    const auto rows = std::to_string(placement.rows);
    if (!writeBytes(output, space + "\x1b[" + rows + "A")) return false;
    const std::string size = placement.heightLimited ? "r=" + rows : "c=" + std::to_string(placement.columns);
    constexpr size_t chunkSize = 4096;
    for (size_t offset = 0; offset < base64.size(); offset += chunkSize) {
        std::string command = offset == 0 ? "\x1b_Ga=T,f=100,t=d,q=2,C=1," + size + ",m=" : "\x1b_Gm=";
        command += offset + chunkSize < base64.size() ? "1;" : "0;";
        command.append(base64, offset, chunkSize).append("\x1b\\");
        if (!writeBytes(output, command)) return false;
    }
    return writeBytes(output, "\x1b[" + rows + "B");
}
}

std::wstring showImageInConsole(const std::wstring& path, int columns) {
    auto output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!output || output == INVALID_HANDLE_VALUE) {
        if (!AttachConsole(ATTACH_PARENT_PROCESS)) return L"Open a Still terminal pane to display a PNG.";
        output = GetStdHandle(STD_OUTPUT_HANDLE);
        if (!output || output == INVALID_HANDLE_VALUE) return L"Could not open the terminal output.";
    }
    const auto initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(initialized)) return L"Could not initialize the Windows image decoder.";
    struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;

    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    GUID type{};
    UINT width = 0, height = 0;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                  WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetContainerFormat(&type)) || !IsEqualGUID(type, GUID_ContainerFormatPng) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&width, &height)) || !width || !height)
        return L"Could not open the PNG file: " + path;
    if (uint64_t{width} * height > 64 * 1024 * 1024)
        return L"The PNG is too large to resize. Use a PNG with at most 67,108,864 pixels.";

    const auto placement = fitImage(output, columns, width, height);
    const double scale = std::min({1.0, std::min(2048.0, placement.columns * 16.0) / width,
                                       std::min(2048.0, placement.rows * 32.0) / height});
    ComPtr<IWICBitmapScaler> scaler;
    IWICBitmapSource* source = frame.Get();
    if (scale < 1) {
        width = std::max(1u, static_cast<UINT>(width * scale));
        height = std::max(1u, static_cast<UINT>(height * scale));
        if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(source, width, height, WICBitmapInterpolationModeFant)))
            return L"Could not resize the PNG.";
        source = scaler.Get();
    }
    std::string base64;
    if (!encodePng(*factory.Get(), *source, width, height, base64)) return L"Could not encode the PNG preview.";
    return writeImage(output, base64, placement) ? L"" : L"Could not send the PNG preview to the terminal.";
}
