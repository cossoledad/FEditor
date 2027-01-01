#include "compare_window.h"
#include "localization.h"
#include "portable.h"
#include "resource.h"

#include <commctrl.h>
#include <windowsx.h>
#include <chrono>
#include <future>
#include <limits>

namespace {
constexpr wchar_t compareClass[] = L"FEditor.Compare";
enum { previous = 401, next, list, horizontal };

std::wstring Label(const std::filesystem::path& path, const std::wstring& title, Encoding encoding) {
    return std::wstring(EncodingName(encoding)) + L"    " + (title.empty() ? path.wstring() : title);
}

std::string_view Ending(std::string_view s) {
    if (s.ends_with("\r\n"))
        return "  [CRLF]";
    if (s.ends_with('\n'))
        return "  [LF]";
    if (s.ends_with('\r'))
        return "  [CR]";
    return "  [EOF]";
}

std::string_view Body(std::string_view s) {
    if (s.ends_with('\n'))
        s.remove_suffix(1);
    if (s.ends_with('\r'))
        s.remove_suffix(1);
    return s;
}

std::wstring Slice(std::string_view text, int offset, int count) {
    // Restrict conversion and layout even on a single multi-megabyte line.
    text.remove_prefix(std::min<std::size_t>(offset, text.size()));
    while (!text.empty() && (text.front() & 0xc0) == 0x80)
        text.remove_prefix(1);
    if (text.size() > static_cast<std::size_t>(count)) {
        while (count > 0 && (text[count] & 0xc0) == 0x80)
            --count;
        text = text.substr(0, count);
    }
    auto value = ToWide(text);
    std::replace(value.begin(), value.end(), L'\0', L'·');
    return value;
}

class CompareWindow {
    HWND window_ = nullptr, rows_ = nullptr, scroll_ = nullptr;
    HWND back_ = nullptr, forward_ = nullptr, status_ = nullptr, left_ = nullptr, right_ = nullptr;
    HFONT ui_ = nullptr, font_ = nullptr;
    int rowHeight_ = 20, column_ = 8, gutter_ = 55, offset_ = 0;
    bool contrast_ = false, standalone_ = false;
    CompareRequest request_;
    EditorSettings settings_;
    Comparison result_;
    std::stop_source stop_;
    std::future<Comparison> loading_;

