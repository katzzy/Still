#include "window.h"
#include "diagnostics.h"
#include "resource.h"

#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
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
        : font(config.font), points(fontPoints), background(config.chromeBackground), foreground(config.chromeForeground) {
        highContrast = highContrastEnabled();
        surface = CreateSolidBrush(color(4, COLOR_WINDOW));
        field = CreateSolidBrush(color(0, COLOR_WINDOW));
        border = CreateSolidBrush(color(23, COLOR_WINDOWTEXT));
    }

    ~ReviewDialog() {
        const HGDIOBJ objects[]{surface, field, border, headingFont, editorFont};
        for (auto object : objects) if (object) DeleteObject(object);
    }

    COLORREF color(unsigned amount, int systemColor) const {
        return highContrast ? GetSysColor(systemColor) : winColor(blend(background, foreground, amount));
    }

    void setFonts(HWND dialog, UINT dpi) {
        LOGFONTW description{};
        description.lfHeight = -MulDiv(11, dpi, 72);
        description.lfWeight = FW_SEMIBOLD;
        wcscpy_s(description.lfFaceName, L"Segoe UI");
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
    float points;
    uint32_t background, foreground;
    bool highContrast = false;
    int wheelRemainder = 0;
    HBRUSH surface{}, field{}, border{};
    HFONT headingFont{}, editorFont{};
};

LRESULT CALLBACK pasteReviewEdit(HWND edit, UINT message, WPARAM wparam, LPARAM lparam,
                                 UINT_PTR id, DWORD_PTR data) {
    if (message == WM_NCDESTROY) RemoveWindowSubclass(edit, pasteReviewEdit, id);
    if (message != WM_MOUSEWHEEL) return DefSubclassProc(edit, message, wparam, lparam);

    auto& review = *reinterpret_cast<ReviewDialog*>(data);
    const int delta = review.wheelRemainder + GET_WHEEL_DELTA_WPARAM(wparam);
    const int steps = delta / WHEEL_DELTA;
    review.wheelRemainder = delta % WHEEL_DELTA;
    if (steps == 0) return 0;
    UINT lines = 3;
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    if (lines == WHEEL_PAGESCROLL) {
        for (int i = 0; i < std::abs(steps); ++i)
            SendMessageW(edit, EM_SCROLL, steps > 0 ? SB_PAGEUP : SB_PAGEDOWN, 0);
    } else {
        SendMessageW(edit, EM_LINESCROLL, 0, -steps * static_cast<int>(lines));
    }
    return 0;
}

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

LRESULT CALLBACK chromeButtonProcedure(HWND button, UINT message, WPARAM wparam, LPARAM lparam,
                                      UINT_PTR id, DWORD_PTR hovered) {
    if (message == WM_MOUSEMOVE && !hovered) {
        TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, button, 0};
        if (TrackMouseEvent(&tracking)) {
            SetWindowSubclass(button, chromeButtonProcedure, id, TRUE);
            InvalidateRect(button, nullptr, FALSE);
        }
    } else if (message == WM_MOUSELEAVE) {
        SetWindowSubclass(button, chromeButtonProcedure, id, FALSE);
        InvalidateRect(button, nullptr, FALSE);
    } else if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(button, chromeButtonProcedure, id);
    }
    return DefSubclassProc(button, message, wparam, lparam);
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

void styleChromeButton(HWND button) {
    SetWindowSubclass(button, chromeButtonProcedure, 1, FALSE);
}

bool chromeButtonHovered(HWND button) {
    DWORD_PTR hovered = FALSE;
    GetWindowSubclass(button, chromeButtonProcedure, 1, &hovered);
    return hovered != FALSE;
}

void setDialogIcon(HWND dialog) {
    for (const auto type : {ICON_SMALL, ICON_BIG}) {
        const auto metric = type == ICON_SMALL ? SM_CXSMICON : SM_CXICON;
        const auto size = GetSystemMetricsForDpi(metric, GetDpiForWindow(dialog));
        const auto icon = LoadImageW(instance, MAKEINTRESOURCEW(IDI_STILL), IMAGE_ICON, size, size, LR_SHARED);
        SendMessageW(dialog, WM_SETICON, type, reinterpret_cast<LPARAM>(icon));
    }
}

void setDialogCaptionColors(HWND dialog, bool dark, COLORREF paper, COLORREF ink) {
    const BOOL immersiveDark = dark;
    if (FAILED(DwmSetWindowAttribute(dialog, 20, &immersiveDark, sizeof(immersiveDark))))
        DwmSetWindowAttribute(dialog, 19, &immersiveDark, sizeof(immersiveDark));
    DwmSetWindowAttribute(dialog, DWMWA_CAPTION_COLOR, &paper, sizeof(paper));
    DwmSetWindowAttribute(dialog, DWMWA_TEXT_COLOR, &ink, sizeof(ink));
}

