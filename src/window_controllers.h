#pragma once

#include "workspace.h"
#include "clipboard.h"
#include "win32_resource.h"
#include <bitset>
#include <future>
#include <shobjidl.h>
#include <wrl/client.h>

namespace still {

struct WindowInputController {
    size_t tabDrag_ = SIZE_MAX;
    POINT dragStart_{}, hover_{-1, -1};
    Pane* dividerDrag_ = nullptr;
    Pane* scrollbarPane_ = nullptr;
    double scrollbarGrab_ = 0;
    int scrollbarPage_ = 0;
    Pane* pointerPane_ = nullptr;
    std::wstring pressedLink_;
    std::shared_ptr<const RasterImage> pressedImage_;
    GhosttyMouseButton pointerButton_ = GHOSTTY_MOUSE_BUTTON_UNKNOWN;
    bool selectionDrag_ = false, selectionStarted_ = false, draggingTab_ = false;
    bool rectangleSelection_ = false;
    UINT_PTR doubleClickSession_ = 0;
    DWORD doubleClickTime_ = 0;
    POINT doubleClickPoint_{};
    std::bitset<256> shortcutKeys_;
    wchar_t highSurrogate_ = 0;
    unsigned surrogateScan_ = 0, surrogateRepeat_ = 1;
    std::bitset<8> pointerButtons_;
    int captionHot_ = -1, captionPressed_ = -1;
    GhosttyKey textPhysical_ = GHOSTTY_KEY_UNIDENTIFIED;
    GhosttyKeyAction textAction_ = GHOSTTY_KEY_ACTION_PRESS;
    GhosttyMods textMods_ = 0;
    uint32_t textBase_ = 0;
    GhosttyKeyEventWin32 textWin32_{};
    struct PressedKey {
        GhosttyKey key = GHOSTTY_KEY_UNIDENTIFIED;
        GhosttyMods mods = 0;
        uint32_t codepoint = 0;
        GhosttyKeyEventWin32 win32{};
    };
    std::optional<size_t> pendingTextKey_;

    void endDrag();
    int zoomSteps(int delta);
    int wheelSteps(UINT_PTR target, bool horizontal, GhosttyMods mod, int delta);
    UINT_PTR wheelTarget() const { return wheelTarget_; }
    int wheelRemainder() const { return wheelDelta_; }

    void pressKey(size_t slot, PressedKey key) { pressedKeys_[slot] = key; }
    GhosttyKey pressedKey(size_t slot) const { return pressedKeys_[slot].key; }
    PressedKey releaseKey(size_t slot) {
        if (pendingTextKey_ == slot) pendingTextKey_.reset();
        return std::exchange(pressedKeys_[slot], {});
    }
    void releaseKeys(Terminal* current);
    bool composing() const { return imeComposing_; }
    UINT_PTR imeSession() const { return imeSession_; }
    void beginIme(UINT_PTR session) {
        imeComposing_ = true;
        imeSession_ = session;
        pendingTextKey_.reset();
        highSurrogate_ = 0;
    }
    void endIme() {
        imeComposing_ = false;
        imeSession_ = 0;
    }
    bool cancelText() {
        pendingTextKey_.reset();
        highSurrogate_ = 0;
        imeSession_ = 0;
        return std::exchange(imeComposing_, false);
    }

private:
    std::array<PressedKey, 768> pressedKeys_{};
    bool imeComposing_ = false;
    UINT_PTR imeSession_ = 0;
    int wheelDelta_ = 0, zoomWheelDelta_ = 0;
    UINT_PTR wheelTarget_ = 0;
    bool wheelHorizontal_ = false;
    GhosttyMods wheelMods_ = 0;
};

class WindowClipboardController {
public:
    struct PendingClipboardRead {
        std::shared_ptr<ClipboardReadRequest> request;
        std::optional<ClipboardPolicy> policy;
        UINT_PTR session;
        ULONGLONG deadline;
        bool timerFallback;
        DWORD sequence = 0;
    };
    bool timerFallback() const { return read_ && read_->timerFallback; }
    bool canStart(std::optional<ClipboardPolicy> policy) const {
        return !read_ && (!reviewing_ || policy == ClipboardPolicy::Allow);
    }
    bool shouldCancel(bool closing) const {
        return read_ && (closing || read_->policy != ClipboardPolicy::Allow);
    }
    bool reviewing() const { return reviewing_; }
    void setReviewing(bool active) { reviewing_ = active; }
    const PendingClipboardRead* pending() const { return read_ ? &*read_ : nullptr; }
    void start(PendingClipboardRead read) { read_.emplace(std::move(read)); }
    void attach(std::shared_ptr<ClipboardReadRequest> request) { read_->request = std::move(request); }
    PendingClipboardRead take() {
        auto pending = std::move(*read_);
        read_.reset();
        return pending;
    }

private:
    std::optional<PendingClipboardRead> read_;
    bool reviewing_ = false;
};

class WindowSnapshotTasks {
public:
    struct SnapshotFile {
        HRESULT status;
        std::wstring name;
        Terminal::PreparedSnapshot restore;
    };
    struct SnapshotWrite {
        HRESULT status;
        std::wstring target;
        std::unique_ptr<StagedFile> staged;
    };

