#pragma once

#include "config.h"

namespace still {
void initializeShellIdentity() noexcept;
bool removeJumpTasks() noexcept;
void publishJumpTasks(const SessionConfig& config) noexcept;
bool deliverToast(std::wstring_view title, std::wstring_view message) noexcept;
#ifdef STILL_WINDOW_TESTS
bool testWindowsShell();
#endif
}
