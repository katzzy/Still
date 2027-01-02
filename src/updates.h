#pragma once

#include "config.h"
#include <memory>

namespace still {

// An empty version means the feed was valid but contained no eligible release.
std::optional<std::wstring> selectLatestRelease(std::wstring_view json, std::wstring_view current,
                                                UpdateChannel preference = UpdateChannel::Automatic);

class UpdateService;
std::unique_ptr<UpdateService> startUpdateChecks(bool automatic, UpdateChannel channel);
#ifdef STILL_WINDOW_TESTS
bool testUpdateRequestRecovery();
bool testPartialUpdateFeed();
#endif

}
