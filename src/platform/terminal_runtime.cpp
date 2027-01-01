#include "terminal_runtime.h"
#include "win32_resource.h"
#include "diagnostics.h"
#include "png.h"

#include <bcrypt.h>
#include <delayimp.h>
#include <array>
#include <cstring>
#include <string_view>

namespace still {
namespace {
HMODULE verifiedGhostty = nullptr;

bool verifyDependency(const std::wstring& path, std::string_view expected, Win32Handle& file,
                      DiagnosticOperation operation) {
    const auto fail = [operation](DiagnosticDomain domain, uint32_t code) {
        diagnose(operation, domain, code);
        return false;
    };
    Win32Handle mapping;
    file.reset(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    LARGE_INTEGER size{};
    if (!file ||
        !GetFileInformationByHandleEx(file.get(), FileAttributeTagInfo, &attributes, sizeof(attributes)) ||
        !GetFileSizeEx(file.get(), &size)) return fail(DiagnosticDomain::Win32, GetLastError());
    if ((attributes.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        size.QuadPart <= 0 || size.QuadPart > 64 * 1024 * 1024)
        return fail(DiagnosticDomain::Integrity, ERROR_INVALID_DATA);
    mapping.reset(CreateFileMappingW(file.get(), nullptr, PAGE_READONLY, 0, 0, nullptr));
    if (!mapping) return fail(DiagnosticDomain::Win32, GetLastError());
    auto* bytes = MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, 0);
    if (!bytes) return fail(DiagnosticDomain::Win32, GetLastError());
    BCRYPT_ALG_HANDLE algorithm{};
    std::array<uint8_t, 32> actual{};
    bool valid = false;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0) {
        valid = BCryptHash(algorithm, nullptr, 0, static_cast<PUCHAR>(bytes), static_cast<ULONG>(size.QuadPart),
                           actual.data(), static_cast<ULONG>(actual.size())) >= 0;
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    UnmapViewOfFile(bytes);
    if (!valid) return fail(DiagnosticDomain::Integrity, ERROR_INVALID_DATA);
    constexpr char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < actual.size(); ++i) {
        if (expected[i * 2] != hex[actual[i] >> 4] || expected[i * 2 + 1] != hex[actual[i] & 15])
            return fail(DiagnosticDomain::Integrity, ERROR_CRC);
    }
    return true;
}

HMODULE loadGhostty() {
    const auto path = applicationFilePath(L"ghostty-vt.dll");
    Win32Handle file;
    if (!verifyDependency(path, GHOSTTY_DLL_SHA256, file, DiagnosticOperation::Ghostty)) return nullptr;
    const auto module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) diagnose(DiagnosticOperation::Ghostty, DiagnosticDomain::Win32, GetLastError());
    return module;
}

FARPROC WINAPI ghosttyDelayHook(unsigned notice, PDelayLoadInfo info) {
    if (notice != dliNotePreLoadLibrary || std::strcmp(info->szDll, "ghostty-vt.dll")) return nullptr;
    if (!verifiedGhostty)
        RaiseException(VcppException(ERROR_SEVERITY_ERROR, ERROR_MOD_NOT_FOUND), EXCEPTION_NONCONTINUABLE, 0, nullptr);
    return reinterpret_cast<FARPROC>(verifiedGhostty);
}

bool resolveGhosttyImports() {
    __try {
        return SUCCEEDED(__HrLoadAllImportsForDll("ghostty-vt.dll"));
    } __except (GetExceptionCode() == VcppException(ERROR_SEVERITY_ERROR, ERROR_MOD_NOT_FOUND) ||
                GetExceptionCode() == VcppException(ERROR_SEVERITY_ERROR, ERROR_PROC_NOT_FOUND)
                ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}
}

std::wstring applicationFilePath(const wchar_t* name) {
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return {};
    path.resize(length);
    const auto directory = path.find_last_of(L"\\/");
    if (directory == path.npos) return {};
    path.replace(directory + 1, path.npos, name);
    return path;
}

const ConptyApi& conptyApi() {
    static Win32Handle hostFile;
    static const auto api = [] {
        const auto path = applicationFilePath(L"conpty.dll");
        Win32Handle dllFile;
        if (!verifyDependency(applicationFilePath(L"OpenConsole.exe"), CONPTY_HOST_SHA256, hostFile,
                              DiagnosticOperation::OpenConsole) ||
            !verifyDependency(path, CONPTY_DLL_SHA256, dllFile, DiagnosticOperation::Conpty)) {
            hostFile.reset();
            return ConptyApi{};
        }
        const auto module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) {
            diagnose(DiagnosticOperation::Conpty, DiagnosticDomain::Win32, GetLastError());
            hostFile.reset();
            return ConptyApi{};
        }
        const ConptyApi functions{
            reinterpret_cast<decltype(&CreatePseudoConsole)>(GetProcAddress(module, "ConptyCreatePseudoConsole")),
            reinterpret_cast<decltype(&ResizePseudoConsole)>(GetProcAddress(module, "ConptyResizePseudoConsole")),
            reinterpret_cast<decltype(&ClosePseudoConsole)>(GetProcAddress(module, "ConptyClosePseudoConsole")),
        };
        if (!functions) {
            diagnose(DiagnosticOperation::Conpty, DiagnosticDomain::Win32, ERROR_PROC_NOT_FOUND);
            FreeLibrary(module);
            hostFile.reset();
        }
        return functions;
    }();
    return api;
}

bool checkConpty() {
    return static_cast<bool>(conptyApi());
}

bool checkVt() {
    if (!verifiedGhostty) verifiedGhostty = loadGhostty();
    if (!verifiedGhostty) return false;
    if (!resolveGhosttyImports()) {
        diagnose(DiagnosticOperation::Ghostty, DiagnosticDomain::Win32, ERROR_PROC_NOT_FOUND);
        return false;
    }
    const auto* version = ghostty_version();
    if (!version || std::string_view(version) != GHOSTTY_EXPECTED_VERSION) {
        diagnose(DiagnosticOperation::Ghostty, DiagnosticDomain::Version, ERROR_REVISION_MISMATCH);
        return false;
    }
    for (auto feature : {GHOSTTY_BUILD_INFO_FEATURE_RENDER_STATE, GHOSTTY_BUILD_INFO_FEATURE_INPUT_ENCODE,
                         GHOSTTY_BUILD_INFO_FEATURE_SELECTION, GHOSTTY_BUILD_INFO_FEATURE_SEARCH,
                         GHOSTTY_BUILD_INFO_FEATURE_FORMATTER, GHOSTTY_BUILD_INFO_FEATURE_GRID_INTROSPECTION,
                         GHOSTTY_BUILD_INFO_FEATURE_COLOR}) {
        bool enabled = false;
        if (ghostty_build_info(feature, &enabled) != GHOSTTY_SUCCESS || !enabled) {
            diagnose(DiagnosticOperation::Ghostty, DiagnosticDomain::Version, static_cast<uint32_t>(feature));
            return false;
        }
    }
    static const auto png = ghostty_sys_set(GHOSTTY_SYS_OPT_DECODE_PNG, reinterpret_cast<const void*>(&decodePng));
    if (png != GHOSTTY_SUCCESS) return false;
    return true;
}
}

extern "C" const PfnDliHook __pfnDliNotifyHook2 = still::ghosttyDelayHook;
