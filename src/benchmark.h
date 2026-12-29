#pragma once

#include <windows.h>

bool benchmarkEnabled() noexcept;
bool benchmarkStagesEnabled() noexcept;
LONGLONG benchmarkTick() noexcept;
void benchmarkEvent(const wchar_t* name) noexcept;
