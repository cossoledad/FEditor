#include "editor_tab.h"
#include "Scintilla.h"
#include "SciLexer.h"
#include <commctrl.h>
#include <fstream>
#include <iostream>

namespace {
#define CHECK(test) do { if (!(test)) { std::cerr << "Line " << __LINE__ << ": " #test "\n"; return 1; } } while (0)

bool Wait(auto ready) {
    const auto start = GetTickCount64();
    while (!ready()) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
            DispatchMessageW(&message);
        if (GetTickCount64() - start > 8000)
            return false;
        MsgWaitForMultipleObjectsEx(0, nullptr, 2, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    return true;
}

struct TestFile {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("feditor-large-" + std::to_string(GetCurrentProcessId()) + ".cpp");
    ~TestFile() {
        std::error_code error;
        std::filesystem::remove(path, error);
    }
};
}

int main() {
    const auto instance = GetModuleHandleW(nullptr);
    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    CHECK(InitCommonControlsEx(&controls) && Scintilla_RegisterClasses(instance) && RegisterEditorTab(instance));
    const auto parent = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 900, 700, nullptr, nullptr, instance, nullptr);
    EditorSettings settings;
    settings.floatingSearch = false;
    const auto tab = CreateEditorTab(parent, instance, settings, 1);
    CHECK(tab);
    MoveWindow(tab, 0, 0, 900, 700, FALSE);
    ShowWindow(tab, SW_SHOW);
    const auto page = FindWindowExW(tab, nullptr, L"Scintilla", nullptr);
    CHECK(page);
    const TestFile file;
    std::string original = "int key1;\r\n/* start\ncontinued */\r";
    const auto first = original.size();
    original += "int key2;\r\nint key3;\n";
    for (int i = 0; i < 100100; ++i)
        original += "int item = 42;\n";
    original += "int key4;\n";
    const auto last = original.size();
    original += "int key5;\n";
    std::ofstream(file.path, std::ios::binary) << original;
    OpenInEditorTab(tab, DocumentPath::Inspect(file.path));
    HWND storage = nullptr;
    CHECK(Wait([&] {
        storage = FindWindowExW(tab, page, L"Scintilla", nullptr);
        return storage && SendMessageW(storage, SCI_GETLENGTH, 0, 0) == static_cast<LRESULT>(original.size());
    }));
    const auto command = [&](Command id) { SendMessageW(tab, WM_COMMAND, id, 0); };
    const auto doc = [&](UINT message, WPARAM w = 0) { return SendMessageW(storage, message, w, 0); };
    const auto text = [&] {
        return std::string_view(reinterpret_cast<const char*>(doc(SCI_GETCHARACTERPOINTER)), doc(SCI_GETLENGTH));
    };
    const auto query = [&](SearchMode mode, const wchar_t* find, const wchar_t* replacement) {
        SendDlgItemMessageW(tab, searchPatternMode, CB_SETCURSEL, static_cast<WPARAM>(mode), 0);
        SendMessageW(tab, WM_COMMAND, MAKEWPARAM(searchPatternMode, CBN_SELCHANGE), 0);
        SetDlgItemTextW(tab, findInput, find);
        SetDlgItemTextW(tab, replacementInput, replacement);
    };
    const auto style = [&](int pos) { return SendMessageW(page, SCI_GETSTYLEAT, pos, 0); };
    CHECK(text() == original);
    CHECK(style(0) == SCE_C_WORD);
    command(temporaryReadOnly);
    CHECK(doc(SCI_GETREADONLY));
    SendMessageW(page, WM_CHAR, 'a', 0);
    command(deleteLines);
    command(eolCr);
    CHECK(text() == original && !doc(SCI_CANUNDO));
    command(documentEnd);
    CHECK(EditorTabSession(tab).view.caret == original.size());
    command(navigateBack);
    CHECK(EditorTabSession(tab).view.caret == 0);
    command(navigateForward);
    CHECK(EditorTabSession(tab).view.caret == original.size());
    command(temporaryReadOnly);
    CHECK(!doc(SCI_GETREADONLY));
    RestoreEditorView(tab, {0, 0, 2});
    CHECK(Wait([&] { return style(0) == SCE_C_COMMENT; }));
    command(toggleSyntax);
    CHECK(style(0) == 0 || style(0) == STYLE_DEFAULT);
    command(toggleSyntax);
    CHECK(Wait([&] { return style(0) == SCE_C_COMMENT; }));

