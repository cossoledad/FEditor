#include "file_search_window.h"
#include "editor_tab.h"
#include "localization.h"
#include "resource.h"
#include <commctrl.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include <algorithm>
#include <climits>

namespace {
constexpr UINT searchProgress = WM_APP + 84;

std::wstring ReadText(HWND control) {
    std::wstring value(GetWindowTextLengthW(control) + 1, L'\0');
    value.resize(GetWindowTextW(control, value.data(), static_cast<int>(value.size())));
    return value;
}

void ChooseFolder(HWND owner, HWND edit) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return;
    dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_DONTADDTORECENT);
    ComPtr<IShellItem> item;
    if (SUCCEEDED(SHCreateItemFromParsingName(ReadText(edit).c_str(), nullptr, IID_PPV_ARGS(&item)))) {
        dialog->SetFolder(item.Get());
        item.Reset();
    }
    if (SUCCEEDED(dialog->Show(owner)) && SUCCEEDED(dialog->GetResult(&item))) {
        PWSTR path = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            SetWindowTextW(edit, path);
            CoTaskMemFree(path);
        }
    }
}
}

void FileSearchWindow::Show(HWND owner, std::wstring selection, const std::filesystem::path& directory,
                            Collect collect, Open open) {
    collect_ = std::move(collect);
    open_ = std::move(open);
    closing_ = false;
    if (!dialog_) {
        if (!CreateDialogParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_FILE_SEARCH), owner,
                                Proc, reinterpret_cast<LPARAM>(this))) {
            MessageBoxW(owner, Tr(L"Could not open search."), L"FEditor", MB_ICONERROR);
            return;
        }
        SetDlgItemTextW(dialog_, IDC_FS_FOLDER, directory.c_str());
    }
    ShowWindow(dialog_, SW_SHOWNORMAL);
    SetForegroundWindow(dialog_);
    if (!job_.Running() && !selection.empty()) {
        const bool multiline = selection.find_first_of(L"\r\n") != selection.npos;
        const auto mode = multiline ? SearchMode::regex : SearchMode::literal;
        SendMessageW(Control(IDC_FS_MODE), CB_SETCURSEL, static_cast<WPARAM>(mode), 0);
        SetDlgItemTextW(dialog_, IDC_FS_QUERY, QuoteSearchSelection(mode, selection).c_str());
        Controls();
    }
    SetFocus(Control(IDC_FS_QUERY));
    SendMessageW(Control(IDC_FS_QUERY), EM_SETSEL, 0, -1);
}

void FileSearchWindow::Localize() {
    if (!dialog_)
        return;
    SetWindowTextW(dialog_, Tr(L"Find in Files"));
    const auto set = [&](int id, const wchar_t* text) { SetDlgItemTextW(dialog_, id, Tr(text)); };
    set(IDC_FS_FIND_LABEL, L"Find");
    set(IDC_FS_SCOPE_LABEL, L"Scope");
    set(IDC_FS_FILES_LABEL, L"Files");
    set(IDC_FS_SKIP_LABEL, L"Skip folders");
    set(IDC_FS_BROWSE, L"Browse");
    set(IDC_FS_CASE, L"Match case");
    set(IDC_FS_WORD, L"Whole word");
    set(IDC_FS_RECURSE, L"Subfolders");
    set(IDC_FS_PREVIOUS, L"Previous  Shift+F4");
    set(IDC_FS_NEXT, L"Next  F4");
    set(IDC_FS_GO, L"Go");
    set(IDCANCEL, L"Close");
    const auto combo = [&](int id, std::initializer_list<const wchar_t*> labels) {
        const auto box = Control(id);
        const auto selection = SendMessageW(box, CB_GETCURSEL, 0, 0);
        SendMessageW(box, CB_RESETCONTENT, 0, 0);
        for (const auto text : labels)
            SendMessageW(box, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(Tr(text)));
        SendMessageW(box, CB_SETCURSEL, selection < 0 ? 0 : selection, 0);
    };
    combo(IDC_FS_MODE, {L"Literal", L"Wildcards", L"Regular expression"});
    combo(IDC_FS_SCOPE, {L"Open tabs", L"Folder"});
    int i = 0;
    for (const auto name : {L"File", L"Line", L"Hits", L"Text", L"Path"}) {
        LVCOLUMNW column{LVCF_TEXT | LVCF_FMT};
        column.pszText = const_cast<wchar_t*>(Tr(name));
        column.fmt = i == 1 || i == 2 ? LVCFMT_RIGHT : LVCFMT_LEFT;
        if (!ListView_SetColumn(list_, i, &column))
            ListView_InsertColumn(list_, i, &column);
        ++i;
    }
    Controls();
    if (search_ && !summary_.empty() && search_->Error().empty())
        Update();
}

