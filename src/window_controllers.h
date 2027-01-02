#pragma once

#include "workspace.h"
#include "config.h"
#include "png.h"
#include "snapshot_codec.h"
#include <array>
#include "clipboard.h"
#include "win32_resource.h"
#include <atomic>
#include <bitset>
#include <future>
#include <shobjidl.h>
#include <wrl/client.h>

namespace still {

class WindowInputController {
public:
    struct PressedKey {
        GhosttyKey key = GHOSTTY_KEY_UNIDENTIFIED;
        GhosttyMods mods = 0;
        uint32_t codepoint = 0;
        GhosttyKeyEventWin32 win32{};
    };

    struct TextKey {
        GhosttyKey physical = GHOSTTY_KEY_UNIDENTIFIED;
        GhosttyKeyAction action = GHOSTTY_KEY_ACTION_PRESS;
        GhosttyMods mods = 0;
        uint32_t base = 0;
        GhosttyKeyEventWin32 win32{};
        std::optional<size_t> slot;
    };
    const TextKey& textKeyState() const { return textKeyState_; }

    struct PointerGesture {
        size_t tabDrag = SIZE_MAX;
        POINT dragStart{};
        Pane* dividerDrag = nullptr;
        Pane* scrollbarPane = nullptr;
        double scrollbarGrab = 0;
        int scrollbarPage = 0;
        Pane* pointerPane = nullptr;
        std::wstring pressedLink;
        std::shared_ptr<const RasterImage> pressedImage;
        GhosttyMouseButton pointerButton = GHOSTTY_MOUSE_BUTTON_UNKNOWN;
        bool selectionDrag = false, selectionStarted = false, draggingTab = false;
        bool rectangleSelection = false;
        std::bitset<8> pointerButtons;
    };
    const PointerGesture& gesture() const { return gesture_; }

    auto captionHot() const { return captionHot_; }
    auto captionPressed() const { return captionPressed_; }
    auto hover() const { return hover_; }

    bool prepareKey(const MSG& message, GhosttyMods mods, bool repeat, Terminal* target);
    size_t decodeCharacter(wchar_t character, unsigned scan, unsigned& repeat, wchar_t (&text)[2]);
    bool shortcutHeld(WPARAM key) const { return key < shortcutKeys_.size() && shortcutKeys_[key]; }
    void trackShortcut(WPARAM key, bool held) {
        if (key < shortcutKeys_.size()) shortcutKeys_.set(key, held);
    }

    POINT hoverAt(POINT point) { return std::exchange(hover_, point); }
    bool hoverCaption(int index) { return std::exchange(captionHot_, index) != index; }
    void pressCaption(int index) { captionPressed_ = captionHot_ = index; }
    bool releaseCaption() { return std::exchange(captionPressed_, -1) >= 0; }
#ifdef STILL_WINDOW_TESTS
    void simulateCaption(int hot, int pressed) { captionHot_ = hot; captionPressed_ = pressed; }
#endif
    bool beginScrollbar(Pane& pane, POINT point, const RECT& thumb);
    bool endScrollbar() {
        gesture_.scrollbarPage = 0;
        return std::exchange(gesture_.scrollbarPane, nullptr) != nullptr;
    }
    UINT_PTR takeDoubleClick() { return std::exchange(doubleClickSession_, 0); }
    bool beginSelection(UINT_PTR session, UINT_PTR previousDoubleClick, POINT point,
                        GhosttyMouseButton button, GhosttyMods mods, bool doubleClick, bool appMouse);
    void startSelection() { gesture_.selectionStarted = true; }
    void holdButton(GhosttyMouseButton button) {
        gesture_.pointerButtons.set(button);
        gesture_.pointerButton = button;
    }
    void releaseButton(GhosttyMouseButton button) { gesture_.pointerButtons.reset(button); }
    void resumeHeldButton() {
        for (auto held : {GHOSTTY_MOUSE_BUTTON_LEFT, GHOSTTY_MOUSE_BUTTON_RIGHT, GHOSTTY_MOUSE_BUTTON_MIDDLE})
            if (gesture_.pointerButtons.test(held)) { gesture_.pointerButton = held; break; }
    }
    void beginTabDrag(size_t index, POINT point) {
        gesture_.tabDrag = index;
        gesture_.dragStart = point;
    }
    void trackTabDrag(POINT point) {
        if (std::abs(point.x - gesture_.dragStart.x) > GetSystemMetrics(SM_CXDRAG)) gesture_.draggingTab = true;
    }
    void moveTab(Workspace& workspace, size_t index) {
        workspace.moveTab(gesture_.tabDrag, index);
        gesture_.tabDrag = index;
    }
    void beginDividerDrag(Pane* pane) { gesture_.dividerDrag = pane; }
    void pressLink(Pane* pane, POINT point, std::wstring link) {
        gesture_.pressedLink = std::move(link);
        gesture_.pointerPane = pane;
        gesture_.dragStart = point;
    }
    std::wstring takeLink() { return std::exchange(gesture_.pressedLink, {}); }
    void pressPane(Pane* pane, GhosttyMouseButton button) {
        gesture_.pointerPane = pane;
        gesture_.pointerButton = button;
    }
    bool pressImage(std::shared_ptr<const RasterImage> image, POINT point) {
        gesture_.pressedImage = std::move(image);
        if (gesture_.pressedImage) gesture_.dragStart = point;
        return gesture_.pressedImage != nullptr;
    }
    void cancelImage() { gesture_.pressedImage.reset(); }
    void endDrag();
    int zoomSteps(int delta);
    int wheelSteps(UINT_PTR target, bool horizontal, GhosttyMods mod, int delta);
    UINT_PTR wheelTarget() const { return wheelTarget_; }
    int wheelRemainder() const { return wheelDelta_; }