    template<class Work> HRESULT startRead(HWND window, Work work);
    template<class Work> HRESULT startWrite(HWND window, Work work);
    SnapshotFile takeRead() { return snapshotRead_.get(); }
    SnapshotWrite takeWrite() { return snapshotWrite_.get(); }
    bool writing() const { return snapshotWrite_.valid(); }
    bool idle() const { return !snapshotRead_.valid() && !writing(); }
    bool readReady() const { return ready(snapshotRead_); }
    bool writeReady() const { return ready(snapshotWrite_); }
    bool deferClose() {
        if (!writing()) return false;
        return closeAfterSnapshotWrite_ = true;
    }
    bool takeClose() { return !writing() && std::exchange(closeAfterSnapshotWrite_, false); }
    void cancel() { snapshotRead_ = {}; snapshotWrite_ = {}; }
    bool advance(std::vector<Terminal*>& loading);

#ifdef STILL_WINDOW_TESTS
    auto& readForTest() { return snapshotRead_; }
    auto& writeForTest() { return snapshotWrite_; }
    bool closeDeferred() const { return closeAfterSnapshotWrite_; }
#endif

private:
    template<class T>
    static bool ready(const std::future<T>& job) {
        return job.valid() && job.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }
    std::future<SnapshotFile> snapshotRead_;
    std::future<SnapshotWrite> snapshotWrite_;
    bool closeAfterSnapshotWrite_ = false;
    size_t nextSnapshotRestore_ = 0;
};

class SearchBar {
public:
    ~SearchBar() { if (searchFont_) DeleteObject(searchFont_); }
    bool show(HWND owner, bool show, int height);
    void setFont(int height);
    int layout(RECT client, int top, UINT dpi);
    std::wstring query() const;
    void clear() { searchStatus_.clear(); }
    void showResult(std::optional<std::wstring> result) {
        searchStatus_ = result ? std::move(*result) : L"Searching…";
    }
    bool visible() const { return searchInput_ && IsWindowVisible(searchInput_); }
    HWND input() const { return searchInput_; }
    HWND next() const { return searchNext_; }
    HWND closeButton() const { return searchClose_; }
    RECT field() const { return searchField_; }
    RECT result() const { return searchResult_; }
    const std::wstring& status() const { return searchStatus_; }
#ifdef STILL_WINDOW_TESTS
    HFONT font() const { return searchFont_; }
#endif

private:
    HWND searchInput_{}, searchNext_{}, searchClose_{};
    HFONT searchFont_{};
    RECT searchField_{}, searchResult_{};
    std::wstring searchStatus_;
};

class TaskbarController {
public:
    void listen() { taskbarButtonCreated_ = RegisterWindowMessageW(L"TaskbarButtonCreated"); }
    bool created(UINT message) const { return taskbarButtonCreated_ && message == taskbarButtonCreated_; }
    bool connect();
    void update(HWND owner, TerminalProgress progress);
#ifdef STILL_WINDOW_TESTS
    auto replace(Microsoft::WRL::ComPtr<ITaskbarList3> taskbar) {
        taskbarProgress_.reset();
        return std::exchange(taskbar_, std::move(taskbar));
    }
#endif

private:
    Microsoft::WRL::ComPtr<ITaskbarList3> taskbar_;
    std::optional<TerminalProgress> taskbarProgress_;
    UINT taskbarButtonCreated_ = 0;
};

}