void FileSearchWindow::Layout() {
    RECT area{};
    GetClientRect(dialog_, &area);
    RECT design{0, 0, 514, 295};
    MapDialogRect(dialog_, &design);
    const auto dx = area.right - design.right, dy = area.bottom - design.bottom;
    const auto move = [&](int id, int x, int y, int width, int height, int grow, int bottom = 0) {
        RECT r{x,y,x+width,y+height};
        MapDialogRect(dialog_, &r);
        MoveWindow(Control(id), r.left + (grow == 2 ? dx : 0), r.top + (bottom == 2 ? dy : 0),
                   r.right - r.left + (grow == 1 ? dx : 0), r.bottom - r.top + (bottom == 1 ? dy : 0), TRUE);
    };
    move(IDC_FS_QUERY,58,8,268,15,1);
    move(IDC_FS_MODE,332,8,105,70,2);
    move(IDOK,443,7,63,17,2);
    move(IDC_FS_FOLDER,172,29,265,15,1);
    move(IDC_FS_BROWSE,443,28,63,17,2);
    move(IDC_FS_EXCLUDE,293,50,213,15,1);
    move(IDC_FS_LIST,8,89,498,153,1,1);
    move(IDC_FS_STATUS,8,248,498,14,1,2);
    move(IDC_FS_PREVIOUS,8,270,98,17,0,2);
    move(IDC_FS_NEXT,112,270,85,17,0,2);
    move(IDC_FS_GO,374,270,63,17,2,2);
    move(IDCANCEL,443,270,63,17,2,2);
    GetClientRect(list_, &area);
    int col = 0;
    for (const int percent : {20, 9, 8, 36, 27})
        ListView_SetColumnWidth(list_, col++, std::max(1, (static_cast<int>(area.right) -
            GetSystemMetricsForDpi(SM_CXVSCROLL, GetDpiForWindow(dialog_))) * percent / 100));
}

void FileSearchWindow::Controls() {
    const bool busy = job_.Running();
    const bool folder = SendMessageW(Control(IDC_FS_SCOPE), CB_GETCURSEL, 0, 0) == 1;
    for (int id : {IDC_FS_FOLDER, IDC_FS_BROWSE, IDC_FS_EXCLUDE, IDC_FS_RECURSE})
        EnableWindow(Control(id), folder && !busy);
    for (int id : {IDC_FS_QUERY, IDC_FS_CASE, IDC_FS_MASK, IDC_FS_SCOPE, IDC_FS_MODE})
        EnableWindow(Control(id), !busy);
    EnableWindow(Control(IDC_FS_WORD), !busy && SendMessageW(Control(IDC_FS_MODE), CB_GETCURSEL, 0, 0) == 0);
    SetDlgItemTextW(dialog_, IDOK, Tr(busy ? L"Cancel" : L"Search"));
    for (int id : {IDC_FS_GO, IDC_FS_PREVIOUS, IDC_FS_NEXT})
        EnableWindow(Control(id), visibleRows_ != 0);
}

void FileSearchWindow::Start() {
    if (job_.Running()) {
        stop_.request_stop();
        return;
    }
    const bool folder = SendMessageW(Control(IDC_FS_SCOPE), CB_GETCURSEL, 0, 0) == 1;
    FileQuery query;
    query.text = ReadText(Control(IDC_FS_QUERY));
    if (query.text.empty())
        return Status(Tr(L"Enter search text."));
    if (folder) {
        query.folder = ReadText(Control(IDC_FS_FOLDER));
        if (query.folder.empty())
            return Status(Tr(L"Choose a folder."));
    }
    query.files = ReadText(Control(IDC_FS_MASK));
    query.excluded = ReadText(Control(IDC_FS_EXCLUDE));
    query.mode = static_cast<SearchMode>(SendMessageW(Control(IDC_FS_MODE), CB_GETCURSEL, 0, 0));
    query.recursive = IsDlgButtonChecked(dialog_, IDC_FS_RECURSE) == BST_CHECKED;
    query.matchCase = IsDlgButtonChecked(dialog_, IDC_FS_CASE) == BST_CHECKED;
    query.wholeWord = IsDlgButtonChecked(dialog_, IDC_FS_WORD) == BST_CHECKED;
    auto buffers = collect_(folder);
    stop_ = std::stop_source{};
    cachedRow_ = -1;
    selected_ = -1;
    index_ = 0;
    pending_.reset();
    visibleRows_ = 0;
    ListView_SetItemCount(list_, 0);
    search_ = std::make_unique<FileSearch>();
    const auto stop = stop_.get_token();
    // Only the window thread may read Scintilla. The worker borrows one
    // bounded block at a time, and each read checks the document revision.
    for (auto& buffer : buffers) {
        if (buffer.text.read) {
            auto source = std::move(buffer.text);
            buffer.text = {source.size, [this, source = std::move(source), stop](std::size_t at, std::span<char> bytes) {
                return !stop.stop_requested() && job_.Read(source, at, bytes);
            }};
        }
    }
    SetTimer(dialog_, 1, 60, nullptr);
    job_.Start(dialog_, searchProgress, [this, query = std::move(query), buffers = std::move(buffers), stop] {
        return search_->Run(query, buffers, stop);
    });
    Controls();
    SetFocus(Control(IDOK));
    Update();
}

