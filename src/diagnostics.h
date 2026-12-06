#pragma once

#include <windows.h>
#include <cstdint>
#include <string>

enum class DiagnosticOperation {
    Ghostty, Conpty, OpenConsole, CreatePipes, CreatePseudoconsole, StartProcess, SessionWorker,
    ReadOutput, WriteInput, WaitForChild, ResizeConsole, Snapshot, GraphicsDevice, ResizeSwapChain,
    Draw, Present, WindowMessage, KeyboardMessage, Startup,
};
enum class DiagnosticDomain { Win32, HResult, Ghostty, Integrity, Version, Exception };

void diagnose(DiagnosticOperation operation, DiagnosticDomain domain, uint32_t code, UINT_PTR session = 0) noexcept;
void diagnoseException(DiagnosticOperation operation, UINT_PTR session = 0) noexcept;
std::wstring diagnosticSummary();
