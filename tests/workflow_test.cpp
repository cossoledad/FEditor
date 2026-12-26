#include "editor_tab.h"
#include "Scintilla.h"
#include "file_compare.h"
#include "item_picker.h"
#include "resource.h"
#include <richedit.h>
#include <commctrl.h>
#include <fstream>
#include <iostream>

namespace {
#define CHECK(test) do { if (!(test)) { std::cerr << "Line " << __LINE__ << ": " #test "\n"; return 1; } } while (0)

bool Wait(auto ready) {
    const auto start = GetTickCount64();
    while (!ready()) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (GetTickCount64() - start > 8000)
                return false;
            DispatchMessageW(&message);
        }
        if (GetTickCount64() - start > 8000)
            return false;
        MsgWaitForMultipleObjectsEx(0, nullptr, 2, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    return true;
}

// Only drive windows owned by this test thread. Do not touch the desktop clipboard.
HWND Popup(const wchar_t* type) {
    struct Request { const wchar_t* type; HWND result; } request{type, nullptr};
    EnumThreadWindows(GetCurrentThreadId(), [](HWND window, LPARAM data) -> BOOL {
        auto& state = *reinterpret_cast<Request*>(data);
        wchar_t name[64]{};
        GetClassNameW(window, name, 64);
        if (!wcscmp(name, state.type) && IsWindowVisible(window)) {
            state.result = window;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&request));
    return request.result;
}

enum class Step { line, pick, conflict, compare, overwrite, stale, done };
Step step;
std::filesystem::path path;

void CALLBACK DriveDialog(HWND, UINT, UINT_PTR, DWORD) {
    if (step == Step::compare) {
        const auto diff = Popup(L"FEditor.Compare");
        if (!diff)
            return;
        const auto list = FindWindowExW(diff, nullptr, L"LISTBOX", nullptr);
        if (list && SendMessageW(list, LB_GETCOUNT, 0, 0) > 0) {
            std::ofstream(path) << "changed again";
            step = Step::overwrite;
            PostMessageW(diff, WM_CLOSE, 0, 0);
        }
        return;
    }
    const auto dialog = Popup(L"#32770");
    if (!dialog)
        return;
    if (step == Step::line) {
        SetDlgItemTextW(dialog, 100, L"2,3");
        step = Step::done;
        PostMessageW(dialog, WM_COMMAND, IDOK, 0);
    } else if (step == Step::pick) {
        SetDlgItemTextW(dialog, IDC_PICK_FILTER, L"two");
        SendMessageW(dialog, WM_COMMAND, IDC_PICK_REMOVE, 0);
        SetDlgItemTextW(dialog, IDC_PICK_FILTER, L"THREE");
        step = Step::done;
        PostMessageW(dialog, WM_COMMAND, IDOK, 0);
    } else if (step == Step::conflict) {
        step = Step::compare;
        PostMessageW(dialog, TDM_CLICK_BUTTON, 99, 0);
    } else if (step == Step::overwrite) {
        step = Step::stale;
        PostMessageW(dialog, TDM_CLICK_BUTTON, 102, 0);
    } else if (step == Step::stale) {
        step = Step::done;
        PostMessageW(dialog, TDM_CLICK_BUTTON, IDCANCEL, 0);
    }
}
}

int main() {
    const auto instance = GetModuleHandleW(nullptr);
    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    CHECK(InitCommonControlsEx(&controls) && Scintilla_RegisterClasses(instance) && RegisterEditorTab(instance));
    const auto parent = CreateWindowW(L"STATIC", L"", WS_POPUP, -30000, -30000, 900, 700, nullptr, nullptr, instance, nullptr);
    EditorSettings settings;
    settings.floatingSearch = false;
    settings.newEncoding = Encoding::utf16LE;
    settings.spaces = true;
    settings.indentWidth = 2;
    settings.newEol = SC_EOL_LF;
    const auto tab = CreateEditorTab(parent, instance, settings, 1);
    CHECK(tab);
    MoveWindow(tab, 0, 0, 900, 700, FALSE);
    ShowWindow(tab, SW_SHOWNOACTIVATE);
    ShowWindow(parent, SW_SHOWNOACTIVATE);
    const auto page = FindWindowExW(tab, nullptr, L"Scintilla", nullptr);
    const auto command = [&](Command id) { SendMessageW(tab, WM_COMMAND, id, 0); };
    const auto sci = [&](UINT message, WPARAM w = 0, LPARAM l = 0) { return SendMessageW(page, message, w, l); };
    CHECK(page && sci(SCI_GETEOLMODE) == SC_EOL_LF && !sci(SCI_GETUSETABS) && sci(SCI_GETINDENT) == 2);
    CHECK(EditorTabSession(tab).options.encoding == Encoding::utf16LE && !EditorTabHasUnsavedChanges(tab));
    ApplyEditorTabSettings(tab, {});
    CHECK(sci(SCI_GETEOLMODE) == SC_EOL_LF && !sci(SCI_GETUSETABS) && sci(SCI_GETINDENT) == 2);
    ApplyEditorTabSettings(tab, settings);
    sci(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>("abc\n1234\n"));
    sci(SCI_SETSEL, 0, 2);
    const auto timer = SetTimer(nullptr, 0, 35, DriveDialog);
    CHECK(timer);
    step = Step::line;
    NMMOUSE click{};
    click.hdr.hwndFrom = FindWindowExW(tab, nullptr, STATUSCLASSNAMEW, nullptr);
    click.hdr.code = NM_CLICK;
    click.dwItemSpec = 2;
    SendMessageW(tab, WM_NOTIFY, 0, reinterpret_cast<LPARAM>(&click));
    CHECK(step == Step::done && sci(SCI_GETCURRENTPOS) == 6);
    command(navigateBack);
    CHECK(sci(SCI_GETANCHOR) == 0 && sci(SCI_GETCURRENTPOS) == 2);
    command(navigateForward);
    CHECK(sci(SCI_GETCURRENTPOS) == 6);
    sci(SCI_INSERTTEXT, 4, reinterpret_cast<LPARAM>("x"));
    sci(SCI_SETSEL, 0, 0);
    command(navigateBack);
    CHECK(sci(SCI_GETCURRENTPOS) == 5);
    command(navigateForward);
    CHECK(sci(SCI_GETCURRENTPOS) == 0);
    command(undo);
    command(temporaryReadOnly);
    command(deleteLines);
    command(undo);
    CHECK(sci(SCI_GETREADONLY) && sci(SCI_GETLENGTH) == 9);
    click.dwItemSpec = 0;
    SendMessageW(tab, WM_NOTIFY, 0, reinterpret_cast<LPARAM>(&click));
    CHECK(!sci(SCI_GETREADONLY));
    step = Step::pick;
    bool removed = false;
    ItemPicker picker{L"Picker", {L"one", L"two", L"three"}, [&](auto index) {
        removed = index == 1;
        return true;
    }};
    CHECK(picker.Show(parent) == 2 && removed);
    command(showReplace);
    SetDlgItemTextW(tab, findInput, L"abc");
    const auto field = GetDlgItem(tab, replacementInput);
    CHECK(field && SendMessageW(field, EM_GETLIMITTEXT, 0, 0) == 1024);
    // Ctrl+Enter follows the paste path, including escape expansion of the other field.
    BYTE keys[256]{};
    keys[VK_CONTROL] = 0x80;
    SetWindowTextW(field, std::wstring(1023, L'x').c_str());
    SendMessageW(field, EM_SETSEL, 1023, 1023);
    CHECK(SetKeyboardState(keys));
    SendMessageW(field, WM_KEYDOWN, VK_RETURN, 0);
    keys[VK_CONTROL] = 0;
    CHECK(SetKeyboardState(keys));
    CHECK(GetWindowTextLengthW(field) == 1023 && !IsDlgButtonChecked(tab, searchEscapes));
    command(replaceAll);
    CHECK(sci(SCI_GETLENGTH) == 9);
    SetWindowTextW(field, std::wstring(1022, L'x').c_str());
    SendMessageW(field, EM_SETSEL, 1022, 1022);
    keys[VK_CONTROL] = 0x80;
    CHECK(SetKeyboardState(keys));
    SendMessageW(field, WM_KEYDOWN, VK_RETURN, 0);
    keys[VK_CONTROL] = 0;
    CHECK(SetKeyboardState(keys));
    CHECK(GetWindowTextLengthW(field) == 1024 && IsDlgButtonChecked(tab, searchEscapes));
    SetWindowTextW(field, L"x");
    SetDlgItemTextW(tab, findInput, L"aaa");
    command(hideFind);
    sci(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(std::string(1025, 'a').c_str()));
    sci(SCI_SELECTALL);
    command(showReplace);
    CHECK(GetWindowTextLengthW(GetDlgItem(tab, findInput)) == 3);
    command(replaceAll);
    CHECK(sci(SCI_GETLENGTH) == 1025);
    command(hideFind);
    sci(SCI_SETSAVEPOINT);
    path = std::filesystem::temp_directory_path() / ("feditor-wf-" + std::to_string(GetCurrentProcessId()) + ".txt");
    std::ofstream(path) << "disk";
    OpenInEditorTab(tab, DocumentPath::Inspect(path));
    CHECK(Wait([&] { return sci(SCI_GETLENGTH) == 4 && !sci(SCI_GETREADONLY); }));
    sci(SCI_APPENDTEXT, 1, reinterpret_cast<LPARAM>("!"));
    CompareRequest comparison;
    comparison.left = path;
    comparison.rightBytes = "";
    CHECK(CompareFiles(comparison).ExitCode() == 1);
    comparison.rightBytes = "disk";
    CHECK(CompareFiles(comparison).ExitCode() == 0);
    std::ofstream(path) << "external";
    step = Step::conflict;
    command(saveFile);
    CHECK(Wait([&] { return step == Step::done; }));
    CHECK(EditorTabHasUnsavedChanges(tab) && sci(SCI_GETLENGTH) == 5 && sci(SCI_CANUNDO));
    std::string disk;
    std::getline(std::ifstream(path), disk);
    CHECK(disk == "changed again");
    std::filesystem::remove(path);
    KillTimer(nullptr, timer);
    DestroyWindow(parent);
    Scintilla_ReleaseResources();
    return 0;
}