    int Px(int n) const { return MulDiv(n, GetDpiForWindow(window_), 96); }
    void Fonts() {
        const auto oldUi = ui_, oldText = font_;
        ui_ = CreateInterfaceFont(window_);
        for (auto control : {back_, forward_, status_, left_, right_})
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(ui_), TRUE);
        const int height = MulDiv(settings_.fontSize * settings_.zoomPercent, GetDpiForWindow(window_), 7200);
        font_ = CreateFontW(-height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, settings_.fontFace.c_str());
        auto dc = GetDC(rows_);
        auto old = SelectObject(dc, font_);
        TEXTMETRICW tm{};
        GetTextMetricsW(dc, &tm);
        SelectObject(dc, old);
        ReleaseDC(rows_, dc);
        column_ = std::max(1L, tm.tmAveCharWidth);
        rowHeight_ = tm.tmHeight + Px(4);
        SendMessageW(rows_, LB_SETITEMHEIGHT, 0, rowHeight_);
        if (oldUi) DeleteObject(oldUi);
        if (oldText) DeleteObject(oldText);
        HIGHCONTRASTW hc{sizeof(hc)};
        contrast_ = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON);
    }

    void Layout() {
        if (!rows_)
            return;
        RECT area{};
        GetClientRect(window_, &area);
        const int w = area.right, h = area.bottom;
        const int pad = Px(6), button = Px(148), head = Px(36), label = Px(26);
        MoveWindow(back_, pad, pad, button, head - 2 * pad, TRUE);
        MoveWindow(forward_, 2 * pad + button, pad, button, head - 2 * pad, TRUE);
        MoveWindow(status_, 4 * pad + 2 * button, pad, std::max(0, w - 5 * pad - 2 * button), head - 2 * pad, TRUE);
        const int longest = static_cast<int>(std::min<std::size_t>(INT_MAX - 8,
            std::max(result_.left.longest, result_.right.longest))) + 8;
        gutter_ = column_ * static_cast<int>(std::to_wstring(result_.rows).size() + 3);
        const int visible = std::max(1, (w / 2 - gutter_ - Px(16)) / column_);
        const int bar = longest > visible ? GetSystemMetricsForDpi(SM_CYHSCROLL, GetDpiForWindow(window_)) : 0;
        MoveWindow(rows_, 0, head + label, w, std::max(0, h - head - label - bar), TRUE);
        RECT body{};
        GetClientRect(rows_, &body);
        const int half = body.right / 2;
        MoveWindow(left_, pad, head, std::max(0, half - 2 * pad), label, TRUE);
        MoveWindow(right_, half + pad, head, std::max(0, half - pad), label, TRUE);
        MoveWindow(scroll_, 0, h - bar, w, bar, TRUE);
        ShowWindow(scroll_, bar ? SW_SHOWNA : SW_HIDE);
        SCROLLINFO si{sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS, 0, longest - 1, static_cast<UINT>(visible), offset_};
        SetScrollInfo(scroll_, SB_CTL, &si, TRUE);
        offset_ = GetScrollPos(scroll_, SB_CTL);
        InvalidateRect(rows_, nullptr, TRUE);
    }

    void Scroll(int action) {
        SCROLLINFO si{sizeof(si), SIF_ALL};
        GetScrollInfo(scroll_, SB_CTL, &si);
        std::int64_t pos = si.nPos;
        switch (action) {
        case SB_LINELEFT: pos -= 4; break;
        case SB_LINERIGHT: pos += 4; break;
        case SB_PAGELEFT: pos -= si.nPage; break;
        case SB_PAGERIGHT: pos += si.nPage; break;
        case SB_THUMBPOSITION: case SB_THUMBTRACK: pos = si.nTrackPos; break;
        case SB_LEFT: pos = 0; break;
        case SB_RIGHT: pos = si.nMax; break;
        default: return;
        }
        SetScrollPos(scroll_, SB_CTL, static_cast<int>(std::clamp<std::int64_t>(pos, 0, si.nMax)), TRUE);
        offset_ = GetScrollPos(scroll_, SB_CTL);
        InvalidateRect(rows_, nullptr, FALSE);
    }

    void Draw(const DRAWITEMSTRUCT& item) const {
        if (item.itemID >= result_.rows)
            return;
        const auto row = result_.Row(item.itemID);
        const auto dc = item.hDC;
        const auto old = SelectObject(dc, font_);
        SetBkMode(dc, TRANSPARENT);
        const auto a = row.left ? result_.left.Line(*row.left) : std::string_view{};
        const auto b = row.right ? result_.right.Line(*row.right) : std::string_view{};
        const auto drawSide = [&](RECT box, bool right) {
            const auto index = right ? row.right : row.left;
            auto background = GetSysColor(index ? COLOR_WINDOW : COLOR_BTNFACE);
            if (index && row.changed && !contrast_)
                background = right ? RGB(221, 247, 226) : RGB(255, 229, 227);
            SetDCBrushColor(dc, background);
            FillRect(dc, &box, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            RECT gutter = box;
            gutter.right = std::min(box.right, box.left + gutter_);
            FillRect(dc, &gutter, GetSysColorBrush(COLOR_BTNFACE));
            if (!index)
                return;
            auto number = std::to_wstring(*index + 1);
            number += !row.changed ? L"  " : right ? L" +" : L" −";
            SetTextColor(dc, !contrast_ && row.changed ? (right ? RGB(14, 106, 48) : RGB(159, 36, 35)) :
                         GetSysColor(COLOR_BTNTEXT));
            gutter.right -= Px(4);
            DrawTextW(dc, number.c_str(), -1, &gutter, DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
            box.left += gutter_ + Px(5);
            if (box.left >= box.right)
                return;
            const auto count = (box.right - box.left) * 4 / column_ + 32;
            const auto display = [&](std::string_view line) {
                auto value = Slice(Body(line), offset_, count);
                if (row.changed && row.left && row.right && Ending(a) != Ending(b))
                    value += ToWide(Ending(line));
                return value;
            };
            const auto value = display(right ? b : a);
            constexpr UINT format = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_EXPANDTABS;
            if (!contrast_ && row.changed && row.left && row.right) {
                const auto other = display(right ? a : b);
                const auto common = std::min(value.size(), other.size());
                std::size_t start = 0, tail = 0;
                while (start < common && value[start] == other[start])
                    ++start;
                while (tail < common - start && value[value.size() - 1 - tail] == other[other.size() - 1 - tail])
                    ++tail;
                const auto boundary = [&](std::size_t n) {
                    RECT measure{};
                    if (n)
                        DrawTextW(dc, value.c_str(), static_cast<int>(n), &measure, format | DT_CALCRECT);
                    return std::min(box.right, box.left + measure.right);
                };
                RECT mark{boundary(start), box.top, boundary(value.size() - tail), box.bottom};
                SetDCBrushColor(dc, right ? RGB(171, 233, 185) : RGB(255, 184, 180));
                FillRect(dc, &mark, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            }
            SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
            DrawTextW(dc, value.c_str(), -1, &box, format);
        };
        auto box = item.rcItem;
        box.right /= 2;
        drawSide(box, false);
        box.left = box.right;
        box.right = item.rcItem.right;
        drawSide(box, true);
        if (item.itemState & ODS_SELECTED)
            FrameRect(dc, &item.rcItem, GetSysColorBrush(COLOR_HIGHLIGHT));
        SelectObject(dc, old);
    }

    void Jump(bool forward) {
        const auto& changes = result_.changes;
        if (changes.empty())
            return;
        const auto index = SendMessageW(rows_, LB_GETCURSEL, 0, 0);
        auto it = changes.begin();
        if (index >= 0) {
            const auto row = static_cast<std::size_t>(index);
            if (forward) {
                it = std::upper_bound(changes.begin(), changes.end(), row,
                    [](std::size_t value, const Difference& d) { return value < d.row; });
                if (it == changes.end())
                    it = changes.begin();
            } else {
                it = std::lower_bound(changes.begin(), changes.end(), row,
                    [](const Difference& d, std::size_t value) { return d.row < value; });
                if (it == changes.begin())
                    it = changes.end();
                --it;
            }
        }
        SendMessageW(rows_, LB_SETCURSEL, it->row, 0);
        SendMessageW(rows_, LB_SETTOPINDEX, it->row > 3 ? it->row - 3 : 0, 0);
        SetWindowTextW(status_, TrFormat(L"Difference {} of {}", it - changes.begin() + 1, changes.size()).c_str());
        SetFocus(rows_);
    }

    void Finish() {
        if (loading_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
            return;
        KillTimer(window_, 1);
        result_ = loading_.get();
        if (result_.rows > INT_MAX || (result_.rows &&
            SendMessageW(rows_, LB_SETCOUNT, result_.rows, 0) < 0))
            result_.error = Tr(L"Comparison failed.");
        if (!result_.error.empty()) {
            MessageBoxW(window_, result_.error.c_str(), L"FEditor", MB_ICONERROR);
            DestroyWindow(window_);
            return;
        }
        SetWindowTextW(left_, Label(request_.left, request_.leftTitle, result_.left.encoding).c_str());
        SetWindowTextW(right_, Label(request_.right, request_.rightTitle, result_.right.encoding).c_str());
        Layout();
        if (result_.changes.empty()) {
            SetWindowTextW(status_, Tr(result_.ExitCode() ? L"Same text, different encodings" : L"Files are identical"));
        } else {
            EnableWindow(back_, TRUE);
            EnableWindow(forward_, TRUE);
            Jump(true);
        }
    }

    bool Create() {
        const auto control = [&](LPCWSTR type, const wchar_t* caption, DWORD style, int id = 0) {
            return CreateWindowW(type, caption, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, window_,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
        };
        back_ = control(L"BUTTON", Tr(L"Previous  Shift+F7"), WS_TABSTOP | WS_DISABLED, previous);
        forward_ = control(L"BUTTON", Tr(L"Next  F7"), WS_TABSTOP | WS_DISABLED, next);
        status_ = control(L"STATIC", Tr(L"Comparing…"), SS_CENTERIMAGE | SS_NOPREFIX);
        left_ = control(L"STATIC", L"", SS_CENTERIMAGE | SS_PATHELLIPSIS | SS_NOPREFIX);
        right_ = control(L"STATIC", L"", SS_CENTERIMAGE | SS_PATHELLIPSIS | SS_NOPREFIX);
        rows_ = control(L"LISTBOX", L"", WS_TABSTOP | WS_VSCROLL | LBS_NOINTEGRALHEIGHT |
                        LBS_NODATA | LBS_OWNERDRAWFIXED | LBS_NOTIFY, list);
        scroll_ = control(L"SCROLLBAR", L"", SBS_HORZ, horizontal);
        if (!back_ || !forward_ || !status_ || !left_ || !right_ || !rows_ || !scroll_)
            return false;
        Fonts();
        // Keep the labels on the UI thread and transfer the snapshot only once.
        CompareRequest input;
        input.left = request_.left;
        input.right = request_.right;
        input.rightBytes = std::move(request_.rightBytes);
        input.rightEncoding = request_.rightEncoding;
        input.leftOptions = request_.leftOptions;
        loading_ = std::async(std::launch::async, CompareFiles, std::move(input), stop_.get_token());
        return SetTimer(window_, 1, 25, nullptr) != 0;
    }

    LRESULT Handle(UINT message, WPARAM w, LPARAM l) {
        switch (message) {
        case WM_CREATE: return Create() ? 0 : -1;
        case WM_SIZE: Layout(); return 0;
        case WM_SETFOCUS: SetFocus(rows_); return 0;
        case WM_TIMER: if (w == 1 && loading_.valid()) Finish(); return 0;
        case WM_MEASUREITEM: reinterpret_cast<MEASUREITEMSTRUCT*>(l)->itemHeight = rowHeight_; return TRUE;
        case WM_DRAWITEM: Draw(*reinterpret_cast<DRAWITEMSTRUCT*>(l)); return TRUE;
        case WM_HSCROLL: Scroll(LOWORD(w)); return 0;
        case WM_COMMAND:
            if (LOWORD(w) == previous || LOWORD(w) == next) {
                Jump(LOWORD(w) == next);
            } else if (LOWORD(w) == list && HIWORD(w) == LBN_SELCHANGE && !result_.changes.empty()) {
                const auto index = static_cast<std::size_t>(SendMessageW(rows_, LB_GETCURSEL, 0, 0));
                const auto& changes = result_.changes;
                const auto it = std::upper_bound(changes.begin(), changes.end(), index,
                    [](std::size_t value, const Difference& d) { return value < d.row; });
                const auto label = it != changes.begin() && index - (it - 1)->row < (it - 1)->Height() ?
                    TrFormat(L"Difference {} of {}", it - changes.begin(), changes.size()) :
                    TrFormat(L"{} differences", changes.size());
                SetWindowTextW(status_, label.c_str());
            }
            return 0;
        case WM_GETMINMAXINFO:
            reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = {Px(550), Px(230)};
            return 0;
        case WM_DPICHANGED: {
            const auto& r = *reinterpret_cast<RECT*>(l);
            Fonts();
            SetWindowPos(window_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
            Layout();
            return 0;
        }
        case WM_DESTROY:
            stop_.request_stop();
            if (standalone_)
                PostQuitMessage(loading_.valid() ? 2 : result_.ExitCode());
            return 0;
        }
        return DefWindowProcW(window_, message, w, l);
    }

    static LRESULT CALLBACK Proc(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
        auto self = reinterpret_cast<CompareWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            self = static_cast<CompareWindow*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            self->window_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self)
            return DefWindowProcW(hwnd, message, w, l);
        if (message == WM_NCDESTROY) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            if (self->owned_)
                delete self;
            return DefWindowProcW(hwnd, message, w, l);
        }
        try {
            return self->Handle(message, w, l);
        } catch (...) {
            if (message == WM_CREATE)
                return -1;
            return DefWindowProcW(hwnd, message, w, l);
        }
    }
    bool owned_ = false;

public:
    ~CompareWindow() {
        stop_.request_stop();
        if (font_) DeleteObject(font_);
        if (ui_) DeleteObject(ui_);
    }

    CompareWindow(CompareRequest request, const EditorSettings& settings)
        : request_(std::move(request)), settings_(settings) {}

    HWND HandleWindow() const { return window_; }

    bool Open(HWND owner) {
        standalone_ = owner == nullptr;
        const auto instance = GetModuleHandleW(nullptr);
        WNDCLASSW wc{};
        wc.lpfnWndProc = Proc;
        wc.hInstance = instance;
        wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_EDITOR));
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
        wc.lpszClassName = compareClass;
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return false;
        RECT bounds{};
        if (owner)
            GetWindowRect(owner, &bounds);
        else
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &bounds, 0);
        const auto width = std::min(1200L, bounds.right - bounds.left);
        const auto height = std::min(780L, bounds.bottom - bounds.top);
        const auto title = std::wstring(Tr(L"Compare Files")) + L" — FEditor";
        if (!CreateWindowW(compareClass, title.c_str(), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
            (bounds.left + bounds.right - width) / 2, (bounds.top + bounds.bottom - height) / 2,
            width, height, owner, nullptr, instance, this))
            return false;
        owned_ = true;
        ShowWindow(window_, SW_SHOWNORMAL);
        return true;
    }
};
}

