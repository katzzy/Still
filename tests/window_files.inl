bool testFileWriteSlots(HWND owner) {
    using Save = WindowFileTasks::Save;
    WindowFileTasks first, second, third;
    const auto pending = [](const auto&, const auto& confirm) {
        return confirm() ? S_OK : HRESULT_FROM_WIN32(ERROR_CANCELLED);
    };
    const auto complete = [](const auto&, const auto&) { return S_OK; };
    if (FAILED(first.startWrite(owner, Save::Output, L"output", pending)) ||
        FAILED(second.startWrite(owner, Save::Download, L"download", pending)) ||
        third.startWrite(owner, Save::Snapshot, L"snapshot", complete) != HRESULT_FROM_WIN32(ERROR_BUSY))
        return false;
    const auto deadline = GetTickCount64() + 3000;
    while ((!first.needsApproval() || !second.needsApproval()) && GetTickCount64() < deadline) Sleep(1);
    if (!first.needsApproval() || !second.needsApproval()) return false;
    auto abandoned = std::move(first.writeForTest());
    first.cancel();
    second.approve(true);
    if (abandoned.wait_for(std::chrono::seconds(2)) != std::future_status::ready ||
        abandoned.get() != HRESULT_FROM_WIN32(ERROR_CANCELLED) ||
        second.writeForTest().wait_for(std::chrono::seconds(2)) != std::future_status::ready ||
        FAILED(second.takeWrite())) return false;
    if (FAILED(third.startWrite(owner, Save::Snapshot, L"snapshot", complete))) return false;
    return third.writeForTest().wait_for(std::chrono::seconds(2)) == std::future_status::ready &&
           SUCCEEDED(third.takeWrite());
}

bool testDownloadCommit() {
    const auto directory = std::filesystem::current_path() / (L"download-test-" + std::to_wstring(GetCurrentProcessId()));
    if (!std::filesystem::create_directory(directory)) return false;
    struct Cleanup {
        const std::filesystem::path& directory;
        ~Cleanup() {
            std::error_code error;
            std::filesystem::remove_all(directory, error);
        }
    } cleanup{directory};
    const auto file = (directory / L"download.txt").wstring();
    const std::vector<uint8_t> first(2 * 1024 * 1024 + 1, 'a'), second{'b'};
    const auto contents = [&] {
        std::ifstream input(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input), {});
    };
    const auto allow = [] { return true; };
    const auto deny = [] { return false; };
    if (FAILED(commitTerminalDownload(file, first, deny)) ||
        commitTerminalDownload(file, second, deny) != HRESULT_FROM_WIN32(ERROR_CANCELLED) ||
        contents() != std::string(first.size(), 'a') ||
        FAILED(commitTerminalDownload(file, second, allow)) || contents() != "b") return false;
    const auto open = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (open == INVALID_HANDLE_VALUE) return false;
    const auto blocked = commitTerminalDownload(file, first, allow);
    CloseHandle(open);
    return FAILED(blocked) && contents() == "b" &&
           std::distance(std::filesystem::directory_iterator(directory), std::filesystem::directory_iterator{}) == 1;
}
