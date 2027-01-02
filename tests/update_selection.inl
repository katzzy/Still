bool testUpdateReleaseSelection() {
    if (!testUpdateRequestRecovery() || !testPartialUpdateFeed()) {
        std::fputs("Update checks must recover lost completions and preserve releases from incomplete feeds.\n", stderr);
        return false;
    }
    constexpr auto previews = LR"([
        {"tag_name":"v0.5.0-beta.10","draft":false,"prerelease":true},
        {"tag_name":"v0.5.0-beta.9","draft":false,"prerelease":true},
        {"tag_name":"v0.6.0-alpha.1","draft":false,"prerelease":true},
        {"tag_name":"v0.6.0-rc.1","draft":true,"prerelease":true},
        {"tag_name":"v0.6.0","draft":false,"prerelease":true},
        {"tag_name":"v0.5.0-rc.01","draft":false,"prerelease":true},
        {"tag_name":"v0.6.0/path","draft":false,"prerelease":false},
        {"tag_name":"v0.4.10","draft":false,"prerelease":false}
    ])";
    constexpr auto finalAndRc = LR"([
        {"tag_name":"v0.5.0","draft":false,"prerelease":false},
        {"tag_name":"v0.5.0-rc.9","draft":false,"prerelease":true}
    ])";
    if (selectLatestRelease(previews, L"0.5.0-beta.1") != L"0.5.0-beta.10" ||
        selectLatestRelease(previews, L"0.5.0-alpha.1") != L"0.6.0-alpha.1" ||
        selectLatestRelease(finalAndRc, L"0.5.0-rc.1") != L"0.5.0" ||
        selectLatestRelease(previews, L"0.4.8") != L"0.4.10" ||
        selectLatestRelease(previews, L"0.4.8-beta.1", UpdateChannel::Stable) != L"0.4.10" ||
        selectLatestRelease(previews, L"0.4.8", UpdateChannel::Prerelease) != L"0.6.0-alpha.1" ||
        selectLatestRelease(finalAndRc, L"0.4.8", UpdateChannel::Prerelease) != L"0.5.0" ||
        selectLatestRelease(L"[]", L"0.4.8-beta.1") != L"" ||
        selectLatestRelease(L"[", L"0.4.8-beta.1") ||
        selectLatestRelease(LR"([{"tag_name":"v0.5.0-beta.1","draft":false,"prerelease":true}])", L"0.4.8") != L"") {
        std::fputs("Update checks must sort numeric versions, honor release channels, and reject invalid feeds.\n", stderr);
        return false;
    }
    std::wstring error;
    ConfigDocument document;
    const auto on = parseConfig(document, error);
    document = decodeConfigDocument("version=2\n[terminal]\ncheck-for-updates=false\nupdate-channel='PRERELEASE'\n", error).value();
    const auto off = parseConfig(document, error);
    document = decodeConfigDocument("version=2\n[terminal]\nupdate-channel='unknown'\n", error).value();
    if (!on || !on->automaticUpdateChecks || on->updateChannel != UpdateChannel::Automatic ||
        !off || off->automaticUpdateChecks || off->updateChannel != UpdateChannel::Prerelease ||
        parseConfig(document, error) || error.find(L"update-channel") == std::wstring::npos) {
        std::fputs("Update settings should honor opt-out and channel preferences, and reject unknown channels.\n", stderr);
        return false;
    }
    return true;
}
