#pragma once

#include <windows.h>
#include <algorithm>
#include <span>
#include <string>
#include <utility>

namespace still {
class Win32Handle {
public:
    explicit Win32Handle(HANDLE handle = nullptr) noexcept : handle_(handle) {}
    Win32Handle(const Win32Handle&) = delete;
    Win32Handle& operator=(const Win32Handle&) = delete;
    ~Win32Handle() { close(); }

    HANDLE get() const noexcept { return handle_; }
    explicit operator bool() const noexcept { return handle_ && handle_ != INVALID_HANDLE_VALUE; }
    bool close() noexcept {
        const bool valid = static_cast<bool>(*this);
        const auto handle = std::exchange(handle_, nullptr);
        return !valid || CloseHandle(handle);
    }
    void reset(HANDLE handle = nullptr) noexcept {
        if (handle == handle_) return;
        close();
        handle_ = handle;
    }
    HANDLE* put() noexcept {
        reset();
        return &handle_;
    }

private:
    HANDLE handle_;
};

class StagedFile {
public:
    explicit StagedFile(std::wstring path) : path_(std::move(path)) {}
    StagedFile(const StagedFile&) = delete;
    StagedFile& operator=(const StagedFile&) = delete;
    ~StagedFile() { if (owned_) DeleteFileW(path_.c_str()); }

    HRESULT write(std::span<const std::byte> bytes) {
        Win32Handle file(CreateFileW(path_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file) return HRESULT_FROM_WIN32(GetLastError());
        owned_ = true;
        while (!bytes.empty()) {
            DWORD written = 0;
            if (!WriteFile(file.get(), bytes.data(), static_cast<DWORD>(std::min<size_t>(bytes.size(), 1024 * 1024)),
                           &written, nullptr)) return HRESULT_FROM_WIN32(GetLastError());
            if (!written) return STG_E_WRITEFAULT;
            bytes = bytes.subspan(written);
        }
        if (!FlushFileBuffers(file.get()) || !file.close()) return HRESULT_FROM_WIN32(GetLastError());
        return S_OK;
    }

    bool created() const noexcept { return owned_; }
    const std::wstring& path() const noexcept { return path_; }
    void committed() noexcept { owned_ = false; }

private:
    std::wstring path_;
    bool owned_ = false;
};
}
