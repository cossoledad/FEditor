#include "icon_manager.h"
#include "match_list.h"

#include <commctrl.h>
#include <commdlg.h>
#include <chrono>
#include <cstring>

#include "Scintilla.h"
#include "editor_tab.h"

#include <algorithm>
#include <utility>

#include "localization.h"
#include "resource.h"
#include "scroll_range.h"

MatchListWindow::MatchListWindow(std::function<std::wstring(std::uint64_t)> excerpt,
                                 std::function<void(std::uint64_t)> jump,
                                 std::function<void(std::size_t)> reveal)
    : reveal_(std::move(reveal)), excerpt_(std::move(excerpt)), jump_(std::move(jump)) {}

MatchListWindow::~MatchListWindow() {
    if (dialog_)
        DestroyWindow(dialog_);
}

void MatchListWindow::Open(HINSTANCE instance, HWND owner, HWND document) {
    document_ = document;
    if (!dialog_)
        CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_MATCH_LIST), owner, DialogProc,
                           reinterpret_cast<LPARAM>(this));
    if (dialog_) {
        open_ = true;
        ShowWindow(dialog_, SW_SHOW);
        SetFocus(list_);
        if (ready_ && !scanning_ && !cursor_)
            StartRows();
        Render();
    }
}

void MatchListWindow::OpenFilter(HINSTANCE instance, HWND tab, HWND document) {
    filtering_ = true;
    document_ = document;
    if (!dialog_)
        CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_LINE_FILTER), tab, DialogProc,
                           reinterpret_cast<LPARAM>(this));
    if (!dialog_)
        return;
    open_ = true;
    ShowWindow(dialog_, SW_SHOW);
    Focus();
    StartRows();
}

void MatchListWindow::PlaceFilter(int width, int height) {
    if (open_ && filtering_)
        SetWindowPos(dialog_, HWND_TOP, 0, 0, width, height, SWP_NOACTIVATE);
}

void MatchListWindow::Focus() const {
    if (dialog_)
        SetFocus(GetDlgItem(dialog_, filtering_ ? IDC_INCLUDE : IDC_MATCH_ROWS));
}