    command(showReplace);
    RestoreEditorView(tab, {last, first, 3});
    SendDlgItemMessageW(tab, inSelection, BM_CLICK, 0, 0);
    CHECK(IsDlgButtonChecked(tab, inSelection) == BST_CHECKED);
    query(SearchMode::regex, L"key([0-9])", L"键$1");
    command(findNext);
    CHECK(Wait([&] { return EditorTabSession(tab).view.anchor == first + 4; }));
    command(findPrevious);
    CHECK(Wait([&] { return EditorTabSession(tab).view.anchor == last - 6; }));
    command(replaceAll);
    CHECK(Wait([&] { return doc(SCI_CANUNDO); }));
    CHECK(text().starts_with("int key1;\r\n/* start\ncontinued */\rint 键2;\r\nint 键3;\n"));
    CHECK(text().ends_with("int 键4;\nint key5;\n"));
    command(undo);
    CHECK(text() == original && !doc(SCI_CANUNDO) && !EditorTabHasUnsavedChanges(tab));
    command(redo);
    CHECK(text().ends_with("int 键4;\nint key5;\n"));
    command(undo);

    RestoreEditorView(tab, {first, first, 3});
    query(SearchMode::regex, L"key(2);\\Rint key(3)", L"pair$1$2");
    command(replaceOne);
    CHECK(text().substr(first).starts_with("int pair23;\n"));
    command(undo);
    CHECK(text() == original);
    query(SearchMode::wildcards, L"key?", L"value");
    command(replaceAll);
    CHECK(Wait([&] { return doc(SCI_CANUNDO); }));
    CHECK(text().starts_with("int value;") && text().ends_with("int value;\nint value;\n"));
    command(undo);
    CHECK(text() == original);

    query(SearchMode::literal, L"item", L"long_variable_name");
    command(replaceAll);
    command(replaceAll); // cancel during preparation
    CHECK(!doc(SCI_CANUNDO) && text() == original);
    const auto start = GetTickCount64();
    command(replaceAll);
    CHECK(Wait([&] { return doc(SCI_CANUNDO); }));
    std::cout << "100100 replacements in " << GetTickCount64() - start << " ms\n";
    CHECK(text().find("item") == text().npos && text().find("long_variable_name") != text().npos);
    CHECK(text().size() == original.size() + 100100 * 14);
    command(undo);
    CHECK(text() == original && !doc(SCI_CANUNDO));
    command(redo);
    CHECK(text().size() == original.size() + 100100 * 14);
    command(undo);

