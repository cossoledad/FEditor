#include "editor_tab.h"
#include "Scintilla.h"
#include "SciLexer.h"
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

}

int main() {
    const auto instance = GetModuleHandleW(nullptr);
    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    CHECK(InitCommonControlsEx(&controls) && Scintilla_RegisterClasses(instance) && RegisterEditorTab(instance));
    const auto parent = CreateWindowW(L"STATIC", L"", WS_POPUP, -30000, -30000, 900, 700, nullptr, nullptr, instance, nullptr);
    EditorSettings settings;
    settings.floatingSearch = false;
    const auto tab = CreateEditorTab(parent, instance, settings, 3);
    CHECK(tab);
    MoveWindow(tab, 0, 0, 900, 700, FALSE);
    ShowWindow(tab, SW_SHOWNOACTIVATE);
    ShowWindow(parent, SW_SHOWNOACTIVATE);
    const auto page = FindWindowExW(tab, nullptr, L"Scintilla", nullptr);
    CHECK(page);
    const auto command = [&](Command id) { SendMessageW(tab, WM_COMMAND, id, 0); };
    const auto sci = [&](UINT message, WPARAM w = 0, LPARAM l = 0) { return SendMessageW(page, message, w, l); };
    const auto pane = [&] { return FindWindowExW(tab, nullptr, MSFTEDIT_CLASS, nullptr); };
    const auto title = [&] {
        wchar_t name[128]{};
        GetWindowTextW(tab, name, static_cast<int>(std::size(name)));
        return std::wstring(name);
    };
    const auto paste = [&](const char* value) {
        // Replace the selection through Scintilla without changing the user's clipboard.
        sci(SCI_SELECTALL);
        sci(SCI_REPLACESEL, 0, reinterpret_cast<LPARAM>(value));
        // Only drain posted work. Detection must not need an idle timer.
        MSG msg{};
        while (PeekMessageW(&msg, tab, WM_APP, 0xbfff, PM_REMOVE))
            DispatchMessageW(&msg);
    };
    CHECK(title().ends_with(L"3 *") && EditorTabIsEmpty(tab));
    CHECK(!EditorTabHasUnsavedChanges(tab) && ConfirmEditorTabClose(tab));
    const std::string xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\r\n"
        "<book id=\"101\">\r\n  <title>Harry Potter and the Sorcerer's Stone</title>\r\n"
        "  <author>J.K. Rowling</author>\r\n  <year>1997</year>\r\n</book>";
    paste(xml.c_str());
    CHECK(sci(SCI_GETLEXER) == SCLEX_XML && !pane());
    CHECK(sci(SCI_GETSTYLEAT, xml.find("book")) == SCE_H_TAG);
    CHECK(sci(SCI_GETSTYLEAT, xml.find("id=")) == SCE_H_ATTRIBUTE);
    CHECK(sci(SCI_GETSTYLEAT, xml.find("101")) == SCE_H_DOUBLESTRING);
    CHECK(title().ends_with(L"3 *") && EditorTabHasUnsavedChanges(tab));
    paste(R"({"id":101})");
    CHECK(sci(SCI_GETLEXER) == SCLEX_JSON && sci(SCI_GETSTYLEAT, 6) == SCE_JSON_NUMBER);
    sci(SCI_UNDO);
    CHECK(Wait([&] { return sci(SCI_GETLEXER) == SCLEX_XML; }));
    sci(SCI_REDO);
    CHECK(Wait([&] { return sci(SCI_GETLEXER) == SCLEX_JSON; }));
    paste("# 笔记\n\n~~~cpp\nint x;\n~~~");
    CHECK(sci(SCI_GETLEXER) == SCLEX_MARKDOWN && pane());
    CHECK(Wait([&] { return GetWindowTextLengthW(pane()) > 0; }));
    paste("def greet(name):\n    return name");
    CHECK(sci(SCI_GETLEXER) == SCLEX_PYTHON && !pane());
    paste("export interface Page { title: string }");
    CHECK(sci(SCI_GETLEXER) == SCLEX_CPP && sci(SCI_GETSTYLEAT, 7) == SCE_C_WORD);
    paste("fn main() { println!(\"Hello\"); }");
    CHECK(sci(SCI_GETLEXER) == SCLEX_RUST && sci(SCI_GETSTYLEAT, 0) == SCE_RUST_WORD);
    paste("name: editor\nversion: 1");
    CHECK(sci(SCI_GETLEXER) == SCLEX_YAML);
    paste("<r><a/></r>");
    command(formatDocument);
    CHECK(Wait([&] { return sci(SCI_GETLINECOUNT) == 3; }));
    sci(SCI_UNDO);
    CHECK(sci(SCI_GETLINECOUNT) == 1 && sci(SCI_GETLENGTH) == 11);
    const auto read = [&] {
        std::string result(sci(SCI_GETLENGTH) + 1, '\0');
        sci(SCI_GETTEXT, result.size(), reinterpret_cast<LPARAM>(result.data()));
        result.pop_back();
        return result;
    };
    struct Sample { Language lang; const char* text; };
    const Sample samples[] = {
        {Language::html, "<div><p>Text</p></div>"}, {Language::css, "a{color:red}"},
        {Language::sql, "SELECT a,b FROM t WHERE id=1"}, {Language::yaml, "name:   value"},
        {Language::toml, "x=[1,2]"}, {Language::ini, "key=value"}
    };
    for (const auto& item : samples) {
        SetEditorTabLanguage(tab, item.lang);
        paste(item.text);
        sci(SCI_EMPTYUNDOBUFFER);
        sci(SCI_SETSAVEPOINT);
        command(formatDocument);
        CHECK(Wait([&] { return sci(SCI_CANUNDO) != 0; }));
        const auto formatted = read();
        CHECK(formatted != item.text);
        sci(SCI_UNDO);
        CHECK(read() == item.text && !sci(SCI_CANUNDO) && !sci(SCI_GETMODIFY));
        sci(SCI_REDO);
        CHECK(read() == formatted);
    }
    // Cancel before the first background read. A stale result must never
    // replace newer edits, including changes to an untitled tab.
    paste("first=value");
    command(formatDocument);
    paste("user edits");
    const auto until = GetTickCount64() + 100;
    CHECK(Wait([&] { return GetTickCount64() >= until; }));
    CHECK(read() == "user edits");
    SetEditorTabLanguage(tab, std::nullopt);
    paste("Just a note.");
    CHECK(sci(SCI_GETLEXER) == SCLEX_CONTAINER && sci(SCI_GETSTYLEAT, 0) == 0);
    SetEditorTabLanguage(tab, Language::plain);
    paste(xml.c_str());
    CHECK(sci(SCI_GETLEXER) == SCLEX_CONTAINER);
    SetEditorTabLanguage(tab, std::nullopt);
    CHECK(sci(SCI_GETLEXER) == SCLEX_XML);
    paste("# comment");
    CHECK(!pane() && sci(SCI_GETLEXER) == SCLEX_MARKDOWN);
    paste("- one\n- two");
    CHECK(!pane() && sci(SCI_GETLEXER) == SCLEX_MARKDOWN);
    settings.manualPreview = true;
    ApplyEditorTabSettings(tab, settings);
    paste("# Heading\n\nBody");
    CHECK(!pane());
    settings.manualPreview = false;
    ApplyEditorTabSettings(tab, settings);
    CHECK(pane());
    paste("# Heading\n\nText");
    CHECK(pane());
    command(toggleMarkdown);
    paste("# Another heading\n\n- First\n- Second");
    CHECK(!pane() && sci(SCI_GETLEXER) == SCLEX_MARKDOWN);
    paste("");
    for (const char ch : std::string("<root/>"))
        sci(WM_CHAR, ch);
    CHECK(Wait([&] { return sci(SCI_GETLEXER) == SCLEX_XML && sci(SCI_GETSTYLEAT, 1) == SCE_H_TAG; }));
    // Opening a real plain-text path must retain its filename, even when
    // automatic content detection switches the active lexer.
    sci(SCI_SETSAVEPOINT);
    const auto file = std::filesystem::temp_directory_path() /
        ("feditor-detection-" + std::to_string(GetCurrentProcessId()) + ".txt");
    std::ofstream(file, std::ios::binary) << xml;
    OpenInEditorTab(tab, DocumentPath::Inspect(file));
    const bool opened = Wait([&] { return title() == file.filename().wstring() && sci(SCI_GETLENGTH) == static_cast<LRESULT>(xml.size()); });
    std::error_code ignored;
    std::filesystem::remove(file, ignored);
    CHECK(opened && !EditorTabHasUnsavedChanges(tab));
    CHECK(sci(SCI_GETLEXER) == SCLEX_XML && sci(SCI_GETSTYLEAT, xml.find("book")) == SCE_H_TAG);
    paste(R"({"new":true})");
    CHECK(sci(SCI_GETLEXER) == SCLEX_JSON && title().ends_with(L".txt *"));
    sci(SCI_UNDO);
    CHECK(Wait([&] { return sci(SCI_GETLEXER) == SCLEX_XML && title() == file.filename().wstring(); }));
    const auto header = [&](int n) { return (sci(SCI_GETFOLDLEVEL, n) & SC_FOLDLEVELHEADERFLAG) != 0; };
    for (const auto& [language, source] : {
        std::pair{Language::cpp, "void f() {\n if (x) {\n puts(\"}\"); // {\n }\n}\n// end"},
        std::pair{Language::json, "{\n \"items\": [\n \"}]\", \"{\"\n ]\n}\n"},
        std::pair{Language::xml, "<root>\n <items>\n <item a=\">\"/><!-- </items> -->\n </items>\n</root>\n"}}) {
        paste(source);
        SetEditorTabLanguage(tab, language);
        sci(SCI_COLOURISE, 0, -1);
        CHECK(sci(SCI_GETMARGINWIDTHN, 2) > 0 && header(0) && header(1) && !header(2));
        CHECK(sci(SCI_GETLASTCHILD, 1, -1) == 3);
        sci(SCI_GOTOPOS, sci(SCI_POSITIONFROMLINE, 2));
        sci(SCI_SETSAVEPOINT);
        command(toggleBookmark);
        command(foldCurrent);
        CHECK(!sci(SCI_GETLINEVISIBLE, 2) && sci(SCI_GETLINEVISIBLE, 4));
        CHECK(sci(SCI_LINEFROMPOSITION, sci(SCI_GETCURRENTPOS)) == 1);
        command(expandCurrent);
        CHECK(sci(SCI_GETLINEVISIBLE, 2));
        command(foldAll);
        CHECK(!sci(SCI_GETLINEVISIBLE, 1));
        command(expandCurrent);
        CHECK(sci(SCI_GETLINEVISIBLE, 1) && !sci(SCI_GETLINEVISIBLE, 2));
        command(nextBookmark);
        CHECK(sci(SCI_GETLINEVISIBLE, 2) && sci(SCI_LINEFROMPOSITION, sci(SCI_GETCURRENTPOS)) == 2);
        command(clearBookmarks);
        command(foldAll);
        command(expandAll);
        CHECK(sci(SCI_GETLINEVISIBLE, 3) && !sci(SCI_GETMODIFY));
        command(foldAll);
        SetEditorTabLanguage(tab, Language::plain);
        CHECK(sci(SCI_GETLINEVISIBLE, 3) && sci(SCI_GETMARGINWIDTHN, 2) == 0);
    }
    SetEditorTabLanguage(tab, Language::cpp);
    paste("void f() {\n if (ok) {\n  first();\n } else {\n  second();\n }\n}\n");
    sci(SCI_COLOURISE, 0, -1);
    CHECK(header(0) && header(1) && header(3));
    sci(SCI_GOTOPOS, sci(SCI_POSITIONFROMLINE, 1));
    command(foldCurrent);
    CHECK(!sci(SCI_GETLINEVISIBLE, 2) && sci(SCI_GETLINEVISIBLE, 3));
    settings.fontSize += 1;
    settings.lineNumbers = false;
    ApplyEditorTabSettings(tab, settings);
    CHECK(sci(SCI_GETMARGINWIDTHN, 2) && !sci(SCI_GETLINEVISIBLE, 2));
    sci(SCI_INSERTTEXT, 0, reinterpret_cast<LPARAM>("// heading\n"));
    sci(SCI_COLOURISE, 0, -1);
    CHECK(header(2) && !sci(SCI_GETLINEVISIBLE, 3) && sci(SCI_GETLINEVISIBLE, 4));
    sci(SCI_UNDO);
    sci(SCI_COLOURISE, 0, -1);
    CHECK(header(1) && !sci(SCI_GETLINEVISIBLE, 2));
    // Removing a header must not strand its formerly hidden lines.
    sci(SCI_DELETERANGE, sci(SCI_GETLINEENDPOSITION, 1) - 1, 1);
    sci(SCI_COLOURISE, 0, -1);
    CHECK(!header(1) && sci(SCI_GETLINEVISIBLE, 2));
    SetEditorTabLanguage(tab, Language::json);
    paste("{\n\"first\":[\n 1\n],\n\"last\":[\n \"target\"\n]\n}");
    sci(SCI_COLOURISE, 0, -1);
    sci(SCI_GOTOPOS, 0);
    sci(SCI_EMPTYUNDOBUFFER);
    command(foldAll);
    UseEditorSearch(tab, {L"target"});
    command(findNext);
    CHECK(Wait([&] { return sci(SCI_GETLINEVISIBLE, 5) && sci(SCI_GETSELECTIONEND) - sci(SCI_GETSELECTIONSTART) == 6; }));
    CHECK(!sci(SCI_GETLINEVISIBLE, 2) && !sci(SCI_CANUNDO));
    command(hideFind);
    for (const auto& item : {
        Sample{Language::html, "<div>\n<span>test</span>\n</div>"},
        Sample{Language::css, ".a {\n display: flex;\n}"},
        Sample{Language::python, "def f():\n    return 42\n"},
        Sample{Language::rust, "fn main() {\n let a = 0;\n}"},
        Sample{Language::go, "func main() {\n println(1)\n}"}}) {
        SetEditorTabLanguage(tab, item.lang);
        paste(item.text);
        sci(SCI_COLOURISE, 0, -1);
        CHECK(header(0));
        command(foldAll);
        CHECK(!sci(SCI_GETLINEVISIBLE, 1));
        command(expandAll);
    }
    CHECK(sci(SCI_MARKERSYMBOLDEFINED, SC_MARKNUM_FOLDER) == SC_MARK_RGBAIMAGE);
    CHECK(sci(SCI_MARKERSYMBOLDEFINED, 0) == SC_MARK_RGBAIMAGE);
    SetEditorTabLanguage(tab, Language::plain);
    paste("前 https://example.org, [文](https://site.org) a@b.com [bad](javascript:alert(1))");
    sci(SCI_EMPTYUNDOBUFFER);
    CHECK(Wait([&] { return sci(SCI_INDICATORVALUEAT, 9, 4) && sci(SCI_INDICATORVALUEAT, 10, 4); }));
    for (int id : {9, 10}) {
        CHECK(!sci(SCI_INDICATORVALUEAT, id, 3) && !sci(SCI_INDICATORVALUEAT, id, 23));
        CHECK(sci(SCI_INDICATORVALUEAT, id, 26) && sci(SCI_INDICATORVALUEAT, id, 35));
        CHECK(sci(SCI_INDICATORVALUEAT, id, 52) && !sci(SCI_INDICATORVALUEAT, id, 60));
    }
    CHECK(!sci(SCI_CANUNDO));
    sci(SCI_DELETERANGE, 4, 8);
    CHECK(Wait([&] { return !sci(SCI_INDICATORVALUEAT, 10, 4); }));
    DestroyWindow(parent);
    Scintilla_ReleaseResources();
    return 0;
}