void MatchListWindow::Close() {
    if (!open_)
        return;
    open_ = false;
    ResetRows();
    scope_ = {};
    if (filtering_) {
        CheckDlgButton(dialog_, IDC_REFINE_FILTER, BST_UNCHECKED);
        SetFocus(GetParent(dialog_));
    }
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

bool MatchListWindow::Translate(MSG message) {
    if (list_ && message.message == WM_KEYDOWN && message.hwnd == list_ && message.wParam == VK_RETURN) {
        Jump();
        return true;
    }
    return dialog_ && IsWindowVisible(dialog_) && IsChild(dialog_, message.hwnd) &&
           message.message == WM_KEYDOWN &&
           (message.wParam == VK_TAB || message.wParam == VK_RETURN || message.wParam == VK_ESCAPE) &&
           IsDialogMessageW(dialog_, &message);
}

void MatchListWindow::Relocalize() const {
    if (!dialog_)
        return;
    if (filtering_) {
        SetDlgItemTextW(dialog_, IDC_INCLUDE_LABEL, Tr(L"Include"));
        SetDlgItemTextW(dialog_, IDC_EXCLUDE_LABEL, Tr(L"Exclude"));
        SetDlgItemTextW(dialog_, IDC_CASE_FILTER, Tr(L"Match case"));
        SetDlgItemTextW(dialog_, IDC_REFINE_FILTER, Tr(L"Within results"));
        SetDlgItemTextW(dialog_, IDC_USE_REGEX, Tr(L"Regex"));
        SetDlgItemTextW(dialog_, IDC_APPLY_FILTER, Tr(L"Apply"));
    } else {
        SetWindowTextW(dialog_, Tr(L"Matches"));
        SetDlgItemTextW(dialog_, IDC_BEFORE_LABEL, Tr(L"Before"));
        SetDlgItemTextW(dialog_, IDC_AFTER_LABEL, Tr(L"After"));
        SetDlgItemTextW(dialog_, IDC_COPY_MATCHES, Tr(L"Copy matches"));
    }
    SetDlgItemTextW(dialog_, IDC_COPY_LINES, Tr(L"Copy lines"));
    SetDlgItemTextW(dialog_, IDC_EXPORT_LINES, Tr(L"Export…"));
    SetDlgItemTextW(dialog_, IDC_RESULTS_TAB, Tr(L"New Tab"));
    SetDlgItemTextW(dialog_, IDOK, Tr(L"Go"));
    SetDlgItemTextW(dialog_, IDCANCEL, Tr(L"Close"));
}

void MatchListWindow::Update(const std::shared_ptr<SearchMatches>& hits, bool ready,
                             const std::wstring& status) {
    const bool reset = hits_ != hits;
    const bool start = ready && (!ready_ || reset);
    if (reset) {
        ResetRows();
        hits_ = hits;
    }
    ready_ = ready;
    searchStatus_ = status;
    if (!LineMode() || !ready)
        Display(LineMode() || !hits ? 0 : hits->Size(), status);
    if (open_ && start)
        StartRows();
}

void MatchListWindow::Display(std::uint64_t count, const std::wstring& status) {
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
    const auto place = [&](int id, int x, int y, int w, int h = 24) {
        MoveWindow(GetDlgItem(dialog_, id), x, y, std::max(1, w), px(h), TRUE);
    };
    const auto top = px(filtering_ ? 68 : 40);
    if (filtering_) {
        const auto field = (width - px(220)) / 2;
        place(IDC_INCLUDE_LABEL, px(8), px(11), px(60));
        place(IDC_INCLUDE, px(68), px(8), field);
        place(IDC_EXCLUDE_LABEL, px(76) + field, px(11), px(60));
        place(IDC_EXCLUDE, px(136) + field, px(8), field);
        place(IDC_APPLY_FILTER, width - px(78), px(7), px(70), 26);
        place(IDC_USE_REGEX, px(8), px(37), px(104));
        place(IDC_CASE_FILTER, px(116), px(37), px(116));
        place(IDC_REFINE_FILTER, px(236), px(37), px(175));
    } else {
        place(IDC_BEFORE_LABEL, px(8), px(11), px(60));
        place(IDC_BEFORE, px(68), px(8), px(46));
        place(IDC_AFTER_LABEL, px(128), px(11), px(60));
        place(IDC_AFTER, px(188), px(8), px(46));
    }
    const auto listHeight = std::max(1, height - top - px(65));
    MoveWindow(list_, px(8), top, std::max(1, width - px(16) - bar), listHeight, TRUE);
    MoveWindow(scroll_, width - px(8) - bar, top, bar, listHeight, TRUE);
    place(IDC_MATCH_SUMMARY, px(8), height - px(60), width - px(16), 20);
    const int y = height - px(34);
    place(IDC_COPY_LINES, px(8), y, px(90), 26);
    if (!filtering_)
        place(IDC_COPY_MATCHES, px(104), y, px(118), 26);
    place(IDC_EXPORT_LINES, px(filtering_ ? 104 : 228), y, px(78), 26);
    place(IDC_RESULTS_TAB, px(filtering_ ? 188 : 312), y, px(85), 26);
    place(IDOK, width - px(158), y, px(72), 26);
    place(IDCANCEL, width - px(80), y, px(72), 26);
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
        const auto dc = GetDC(list_);
        const auto old = dc ? SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(list_, WM_GETFONT, 0, 0))) : nullptr;
        for (auto row = top_; row < top_ + shown; ++row) {
            const auto line = LineMode() ? LineText(row) : excerpt_(row);
            SIZE size{};
            if (dc && GetTextExtentPoint32W(dc, line.data(), static_cast<int>(line.size()), &size))
                extent_ = std::max(extent_, size.cx + (LineMode() ? MulDiv(100, GetDpiForWindow(dialog_), 96) : 12));
            const auto index = SendMessageW(list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(line.c_str()));
            if (index >= 0 && !filtering_ && LineMode() && marked_.Contains(lines_.Line(row)))
                SendMessageW(list_, LB_SETITEMDATA, index, 1);
        }
        if (dc) {
            SelectObject(dc, old);
            ReleaseDC(list_, dc);
        }
        SendMessageW(list_, LB_SETHORIZONTALEXTENT, extent_, 0);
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
    if (!selection_ || *selection_ < top_ || *selection_ >= top_ + renderedCount_)
        return;
    if (!LineMode()) {
        jump_(*selection_);
        return;
    }
    const auto line = lines_.Line(*selection_);
    if (filtering_)
        Close();
    else if (hits_) {
        const auto start = SendMessageW(document_, SCI_POSITIONFROMLINE, line, 0);
        const auto row = hits_->LowerBound(start);
        if (const auto hit = hits_->At(row); hit &&
            SendMessageW(document_, SCI_LINEFROMPOSITION, hit->begin, 0) == static_cast<LRESULT>(line)) {
            jump_(row);
            return;
        }
    }
    reveal_(line);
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
        if (!self->filtering_) {
            for (auto id : {IDC_BEFORE, IDC_AFTER}) {
                SendDlgItemMessageW(dialog, id, EM_SETLIMITTEXT, 3, 0);
                SetDlgItemInt(dialog, id, 0, FALSE);
            }
        }
        SendMessageW(self->list_, LB_SETITEMHEIGHT, 0, MulDiv(19, GetDpiForWindow(dialog), 96));
        self->UpdateButtons();
        SetDlgItemTextW(dialog, IDC_MATCH_SUMMARY, self->status_.c_str());
        self->Layout();
        return TRUE;
    }
    const auto self = reinterpret_cast<MatchListWindow*>(GetWindowLongPtrW(dialog, DWLP_USER));
    return self ? self->Dispatch(message, wParam, lParam) : FALSE;
}