    const auto oldEol = doc(SCI_GETEOLMODE);
    RestoreEditorView(tab, {last, first, 3});
    command(eolCrLf);
    CHECK(doc(SCI_GETEOLMODE) == SC_EOL_CRLF && doc(SCI_GETLINECOUNT) == 100108);
    CHECK(text().starts_with("int key1;\r\n/* start\r\ncontinued */\r\nint key2;"));
    CHECK(text().ends_with("int key4;\r\nint key5;\r\n"));
    CHECK(EditorTabSession(tab).view.caret == first + 2);
    command(undo);
    CHECK(text() == original && doc(SCI_GETEOLMODE) == oldEol && !doc(SCI_CANUNDO));
    command(redo);
    CHECK(doc(SCI_GETEOLMODE) == SC_EOL_CRLF && text().ends_with("key5;\r\n"));
    command(eolCr);
    CHECK(text().find('\n') == text().npos && doc(SCI_GETEOLMODE) == SC_EOL_CR);
    command(eolLf);
    CHECK(text().find('\r') == text().npos && doc(SCI_GETEOLMODE) == SC_EOL_LF);
    command(undo);
    CHECK(doc(SCI_GETEOLMODE) == SC_EOL_CR);
    command(undo);
    command(undo);
    CHECK(text() == original && !doc(SCI_CANUNDO));
    // Force unstyled storage with one huge line. The string continues across
    // visual rows, while the two edits are separated by an untouched 20 MiB.
    command(hideFind);
    const std::string prefix = "const char *s = \"left https://example.org/" + std::string(320, 'x') + " ";
    const std::string suffix = "right\";";
    constexpr std::size_t padding = 20 * 1024 * 1024;
    {
        std::ofstream out(file.path, std::ios::binary);
        out << prefix;
        const std::string block(65536, 'a');
        for (std::size_t i = 0; i < padding; i += block.size())
            out << block;
        out << suffix;
    }
    command(reloadFile);
    CHECK(Wait([&] { return doc(SCI_GETLENGTH) == static_cast<LRESULT>(prefix.size() + padding + suffix.size()); }));
    CHECK(doc(SCI_GETDOCUMENTOPTIONS) & SC_DOCUMENTOPTION_STYLES_NONE);
    CHECK(Wait([&] { return SendMessageW(page, SCI_GETLINECOUNT, 0, 0) > 1; }));
    const auto second = SendMessageW(page, SCI_POSITIONFROMLINE, 1, 0);
    CHECK(style(static_cast<int>(second)) == SCE_C_STRING);
    // Decoration crosses soft wraps without touching the 20 MiB backing document.
    SetWindowPos(parent, nullptr, -20000, -20000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(tab, SW_HIDE);
    ShowWindow(parent, SW_SHOWNOACTIVATE);
    ShowWindow(tab, SW_SHOWNOACTIVATE);
    CHECK(Wait([&] { return SendMessageW(page, SCI_INDICATORVALUEAT, 10, second + 2); }));
    CHECK(SendMessageW(page, SCI_INDICATORVALUEAT, 9, second + 2));
    CHECK(!doc(SCI_CANUNDO) && !SendMessageW(storage, SCI_INDICATORVALUEAT, 9, second + 2));
    ShowWindow(parent, SW_HIDE);
    command(showReplace);
    query(SearchMode::regex, L"left|right", L"中");
    command(replaceAll);
    CHECK(Wait([&] { return doc(SCI_CANUNDO); }));
    CHECK(text().starts_with("const char *s = \"中") && text().ends_with("中\";"));
    CHECK(doc(SCI_GETLINECOUNT) == 1);
    command(undo);
    CHECK(text().starts_with(prefix) && text().ends_with(suffix) && !doc(SCI_CANUNDO));
    const auto right = prefix.size() + padding;
    RestoreEditorView(tab, {right, right + 5});
    SendDlgItemMessageW(tab, inSelection, BM_CLICK, 0, 0);
    query(SearchMode::literal, L"right", L"longer");
    command(findNext);
    CHECK(EditorTabSession(tab).view.anchor == right);
    command(replaceOne);
    CHECK(text().ends_with("longer\";"));
    query(SearchMode::regex, L"(?=er)", L"!");
    command(replaceAll);
    CHECK(Wait([&] { return text().ends_with("long!er\";"); }));
    command(undo);
    CHECK(text().ends_with("longer\";"));
    command(undo);
    CHECK(text().ends_with(suffix) && !doc(SCI_CANUNDO));
    command(redo);
    command(eolCrLf);
    CHECK(SaveEditorTab(tab) && FlushEditorSave(tab) && !EditorTabHasUnsavedChanges(tab));
    CHECK(std::filesystem::file_size(file.path) == prefix.size() + padding + suffix.size() + 1);
    std::ifstream saved(file.path, std::ios::binary);
    saved.seekg(-8, std::ios::end);
    char tail[8]{};
    CHECK(saved.read(tail, sizeof(tail)) && std::string_view(tail, 8) == "longer\";");
    saved.close();
    // Force a live scan, then move the gap by editing and destroy the tab
    // during a second scan. No worker may outlive the borrowed text.
    query(SearchMode::regex, L"[a-z]", L"");
    command(toggleCount);
    SendMessageW(tab, WM_TIMER, 3, 0);
    RestoreEditorView(tab, {3, 3});
    SendMessageW(page, WM_CHAR, 'x', 0);
    CHECK(text().starts_with("conxst"));
    command(undo);
    CHECK(text().starts_with(prefix));
    command(toggleCount);
    SendMessageW(tab, WM_TIMER, 3, 0);
    DestroyWindow(parent);
    return 0;
}
