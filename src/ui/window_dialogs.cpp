#include "window.h"
#include "diagnostics.h"
#include "resource.h"

#include <commctrl.h>
#include <commdlg.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <utility>

namespace still {
namespace { constexpr size_t ClipboardTextLimit = 2 * 1024 * 1024; }

void Window::copy(bool commandOutput) {
    if (terminal()) {
        std::string html;
        const auto text = terminal()->copy(&html, commandOutput);
        if (!text.empty()) writeClipboard(window_, text, html);
    }
}

enum class ReviewAction { Paste, ClipboardRead, ClipboardWrite, Close, Notice };

struct ReviewDialog {
    ReviewDialog(const Config& config, float fontPoints)
        : font(config.font), points(fontPoints), theme(config), palette(theme, highContrastEnabled()) {}

    ~ReviewDialog() {
        const HGDIOBJ objects[]{headingFont, editorFont};
        for (auto object : objects) if (object) DeleteObject(object);
    }

    void setFonts(HWND dialog, UINT dpi) {
        LOGFONTW description{};
        description.lfHeight = -MulDiv(11, dpi, 72);
        description.lfWeight = FW_SEMIBOLD;
        wcscpy_s(description.lfFaceName, ChromeMetrics::textFace);
        auto title = CreateFontIndirectW(&description);
        if (title) {
            SendDlgItemMessageW(dialog, IDC_REVIEW_HEADING, WM_SETFONT, reinterpret_cast<WPARAM>(title), TRUE);
            if (headingFont) DeleteObject(headingFont);
            headingFont = title;
        }
        if (const auto edit = GetDlgItem(dialog, IDC_PASTE_TEXT)) {
            description.lfHeight = -static_cast<LONG>(std::lround(points * dpi / 72.f));
            description.lfWeight = FW_NORMAL;
            wcsncpy_s(description.lfFaceName, font.c_str(), _TRUNCATE);
            if (const auto editor = CreateFontIndirectW(&description)) {
                SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(editor), TRUE);
                if (editorFont) DeleteObject(editorFont);
                editorFont = editor;
            }
        }
    }

    std::wstring text, font;
    ReviewAction action = ReviewAction::Paste;
    const wchar_t* heading = nullptr;
    const wchar_t* note = nullptr;
    const wchar_t* acceptLabel = nullptr;
    bool conflict = false;
    float points;
    ThemeColors theme;
    ChromePalette palette;
    HFONT headingFont{}, editorFont{};
};