bool ShowComparison(HWND owner, CompareRequest request, const EditorSettings& settings, bool modal) {
    const auto focus = GetFocus();
    auto state = std::make_unique<CompareWindow>(std::move(request), settings);
    if (!state->Open(owner))
        return false;
    const auto popup = state.release()->HandleWindow();
    if (modal && owner) {
        const bool disable = IsWindowEnabled(owner) != FALSE;
        if (disable)
            EnableWindow(owner, FALSE);
        MSG message{};
        while (IsWindow(popup)) {
            const auto status = GetMessageW(&message, nullptr, 0, 0);
            if (status <= 0) {
                if (!status)
                    PostQuitMessage(static_cast<int>(message.wParam));
                break;
            }
            if (!CompareMessage(message)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
        if (disable && IsWindow(owner)) {
            EnableWindow(owner, TRUE);
            SetActiveWindow(owner);
            if (IsChild(owner, focus))
                SetFocus(focus);
        }
    }
    return true;
}

bool CompareMessage(MSG& message) {
    if (message.message != WM_KEYDOWN)
        return false;
    const auto root = GetAncestor(message.hwnd, GA_ROOT);
    wchar_t name[32]{};
    if (!GetClassNameW(root, name, 32) || lstrcmpW(name, compareClass))
        return false;
    switch (message.wParam) {
    case VK_ESCAPE: SendMessageW(root, WM_CLOSE, 0, 0); break;
    case VK_F7: SendMessageW(root, WM_COMMAND, GetKeyState(VK_SHIFT) < 0 ? previous : next, 0); break;
    case VK_LEFT: case VK_RIGHT:
        SendMessageW(root, WM_HSCROLL, message.wParam == VK_LEFT ? SB_LINELEFT : SB_LINERIGHT, 0);
        break;
    case VK_TAB:
        SetFocus(GetNextDlgTabItem(root, message.hwnd, GetKeyState(VK_SHIFT) < 0));
        break;
    default:
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return true;
}

int RunComparison(CompareRequest request) {
    const auto settings = ReadEditorSettings(PortableDataDirectory());
    SetUiLanguage(settings.uiLanguage);
    if (!request.valid) {
        if (!request.quiet)
            MessageBoxW(nullptr, Tr(L"Usage: FEditor.exe --diff LEFT RIGHT"), L"FEditor", MB_ICONERROR);
        return 2;
    }
    if (request.quiet)
        return CompareFiles(request).ExitCode();
    if (!ShowComparison(nullptr, std::move(request), settings))
        return 2;
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (!CompareMessage(message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return static_cast<int>(message.wParam);
}
