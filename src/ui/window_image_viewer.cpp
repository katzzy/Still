#include "window.h"
#include "resource.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <windowsx.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>

namespace still {
namespace {
constexpr UINT_PTR LoadTimer = 1;
constexpr UINT ArrangeForDpi = WM_APP + 1;
constexpr int FooterHeight = 52;

class ImageViewer {
public:
    ImageViewer(const Config& config, bool highContrast, ViewerImage image, std::wstring path)
        : config_(config), image_(std::move(image)), path_(std::move(path)), highContrast_(highContrast) {}

    void show(HWND owner) {
        DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_IMAGE_VIEWER), owner, dialogProc,
                        reinterpret_cast<LPARAM>(this));
    }

private:
    static INT_PTR CALLBACK dialogProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
        auto* self = reinterpret_cast<ImageViewer*>(GetWindowLongPtrW(window, DWLP_USER));
        try {
            if (message == WM_INITDIALOG) {
                self = reinterpret_cast<ImageViewer*>(lparam);
                self->dialog_ = window;
                SetWindowLongPtrW(window, DWLP_USER, lparam);
                return self->initialize();
            }
            return self ? self->message(message, wparam, lparam) : FALSE;
        } catch (...) {
            EndDialog(window, IDCANCEL);
            return TRUE;
        }
    }

    static LRESULT CALLBACK canvasProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                                       UINT_PTR id, DWORD_PTR data) noexcept {
        auto& self = *reinterpret_cast<ImageViewer*>(data);
        try {
            if (message == WM_NCDESTROY) RemoveWindowSubclass(window, canvasProc, id);
            if (const auto handled = self.canvasMessage(message, wparam, lparam)) return *handled;
        } catch (...) {
            PostMessageW(self.dialog_, WM_CLOSE, 0, 0);
            return 0;
        }
        return DefSubclassProc(window, message, wparam, lparam);
    }

    INT_PTR initialize() {
        canvas_ = GetDlgItem(dialog_, IDC_IMAGE_CANVAS);
        if (!SetWindowSubclass(canvas_, canvasProc, 1, reinterpret_cast<DWORD_PTR>(this))) {
            EndDialog(dialog_, IDCANCEL);
            return FALSE;
        }
        for (const auto id : {IDC_IMAGE_FIT, IDC_IMAGE_ACTUAL, IDCANCEL}) styleChromeButton(GetDlgItem(dialog_, id));
        setDialogIcon(dialog_);
        SetPropW(dialog_, ThemeListener, dialog_);
        chrome_.attach(dialog_, config_, highContrast_);
        styleChromeLabel(GetDlgItem(dialog_, IDC_IMAGE_STATUS));
        updateTheme();
        arrange();
        if (!path_.empty()) {
            const auto title = std::filesystem::path(path_).filename().wstring() + L" — Image Viewer";
            SetWindowTextW(dialog_, title.c_str());
            if (FAILED(startImageViewerRead(dialog_, LoadTimer, loading_, std::move(path_), cancelled_))) failed_ = true;
        }
        refresh();
        SetFocus(image_ ? canvas_ : GetDlgItem(dialog_, IDCANCEL));
        return FALSE;
    }

    void updateTheme() {
        palette_ = ChromePalette(config_, highContrast_);
        background_ = winColor(palette_.window);
        chrome_.update(config_, highContrast_);
        RedrawWindow(dialog_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
    }

    int scale(int dip) const { return pixels(dip, GetDpiForWindow(dialog_)); }

    void arrange() {
        RECT client{};
        GetClientRect(dialog_, &client);
        const int inset = scale(ChromeMetrics::inset), gap = scale(ChromeMetrics::gap);
        const int height = scale(ChromeMetrics::compactHeight), button = scale(72);
        const LONG footer = std::max(0L, client.bottom - scale(FooterHeight));
        const LONG top = footer + (client.bottom - footer - height) / 2;
        const auto close = std::max(inset, static_cast<int>(client.right) - button - inset);
        const int caption = chrome_.height();
        const int status = 2 * (inset + button) + gap;
        arrangeChildren({
            {canvas_, 0, caption, client.right, std::max(0L, footer - caption)},
            {GetDlgItem(dialog_, IDC_IMAGE_FIT), inset, top, button, height},
            {GetDlgItem(dialog_, IDC_IMAGE_ACTUAL), inset + button + gap, top, button, height},
            {GetDlgItem(dialog_, IDC_IMAGE_STATUS), status, top, std::max(0, close - status - inset), height},
            {GetDlgItem(dialog_, IDCANCEL), close, top, button, height}
        });
        InvalidateRect(dialog_, nullptr, TRUE);
        clampPan();
    }

    D2D1_SIZE_F viewport() const {
        RECT canvas{};
        GetClientRect(canvas_, &canvas);
        return D2D1::SizeF(static_cast<float>(canvas.right), static_cast<float>(canvas.bottom));
    }

    float zoom() const {
        if (!fit_) return zoom_;
        const auto size = viewport();
        const float edge = static_cast<float>(scale(ChromeMetrics::inset));
        return std::min({1.f, std::max(1.f, size.width - edge) / image_->width,
                         std::max(1.f, size.height - edge) / image_->height});
    }

    void clampPan() {
        if (!image_) return;
        const auto size = viewport();
        const auto z = zoom();
        const float x = std::max(0.f, (image_->width * z - size.width) / 2.f);
        const float y = std::max(0.f, (image_->height * z - size.height) / 2.f);
        pan_.x = std::clamp(pan_.x, -x, x);
        pan_.y = std::clamp(pan_.y, -y, y);
    }

    void refresh() {
        EnableWindow(GetDlgItem(dialog_, IDC_IMAGE_FIT), image_ != nullptr);
        EnableWindow(GetDlgItem(dialog_, IDC_IMAGE_ACTUAL), image_ != nullptr);
        std::wstring status;
        if (image_) {
            status = std::to_wstring(image_->width) + L" × " + std::to_wstring(image_->height) + L"   ·   " +
                     std::to_wstring(std::max(1L, std::lround(zoom() * 100))) + L"%";
        } else {
            status = failed_ ? L"Image could not be opened." : L"Loading image…";
        }
        if (status != status_) {
            SetDlgItemTextW(dialog_, IDC_IMAGE_STATUS, status.c_str());
            status_ = std::move(status);
        }
        InvalidateRect(canvas_, nullptr, FALSE);
    }

    void wheel(POINT screen, int delta) {
        if (!image_ || !ScreenToClient(canvas_, &screen)) return;
        const auto size = viewport();
        const float old = zoom();
        zoom_ = std::clamp(old * std::pow(1.2f, static_cast<float>(delta) / WHEEL_DELTA), std::min(old, .05f), 16.f);
        fit_ = false;
        const auto ratio = zoom_ / old;
        const auto x = screen.x - size.width / 2.f, y = screen.y - size.height / 2.f;
        pan_ = {x - (x - pan_.x) * ratio, y - (y - pan_.y) * ratio};
        clampPan();
        refresh();
    }

    void paint() {
        PAINTSTRUCT info{};
        const auto dc = BeginPaint(canvas_, &info);
        struct PaintEnd {
            HWND window;
            const PAINTSTRUCT& paint;
            ~PaintEnd() { EndPaint(window, &paint); }
        } painting{canvas_, info};
        RECT rect{};
        GetClientRect(canvas_, &rect);
        if (IsRectEmpty(&rect)) return;
        const auto bg = (uint32_t(GetRValue(background_)) << 16) | (uint32_t(GetGValue(background_)) << 8) |
                        GetBValue(background_);
        if (image_) {
            if (!graphicsReady_) graphicsReady_ = graphics_.initialize(canvas_, config_);
            if (graphicsReady_ && graphics_.begin(rect.right, rect.bottom, bg)) {
                const float z = zoom(), width = image_->width * z, height = image_->height * z;
                const float x = std::round((rect.right - width) / 2 + pan_.x);
                const float y = std::round((rect.bottom - height) / 2 + pan_.y);
                const bool drawn = graphics_.raster(image_, D2D1::RectF(x, y, x + width, y + height),
                    D2D1::RectF(0, 0, static_cast<float>(image_->width), static_cast<float>(image_->height)),
                    z >= 1 ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_INTERPOLATION_MODE_LINEAR);
                const bool presented = graphics_.end();
                if (drawn && presented) return;
            }
            graphics_.resetDevice();
            graphicsReady_ = false;
            status_ = L"Image could not be displayed.";
            SetDlgItemTextW(dialog_, IDC_IMAGE_STATUS, status_.c_str());
        }
        SetDCBrushColor(dc, background_);
        FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }

    INT_PTR message(UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_SIZE: if (canvas_ && wparam != SIZE_MINIMIZED) { arrange(); refresh(); } return TRUE;
        case WM_DPICHANGED:
            PostMessageW(dialog_, ArrangeForDpi, 0, 0);
            break;
        case ArrangeForDpi:
            setDialogIcon(dialog_);
            arrange();
            refresh();
            return TRUE;
        case WM_GETMINMAXINFO: {
            auto& limits = *reinterpret_cast<MINMAXINFO*>(lparam);
            limits.ptMinTrackSize = {scale(440), scale(230)};
            return TRUE;
        }
        case WM_NCDESTROY:
            RemovePropW(dialog_, ThemeListener);
            break;
        case ThemeChanged:
            if (const auto config = activeConfig(dialog_)) static_cast<ThemeColors&>(config_) = *config;
            [[fallthrough]];
        case WM_SETTINGCHANGE: case WM_SYSCOLORCHANGE: case WM_THEMECHANGED:
            highContrast_ = highContrastEnabled();
            updateTheme(); return TRUE;
        case WM_TIMER:
            if (wparam != LoadTimer || !loading_.valid() ||
                loading_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return FALSE;
            KillTimer(dialog_, LoadTimer);
            try { image_ = loading_.get(); } catch (...) { image_.reset(); }
            failed_ = !image_;
            refresh();
            return TRUE;
        case WM_ERASEBKGND: {
            const auto dc = reinterpret_cast<HDC>(wparam);
            const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
            RECT client{};
            GetClientRect(dialog_, &client);
            SetDCBrushColor(dc, winColor(palette_.panel));
            FillRect(dc, &client, brush);
            client.top = std::max(0L, client.bottom - scale(FooterHeight));
            client.bottom = client.top + 1;
            SetDCBrushColor(dc, winColor(palette_.edge));
            FillRect(dc, &client, brush);
            return TRUE;
        }
        case WM_DRAWITEM:
            drawDialogButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lparam), palette_, false);
            return TRUE;
        case WM_CTLCOLORSTATIC: {
            const auto dc = reinterpret_cast<HDC>(wparam);
            SetTextColor(dc, winColor(image_ ? palette_.muted : palette_.ink));
            SetBkColor(dc, winColor(palette_.panel));
            SetDCBrushColor(dc, winColor(palette_.panel));
            return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
        }
        case WM_MOUSEWHEEL:
            wheel({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}, GET_WHEEL_DELTA_WPARAM(wparam));
            return TRUE;
        case WM_COMMAND:
            if (LOWORD(wparam) == IDCANCEL) { EndDialog(dialog_, IDCANCEL); return TRUE; }
            if (image_ && (LOWORD(wparam) == IDC_IMAGE_FIT || LOWORD(wparam) == IDC_IMAGE_ACTUAL)) {
                fit_ = LOWORD(wparam) == IDC_IMAGE_FIT;
                zoom_ = 1;
                pan_ = {};
                refresh();
                return TRUE;
            }
            return FALSE;
        case WM_CLOSE: EndDialog(dialog_, IDCANCEL); return TRUE;
        case WM_DESTROY: *cancelled_ = true; return TRUE;
        }
        return FALSE;
    }

    std::optional<LRESULT> canvasMessage(UINT message, WPARAM wparam, LPARAM lparam) {
        const POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        switch (message) {
        case WM_PAINT: paint(); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_GETDLGCODE: return DLGC_WANTARROWS;
        case WM_MOUSEWHEEL: wheel(point, GET_WHEEL_DELTA_WPARAM(wparam)); return 0;
        case WM_LBUTTONDOWN:
            SetFocus(canvas_);
            if (image_ && !fit_) { dragging_ = true; drag_ = point; SetCapture(canvas_); }
            return 0;
        case WM_MOUSEMOVE:
            if (dragging_) {
                pan_.x += point.x - drag_.x;
                pan_.y += point.y - drag_.y;
                drag_ = point;
                clampPan();
                InvalidateRect(canvas_, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONUP:
            if (dragging_) ReleaseCapture();
            return 0;
        case WM_CAPTURECHANGED: dragging_ = false; return 0;
        case WM_KEYDOWN:
            if (image_ && !fit_) {
                const auto step = static_cast<float>(scale(32));
                if (wparam == VK_LEFT) pan_.x += step;
                if (wparam == VK_RIGHT) pan_.x -= step;
                if (wparam == VK_UP) pan_.y += step;
                if (wparam == VK_DOWN) pan_.y -= step;
                clampPan();
                InvalidateRect(canvas_, nullptr, FALSE);
                return 0;
            }
            break;
        }
        return std::nullopt;
    }

    Config config_;
    ChromePalette palette_;
    DialogChrome chrome_;
    ViewerImage image_;
    std::wstring path_, status_;
    std::future<ViewerImage> loading_;
    std::shared_ptr<std::atomic_bool> cancelled_ = std::make_shared<std::atomic_bool>(false);
    Graphics graphics_;
    HWND dialog_{}, canvas_{};
    COLORREF background_{};
    bool highContrast_ = false, graphicsReady_ = false, failed_ = false;
    bool fit_ = true, dragging_ = false;
    float zoom_ = 1;
    D2D1_POINT_2F pan_{};
    POINT drag_{};
};
}

void showImageViewer(HWND owner, const Config& config, bool highContrast, ViewerImage image, std::wstring path) {
    ImageViewer viewer(config, highContrast, std::move(image), std::move(path));
    viewer.show(owner);
}
}
