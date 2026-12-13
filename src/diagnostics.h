#pragma once

#include <windows.h>
#include <cstdint>
#include <string>
#include <string_view>

enum class DiagnosticOperation {
    Ghostty, Conpty, OpenConsole, CreatePipes, CreatePseudoconsole, StartProcess, SessionWorker,
    ReadOutput, WriteInput, WaitForChild, ResizeConsole, Snapshot, GraphicsDevice, ResizeSwapChain,
    Draw, Present, WindowMessage, KeyboardMessage, Startup, TerminalFont, TextAtlas, SessionShutdown, DecodeInlineMedia,
    SessionCapacity,
};
enum class DiagnosticDomain { Win32, HResult, Ghostty, Integrity, Version, Exception };

void diagnose(DiagnosticOperation operation, DiagnosticDomain domain, uint32_t code, UINT_PTR session = 0,
              std::wstring_view detail = {}) noexcept;
void diagnoseException(DiagnosticOperation operation, UINT_PTR session = 0) noexcept;
std::wstring diagnosticSummary();