namespace {
void centerReviewDialog(HWND dialog) {
    const auto owner = GetWindow(dialog, GW_OWNER);
    RECT area{}, bounds{};
    if (!owner || !GetClientRect(owner, &area) || IsRectEmpty(&area) || !GetWindowRect(dialog, &bounds)) return;
    MapWindowPoints(owner, nullptr, reinterpret_cast<POINT*>(&area), 2);
    const LONG width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
    LONG x = area.left + (area.right - area.left - width) / 2;
    LONG y = area.top + (area.bottom - area.top - height) / 2;
    MONITORINFO monitor{sizeof(monitor)};
    if (GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor)) {
        const auto& work = monitor.rcWork;
        x = std::clamp(x, work.left, std::max(work.left, work.right - width));
        y = std::clamp(y, work.top, std::max(work.top, work.bottom - height));
    }
    SetWindowPos(dialog, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

LRESULT CALLBACK pasteEditorProcedure(HWND edit, UINT message, WPARAM wparam, LPARAM lparam,
                                      UINT_PTR id, DWORD_PTR) {
    if (message == WM_KEYDOWN && wparam == VK_RETURN && GetKeyState(VK_CONTROL) < 0 &&
        GetKeyState(VK_MENU) >= 0 && GetKeyState(VK_SHIFT) >= 0) {
        SendMessageW(GetParent(edit), WM_COMMAND, IDC_REVIEW_ACCEPT, 0);
        return 0;
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(edit, pasteEditorProcedure, id);
    return DefSubclassProc(edit, message, wparam, lparam);
}

LRESULT CALLBACK closeReviewButtonProcedure(HWND button, UINT message, WPARAM wparam, LPARAM lparam,
                                          UINT_PTR id, DWORD_PTR) {
    if (message == WM_GETDLGCODE && lparam) {
        const auto& key = *reinterpret_cast<const MSG*>(lparam);
        if (key.message == WM_KEYDOWN && key.wParam == VK_RETURN) return DLGC_WANTMESSAGE;
    }
    if (message == WM_KEYDOWN && wparam == VK_RETURN) {
        SendMessageW(button, BM_CLICK, 0, 0);
        return 0;
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(button, closeReviewButtonProcedure, id);
    return DefSubclassProc(button, message, wparam, lparam);
}
}

INT_PTR CALLBACK reviewDialog(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) try {
    if (message == WM_INITDIALOG) {
        auto& review = *reinterpret_cast<ReviewDialog*>(lparam);
        SetWindowLongPtrW(dialog, DWLP_USER, lparam);
        if (review.action == ReviewAction::Close || review.action == ReviewAction::Notice) {
            SetDlgItemTextW(dialog, IDC_REVIEW_HEADING, review.heading);
            if (review.action == ReviewAction::Notice) {
                if (const auto alternative = GetDlgItem(dialog, IDNO)) {
                    if (review.conflict) {
                        styleChromeButton(alternative);
                        SetWindowSubclass(alternative, closeReviewButtonProcedure, 1, 0);
                    } else {
                        ShowWindow(alternative, SW_HIDE);
                        if (review.acceptLabel) {
                            RECT slot{};
                            GetWindowRect(alternative, &slot);
                            MapWindowPoints(nullptr, dialog, reinterpret_cast<POINT*>(&slot), 2);
                            MoveWindow(GetDlgItem(dialog, IDCANCEL), slot.left, slot.top,
                                       slot.right - slot.left, slot.bottom - slot.top, FALSE);
                        }
                    }
                    styleChromeEdit(GetDlgItem(dialog, IDC_REVIEW_NOTE), review.palette);
                    styleChromeScroll(GetDlgItem(dialog, IDC_REVIEW_NOTE), review.palette);
                }
                SetDlgItemTextW(dialog, IDC_REVIEW_NOTE, review.note);
                if (review.acceptLabel) SetDlgItemTextW(dialog, IDC_REVIEW_ACCEPT, review.acceptLabel);
                else ShowWindow(GetDlgItem(dialog, IDCANCEL), SW_HIDE);
            }
        } else if (review.action != ReviewAction::Paste) {
            const bool reading = review.action == ReviewAction::ClipboardRead;
            SetDlgItemTextW(dialog, IDC_REVIEW_HEADING, reading ? L"Allow clipboard read?" : L"Allow clipboard write?");
            SetDlgItemTextW(dialog, IDC_REVIEW_NOTE, reading
                ? L"The program in this pane will receive the full clipboard text."
                : L"The text below will replace the entire Windows clipboard.");
            SetDlgItemTextW(dialog, IDC_REVIEW_ACCEPT, L"&Allow once");
            SetDlgItemTextW(dialog, IDCANCEL, L"&Deny");
        }
        wchar_t title[64]{};
        GetDlgItemTextW(dialog, IDC_REVIEW_HEADING, title, 64);
        SetWindowTextW(dialog, title);
        SetPropW(dialog, ThemeListener, dialog);
        centerReviewDialog(dialog);
        review.setFonts(dialog, GetDpiForWindow(dialog));
        styleChromeLabel(GetDlgItem(dialog, IDC_REVIEW_HEADING));
        if (!GetDlgItem(dialog, IDNO)) styleChromeLabel(GetDlgItem(dialog, IDC_REVIEW_NOTE));
        styleChromeButton(GetDlgItem(dialog, IDCANCEL));
        styleChromeButton(GetDlgItem(dialog, IDC_REVIEW_ACCEPT));
        const auto edit = GetDlgItem(dialog, IDC_PASTE_TEXT);
        if (!edit) {
            const int defaultButton = review.action == ReviewAction::Notice && !review.acceptLabel
                ? IDC_REVIEW_ACCEPT : IDCANCEL;
            SendMessageW(dialog, DM_SETDEFID, defaultButton, 0);
            SetWindowSubclass(GetDlgItem(dialog, IDCANCEL), closeReviewButtonProcedure, 1, 0);
            SetWindowSubclass(GetDlgItem(dialog, IDC_REVIEW_ACCEPT), closeReviewButtonProcedure, 1, 0);
            SetFocus(GetDlgItem(dialog, defaultButton));
            return FALSE;
        }
        if (review.action != ReviewAction::Paste) SendMessageW(edit, EM_SETREADONLY, TRUE, 0);
        else SetWindowSubclass(edit, pasteEditorProcedure, 1, 0);
        styleChromeEdit(edit, review.palette);
        styleChromeScroll(edit, review.palette);
        SendMessageW(edit, EM_SETLIMITTEXT, std::max(ClipboardTextLimit, review.text.size()), 0);
        if (!SetWindowTextW(edit, review.text.c_str()) ||
            static_cast<size_t>(GetWindowTextLengthW(edit)) != review.text.size()) {
            EndDialog(dialog, -1);
            return TRUE;
        }
        SendMessageW(edit, EM_SETSEL, 0, 0);
        SetFocus(review.action == ReviewAction::Paste ? edit : GetDlgItem(dialog, IDCANCEL));
        return FALSE;
    }
    auto* review = reinterpret_cast<ReviewDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!review) return FALSE;

    const bool details = GetDlgItem(dialog, IDNO) != nullptr;
    const auto edit = GetDlgItem(dialog, details ? IDC_REVIEW_NOTE : IDC_PASTE_TEXT);
    switch (message) {
    case WM_NCDESTROY:
        RemovePropW(dialog, ThemeListener);
        break;
    case ThemeChanged:
        if (const auto config = activeConfig(dialog)) review->theme = *config;
        [[fallthrough]];
    case WM_SETTINGCHANGE: case WM_SYSCOLORCHANGE: case WM_THEMECHANGED:
        review->palette = ChromePalette(review->theme, highContrastEnabled());
        RedrawWindow(dialog, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
        break;
    case WM_ERASEBKGND: {
        const auto dc = reinterpret_cast<HDC>(wparam);
        const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        RECT rect{};
        GetClientRect(dialog, &rect);
        SetDCBrushColor(dc, winColor(review->palette.panel));
        FillRect(dc, &rect, brush);
        SetDCBrushColor(dc, winColor(review->palette.edge));
        FrameRect(dc, &rect, brush);
        if (!edit) return TRUE;
        GetWindowRect(edit, &rect);
        MapWindowPoints(nullptr, dialog, reinterpret_cast<POINT*>(&rect), 2);
        const int inset = pixels(7, GetDpiForWindow(dialog));
        InflateRect(&rect, inset, inset);
        const auto colors = review->palette.editor(IsWindowEnabled(edit) != FALSE, false, GetFocus() == edit);
        const auto saved = SaveDC(dc);
        SelectObject(dc, brush);
        SelectObject(dc, GetStockObject(DC_PEN));
        SetDCBrushColor(dc, winColor(colors.fill));
        SetDCPenColor(dc, winColor(colors.edge));
        const int diameter = pixels(2 * ChromeMetrics::fieldRadius, GetDpiForWindow(dialog));
        RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, diameter, diameter);
        RestoreDC(dc, saved);
        return TRUE;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        const auto dc = reinterpret_cast<HDC>(wparam);
        const bool editing = reinterpret_cast<HWND>(lparam) == edit;
        const bool note = !editing && GetDlgCtrlID(reinterpret_cast<HWND>(lparam)) == IDC_REVIEW_NOTE;
        SetTextColor(dc, winColor(note ? review->palette.muted : review->palette.ink));
        SetBkMode(dc, editing ? OPAQUE : TRANSPARENT);
        const auto surface = winColor(editing ? review->palette.editor(IsWindowEnabled(edit) != FALSE, false,
                                                                      GetFocus() == edit).fill : review->palette.panel);
        SetBkColor(dc, surface);
        SetDCBrushColor(dc, surface);
        return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
    }
    case WM_COMMAND:
        if (review->conflict && LOWORD(wparam) == IDNO) {
            EndDialog(dialog, IDNO);
            return TRUE;
        }
        if (edit && reinterpret_cast<HWND>(lparam) == edit &&
            (HIWORD(wparam) == EN_SETFOCUS || HIWORD(wparam) == EN_KILLFOCUS)) {
            RECT area{};
            GetWindowRect(edit, &area);
            MapWindowPoints(nullptr, dialog, reinterpret_cast<POINT*>(&area), 2);
            const int inset = pixels(7, GetDpiForWindow(dialog));
            InflateRect(&area, inset, inset);
            InvalidateRect(dialog, &area, TRUE);
            RedrawWindow(edit, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME);
            return TRUE;
        }
        break;
    case WM_DRAWITEM:
        drawDialogButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lparam), review->palette, wparam == IDC_REVIEW_ACCEPT);
        return TRUE;
    case WM_DPICHANGED:
        review->setFonts(dialog, HIWORD(wparam));
        break;
    case WM_NCHITTEST: {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(dialog, &point);
        const int dragHeight = edit ? 42 : 36;
        if (point.y >= 0 && point.y < pixels(dragHeight, GetDpiForWindow(dialog))) {
            SetWindowLongPtrW(dialog, DWLP_MSGRESULT, HTCAPTION);
            return TRUE;
        }
        break;
    }
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wparam) == IDCANCEL)) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (message != WM_COMMAND || LOWORD(wparam) != IDC_REVIEW_ACCEPT) return FALSE;
    if (review->action != ReviewAction::Paste) {
        EndDialog(dialog, IDOK);
        return TRUE;
    }
    if (!edit) {
        EndDialog(dialog, -1);
        return TRUE;
    }

    const auto length = GetWindowTextLengthW(edit);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    if (GetWindowTextW(edit, text.data(), length + 1) != length) {
        EndDialog(dialog, -1);
        return TRUE;
    }
    text.resize(length);
    review->text = std::move(text);
    EndDialog(dialog, IDOK);
    return TRUE;
} catch (...) {
    EndDialog(dialog, -1);
    return TRUE;
}