INT_PTR MatchListWindow::Dispatch(UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_DRAWITEM: {
        const auto& item = *reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
        if (item.hwndItem != list_ || item.itemID == UINT(-1))
            return FALSE;
        const auto length = SendMessageW(list_, LB_GETTEXTLEN, item.itemID, 0);
        if (length < 0)
            return FALSE;
        std::wstring text(length + 1, 0);
        SendMessageW(list_, LB_GETTEXT, item.itemID, reinterpret_cast<LPARAM>(text.data()));
        const bool selected = item.itemState & ODS_SELECTED;
        const auto ink = GetSysColor(selected ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT);
        const int dpi = GetDpiForWindow(dialog_);
        const auto dc = item.hDC;
        const auto saved = SaveDC(dc);
        RECT row = item.rcItem;
        FillRect(dc, &row, GetSysColorBrush(selected ? COLOR_HIGHLIGHT : COLOR_WINDOW));
        SetTextColor(dc, ink);
        SetBkMode(dc, TRANSPARENT);
        if (LineMode() && !filtering_) {
            RECT mark = row;
            row.left = mark.right = row.left + MulDiv(18, dpi, 96);
            if (item.itemData)
                IconManager::Draw(dc, mark, IconId::match, MulDiv(14, dpi, 96), ink);
        }
        row.left += 2;
        constexpr UINT flags = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX;
        const auto split = text.find(L'\t');
        if (LineMode() && split != text.npos) {
            RECT number = row;
            number.right = row.left + MulDiv(68, dpi, 96);
            DrawTextW(dc, text.data(), static_cast<int>(split), &number, flags | DT_RIGHT);
            row.left = number.right + MulDiv(10, dpi, 96);
            DrawTextW(dc, text.data() + split + 1, static_cast<int>(length - split - 1), &row, flags);
        } else {
            DrawTextW(dc, text.data(), static_cast<int>(length), &row, flags);
        }
        if ((item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT))
            DrawFocusRect(dc, &item.rcItem);
        RestoreDC(dc, saved);
        return TRUE;
    }
    case WM_GETMINMAXINFO: {
        auto& info = *reinterpret_cast<MINMAXINFO*>(lParam);
        const auto dpi = GetDpiForWindow(dialog_);
        info.ptMinTrackSize = {MulDiv(600, dpi, 96), MulDiv(245, dpi, 96)};
        return TRUE;
    }
    case WM_SIZE: Layout(); return TRUE;
    case WM_TIMER:
        if (wParam == 1)
            ScanRows();
        else if (wParam == 3)
            CopyMatches();
        else if (wParam == 2) {
            KillTimer(dialog_, 2);
            StartRows();
        }
        return TRUE;
    case WM_APP + 47:
        if (writer_.Running() && writer_.Poll()) {
            const auto result = writer_.Wait();
            UpdateButtons();
            if (open_)
                SetDlgItemTextW(dialog_, IDC_MATCH_SUMMARY,
                    result.status == SaveStatus::saved ? Tr(L"Exported") : Tr(L"Export failed"));
        }
        return TRUE;
    case WM_VSCROLL: Scroll(LOWORD(wParam)); return TRUE;
    case WM_CLOSE: Close(); return TRUE;
    case WM_COMMAND: {
        const auto command = LOWORD(wParam);
        if ((command == IDC_BEFORE || command == IDC_AFTER) && HIWORD(wParam) == EN_CHANGE && open_) {
            SetTimer(dialog_, 2, 180, nullptr);
            return TRUE;
        }
        if (command == IDC_APPLY_FILTER) {
            StartRows();
            return TRUE;
        }
        if (command == IDC_COPY_LINES || command == IDC_COPY_MATCHES ||
            command == IDC_RESULTS_TAB || command == IDC_EXPORT_LINES) {
            Output(command);
            return TRUE;
        }
        if (command == IDCANCEL) {
            Close();
            return TRUE;
        }
        if (command == IDC_MATCH_ROWS) {
            const auto row = SendMessageW(list_, LB_GETCURSEL, 0, 0);
            if (row != LB_ERR)
                selection_ = top_ + row;
            if (HIWORD(wParam) == LBN_DBLCLK)
                Jump();
            else
                EnableWindow(GetDlgItem(dialog_, IDOK), row != LB_ERR);
            return TRUE;
        }
        if (command == IDOK) {
            Jump();
            return TRUE;
        }
        break;
    }
    case WM_NCDESTROY:
        ++generation_;
        if (writer_.Running())
            writer_.Wait();
        dialog_ = list_ = scroll_ = nullptr;
        break;
    }
    return FALSE;
}