void drawDialogButton(const DRAWITEMSTRUCT& button, const Config& theme, bool highContrast, bool primary) {
    const auto color = [&](unsigned amount, int system) {
        return highContrast ? GetSysColor(system) : winColor(blend(theme.chromeBackground, theme.chromeForeground, amount));
    };
    const bool disabled = (button.itemState & ODS_DISABLED) != 0;
    const bool pressed = !disabled && (button.itemState & ODS_SELECTED) != 0;
    const bool focused = !disabled && (button.itemState & ODS_FOCUS) != 0;
    const bool hot = !disabled && (pressed || chromeButtonHovered(button.hwndItem));
    const unsigned base = primary ? 22 : 10;
    drawChromeButton(button, color(3, COLOR_WINDOW),
        color(base + (pressed ? 14 : hot ? 7 : 0), hot ? COLOR_HIGHLIGHT : COLOR_BTNFACE),
        highContrast ? GetSysColor(focused ? COLOR_HIGHLIGHT : COLOR_BTNSHADOW) :
            winColor(focused ? theme.accent : theme.border),
        highContrast ? GetSysColor(disabled ? COLOR_GRAYTEXT : hot ? COLOR_HIGHLIGHTTEXT : COLOR_BTNTEXT) :
            winColor(disabled ? theme.chromeMuted : theme.chromeForeground));
}

void drawChromeButton(const DRAWITEMSTRUCT& button, COLORREF surface, COLORREF fill, COLORREF edge, COLORREF ink) {
    const auto dc = button.hDC;
    const auto saved = SaveDC(dc);
    if (!saved) return;
    auto rect = button.rcItem;
    const auto brush = reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc, surface);
    FillRect(dc, &rect, brush);
    SelectObject(dc, brush);
    SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, fill);
    SetDCPenColor(dc, edge);
    const int diameter = MulDiv(12, GetDpiForWindow(button.hwndItem), 96);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, diameter, diameter);
    auto font = SendMessageW(button.hwndItem, WM_GETFONT, 0, 0);
    if (font) SelectObject(dc, reinterpret_cast<HFONT>(font));
    wchar_t label[64]{};
    GetWindowTextW(button.hwndItem, label, 64);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, ink);
    DrawTextW(dc, label, -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_CENTER |
              ((button.itemState & ODS_NOACCEL) ? DT_HIDEPREFIX : 0));
    RestoreDC(dc, saved);
}

void drawReviewButton(const ReviewDialog& review, const DRAWITEMSTRUCT& button) {
    const bool primary = button.CtlID == IDC_REVIEW_ACCEPT;
    const bool pressed = (button.itemState & ODS_SELECTED) != 0;
    const bool hot = pressed || chromeButtonHovered(button.hwndItem);
    const bool focused = (button.itemState & ODS_FOCUS) != 0;
    drawChromeButton(button, review.color(4, COLOR_WINDOW),
        review.color((primary ? 22 : 10) + (pressed ? 14 : hot ? 7 : 0), hot ? COLOR_HIGHLIGHT : COLOR_BTNFACE),
        review.color(focused ? 78 : 27, focused ? COLOR_HIGHLIGHT : COLOR_BTNTEXT),
        review.color(100, hot ? COLOR_HIGHLIGHTTEXT : COLOR_BTNTEXT));
}

