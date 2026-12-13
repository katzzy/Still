#pragma once

#include <windows.h>
#include <string>
#include <algorithm>
#include <span>

namespace still {
class Win32Handle {
public:
    Win32Handle() = default;
    Win32Handle(const Win32Handle&) = delete;
    Win32Handle& operator=(const Win32Handle&) = delete;
    ~Win32Handle() { reset(); }

    HANDLE value = nullptr;
    void reset() {
        if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
        value = nullptr;
    }
};

class StagedFile {
public:
    explicit StagedFile(const std::wstring& path) : path_(path) {}
    ~StagedFile() {
        file_.reset();
        if (owned_) DeleteFileW(path_.c_str());
    }

    HRESULT write(std::span<const std::byte> bytes) {
        file_.value = CreateFileW(path_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file_.value == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
        owned_ = true;
        while (!bytes.empty()) {
            DWORD written = 0;
            if (!WriteFile(file_.value, bytes.data(), static_cast<DWORD>(std::min<size_t>(bytes.size(), 1024 * 1024)),
                           &written, nullptr)) return HRESULT_FROM_WIN32(GetLastError());
            if (!written) return STG_E_WRITEFAULT;
            bytes = bytes.subspan(written);
        }
        if (!FlushFileBuffers(file_.value) || !CloseHandle(file_.value)) return HRESULT_FROM_WIN32(GetLastError());
        file_.value = nullptr;
        return S_OK;
    }

    bool created() const { return owned_; }
    void committed() { owned_ = false; }

private:
    const std::wstring& path_;
    Win32Handle file_;
    bool owned_ = false;
};

struct ConptyApi {
    decltype(&CreatePseudoConsole) create = nullptr;
    decltype(&ResizePseudoConsole) resize = nullptr;
    decltype(&ClosePseudoConsole) close = nullptr;
    explicit operator bool() const { return create && resize && close; }
};

const ConptyApi& conptyApi();
std::wstring applicationFilePath(const wchar_t* name);
bool checkConpty();
bool checkVt();
}