void MatchListWindow::UpdateButtons() {
    if (!dialog_)
        return;
    const bool available = !scanning_ && !copying_ && (lines_.Size() || (!LineMode() && cursor_)) &&
                           !writer_.Running();
    for (const auto id : {IDC_COPY_LINES, IDC_COPY_MATCHES, IDC_EXPORT_LINES, IDC_RESULTS_TAB}) {
        if (const auto button = GetDlgItem(dialog_, id))
            EnableWindow(button, available);
    }
    if (filtering_) {
        EnableWindow(GetDlgItem(dialog_, IDC_REFINE_FILTER), available);
        EnableWindow(GetDlgItem(dialog_, IDC_APPLY_FILTER), !writer_.Running());
    }
}

void MatchListWindow::ResetRows() {
    ++generation_;
    if (dialog_) {
        KillTimer(dialog_, 1);
        KillTimer(dialog_, 2);
        KillTimer(dialog_, 3);
    }
    copying_ = 0;
    std::string{}.swap(copied_);
    scanning_ = false;
    cursor_ = 0;
    lines_ = {};
    marked_ = {};
    output_ = {};
    extent_ = 0;
    Display(0, L"");
    UpdateButtons();
}

void MatchListWindow::StartRows() {
    if (!open_ || !document_)
        return;
    try {
        if (filtering_) {
            const auto field = [&](int id) {
                const auto box = GetDlgItem(dialog_, id);
                std::wstring value(GetWindowTextLengthW(box) + 1, L'\0');
                value.resize(GetWindowTextW(box, value.data(), static_cast<int>(value.size())));
                return ToUtf8(value);
            };
            const auto error = filter_.Compile(field(IDC_INCLUDE), field(IDC_EXCLUDE),
                IsDlgButtonChecked(dialog_, IDC_USE_REGEX) == BST_CHECKED,
                IsDlgButtonChecked(dialog_, IDC_CASE_FILTER) == BST_CHECKED);
            if (!error.empty()) {
                SetDlgItemTextW(dialog_, IDC_MATCH_SUMMARY, (Tr(L"Invalid regular expression: ") + ToWide(error)).c_str());
                return;
            }
            refine_ = IsDlgButtonChecked(dialog_, IDC_REFINE_FILTER) == BST_CHECKED;
            if (refine_)
                scope_ = std::move(lines_);
            else
                scope_ = {};
            CheckDlgButton(dialog_, IDC_REFINE_FILTER, BST_UNCHECKED);
        } else {
            before_ = GetDlgItemInt(dialog_, IDC_BEFORE, nullptr, FALSE);
            after_ = GetDlgItemInt(dialog_, IDC_AFTER, nullptr, FALSE);
        }
        ResetRows();
        if (!LineMode() && hits_)
            Display(hits_->Size(), searchStatus_);
        if (!filtering_ && (!ready_ || !hits_))
            return;
        scanning_ = true;
        UpdateButtons();
        SetTimer(dialog_, 1, 10, nullptr);
        ScanRows();
    } catch (...) {
        ResetRows();
        SetDlgItemTextW(dialog_, IDC_MATCH_SUMMARY, Tr(L"Could not prepare the search pattern"));
    }
}

