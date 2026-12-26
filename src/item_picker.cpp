#include "item_picker.h"
#include "localization.h"
#include "resource.h"
#include <commctrl.h>
#include <algorithm>

namespace {
LRESULT CALLBACK FilterProc(HWND edit, UINT msg, WPARAM key, LPARAM data, UINT_PTR, DWORD_PTR) {
    if (msg == WM_GETDLGCODE)
        return DefSubclassProc(edit, msg, key, data) | DLGC_WANTARROWS;
    if (msg == WM_KEYDOWN && (key == VK_DOWN || key == VK_UP)) {
        SendDlgItemMessageW(GetParent(edit), IDC_HISTORY_FILES, msg, key, data);
        return 0;
    }
    return DefSubclassProc(edit, msg, key, data);
}

void Refresh(HWND dialog, const ItemPicker& picker) {
    const auto list = GetDlgItem(dialog, IDC_HISTORY_FILES);
    const auto edit = GetDlgItem(dialog, IDC_PICK_FILTER);
    std::wstring filter(GetWindowTextLengthW(edit) + 1, L'\0');
    filter.resize(GetWindowTextW(edit, filter.data(), static_cast<int>(filter.size())));
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    const auto dc = GetDC(list);
    const auto font = reinterpret_cast<HFONT>(SendMessageW(list, WM_GETFONT, 0, 0));
    const auto old = font ? SelectObject(dc, font) : nullptr;
    LONG width = 0;
    bool any = false;
    for (std::size_t i = 0; i < picker.labels.size(); ++i) {
        const auto& label = picker.labels[i];
        if (label.empty())
            continue;
        any = true;
        if (!filter.empty() && FindStringOrdinal(FIND_FROMSTART, label.c_str(), -1, filter.c_str(), -1, TRUE) < 0)
            continue;
        const auto row = SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        if (row >= 0)
            SendMessageW(list, LB_SETITEMDATA, row, i);
        SIZE size{};
        GetTextExtentPoint32W(dc, label.data(), static_cast<int>(label.size()), &size);
        width = std::max(width, size.cx);
    }
    if (old)
        SelectObject(dc, old);
    ReleaseDC(list, dc);
    SendMessageW(list, LB_SETHORIZONTALEXTENT, width + 8, 0);
    const bool found = SendMessageW(list, LB_SETCURSEL, 0, 0) != LB_ERR;
    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(list, nullptr, TRUE);
    EnableWindow(GetDlgItem(dialog, IDOK), found);
    EnableWindow(GetDlgItem(dialog, IDC_PICK_REMOVE), found);
    EnableWindow(GetDlgItem(dialog, IDC_PICK_CLEAR), any);
}

INT_PTR CALLBACK PickerProc(HWND dialog, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, l);
        const auto& picker = *reinterpret_cast<ItemPicker*>(l);
        SetWindowTextW(dialog, picker.title);
        SetDlgItemTextW(dialog, IDOK, Tr(L"Open"));
        SetDlgItemTextW(dialog, IDCANCEL, Tr(L"Close"));
        SetDlgItemTextW(dialog, IDC_PICK_REMOVE, Tr(L"Remove"));
        SetDlgItemTextW(dialog, IDC_PICK_CLEAR, Tr(L"Clear All"));
        for (int id : {IDC_PICK_REMOVE, IDC_PICK_CLEAR})
            ShowWindow(GetDlgItem(dialog, id), picker.remove ? SW_SHOW : SW_HIDE);
        const auto edit = GetDlgItem(dialog, IDC_PICK_FILTER);
        SetWindowSubclass(edit, FilterProc, 1, 0);
        SendMessageW(edit, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(Tr(L"Filter…")));
        Refresh(dialog, picker);
        return TRUE;
    }
    if (message != WM_COMMAND)
        return FALSE;
    auto& picker = *reinterpret_cast<ItemPicker*>(GetWindowLongPtrW(dialog, DWLP_USER));
    const auto id = LOWORD(w);
    if (id == IDCANCEL) {
        EndDialog(dialog, 0);
        return TRUE;
    }
    if (id == IDC_PICK_FILTER && HIWORD(w) == EN_CHANGE) {
        Refresh(dialog, picker);
        return TRUE;
    }
    const auto list = GetDlgItem(dialog, IDC_HISTORY_FILES);
    const auto row = SendMessageW(list, LB_GETCURSEL, 0, 0);
    const auto index = static_cast<std::size_t>(SendMessageW(list, LB_GETITEMDATA, row, 0));
    if (id == IDOK || (id == IDC_HISTORY_FILES && HIWORD(w) == LBN_DBLCLK)) {
        if (index < picker.labels.size())
            EndDialog(dialog, index + 1);
        return TRUE;
    }
    if (picker.remove && (id == IDC_PICK_REMOVE || id == IDC_PICK_CLEAR)) {
        if (id == IDC_PICK_CLEAR && MessageBoxW(dialog, Tr(L"Clear this history?"), picker.title,
                MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
            return TRUE;
        if (id == IDC_PICK_REMOVE && index >= picker.labels.size())
            return TRUE;
        const auto target = id == IDC_PICK_CLEAR ? std::nullopt : std::optional(index);
        if (!picker.remove(target)) {
            MessageBoxW(dialog, Tr(L"Could not update history."), picker.title, MB_ICONWARNING);
            return TRUE;
        }
        if (target)
            picker.labels[*target].clear();
        else
            picker.labels.clear();
        Refresh(dialog, picker);
        SetFocus(GetDlgItem(dialog, IDC_PICK_FILTER));
        return TRUE;
    }
    return FALSE;
}
}

std::optional<std::size_t> ItemPicker::Show(HWND owner) {
    const auto result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_OPEN_HISTORY), owner,
                                        PickerProc, reinterpret_cast<LPARAM>(this));
    if (result > 0 && static_cast<std::size_t>(result) <= labels.size())
        return result - 1;
    return {};
}