static bool showReview(HWND owner, std::wstring_view text, const Config& config, float points, ReviewAction action,
                       std::wstring* edited = nullptr) {
    ReviewDialog review(config, points);
    review.action = action;
    auto& draft = review.text;
    draft.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'\r' || text[i] == L'\n') {
            if (text[i] == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n') ++i;
            draft += L"\r\n";
        } else {
            draft += text[i];
        }
    }
    const auto result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_PASTE_REVIEW), owner, reviewDialog,
                                        reinterpret_cast<LPARAM>(&review));
    if (result == -1 && action == ReviewAction::Paste) {
        showNotice(owner, L"Paste failed", L"Could not open the paste editor.");
    }
    if (action != ReviewAction::Paste) return result == IDOK;
    if (result != IDOK || draft.empty()) return false;
    *edited = std::move(draft);
    return true;
}

bool reviewPaste(HWND owner, std::wstring& text, const Config& config, float points) {
    return showReview(owner, text, config, points, ReviewAction::Paste, &text);
}

static INT_PTR noticeDialog(HWND owner, const wchar_t* heading, const wchar_t* message,
                            const wchar_t* action, bool conflict) {
    const auto* current = activeConfig(owner);
    std::wstring error;
    const auto config = owner ? Window::settingsConfig(owner).value_or(current ? *current : Config{})
                              : readStartupConfig(error);
    ReviewDialog review(config, config.points);
    review.action = ReviewAction::Notice;
    review.heading = heading;
    review.note = message;
    review.acceptLabel = action;
    review.conflict = conflict;
    const bool details = conflict || wcslen(message) > 110 || wcschr(message, L'\n');
    return DialogBoxParamW(instance, MAKEINTRESOURCEW(details ? IDD_DETAILS : IDD_NOTICE),
                           owner, reviewDialog, reinterpret_cast<LPARAM>(&review));
}