void MatchListWindow::AddRows(std::size_t first, std::size_t last) {
    const auto count = static_cast<std::size_t>(SendMessageW(document_, SCI_GETLINECOUNT, 0, 0));
    const auto from = first - std::min(first, before_);
    const auto to = std::min(count - 1, last + after_);
    if (LineMode()) {
        if (!filtering_)
            marked_.Add(first, last);
        lines_.Add(from, to);
    }
    const auto start = SendMessageW(document_, SCI_POSITIONFROMLINE, from, 0);
    const auto end = to + 1 < count ? SendMessageW(document_, SCI_POSITIONFROMLINE, to + 1, 0) :
        SendMessageW(document_, SCI_GETLENGTH, 0, 0);
    output_.Append(start, end);
}

void MatchListWindow::ScanRows() {
    if (!scanning_)
        return;
    try {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(5);
        const auto doc = [this](UINT message, WPARAM w = 0, LPARAM l = 0) {
            return SendMessageW(document_, message, w, l);
        };
        const auto count = filtering_ ? static_cast<std::size_t>(doc(SCI_GETLINECOUNT)) : hits_->Size();
        while (cursor_ < count) {
            const auto i = cursor_++;
            if (filtering_) {
                if (!refine_ || scope_.Contains(i)) {
                    const auto from = doc(SCI_POSITIONFROMLINE, i);
                    const auto length = doc(SCI_GETLINEENDPOSITION, i) - from;
                    const auto part = length ? reinterpret_cast<const char*>(doc(SCI_GETRANGEPOINTER, from, length)) : "";
                    if (!part)
                        throw std::bad_alloc();
                    if ((length || i + 1 != count) && filter_.Accept({part, static_cast<std::size_t>(length)}))
                        AddRows(i, i);
                }
            } else if (const auto hit = hits_->At(i)) {
                const auto first = doc(SCI_LINEFROMPOSITION, hit->begin);
                const auto last = doc(SCI_LINEFROMPOSITION, hit->end > hit->begin ? hit->end - 1 : hit->begin);
                AddRows(first, last);
            }
            if (std::chrono::steady_clock::now() >= deadline)
                break;
        }
        if (cursor_ == count) {
            KillTimer(dialog_, 1);
            scanning_ = false;
            scope_ = {};
            UpdateButtons();
        }
        if (LineMode()) {
            const auto label = TrFormat(L"{} lines", lines_.Size());
            Display(lines_.Size(), scanning_ ? Tr(L"Counting… ") + std::to_wstring(cursor_) + L" / " +
                std::to_wstring(count) : filtering_ ? label : searchStatus_ + L"  ·  " + label);
        }
    } catch (...) {
        ResetRows();
        SetDlgItemTextW(dialog_, IDC_MATCH_SUMMARY, Tr(L"Could not process the lines."));
    }
}

std::wstring MatchListWindow::LineText(std::size_t row) const {
    const auto line = lines_.Line(row);
    const auto start = SendMessageW(document_, SCI_POSITIONFROMLINE, line, 0);
    const auto length = std::min<LRESULT>(4096, SendMessageW(document_, SCI_GETLINEENDPOSITION, line, 0) - start);
    std::wstring label = std::to_wstring(line + 1) + L"\t";
    if (length > 0) {
        const auto data = reinterpret_cast<const char*>(SendMessageW(document_, SCI_GETRANGEPOINTER, start, length));
        if (data) {
            auto end = length;
            const bool clipped = start + length < SendMessageW(document_, SCI_GETLINEENDPOSITION, line, 0);
            if (clipped)
                end = SendMessageW(document_, SCI_POSITIONBEFORE, start + length, 0) - start;
            std::wstring text(end, L'\0');
            text.resize(MultiByteToWideChar(CP_UTF8, 0, data, static_cast<int>(end), text.data(), static_cast<int>(end)));
            for (auto& c : text)
                if (c < L' ') c = L' ';
            label += text;
            if (clipped)
                label += L"…";
        }
    }
    return label;
}

