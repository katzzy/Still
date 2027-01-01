#include "window.h"
#include "diagnostics.h"
#include "kitty_image.h"

#include <semaphore>
#ifdef STILL_WINDOW_TESTS
#include <filesystem>
#include <fstream>
#endif

namespace still {
namespace {
struct DialogApartment {
    const HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ~DialogApartment() { if (SUCCEEDED(result)) CoUninitialize(); }
};

HRESULT dialogPath(IFileDialog* dialog, std::wstring& path) {
    Microsoft::WRL::ComPtr<IShellItem> item;
    if (const auto result = dialog->GetResult(&item); FAILED(result)) return result;
    PWSTR raw = nullptr;
    const auto result = item->GetDisplayName(SIGDN_FILESYSPATH, &raw);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> selected(raw, CoTaskMemFree);
    if (SUCCEEDED(result)) path = selected.get();
    return result;
}
}

std::wstring chooseFolder(HWND owner) {
    DialogApartment apartment;
    const auto pick = [&](std::wstring& folder) -> HRESULT {
        if (FAILED(apartment.result)) return apartment.result;
        Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
        HRESULT result = CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
        if (FAILED(result)) return result;
        if (FAILED(result = dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
                                               FOS_NOCHANGEDIR))) return result;
        if (FAILED(result = dialog->SetTitle(L"Choose a starting folder"))) return result;
        if (FAILED(result = dialog->Show(owner))) return result;
        return dialogPath(dialog.Get(), folder);
    };
    std::wstring folder;
    const auto result = pick(folder);
    if (FAILED(result) && result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        showNotice(owner, L"Still Terminal", L"Could not open the folder picker.");
    return folder;
}

namespace {
HRESULT commitTerminalDownload(const std::wstring& target, std::span<const uint8_t> bytes,
                               const auto& confirmOverwrite) {
    const auto separator = target.find_last_of(L"\\/");
    if (separator == target.npos) return E_INVALIDARG;
    GUID id{};
    if (const auto result = CoCreateGuid(&id); FAILED(result)) return result;
    wchar_t suffix[40]{};
    if (!StringFromGUID2(id, suffix, std::size(suffix))) return E_UNEXPECTED;
    const auto path = target.substr(0, separator + 1) + L".still-download-" + suffix + L".tmp";
    StagedFile staged(path);
    if (const auto result = staged.write(std::as_bytes(bytes)); FAILED(result)) return result;
    if (!MoveFileExW(path.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) {
        const auto error = GetLastError();
        if (error != ERROR_ALREADY_EXISTS && error != ERROR_FILE_EXISTS) return HRESULT_FROM_WIN32(error);
        if (!confirmOverwrite()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        if (!MoveFileExW(path.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH | MOVEFILE_REPLACE_EXISTING))
            return HRESULT_FROM_WIN32(GetLastError());
    }
    staged.committed();
    return S_OK;
}

using FileSlots = std::counting_semaphore<2>;
FileSlots viewerReads(2), snapshotReads(2), fileWrites(2);

template<class Result, class Work>
HRESULT startWindowFileJob(FileSlots& slots, HWND window, UINT_PTR timer, std::future<Result>& result, Work work) {
    if (result.valid()) return HRESULT_FROM_WIN32(ERROR_BUSY);
    try {
        std::packaged_task<Result()> task(std::move(work));
        auto pending = task.get_future();
        // Bound each kind of file operation, including stalled calls on network shares.
        if (!slots.try_acquire()) return HRESULT_FROM_WIN32(ERROR_BUSY);
        auto release = [](auto* semaphore) { semaphore->release(); };
        std::unique_ptr<FileSlots, decltype(release)> slot(&slots, release);
        if (!SetTimer(window, timer, 15, nullptr)) return E_FAIL;
        // A packaged task's future does not wait for a worker when the window closes.
        std::thread([task = std::move(task), slot = std::move(slot)]() mutable {
            task();
            slot.reset();
        }).detach();
        result = std::move(pending);
        return S_OK;
    } catch (...) {
        diagnoseException(DiagnosticOperation::Snapshot, 0);
        return E_FAIL;
    }
}
}

HRESULT startImageViewerRead(HWND window, UINT_PTR timer, std::future<ViewerImage>& result, std::wstring path,
                             std::shared_ptr<std::atomic_bool> cancelled) {
    return startWindowFileJob(viewerReads, window, timer, result,
        [path = std::move(path), cancelled = std::move(cancelled)]() -> ViewerImage {
            const auto bytes = readKittyImage(narrow(path), 0, 0, false, *cancelled);
            if (*cancelled) return {};
            auto image = decodeRaster(bytes, 64 * 1024 * 1024);
            if (*cancelled || image.bgra.empty()) return {};
            return std::make_shared<RasterImage>(std::move(image));
        });
}

void Window::saveTerminalDownload(Terminal::Download download) {
    const auto owner = window_;
    DialogApartment apartment;
    const auto save = [&]() -> HRESULT {
        if (FAILED(apartment.result)) return apartment.result;
        Microsoft::WRL::ComPtr<IFileSaveDialog> dialog;
        auto result = CoCreateInstance(__uuidof(FileSaveDialog), nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&dialog));
        if (FAILED(result)) return result;
        if (FAILED(result = dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR |
                                               FOS_NOREADONLYRETURN))) return result;
        if (FAILED(result = dialog->SetTitle(L"Save terminal download"))) return result;
        if (FAILED(result = dialog->SetFileName(download.name.c_str()))) return result;
        if (FAILED(result = dialog->Show(owner))) return result;
        std::wstring path;
        if (FAILED(result = dialogPath(dialog.Get(), path))) return result;
        if (!ownsWindow(owner, this)) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        return files_.startWrite(owner, Save::Download, std::move(path),
            [bytes = std::move(download.bytes)](const auto& target, const auto& confirm) {
                return commitTerminalDownload(target, bytes, confirm);
            });
    };
    const auto result = save();
    if (FAILED(result) && result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        showNotice(owner, L"Still Terminal", L"Could not save the terminal download.");
}

void Window::saveTerminalOutput(OutputRange range) {
    if (!terminal()) return;
    const auto session = terminal()->id();
    DialogApartment apartment;
    const auto save = [&]() -> HRESULT {
        if (FAILED(apartment.result)) return apartment.result;
        Microsoft::WRL::ComPtr<IFileSaveDialog> dialog;
        auto result = CoCreateInstance(__uuidof(FileSaveDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
        if (FAILED(result)) return result;
        constexpr COMDLG_FILTERSPEC types[]{
            {L"Plain text (*.txt)", L"*.txt"}, {L"HTML (*.html)", L"*.html"}, {L"VT sequences (*.vt)", L"*.vt"},
        };
        constexpr GhosttyFormatterFormat formats[]{
            GHOSTTY_FORMATTER_FORMAT_PLAIN, GHOSTTY_FORMATTER_FORMAT_HTML, GHOSTTY_FORMATTER_FORMAT_VT,
        };
        if (FAILED(result = dialog->SetFileTypes(static_cast<UINT>(std::size(types)), types)) ||
            FAILED(result = dialog->SetDefaultExtension(L"txt")) ||
            FAILED(result = dialog->SetTitle(L"Save terminal output")) ||
            FAILED(result = dialog->SetFileName(L"terminal-output")) ||
            FAILED(result = dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR |
                                               FOS_NOREADONLYRETURN)) ||
            FAILED(result = dialog->Show(window_))) return result;
        UINT index = 0;
        if (FAILED(result = dialog->GetFileTypeIndex(&index))) return result;
        if (index == 0 || index > std::size(formats)) return E_INVALIDARG;
        std::wstring path;
        if (FAILED(result = dialogPath(dialog.Get(), path))) return result;
        if (!terminal() || terminal()->id() != session) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        if (files_.writing()) return HRESULT_FROM_WIN32(ERROR_BUSY);
        auto bytes = terminal()->exportOutput(range, formats[index - 1]);
        if (bytes.empty()) return HRESULT_FROM_WIN32(ERROR_NO_DATA);
        if (formats[index - 1] == GHOSTTY_FORMATTER_FORMAT_HTML)
            bytes = "<!doctype html><meta charset=\"utf-8\"><title>Terminal output</title>" + bytes;
        return files_.startWrite(window_, Save::Output, std::move(path),
            [bytes = std::move(bytes)](const auto& target, const auto& confirm) {
                return commitTerminalDownload(target,
                    {reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()}, confirm);
            });
    };
    const auto result = save();
    if (result == HRESULT_FROM_WIN32(ERROR_BUSY))
        showNotice(window_, L"Still Terminal", L"A save is already in progress. Try again when it finishes.");
    else if (FAILED(result) && result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        showNotice(window_, L"Still Terminal", L"Could not save the requested terminal output.");
}

void Window::saveTerminalSnapshot() {
    if (!terminal()) return;
    const auto session = terminal()->id();
    DialogApartment apartment;
    const auto save = [&]() -> HRESULT {
        if (FAILED(apartment.result)) return apartment.result;
        Microsoft::WRL::ComPtr<IFileSaveDialog> dialog;
        auto result = CoCreateInstance(__uuidof(FileSaveDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
        if (FAILED(result)) return result;
        constexpr COMDLG_FILTERSPEC type{L"Still snapshot (*.stillsnapshot)", L"*.stillsnapshot"};
        if (FAILED(result = dialog->SetFileTypes(1, &type)) ||
            FAILED(result = dialog->SetDefaultExtension(L"stillsnapshot")) ||
            FAILED(result = dialog->SetTitle(L"Save terminal snapshot")) ||
            FAILED(result = dialog->SetFileName(L"terminal")) ||
            FAILED(result = dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR |
                                               FOS_NOREADONLYRETURN)) ||
            FAILED(result = dialog->Show(window_))) return result;
        std::wstring path;
        if (FAILED(result = dialogPath(dialog.Get(), path))) return result;
        if (lifecycle_.retiring() || !terminal() || terminal()->id() != session) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        if (files_.writing()) return HRESULT_FROM_WIN32(ERROR_BUSY);
        return startSnapshotWrite(std::move(path), focus()->terminal.retain());
    };
    const auto result = save();
    if (result == HRESULT_FROM_WIN32(ERROR_BUSY))
        showNotice(window_, L"Still Terminal", L"A save is already in progress. Try again when it finishes.");
    else if (FAILED(result) && result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        showNotice(window_, L"Still Terminal", L"Could not save the terminal snapshot.");
}

template<class Work>
HRESULT WindowFileTasks::startRead(HWND window, Work work) {
    return startWindowFileJob(snapshotReads, window, FileTimer, snapshotRead_, std::move(work));
}

template<class Work>
HRESULT WindowFileTasks::startWrite(HWND window, Save kind, std::wstring path, Work work) {
    if (writing()) return HRESULT_FROM_WIN32(ERROR_BUSY);
    kind_ = kind;
    target_ = path;
    conflict_ = std::make_shared<std::atomic_bool>(false);
    approval_ = {};
    // Keep the staged file on the worker, including cleanup after a refused replacement.
    return startWindowFileJob(fileWrites, window, FileTimer, write_,
        [path = std::move(path), work = std::move(work), conflict = conflict_,
         answer = approval_.get_future()]() mutable {
            return work(path, [&] {
                conflict->store(true);
                try {
                    return answer.get();
                } catch (const std::future_error&) {
                    return false;
                }
            });
        });
}

bool WindowFileTasks::advance(std::vector<Terminal*>& loading) {
    bool completed = false;
    const auto started = std::chrono::steady_clock::now();
    while (!loading.empty()) {
        nextSnapshotRestore_ %= loading.size();
        if (loading[nextSnapshotRestore_]->loadSnapshotStep()) {
            ++nextSnapshotRestore_;
        } else {
            loading.erase(loading.begin() + nextSnapshotRestore_);
            completed = true;
        }
        if (std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(4)) break;
    }
    return completed;
}

HRESULT Window::startSnapshotWrite(std::wstring path, std::shared_ptr<Terminal> session) {
    return files_.startWrite(window_, Save::Snapshot, std::move(path),
        [session = std::move(session)](const auto& target, const auto& confirm) mutable -> HRESULT {
            auto snapshot = session->encodeSnapshot();
            session.reset();
            if (!snapshot) return HRESULT_FROM_WIN32(ERROR_NO_DATA);
            return commitTerminalDownload(target, snapshot->bytes, confirm);
        });
}

HRESULT Window::finishWrite() {
    try {
        return files_.takeWrite();
    } catch (...) {
        diagnoseException(DiagnosticOperation::Snapshot, 0);
        return E_FAIL;
    }
}

void Window::openTerminalSnapshot() {
    DialogApartment apartment;
    const auto open = [&]() -> HRESULT {
        if (FAILED(apartment.result)) return apartment.result;
        Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
        auto result = CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
        if (FAILED(result)) return result;
        constexpr COMDLG_FILTERSPEC type{L"Still snapshot (*.stillsnapshot)", L"*.stillsnapshot"};
        if (FAILED(result = dialog->SetFileTypes(1, &type)) ||
            FAILED(result = dialog->SetTitle(L"Open terminal snapshot")) ||
            FAILED(result = dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_NOCHANGEDIR)) ||
            FAILED(result = dialog->Show(window_))) return result;
        std::wstring path;
        if (FAILED(result = dialogPath(dialog.Get(), path))) return result;
        return startSnapshotRead(std::move(path));
    };
    const auto result = open();
    if (result == HRESULT_FROM_WIN32(ERROR_BUSY))
        showNotice(window_, L"Still Terminal", L"Another snapshot is still opening. Try again when it finishes.");
    else if (FAILED(result) && result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        showNotice(window_, L"Still Terminal", L"Could not open the terminal snapshot. Check its size and Still version.");
}

HRESULT Window::startSnapshotRead(std::wstring path) {
    if (lifecycle_.retiring()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
    if (!Terminal::hasCapacity()) return HRESULT_FROM_WIN32(ERROR_TOO_MANY_SESS);
    return files_.startRead(window_,
        [path = std::move(path), compressHistory = config_.scrollbackCompression]() -> SnapshotFile {
        Win32Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (!file) return {HRESULT_FROM_WIN32(GetLastError()), {}, {}};
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file.get(), &size)) return {HRESULT_FROM_WIN32(GetLastError()), {}, {}};
        if (size.QuadPart <= 0 || size.QuadPart > static_cast<LONGLONG>(Terminal::SnapshotFileLimit))
            return {HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE), {}, {}};
        auto buffer = Terminal::allocateSnapshotBuffer(static_cast<size_t>(size.QuadPart));
        if (!buffer) return {E_OUTOFMEMORY, {}, {}};
        auto& bytes = buffer->bytes;
        for (size_t offset = 0; offset < bytes.size();) {
            DWORD count = 0;
            if (!ReadFile(file.get(), bytes.data() + offset,
                          static_cast<DWORD>(std::min<size_t>(1024 * 1024, bytes.size() - offset)),
                          &count, nullptr)) return {HRESULT_FROM_WIN32(GetLastError()), {}, {}};
            if (!count) return {HRESULT_FROM_WIN32(ERROR_HANDLE_EOF), {}, {}};
            offset += count;
        }
        HRESULT status = S_OK;
        auto restore = Terminal::prepareSnapshot(std::move(*buffer), compressHistory, status);
        if (!restore) return {status, {}, {}};
        return {S_OK, path.substr(path.find_last_of(L"\\/") + 1), std::move(restore)};
    });
}

HRESULT Window::finishSnapshotRead() {
    try {
        auto file = files_.takeRead();
        if (FAILED(file.status)) return file.status;
        // Other tabs or windows may have filled the process session limit during the read.
        if (!Terminal::hasCapacity()) return HRESULT_FROM_WIN32(ERROR_TOO_MANY_SESS);
        auto root = pane(config_.directory, config_.shell);
        auto* leaf = root.get();
        auto& session = *leaf->terminal;
        if (!session.openSnapshot(std::move(file.restore), std::move(file.name)))
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        beginSessionSwitch();
        workspace_.add(std::move(root));
        layout();
        finishSessionSwitch();
        return S_OK;
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    } catch (...) {
        diagnoseException(DiagnosticOperation::Snapshot, 0);
        return E_FAIL;
    }
}

void Window::advanceFileTasks() {
    if (lifecycle_.retiring()) {
        files_.cancel();
        KillTimer(window_, FileTimer);
        return;
    }
    HRESULT opened = S_OK;
    if (files_.readReady())
        opened = finishSnapshotRead();

    std::vector<Terminal*> loading;
    for (auto& tab : workspace_.tabs())
        visitLeaves(*tab.root, [&](Pane& pane) {
            if (pane.terminal->snapshotLoading()) {
                tab.invalidateLabel();
                loading.push_back(pane.terminal.get());
            }
        });
    const bool changed = !loading.empty();
    const bool completed = files_.advance(loading);
    if (loading.empty() && files_.idle()) KillTimer(window_, FileTimer);
    if (completed) layout();
    if (changed) redraw();
    if (FAILED(opened)) {
        const auto* message = opened == E_OUTOFMEMORY
            ? L"Could not open the terminal snapshot. Close other snapshot tabs to free memory, then try again."
            : L"Could not open the terminal snapshot. Check its size and Still version.";
        showNotice(window_, L"Still Terminal", message);
        return;
    }
    if (!lifecycle_.retiring() && !lifecycle_.reviewing() && files_.writing()) advanceSave();
}

void Window::advanceSave() {
    const auto owner = window_;
    const auto kind = files_.kind();
    if (files_.needsApproval()) {
        const auto message = L"Replace the existing file?\r\n\r\n" + files_.target();
        const auto title = kind == Save::Snapshot ? L"Save terminal snapshot" :
                           kind == Save::Output ? L"Save terminal output" : L"Save terminal download";
        if (!lifecycle_.beginReview()) return;
        const bool replace = showNotice(owner, title, message.c_str(), L"&Replace");
        if (!ownsWindow(owner, this)) return;
        lifecycle_.endReview();
        files_.approve(replace);
    } else if (files_.writeReady()) {
        const auto written = finishWrite();
        if (FAILED(written) && written != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
            const auto message = kind == Save::Snapshot ? L"Could not save the terminal snapshot." :
                                 kind == Save::Output ? L"Could not save the requested terminal output." :
                                                        L"Could not save the terminal download.";
            showNotice(owner, L"Still Terminal", message);
            if (!ownsWindow(owner, this)) return;
        }
        if (terminal()) terminal()->notifyPendingDownload();
        if (files_.takeClose()) {
            lifecycle_.finishSave();
            if (SUCCEEDED(written)) closeWindowSessions();
        }
    } else if (files_.closeExpired()) {
        files_.cancelClose();
        lifecycle_.finishSave();
        if (!lifecycle_.beginReview()) return;
        const bool close = showNotice(owner, L"File still saving",
            L"Closing may interrupt the save. Cancel keeps this window open and lets the save continue.", L"Close &anyway");
        if (!ownsWindow(owner, this)) return;
        lifecycle_.endReview();
        if (close) closeWindowSessions(false);
    }
}

#ifdef STILL_WINDOW_TESTS
#include "window_files.inl"
#endif
}
