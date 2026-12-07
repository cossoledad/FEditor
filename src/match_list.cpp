#include "match_list.h"

#include <commctrl.h>

#include <algorithm>
#include <utility>

#include "localization.h"
#include "resource.h"
#include "scroll_range.h"

MatchListWindow::MatchListWindow(std::function<std::wstring(std::uint64_t)> excerpt,
                                 std::function<void(std::uint64_t)> jump)
    : excerpt_(std::move(excerpt)), jump_(std::move(jump)) {}

MatchListWindow::~MatchListWindow() {
    if (dialog_)
        DestroyWindow(dialog_);
}

void MatchListWindow::Open(HINSTANCE instance, HWND owner) {
    if (!dialog_)
        CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_MATCH_LIST), owner, DialogProc,
                           reinterpret_cast<LPARAM>(this));
    if (dialog_) {
        open_ = true;
        ShowWindow(dialog_, SW_SHOW);
        SetFocus(list_);
        Render();
    }
}

void MatchListWindow::Close() {
    open_ = false;
    if (dialog_)
        ShowWindow(dialog_, SW_HIDE);
}

void MatchListWindow::SetOwner(HWND owner) {
    if (dialog_)
        SetWindowLongPtrW(dialog_, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(owner));
}

void MatchListWindow::SetTabVisible(bool visible) {
    if (dialog_ && open_) {
        ShowWindow(dialog_, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
        if (visible)
            Render();
    }
}

bool MatchListWindow::Translate(MSG message) const {
    return dialog_ && IsWindowVisible(dialog_) && IsChild(dialog_, message.hwnd) &&
           message.message == WM_KEYDOWN &&
           (message.wParam == VK_TAB || message.wParam == VK_RETURN || message.wParam == VK_ESCAPE) &&
           IsDialogMessageW(dialog_, &message);
}

void MatchListWindow::Relocalize() const {
    if (!dialog_)
        return;
    SetWindowTextW(dialog_, Tr(L"Matches"));
    SetDlgItemTextW(dialog_, IDOK, Tr(L"Go"));
    SetDlgItemTextW(dialog_, IDCANCEL, Tr(L"Close"));
}

void MatchListWindow::Update(std::uint64_t count, const std::wstring& status) {
    if (count == count_ && status == status_)
        return;
    if (count < count_) {
        top_ = 0;
        selection_.reset();
        renderedCount_ = 0;
        if (list_)
            SendMessageW(list_, LB_RESETCONTENT, 0, 0);
    }
    count_ = count;
    if (status != status_) {
        status_ = status;
        if (dialog_)
            SetDlgItemTextW(dialog_, IDC_MATCH_SUMMARY, status_.c_str());
    }
    if (dialog_ && IsWindowVisible(dialog_))
        Render();
}

void MatchListWindow::Layout() {
    if (!list_)
        return;
    const auto dpi = GetDpiForWindow(dialog_);
    const auto px = [dpi](int value) { return MulDiv(value, dpi, 96); };
    RECT rect{};
    GetClientRect(dialog_, &rect);
    const auto width = static_cast<int>(rect.right), height = static_cast<int>(rect.bottom);
    const auto bar = GetSystemMetricsForDpi(SM_CXVSCROLL, dpi);
    const auto listHeight = std::max(1, height - px(46));
    MoveWindow(list_, px(8), px(8), std::max(1, width - px(16) - bar), listHeight, TRUE);
    MoveWindow(scroll_, width - px(8) - bar, px(8), bar, listHeight, TRUE);
    MoveWindow(GetDlgItem(dialog_, IDC_MATCH_SUMMARY), px(8), height - px(32), std::max(1, width - px(188)), px(24), TRUE);
    MoveWindow(GetDlgItem(dialog_, IDOK), width - px(166), height - px(32), px(75), px(24), TRUE);
    MoveWindow(GetDlgItem(dialog_, IDCANCEL), width - px(83), height - px(32), px(75), px(24), TRUE);
    RECT content{};
    GetClientRect(list_, &content);
    const auto itemHeight = std::max<LRESULT>(1, SendMessageW(list_, LB_GETITEMHEIGHT, 0, 0));
    rows_ = static_cast<int>(std::max<LRESULT>(1, content.bottom / itemHeight));
    SetTop(top_);
}

void MatchListWindow::Render() {
    const auto shown = std::min<std::uint64_t>(rows_, count_ - top_);
    if (!selection_ && count_)
        selection_ = top_;
    if (shown != renderedCount_ || top_ != renderedTop_) {
        SendMessageW(list_, WM_SETREDRAW, FALSE, 0);
        SendMessageW(list_, LB_RESETCONTENT, 0, 0);
        for (auto row = top_; row < top_ + shown; ++row) {
            const auto line = excerpt_(row);
            SendMessageW(list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(line.c_str()));
        }
        SendMessageW(list_, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(list_, nullptr, TRUE);
        renderedTop_ = top_;
        renderedCount_ = shown;
    }
    const auto selected = selection_ && *selection_ >= top_ && *selection_ - top_ < shown ?
        static_cast<LRESULT>(*selection_ - top_) : -1;
    if (SendMessageW(list_, LB_GETCURSEL, 0, 0) != selected)
        SendMessageW(list_, LB_SETCURSEL, selected, 0);
    EnableWindow(GetDlgItem(dialog_, IDOK), selected >= 0);

    const auto total = std::max<std::uint64_t>(count_, rows_);
    const auto range = std::min(total, maxScrollRange);
    const auto page = std::max<std::uint64_t>(1, ScaleScroll(rows_, total, range));
    SCROLLINFO info{sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL};
    info.nMax = static_cast<int>(range - 1);
    info.nPage = static_cast<UINT>(page);
    info.nPos = static_cast<int>(ScaleScroll(top_, total - rows_, range - page));
    SetScrollInfo(scroll_, SB_CTL, &info, TRUE);
}

void MatchListWindow::SetTop(std::uint64_t top) {
    top_ = std::min(top, count_ > static_cast<std::uint64_t>(rows_) ? count_ - rows_ : 0);
    Render();
}

void MatchListWindow::Scroll(int command) {
    switch (command) {
    case SB_LINEUP: SetTop(top_ ? top_ - 1 : 0); break;
    case SB_LINEDOWN: SetTop(top_ + 1); break;
    case SB_PAGEUP: SetTop(top_ > static_cast<std::uint64_t>(rows_) ? top_ - rows_ : 0); break;
    case SB_PAGEDOWN: SetTop(top_ + rows_); break;
    case SB_TOP: SetTop(0); break;
    case SB_BOTTOM: SetTop(count_); break;
    case SB_THUMBTRACK:
    case SB_THUMBPOSITION: {
        SCROLLINFO info{sizeof(info), SIF_TRACKPOS | SIF_PAGE | SIF_RANGE};
        if (GetScrollInfo(scroll_, SB_CTL, &info)) {
            const auto end = info.nMax + 1 - static_cast<int>(info.nPage);
            SetTop(ScaleScroll(std::clamp(info.nTrackPos, 0, end), end,
                              count_ > static_cast<std::uint64_t>(rows_) ? count_ - rows_ : 0));
        }
        break;
    }
    }
}

bool MatchListWindow::Key(WPARAM key) {
    if (!count_)
        return false;
    auto row = selection_.value_or(top_);
    if (row < top_ || row >= top_ + rows_)
        row = top_;
    switch (key) {
    case VK_UP: row = row ? row - 1 : 0; break;
    case VK_DOWN: ++row; break;
    case VK_PRIOR: row = row > static_cast<std::uint64_t>(rows_) ? row - rows_ : 0; break;
    case VK_NEXT: row += rows_; break;
    case VK_HOME: row = 0; break;
    case VK_END: row = count_ - 1; break;
    default: return false;
    }
    selection_ = std::min(row, count_ - 1);
    const auto first = *selection_ < top_ ? *selection_ :
        *selection_ >= top_ + rows_ ? *selection_ - rows_ + 1 : top_;
    SetTop(first);
    return true;
}

void MatchListWindow::Jump() {
    if (selection_ && *selection_ >= top_ && *selection_ < top_ + renderedCount_)
        jump_(*selection_);
}

LRESULT CALLBACK MatchListWindow::ListProc(HWND list, UINT message, WPARAM wParam, LPARAM lParam,
                                           UINT_PTR id, DWORD_PTR data) {
    const auto self = reinterpret_cast<MatchListWindow*>(data);
    if (message == WM_MOUSEWHEEL) {
        self->wheel_ -= GET_WHEEL_DELTA_WPARAM(wParam);
        UINT lines = 3;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
        const auto step = lines == WHEEL_PAGESCROLL ? self->rows_ : static_cast<std::int64_t>(lines);
        const auto move = step * (self->wheel_ / WHEEL_DELTA);
        self->wheel_ %= WHEEL_DELTA;
        self->SetTop(std::max<std::int64_t>(0, static_cast<std::int64_t>(self->top_) + move));
        return 0;
    }
    if (message == WM_KEYDOWN && self->Key(wParam))
        return 0;
    if (message == WM_NCDESTROY)
        RemoveWindowSubclass(list, ListProc, id);
    return DefSubclassProc(list, message, wParam, lParam);
}

INT_PTR CALLBACK MatchListWindow::DialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        const auto self = reinterpret_cast<MatchListWindow*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        self->dialog_ = dialog;
        self->list_ = GetDlgItem(dialog, IDC_MATCH_ROWS);
        self->scroll_ = GetDlgItem(dialog, IDC_MATCH_SCROLL);
        SetWindowSubclass(self->list_, ListProc, 1, reinterpret_cast<DWORD_PTR>(self));
        self->Relocalize();
        SetDlgItemTextW(dialog, IDC_MATCH_SUMMARY, self->status_.c_str());
        self->Layout();
        return TRUE;
    }
    const auto self = reinterpret_cast<MatchListWindow*>(GetWindowLongPtrW(dialog, DWLP_USER));
    return self ? self->Dispatch(message, wParam, lParam) : FALSE;
}