INT_PTR CALLBACK reviewDialog(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) try {
    if (message == WM_INITDIALOG) {
        auto& review = *reinterpret_cast<ReviewDialog*>(lparam);
        SetWindowLongPtrW(dialog, DWLP_USER, lparam);
        if (review.action == ReviewAction::Close || review.action == ReviewAction::Notice) {
            SetDlgItemTextW(dialog, IDC_REVIEW_HEADING, review.heading);
            if (review.action == ReviewAction::Notice) {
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
        centerReviewDialog(dialog);
        review.setFonts(dialog, GetDpiForWindow(dialog));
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
        if (review.highContrast || !SetWindowSubclass(edit, pasteReviewEdit, 1, reinterpret_cast<DWORD_PTR>(&review)))
            ShowScrollBar(edit, SB_VERT, TRUE);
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

    const auto edit = GetDlgItem(dialog, IDC_PASTE_TEXT);
    switch (message) {
    case WM_ERASEBKGND: {
        const auto dc = reinterpret_cast<HDC>(wparam);
        RECT rect{};
        GetClientRect(dialog, &rect);
        FillRect(dc, &rect, review->surface);
        FrameRect(dc, &rect, review->border);
        if (!edit) return TRUE;
        GetWindowRect(edit, &rect);
        MapWindowPoints(nullptr, dialog, reinterpret_cast<POINT*>(&rect), 2);
        const int inset = MulDiv(7, GetDpiForWindow(dialog), 96);
        InflateRect(&rect, inset, inset);
        FillRect(dc, &rect, review->field);
        FrameRect(dc, &rect, review->border);
        return TRUE;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        const auto dc = reinterpret_cast<HDC>(wparam);
        const bool editing = reinterpret_cast<HWND>(lparam) == edit;
        const bool note = GetDlgCtrlID(reinterpret_cast<HWND>(lparam)) == IDC_REVIEW_NOTE;
        SetTextColor(dc, review->color(note ? 77 : 100, COLOR_WINDOWTEXT));
        SetBkMode(dc, editing ? OPAQUE : TRANSPARENT);
        if (editing) SetBkColor(dc, review->color(0, COLOR_WINDOW));
        return reinterpret_cast<INT_PTR>(editing ? review->field : review->surface);
    }
    case WM_DRAWITEM:
        drawReviewButton(*review, *reinterpret_cast<const DRAWITEMSTRUCT*>(lparam));
        return TRUE;
    case WM_DPICHANGED:
        review->setFonts(dialog, HIWORD(wparam));
        break;
    case WM_NCHITTEST: {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(dialog, &point);
        const int dragHeight = edit ? 42 : 36;
        if (point.y >= 0 && point.y < MulDiv(dragHeight, GetDpiForWindow(dialog), 96)) {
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
        MessageBoxW(owner, L"Could not open the paste editor.", L"Paste failed", MB_OK | MB_ICONWARNING);
    }
    if (action != ReviewAction::Paste) return result == IDOK;
    if (result != IDOK || draft.empty()) return false;
    *edited = std::move(draft);
    return true;
}

bool reviewPaste(HWND owner, std::wstring& text, const Config& config, float points) {
    return showReview(owner, text, config, points, ReviewAction::Paste, &text);
}

bool showNotice(HWND owner, const wchar_t* heading, const wchar_t* message, const wchar_t* action) {
    const auto config = Window::settingsConfig(owner).value_or(Config{});
    ReviewDialog review(config, config.points);
    review.action = ReviewAction::Notice;
    review.heading = heading;
    review.note = message;
    review.acceptLabel = action;
    return DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_NOTICE), owner, reviewDialog,
                           reinterpret_cast<LPARAM>(&review)) == IDOK;
}

bool Window::reviewClose(const wchar_t* heading) {
    const auto owner = window_;
    ReviewDialog review(config_, points_);
    review.action = ReviewAction::Close;
    review.heading = heading;
    closeReviewActive_ = true;
    const auto result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_CLOSE_REVIEW), owner, reviewDialog,
                                        reinterpret_cast<LPARAM>(&review));
    if (reinterpret_cast<Window*>(GetWindowLongPtrW(owner, GWLP_USERDATA)) != this) return false;
    closeReviewActive_ = false;
    return result == IDOK;
}

bool Window::ownsWindow(HWND owner, const Window* expected) {
    return reinterpret_cast<Window*>(GetWindowLongPtrW(owner, GWLP_USERDATA)) == expected && !expected->destroyed_;
}

Terminal* Window::focusedSession(UINT_PTR id) {
    if (GetForegroundWindow() != window_ || GetFocus() != window_) return nullptr;
    auto* current = terminal();
    return current && current->id() == id && !current->finished() ? current : nullptr;
}

bool Window::reviewClipboard(std::wstring_view text, bool reading) {
    const auto owner = window_;
    clipboardReviewActive_ = true;
    bool allowed = false;
    try {
        allowed = showReview(owner, text, config_, points_,
                             reading ? ReviewAction::ClipboardRead : ReviewAction::ClipboardWrite);
    } catch (...) {
        diagnoseException(DiagnosticOperation::WindowMessage);
    }
    if (!ownsWindow(owner, this)) return false;
    clipboardReviewActive_ = false;
    return allowed;
}

void Window::paste() {
    if (auto* requester = terminal(); requester && !requester->readOnly()) startClipboardRead(*requester);
}

void Window::startClipboardRead(Terminal& requester, std::optional<ClipboardPolicy> policy) {
    if (clipboardRead_ || (clipboardReviewActive_ && policy != ClipboardPolicy::Allow)) return;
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
    const auto deadline = GetTickCount64() + 1000;
    const bool fallback = !SetTimer(window_, ClipboardTimer, 20, nullptr);
    clipboardRead_.emplace(PendingClipboardRead{std::move(request), policy, requester.id(), deadline, fallback, sequence});
    timerFallback |= fallback;
}

void Window::replyClipboardRead(UINT_PTR session, std::wstring_view text) {
    for (const auto& tab : sessions_.tabs_) {
        if (auto* requester = findSession(*tab.root, session)) {
            if (!requester->finished()) requester->replyClipboardRead(text);
            return;
        }
    }
}

void Window::handleClipboardRequests(Terminal& requester, bool foreground) {
    const auto owner = window_;
    const auto session = requester.id();
    const bool canReview = foreground && GetFocus() == owner && !clipboardReviewActive_;
    if (const auto policy = requester.takeClipboardRead()) {
        if ((canReview || policy == ClipboardPolicy::Allow) && !clipboardRead_) startClipboardRead(requester, policy);
        else requester.replyClipboardRead();
    }
    const auto write = requester.takeClipboardWrite();
    if (!write) return;
    if (write->policy == ClipboardPolicy::Ask &&
        (!canReview || clipboardRead_ || !reviewClipboard(write->text, false) ||
         !focusedSession(session))) return;
    if (!writeClipboard(owner, write->text)) {
        diagnose(DiagnosticOperation::WindowMessage, DiagnosticDomain::Win32, GetLastError(), session,
                 L"Could not commit the terminal clipboard write.");
        MessageBeep(MB_ICONWARNING);
    }
}

Window::PendingClipboardRead Window::takeClipboardRead() {
    KillTimer(window_, ClipboardTimer);
    auto pending = std::move(*clipboardRead_);
    clipboardRead_.reset();
    return pending;
}

void Window::cancelPaste() {
    if (!clipboardRead_ || (!destroyed_ && clipboardRead_->policy == ClipboardPolicy::Allow)) return;
    const auto pending = takeClipboardRead();
    if (pending.policy && !destroyed_) replyClipboardRead(pending.session);
}

void Window::completePaste() {
    if (!clipboardRead_) return;
    auto* requester = focusedSession(clipboardRead_->session);
    if (clipboardRead_->policy != ClipboardPolicy::Allow && !requester) {
        cancelPaste();
        return;
    }
    if (!clipboardRead_->request) {
        // A user paste can wait briefly for the previous worker without starting a second read.
        auto failure = PasteResult::ClipboardBusy;
        if (clipboardRead_->sequence != GetClipboardSequenceNumber()) {
            failure = PasteResult::ClipboardUnavailable;
        } else if (GetTickCount64() < clipboardRead_->deadline) {
            try {
                clipboardRead_->request = readClipboardAsync(ClipboardTextLimit, requester->usesKittyPasteEvents(),
                                                             clipboardRead_->sequence);
                if (!clipboardRead_->request) return;
            } catch (...) {
                diagnoseException(DiagnosticOperation::WindowMessage, requester->id());
                failure = PasteResult::ClipboardUnavailable;
            }
        }
        if (!clipboardRead_->request) {
            takeClipboardRead();
            showPasteResult(failure);
            return;
        }
    }
    const auto completed = clipboardRead_->request->completedAt.load();
    if (!completed && GetTickCount64() < clipboardRead_->deadline) return;
    const auto pending = takeClipboardRead();
    auto& request = *pending.request;
    const auto owner = window_;
    const bool timely = completed && completed <= pending.deadline;
    const auto currentSequence = [&] { return request.sequence == GetClipboardSequenceNumber(); };
    if (pending.policy) {
        const bool available = timely && request.result == ClipboardRead::Success && currentSequence();
        const bool allowBackground = pending.policy == ClipboardPolicy::Allow;
        const bool allowed = available && (allowBackground || reviewClipboard(request.text, true));
        if (ownsWindow(owner, this)) {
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
        if (!reviewPaste(owner, request.text, config_, points_) || !ownsWindow(owner, this)) return;
        requester = focusedSession(pending.session);
        if (!requester) return;
        result = requester->paste(request.text, true);
    }
    showPasteResult(result);
}

void Window::showPasteResult(PasteResult result) {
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
    case PasteResult::ClipboardDenied:
        message = L"Clipboard access was denied.";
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
    MessageBoxW(window_, message, L"Paste failed", MB_OK | MB_ICONWARNING);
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
    if (!GetOpenFileNameW(&dialog) || destroyed_) return false;
    path.resize(std::wcslen(path.c_str()));
    const auto name = std::wstring_view(path).substr(path.find_last_of(L"/\\") + 1);
    if (_wcsicmp(name.data(), L"bash.exe") || !isWindowsExecutable(path)) {
        MessageBoxW(window_, L"Select a valid bin\\bash.exe from Git for Windows.",
                    L"Still Terminal", MB_OK | MB_ICONINFORMATION);
        return false;
    }
    config_.bash = path;
    if (!saveBashPath(path))
        MessageBoxW(window_, L"The path will be used in this window. The settings file could not be written.",
                    L"Still Terminal", MB_OK | MB_ICONINFORMATION);
    return true;
}


}