bool MatchListWindow::ReadBytes(std::size_t offset, std::span<char> buffer) const {
    return output_.Read(offset, buffer, [this](std::size_t pos, std::span<char> part) {
        const auto p = reinterpret_cast<const char*>(SendMessageW(document_, SCI_GETRANGEPOINTER, pos, part.size()));
        if (!p)
            return false;
        std::memcpy(part.data(), p, part.size());
        return true;
    });
}

void MatchListWindow::Output(int command) {
    if (scanning_ || copying_ || !cursor_ || writer_.Running())
        return;
    try {
        if (command == IDC_EXPORT_LINES) {
            Export();
            return;
        }
        if (command == IDC_RESULTS_TAB) {
            TextSource source{output_.Size(), [this](std::size_t pos, std::span<char> part) {
                return ReadBytes(pos, part);
            }};
            if (!SendMessageW(GetAncestor(document_, GA_ROOT), editorNewResults, 0, reinterpret_cast<LPARAM>(&source)))
                throw std::bad_alloc();
            return;
        }
        if (command == IDC_COPY_MATCHES && hits_) {
            copying_ = 1;
            UpdateButtons();
            SetTimer(dialog_, 3, 10, nullptr);
            CopyMatches();
            return;
        }
        std::string value(output_.Size(), '\0');
        if (!ReadBytes(0, value))
            throw std::bad_alloc();
        SendMessageW(document_, SCI_COPYTEXT, value.size(), reinterpret_cast<LPARAM>(value.data()));
    } catch (...) {
        SetDlgItemTextW(dialog_, IDC_MATCH_SUMMARY, Tr(L"Could not process the lines."));
    }
}

void MatchListWindow::Export() {
    wchar_t path[32768] = L"results.txt";
    OPENFILENAMEW choice{sizeof(choice)};
    choice.hwndOwner = dialog_;
    choice.lpstrFile = path;
    choice.nMaxFile = static_cast<DWORD>(std::size(path));
    choice.lpstrDefExt = L"txt";
    choice.lpstrFilter = L"UTF-8 (*.txt)\0*.txt\0*.*\0*.*\0";
    choice.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    const auto expected = generation_;
    if (!GetSaveFileNameW(&choice) || generation_ != expected)
        return;
    const auto target = DocumentPath::Inspect(path);
    if (SendMessageW(GetAncestor(document_, GA_ROOT), editorFileInUse, 0, reinterpret_cast<LPARAM>(&target))) {
        SetDlgItemTextW(dialog_, IDC_MATCH_SUMMARY, Tr(L"Destination already open."));
        return;
    }
    TextSource source{output_.Size(), [this, expected](std::size_t pos, std::span<char> data) {
        return expected == generation_ && ReadBytes(pos, data);
    }};
    writer_.Start(dialog_, WM_APP + 47, [this, target, source = std::move(source)] {
        TextSource stream{source.size, [&](std::size_t pos, std::span<char> data) {
            return writer_.Read(source, pos, data);
        }};
        return SaveStream(target.path, stream, Encoding::utf8, false, &target.snapshot);
    });
    UpdateButtons();
    SetDlgItemTextW(dialog_, IDC_MATCH_SUMMARY, Tr(L"    ·    Saving…"));
}

void MatchListWindow::CopyMatches() {
    if (!copying_ || !hits_)
        return;
    try {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(5);
        const auto count = hits_->Size();
        while (copying_ <= count) {
            const auto hit = hits_->At(copying_ - 1);
            if (!hit)
                throw std::runtime_error("Missing match");
            if (copying_ > 1)
                copied_ += "\r\n";
            if (const auto size = hit->end - hit->begin) {
                const auto bytes = reinterpret_cast<const char*>(SendMessageW(document_, SCI_GETRANGEPOINTER, hit->begin, size));
                if (!bytes)
                    throw std::bad_alloc();
                copied_.append(bytes, size);
            }
            ++copying_;
            if (std::chrono::steady_clock::now() >= deadline)
                return;
        }
        SendMessageW(document_, SCI_COPYTEXT, copied_.size(), reinterpret_cast<LPARAM>(copied_.data()));
    } catch (...) {
        SetDlgItemTextW(dialog_, IDC_MATCH_SUMMARY, Tr(L"Could not process the lines."));
    }
    KillTimer(dialog_, 3);
    copying_ = 0;
    std::string{}.swap(copied_);
    UpdateButtons();
}