void FileSearchWindow::Status(const std::wstring& text) {
    SetDlgItemTextW(dialog_, IDC_FS_STATUS, text.c_str());
}

void FileSearchWindow::Update() {
    const auto state = search_->Progress();
    const auto count = static_cast<int>(std::min<std::size_t>(state.rows, INT_MAX));
    if (count != visibleRows_) {
        const bool first = !visibleRows_;
        visibleRows_ = count;
        ListView_SetItemCountEx(list_, count, LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);
        if (first)
            Controls();
    }
    auto label = TrFormat(L"{} hits  ·  {} lines  ·  {} of {} files  ·  {} skipped",
                          state.hits, state.rows, state.matching, state.files, state.skipped);
    if (job_.Running())
        label = std::wstring(Tr(L"Searching…")) + L"  " + label;
    if (label != summary_)
        Status(summary_ = std::move(label));
}

void FileSearchWindow::Poll() {
    if (!job_.Running() || !job_.Poll())
        return;
    const auto outcome = job_.Wait();
    if (closing_) {
        DestroyWindow(dialog_);
        return;
    }
    Controls();
    Update();
    if (outcome == SearchOutcome::failed) {
        const auto error = search_->Error();
        Status(error.empty() ? Tr(L"Search failed.") : error);
    } else if (outcome == SearchOutcome::canceled) {
        Status(std::wstring(Tr(L"Search canceled")) + L"  " + summary_);
    } else if (visibleRows_) {
        if (GetActiveWindow() == dialog_ && GetFocus() == Control(IDOK))
            SetFocus(list_);
        if (selected_ < 0)
            ListView_SetItemState(list_, 0, LVIS_FOCUSED, LVIS_FOCUSED);
    }
}

