#pragma once

#include "config.h"

namespace still {

// An empty version means the feed was valid but contained no eligible release.
std::optional<std::wstring> selectLatestRelease(std::wstring_view json, std::wstring_view current,
                                                UpdateChannel preference = UpdateChannel::Automatic);

void startUpdateChecks(bool automatic, UpdateChannel channel);
void stopUpdateChecks();
void setUpdatePreferences(bool automatic, UpdateChannel channel);
void checkForUpdates(HWND owner);
bool updateCheckInProgress();
std::wstring_view availableUpdate();
void openUpdateRelease(HWND owner);
#ifdef STILL_WINDOW_TESTS
bool testUpdateRequestRecovery();
bool testPartialUpdateFeed();
#endif

}