INT_PTR reviewSettingsConflict(HWND owner, const wchar_t* description) {
    return noticeDialog(owner, L"Settings changed on disk", description, L"&Keep my edit", true);
}

bool showNotice(HWND owner, const wchar_t* heading, const wchar_t* message, const wchar_t* action) {
    const auto result = noticeDialog(owner, heading, message, action, false);
    if (result == -1) {
        OutputDebugStringW(heading);
        OutputDebugStringW(message);
    }
    return result == IDOK;
}

bool Window::reviewClose(const wchar_t* heading) {
    const auto owner = window_;
    ReviewDialog review(config_, points_);
    review.action = ReviewAction::Close;
    review.heading = heading;
    if (!lifecycle_.beginReview()) return false;
    const auto result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_CLOSE_REVIEW), owner, reviewDialog,
                                        reinterpret_cast<LPARAM>(&review));
    if (reinterpret_cast<Window*>(GetWindowLongPtrW(owner, GWLP_USERDATA)) != this) return false;
    lifecycle_.endReview();
    return result == IDOK;
}

bool Window::ownsWindow(HWND owner, const Window* expected) {
    return reinterpret_cast<Window*>(GetWindowLongPtrW(owner, GWLP_USERDATA)) == expected && !expected->lifecycle_.retiring();
}

Terminal* WindowClipboardController::focusedSession(UINT_PTR id) {
    if (GetForegroundWindow() != owner_.handle || GetFocus() != owner_.handle) return nullptr;
    auto* current = terminal();
    return current && current->id() == id && !current->finished() ? current : nullptr;
}