INT_PTR MatchListWindow::Dispatch(UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_GETMINMAXINFO: {
        auto& info = *reinterpret_cast<MINMAXINFO*>(lParam);
        const auto dpi = GetDpiForWindow(dialog_);
        info.ptMinTrackSize = {MulDiv(370, dpi, 96), MulDiv(180, dpi, 96)};
        return TRUE;
    }
    case WM_SIZE: Layout(); return TRUE;
    case WM_VSCROLL: Scroll(LOWORD(wParam)); return TRUE;
    case WM_CLOSE: Close(); return TRUE;
    case WM_COMMAND:
        if (LOWORD(wParam) == IDCANCEL) {
            Close();
            return TRUE;
        }
        if (LOWORD(wParam) == IDC_MATCH_ROWS) {
            const auto row = SendMessageW(list_, LB_GETCURSEL, 0, 0);
            if (row != LB_ERR)
                selection_ = top_ + row;
            if (HIWORD(wParam) == LBN_DBLCLK)
                Jump();
            else
                EnableWindow(GetDlgItem(dialog_, IDOK), row != LB_ERR);
            return TRUE;
        }
        if (LOWORD(wParam) == IDOK) {
            Jump();
            return TRUE;
        }
        break;
    case WM_NCDESTROY:
        dialog_ = list_ = scroll_ = nullptr;
        break;
    }
    return FALSE;
}
