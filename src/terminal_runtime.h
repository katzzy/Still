#pragma once

#include <windows.h>
#include <string>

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