bool WindowClipboardController::reviewClipboard(std::wstring_view text, bool reading) {
    const auto owner = owner_.handle;
    clipboard_.setReviewing(true);
    bool allowed = false;
    try {
        allowed = showReview(owner, text, config_, points_,
                             reading ? ReviewAction::ClipboardRead : ReviewAction::ClipboardWrite);
    } catch (...) {
        diagnoseException(DiagnosticOperation::WindowMessage);
    }
    if (!alive()) return false;
    clipboard_.setReviewing(false);
    return allowed;
}

void WindowClipboardController::paste() {
    if (auto* requester = terminal(); requester && !requester->readOnly()) startClipboardRead(*requester);
}

void WindowClipboardController::startClipboardRead(Terminal& requester, std::optional<ClipboardPolicy> policy) {
    if (!clipboard_.canStart(policy)) return;
    const auto sequence = GetClipboardSequenceNumber();
    std::shared_ptr<ClipboardReadRequest> request;
    try {
        request = readClipboardAsync(policy ? OscClipboardTextLimit : ClipboardTextLimit,
                                     !policy && requester.usesKittyPasteEvents(), sequence);
    } catch (...) {
        diagnoseException(DiagnosticOperation::WindowMessage, requester.id());
        if (policy) requester.replyClipboardRead();
        else showPasteResult(PasteResult::ClipboardUnavailable);
        return;
    }
    if (!request && policy) {
        requester.replyClipboardRead();
        return;
    }
    const auto deadline = GetTickCount64() + ClipboardReadTimeoutMs;
    const bool fallback = !SetTimer(owner_.handle, ClipboardTimer, 20, nullptr);
    clipboard_.start(PendingClipboardRead{std::move(request), policy, requester.id(), deadline, fallback, sequence});
    fallback_ |= fallback;
}

void WindowClipboardController::replyClipboardRead(UINT_PTR session, std::wstring_view text) {
    for (const auto& tab : workspace_.tabs()) {
        if (auto* requester = findSession(*tab.root, session)) {
            if (!requester->finished()) requester->replyClipboardRead(text);
            return;
        }
    }
}

void WindowClipboardController::handleClipboardRequests(Terminal& requester, bool foreground) {
    const auto owner = owner_.handle;
    const auto session = requester.id();
    const bool canReview = foreground && GetFocus() == owner && !clipboard_.reviewing();
    if (const auto policy = requester.takeClipboardRead()) {
        if ((canReview || policy == ClipboardPolicy::Allow) && !clipboard_.pending()) startClipboardRead(requester, policy);
        else requester.replyClipboardRead();
    }
    const auto write = requester.takeClipboardWrite();
    if (!write) return;
    if (write->policy == ClipboardPolicy::Ask &&
        (!canReview || clipboard_.pending() || !reviewClipboard(write->text, false) ||
         !focusedSession(session))) return;
    if (!writeClipboard(owner, write->text)) {
        diagnose(DiagnosticOperation::WindowMessage, DiagnosticDomain::Win32, GetLastError(), session,
                 L"Could not commit the terminal clipboard write.");
        MessageBeep(MB_ICONWARNING);
    }
}

WindowClipboardController::PendingClipboardRead WindowClipboardController::takeClipboardRead() {
    KillTimer(owner_.handle, ClipboardTimer);
    return clipboard_.take();
}

void WindowClipboardController::cancelPaste() {
    if (!clipboard_.shouldCancel(lifecycle_.retiring())) return;
    const auto pending = takeClipboardRead();
    if (pending.policy && !lifecycle_.retiring()) replyClipboardRead(pending.session);
}