    void pressKey(size_t slot, PressedKey key) { pressedKeys_[slot] = key; }
    GhosttyKey pressedKey(size_t slot) const { return pressedKeys_[slot].key; }
    PressedKey releaseKey(size_t slot) {
        if (textKeyState_.slot == slot) textKeyState_.slot.reset();
        return std::exchange(pressedKeys_[slot], {});
    }
    void releaseKeys(Terminal* current);
    bool composing() const { return imeComposing_; }
    UINT_PTR imeSession() const { return imeSession_; }
    void beginIme(UINT_PTR session) {
        imeComposing_ = true;
        imeSession_ = session;
        textKeyState_.slot.reset();
        highSurrogate_ = 0;
    }
    void endIme() {
        imeComposing_ = false;
        imeSession_ = 0;
    }
    bool cancelText() {
        textKeyState_.slot.reset();
        highSurrogate_ = 0;
        imeSession_ = 0;
        return std::exchange(imeComposing_, false);
    }

private:
    PointerGesture gesture_;
    TextKey textKeyState_;
    POINT hover_{-1, -1};
    UINT_PTR doubleClickSession_ = 0;
    DWORD doubleClickTime_ = 0;
    POINT doubleClickPoint_{};
    std::bitset<256> shortcutKeys_;
    wchar_t highSurrogate_ = 0;
    unsigned surrogateScan_ = 0, surrogateRepeat_ = 1;
    int captionHot_ = -1, captionPressed_ = -1;
    std::array<PressedKey, 768> pressedKeys_{};
    bool imeComposing_ = false;
    UINT_PTR imeSession_ = 0;
    int wheelDelta_ = 0, zoomWheelDelta_ = 0;
    UINT_PTR wheelTarget_ = 0;
    bool wheelHorizontal_ = false;
    GhosttyMods wheelMods_ = 0;
};

class ClipboardState {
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

class WindowFileTasks {
public:
    struct SnapshotFile {
        HRESULT status;
        std::wstring name;
        SnapshotCodec::PreparedSnapshot restore;
    };
    enum class Save { Snapshot, Output, Download };

    template<class Work> HRESULT startRead(HWND window, Work work);
    template<class Work> HRESULT startWrite(HWND window, Save kind, std::wstring path, Work work);
    SnapshotFile takeRead() { return snapshotRead_.get(); }
    HRESULT takeWrite() { return write_.get(); }
    Save kind() const { return kind_; }
    bool writing() const { return write_.valid(); }
    bool idle() const { return !snapshotRead_.valid() && !writing(); }
    bool readReady() const { return ready(snapshotRead_); }
    bool writeReady() const { return ready(write_); }
    bool needsApproval() const { return writing() && conflict_ && conflict_->load(); }
    const std::wstring& target() const { return target_; }
    void approve(bool replace) {
        conflict_.reset();
        approval_.set_value(replace);
    }
    bool deferClose() {
        if (!writing()) return false;
        if (!closeDeadline_) closeDeadline_ = GetTickCount64() + 5000;
        return true;
    }
    bool closeExpired() const { return closeDeadline_ && GetTickCount64() >= closeDeadline_; }
    void cancelClose() { closeDeadline_ = 0; }
    bool takeClose() { return !writing() && std::exchange(closeDeadline_, 0); }
    void cancel() {
        snapshotRead_ = {};
        write_ = {};
        approval_ = {}; // A worker awaiting consent sees a broken promise and discards its file.
        cancelClose();
    }
    bool advance(std::vector<Terminal*>& loading);

#ifdef STILL_WINDOW_TESTS
    void expireClose() { closeDeadline_ = 1; }
    auto& readForTest() { return snapshotRead_; }
    auto& writeForTest() { return write_; }
    bool closeDeferred() const { return closeDeadline_ != 0; }
#endif

private:
    template<class T>
    static bool ready(const std::future<T>& job) {
        return job.valid() && job.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }
    std::future<SnapshotFile> snapshotRead_;
    std::future<HRESULT> write_;
    std::shared_ptr<std::atomic_bool> conflict_;
    std::promise<bool> approval_;
    std::wstring target_;
    Save kind_ = Save::Snapshot;
    ULONGLONG closeDeadline_ = 0;
    size_t nextSnapshotRestore_ = 0;
};

class SearchBar {
public:
    SearchBar() = default;
    SearchBar(const SearchBar&) = delete;
    SearchBar& operator=(const SearchBar&) = delete;
    ~SearchBar() { if (searchFont_) DeleteObject(searchFont_); }
    enum class Action { Show, Hide, Reset, Next, Previous, Advance };
    enum class Change { None, Paint, Layout };
    Change apply(Action action, HWND owner, Terminal* session, POINT* copyCell, int height, const ChromePalette& palette);
    bool cycleFocus(HWND current, bool reverse);
    std::optional<LRESULT> paint(UINT message, WPARAM wparam, LPARAM lparam, const ChromePalette& palette) const;
    std::optional<Action> command(WPARAM wparam);
    void setFont(int height);
    int layout(RECT client, int top, UINT dpi);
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
    bool show(HWND owner, bool show, int height, const ChromePalette& palette);
    std::wstring query() const;
    std::optional<std::wstring> start(HWND owner, Terminal& session, bool reverse);
    std::optional<std::wstring> advance(HWND owner, Terminal& session);
    void cancel(HWND owner, Terminal* session);
    HWND searchInput_{}, searchNext_{}, searchClose_{};
    HFONT searchFont_{};
    RECT searchField_{}, searchResult_{};
    std::wstring searchStatus_;
    UINT_PTR pendingSession_ = 0;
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