void FileSearchWindow::Jump(int row, std::size_t index) {
    if (row < 0 || row >= visibleRows_)
        return;
    pending_ = search_->At(row, index);
    if (!pending_)
        return;
    selected_ = row;
    index_ = index;
    ListView_SetItemState(list_, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(list_, row, FALSE);
    destination_ = open_(pending_->target);
    Reveal();
    if (pending_)
        SetTimer(dialog_, 1, 60, nullptr);
}

void FileSearchWindow::Reveal() {
    if (!pending_)
        return;
    const auto result = (GetWindowLongPtrW(destination_, GWL_STYLE) & WS_VISIBLE)
        ? RevealEditorHit(destination_, *pending_) : RevealResult::stale;
    if (result == RevealResult::waiting)
        return;
    if (result == RevealResult::stale)
        Status(Tr(L"Result changed or closed. Search again."));
    else
        Status(summary_ + L"    " + TrFormat(L"Match {} / {}", index_ + 1, pending_->count));
    pending_.reset();
}

void FileSearchWindow::Step(bool previous) try {
    if (!dialog_ || !visibleRows_)
        return;
    int row = selected_;
    std::size_t index = index_;
    if (row < 0) {
        row = previous ? visibleRows_ - 1 : 0;
        index = previous ? search_->At(row)->count - 1 : 0;
    } else if (previous) {
        if (index)
            --index;
        else {
            row = row ? row - 1 : visibleRows_ - 1;
            index = search_->At(row)->count - 1;
        }
    } else if (++index >= search_->At(row)->count) {
        index = 0;
        row = (row + 1) % visibleRows_;
    }
    Jump(row, index);
} catch (...) {
    pending_.reset();
    Status(Tr(L"Search failed."));
}

bool FileSearchWindow::Translate(MSG& message) {
    if (!dialog_ || !(message.hwnd == dialog_ || IsChild(dialog_, message.hwnd)))
        return false;
    if (message.message == WM_KEYDOWN && message.wParam == VK_F4) {
        Step(GetKeyState(VK_SHIFT) < 0);
        return true;
    }
    if (message.message == WM_KEYDOWN && message.wParam == VK_RETURN && message.hwnd == list_) {
        SendMessageW(dialog_, WM_COMMAND, IDC_FS_GO, 0);
        return true;
    }
    return IsDialogMessageW(dialog_, &message) != FALSE;
}

INT_PTR CALLBACK FileSearchWindow::Proc(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    auto self = reinterpret_cast<FileSearchWindow*>(GetWindowLongPtrW(hwnd, DWLP_USER));
    if (message == WM_INITDIALOG) {
        self = reinterpret_cast<FileSearchWindow*>(l);
        SetWindowLongPtrW(hwnd, DWLP_USER, l);
        self->dialog_ = hwnd;
    }
    if (!self)
        return FALSE;
    try {
        return self->Handle(message, w, l);
    } catch (...) {
        self->stop_.request_stop();
        self->Status(Tr(L"Search failed."));
        return TRUE;
    }
}

INT_PTR FileSearchWindow::Handle(UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_INITDIALOG: {
        RECT frame{};
        GetWindowRect(dialog_, &frame);
        minimum_ = {frame.right - frame.left, frame.bottom - frame.top};
        list_ = Control(IDC_FS_LIST);
        ListView_SetExtendedListViewStyle(list_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
        ListView_SetUnicodeFormat(list_, TRUE);
        CheckDlgButton(dialog_, IDC_FS_RECURSE, BST_CHECKED);
        SendMessageW(Control(IDC_FS_QUERY), EM_SETLIMITTEXT, 65535, 0);
        SetDlgItemTextW(dialog_, IDC_FS_EXCLUDE, L".git;.svn");
        SendMessageW(Control(IDC_FS_MASK), EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"*.log;*.txt"));
        SendMessageW(Control(IDC_FS_EXCLUDE), EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L".git;build;node_modules"));
        Localize();
        Layout();
        return TRUE;
    }
    case WM_SIZE:
        if (w != SIZE_MINIMIZED && list_)
            Layout();
        return TRUE;
    case WM_GETMINMAXINFO:
        reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = {minimum_.cx, minimum_.cy};
        return TRUE;
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case IDOK: Start(); return TRUE;
        case IDCANCEL:
            if (job_.Running() && !l) {
                stop_.request_stop();
                return TRUE;
            }
            SendMessageW(dialog_, WM_CLOSE, 0, 0);
            return TRUE;
        case IDC_FS_BROWSE: {
            const auto result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            ChooseFolder(dialog_, Control(IDC_FS_FOLDER));
            if (SUCCEEDED(result))
                CoUninitialize();
            return TRUE;
        }
        case IDC_FS_SCOPE: case IDC_FS_MODE:
            if (HIWORD(w) == CBN_SELCHANGE)
                Controls();
            return TRUE;
        case IDC_FS_NEXT: case IDC_FS_PREVIOUS:
            Step(LOWORD(w) == IDC_FS_PREVIOUS);
            return TRUE;
        case IDC_FS_GO: {
            const auto row = ListView_GetNextItem(list_, -1, LVNI_SELECTED);
            Jump(row < 0 ? 0 : row, 0);
            return TRUE;
        }
        }
        break;
    case WM_NOTIFY: {
        const auto& header = *reinterpret_cast<NMHDR*>(l);
        if (header.hwndFrom != list_ || !search_)
            break;
        if (header.code == LVN_GETDISPINFOW) {
            auto& item = reinterpret_cast<NMLVDISPINFOW*>(l)->item;
            if ((item.mask & LVIF_TEXT) && item.iItem >= 0) {
                if (item.iItem != cachedRow_) {
                    cachedHit_ = search_->At(item.iItem);
                    cachedRow_ = item.iItem;
                }
                const auto& hit = cachedHit_;
                if (!hit)
                    return TRUE;
                switch (item.iSubItem) {
                case 0: cell_ = hit->target.label; break;
                case 1: cell_ = std::to_wstring(hit->line); break;
                case 2: cell_ = std::to_wstring(hit->count); break;
                case 3: cell_ = hit->excerpt; break;
                default: cell_ = hit->target.path.native(); break;
                }
                if (item.pszText && item.cchTextMax > 0)
                    lstrcpynW(item.pszText, cell_.c_str(), item.cchTextMax);
            }
            return TRUE;
        }
        if (header.code == NM_DBLCLK) {
            const auto row = reinterpret_cast<NMITEMACTIVATE*>(l)->iItem;
            if (row >= 0)
                Jump(row, 0);
            return TRUE;
        }
        break;
    }
    case searchProgress: Poll(); return TRUE;
    case WM_TIMER:
        if (w == 1) {
            if (job_.Running())
                Update();
            Reveal();
            if (!job_.Running() && !pending_)
                KillTimer(dialog_, 1);
        }
        return TRUE;
    case WM_CLOSE:
        if (job_.Running()) {
            closing_ = true;
            stop_.request_stop();
            pending_.reset();
            ShowWindow(dialog_, SW_HIDE);
        } else {
            DestroyWindow(dialog_);
        }
        return TRUE;
    case WM_DESTROY:
        stop_.request_stop();
        if (job_.Running())
            job_.Wait();
        pending_.reset();
        cachedHit_.reset();
        search_.reset();
        summary_.clear();
        visibleRows_ = 0;
        list_ = dialog_ = nullptr;
        return TRUE;
    }
    return FALSE;
}