void WindowClipboardController::completePaste() {
    if (!clipboard_.pending()) return;
    auto* requester = focusedSession(clipboard_.pending()->session);
    if (clipboard_.pending()->policy != ClipboardPolicy::Allow && !requester) {
        cancelPaste();
        return;
    }
    if (!clipboard_.pending()->request) {
        // A user paste can wait briefly for the previous worker without starting a second read.
        auto failure = PasteResult::ClipboardBusy;
        if (clipboard_.pending()->sequence != GetClipboardSequenceNumber()) {
            failure = PasteResult::ClipboardUnavailable;
        } else if (GetTickCount64() < clipboard_.pending()->deadline) {
            try {
                clipboard_.attach(readClipboardAsync(ClipboardTextLimit, requester->usesKittyPasteEvents(),
                                                             clipboard_.pending()->sequence));
                if (!clipboard_.pending()->request) return;
            } catch (...) {
                diagnoseException(DiagnosticOperation::WindowMessage, requester->id());
                failure = PasteResult::ClipboardUnavailable;
            }
        }
        if (!clipboard_.pending()->request) {
            takeClipboardRead();
            showPasteResult(failure);
            return;
        }
    }
    const auto completed = clipboard_.pending()->request->completedAt.load();
    if (!completed && GetTickCount64() < clipboard_.pending()->deadline) return;
    const auto pending = takeClipboardRead();
    auto& request = *pending.request;
    const auto owner = owner_.handle;
    const bool timely = completed && completed <= pending.deadline;
    if (!timely) diagnose(DiagnosticOperation::WindowMessage, DiagnosticDomain::Win32, ERROR_TIMEOUT,
                          pending.session, L"Clipboard read timed out");
    const auto currentSequence = [&] { return request.sequence == GetClipboardSequenceNumber(); };
    if (pending.policy) {
        const bool available = timely && request.result == ClipboardRead::Success && currentSequence();
        const bool allowBackground = pending.policy == ClipboardPolicy::Allow;
        const bool allowed = available && (allowBackground || reviewClipboard(request.text, true));
        if (alive()) {
            const bool canReply = allowBackground || focusedSession(pending.session);
            replyClipboardRead(pending.session, allowed && canReply && currentSequence()
                ? std::wstring_view(request.text) : std::wstring_view{});
        }
        return;
    }
    if (!timely) {
        showPasteResult(PasteResult::ClipboardTimeout);
        return;
    }
    if (!currentSequence()) {
        showPasteResult(PasteResult::ClipboardUnavailable);
        return;
    }
    auto result = terminal()->pasteClipboard(request);
    if (result == PasteResult::NeedsConfirmation) {
        if (!reviewPaste(owner, request.text, config_, points_) || !alive()) return;
        requester = focusedSession(pending.session);
        if (!requester) return;
        result = requester->paste(request.text, true);
    }
    showPasteResult(result);
}

void WindowClipboardController::showPasteResult(PasteResult result) {
    const wchar_t* message = L"The terminal could not accept the paste.";
    switch (result) {
    case PasteResult::Queued:
        return;
    case PasteResult::QueueFull:
        message = L"The text does not fit in the terminal input queue. Try a smaller paste or wait for the shell to catch up.";
        break;
    case PasteResult::ClipboardBusy:
        message = L"The clipboard is busy. Try again when the app providing it is ready.";
        break;
    case PasteResult::ClipboardTimeout:
        message = L"The app providing the clipboard data did not respond in time. Try again when it is ready.";
        break;
    case PasteResult::ClipboardUnavailable:
        message = L"The clipboard has no readable text or supported image.";
        break;
    case PasteResult::ClipboardTooLarge:
        message = L"The clipboard text exceeds the paste size limit. Copy a smaller selection.";
        break;
    default:
        break;
    }
    showNotice(owner_.handle, L"Paste failed", message);
}

bool WindowClipboardController::insertInput(Terminal& requester) {
    auto text = requester.commandInput();
    if (text.empty() || !requester.atShellPrompt()) return true;
    const auto session = requester.id();
    auto result = requester.paste(text, false);
    if (result == PasteResult::NeedsConfirmation) {
        if (!reviewPaste(owner_.handle, text, config_, points_) || !alive()) return false;
        auto* target = focusedSession(session);
        if (!target || !target->atShellPrompt()) return false;
        result = target->paste(text, true);
    }
    showPasteResult(result);
    return true;
}

bool Window::locateBash() {
    std::wstring path(32768, L'\0');
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = window_;
    dialog.lpstrFile = path.data();
    dialog.nMaxFile = static_cast<DWORD>(path.size());
    dialog.lpstrTitle = L"Locate Git for Windows bin\\bash.exe";
    dialog.lpstrFilter = L"Git Bash (bash.exe)\0bash.exe\0";
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&dialog) || lifecycle_.retiring()) return false;
    path.resize(std::wcslen(path.c_str()));
    const auto name = std::wstring_view(path).substr(path.find_last_of(L"/\\") + 1);
    if (_wcsicmp(name.data(), L"bash.exe") || !isWindowsExecutable(path)) {
        showNotice(window_, L"Git Bash", L"Select a valid bin\\bash.exe from Git for Windows.");
        return false;
    }
    config_.bash = path;
    if (!saveBashPath(path))
        showNotice(window_, L"Git Bash", L"The path will be used in this window. The settings file could not be written.");
    return true;
}


}
