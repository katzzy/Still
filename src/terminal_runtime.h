#pragma once

#include <windows.h>
#include <string>

namespace still {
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
