#include "editor_tab.h"
#include "Scintilla.h"
#include "markdown_preview.h"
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

struct TestFile {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("feditor-markdown-" + std::to_string(GetCurrentProcessId()) + ".md");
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
    const auto parent = CreateWindowW(L"STATIC", L"", WS_POPUP, -30000, -30000, 900, 700, nullptr, nullptr, instance, nullptr);
    EditorSettings settings;
    settings.floatingSearch = false;
    const auto tab = CreateEditorTab(parent, instance, settings, 1);
    CHECK(tab);
    MoveWindow(tab, 0, 0, 900, 700, FALSE);
    ShowWindow(tab, SW_SHOWNOACTIVATE);
    ShowWindow(parent, SW_SHOWNOACTIVATE);
    const auto page = FindWindowExW(tab, nullptr, L"Scintilla", nullptr);
    CHECK(page);
    const auto command = [&](Command id) { SendMessageW(tab, WM_COMMAND, id, 0); };
    const auto sci = [&](UINT message, WPARAM w = 0, LPARAM l = 0) { return SendMessageW(page, message, w, l); };
    const auto pane = [&] { return FindWindowExW(tab, nullptr, MSFTEDIT_CLASS, nullptr); };
    const auto rich = [&](UINT message, WPARAM w = 0, LPARAM l = 0) { return SendMessageW(pane(), message, w, l); };
    const auto text = [&] {
        std::wstring result(GetWindowTextLengthW(pane()) + 1, L'\0');
        result.resize(GetWindowTextW(pane(), result.data(), static_cast<int>(result.size())));
        return result;
    };
    const auto width = [](HWND hwnd) {
        RECT area{};
        GetWindowRect(hwnd, &area);
        return area.right - area.left;
    };
    const auto set = [&](const std::string& source) { sci(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(source.c_str())); };

    const std::string sample = "# 标题 😀\r\n\r\n**Bold** &amp; ~~strike~~\n\n"
        "> Hello [link](https://example.org/) ![图](file:///x.png)\n\n"
        "- [x] task\n- item\n\n1. first\n2. second\n\n"
        "```cpp\n{\\rtf1\\object}\nint x;\n```\n\nA | B\n---|---\nX | Y\n";
    const MarkdownStyle style{L"Segoe UI", L"Consolas"};
    std::stop_source stop;
    stop.request_stop();
    CHECK(RenderMarkdown(sample, style, stop.get_token()).rtf.empty());
    const auto result = RenderMarkdown(sample, style);
    CHECK(result.rtf.find("example.org") == std::string::npos && result.rtf.find("file:") == std::string::npos);
    CHECK(result.rtf.find("\\strike ") != std::string::npos);
    CHECK(result.Character(static_cast<unsigned>(sample.find("**Bold"))) == 6);
    CHECK(result.Byte(6) == sample.find("**Bold"));
    CHECK(!pane());
    set(sample);
    sci(SCI_SETSAVEPOINT);
    sci(SCI_EMPTYUNDOBUFFER);
    command(toggleMarkdown);
    CHECK(pane() && (GetWindowLongPtrW(pane(), GWL_STYLE) & ES_READONLY));
    CHECK(Wait([&] { return !text().empty(); }));
    const auto preview = text();
    CHECK(preview.starts_with(L"标题 😀") && preview.find(L"Bold & strike") != std::wstring::npos);
    CHECK(preview.find(L"link [图]") != std::wstring::npos && preview.find(L"☑ task") != std::wstring::npos);
    CHECK(preview.find(L"{\\rtf1\\object}") != std::wstring::npos && preview.find(L"X\tY") != std::wstring::npos);
    CHECK(!sci(SCI_GETMODIFY) && !sci(SCI_CANUNDO));
    CHECK(width(page) > 400 && width(pane()) > 400);
    SendMessageW(tab, markdownResize, 0, 300);
    CHECK(width(page) < 310 && width(pane()) > 550);
    SendMessageW(tab, markdownResize, 1, 0);
    CHECK(width(page) > 400);
    sci(SCI_INSERTTEXT, 0, reinterpret_cast<LPARAM>("# edit\n"));
    CHECK(Wait([&] { return text().starts_with(L"edit"); }));
    sci(SCI_UNDO);
    CHECK(Wait([&] { return text() == preview; }));

    std::string headings;
    for (int i = 0; i < 300; ++i)
        headings += "# Section " + std::to_string(i) + "\n";
    set(headings);
    CHECK(Wait([&] { return text().starts_with(L"Section 0"); }));
    // Off-screen windows do not get regular WM_PAINT messages. Ask Scintilla
    // to paint into a memory DC so it reports SC_UPDATE_V_SCROLL normally.
    const auto paint = [&] {
        const auto screen = GetDC(page);
        const auto dc = CreateCompatibleDC(screen);
        const auto bitmap = CreateCompatibleBitmap(screen, 900, 700);
        const auto old = SelectObject(dc, bitmap);
        sci(WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
        SelectObject(dc, old);
        DeleteObject(bitmap);
        DeleteDC(dc);
        ReleaseDC(page, screen);
    };
    sci(SCI_SETFIRSTVISIBLELINE, 110);
    paint();
    CHECK(Wait([&] { return rich(EM_GETFIRSTVISIBLELINE) == 110; }));
    rich(EM_LINESCROLL, 0, 35);
    CHECK(Wait([&] { return sci(SCI_GETFIRSTVISIBLELINE) == 145; }));
    rich(WM_VSCROLL, SB_TOP);
    CHECK(Wait([&] { return sci(SCI_GETFIRSTVISIBLELINE) == 0; }));
    rich(WM_VSCROLL, SB_BOTTOM);
    CHECK(Wait([&] { return sci(SCI_GETFIRSTVISIBLELINE) + sci(SCI_LINESONSCREEN) >= 300; }));
    sci(SCI_SETFIRSTVISIBLELINE, 0);
    paint();
    CHECK(Wait([&] { return rich(EM_GETFIRSTVISIBLELINE) == 0; }));

    for (int i = 300; i < 4000; ++i)
        headings += "# Section " + std::to_string(i) + "\n";
    set(headings);
    paint();
    CHECK(Wait([&] { return rich(EM_GETLINECOUNT) == 800; }));
    rich(WM_VSCROLL, SB_BOTTOM);
    CHECK(Wait([&] { return text().find(L"Section 900") != std::wstring::npos; }));
    CHECK(sci(SCI_GETFIRSTVISIBLELINE) > 700);
    sci(SCI_SETFIRSTVISIBLELINE, 0);
    paint();
    CHECK(Wait([&] { return text().starts_with(L"Section 0"); }));
    ShowWindow(tab, SW_HIDE);
    CHECK(!pane());
    ShowWindow(tab, SW_SHOWNOACTIVATE);
    CHECK(pane() && Wait([&] { return text().starts_with(L"Section 0"); }));
    command(toggleMarkdown);
    CHECK(!pane() && width(page) == 900);
    // A single long paragraph must respect the byte budget even with no
    // line boundaries. Interrupt the first parse with a newer revision.
    set(std::string(256 * 1024, 'x'));
    command(toggleMarkdown);
    SendMessageW(tab, WM_TIMER, markdownTimer, 0);
    set("# Latest\n\n" + std::string(256 * 1024, 'y'));
    CHECK(Wait([&] { return text().starts_with(L"Latest"); }));
    CHECK(text().size() <= 65536 && text().find(L"yyy") != std::wstring::npos);
    set("# Pending");
    SendMessageW(tab, WM_TIMER, markdownTimer, 0);
    command(toggleMarkdown);
    CHECK(!pane());
    set("");
    sci(SCI_SETSAVEPOINT);
    const TestFile file;
    {
        std::ofstream output(file.path, std::ios::binary);
        for (int i = 0; i < 105000; ++i)
            output << "# Item " << i << "\n";
    }
    OpenInEditorTab(tab, DocumentPath::Inspect(file.path));
    CHECK(Wait([&] {
        const auto storage = FindWindowExW(tab, page, L"Scintilla", nullptr);
        return storage && SendMessageW(storage, SCI_GETLINECOUNT, 0, 0) == 105001;
    }));
    command(toggleMarkdown);
    CHECK(Wait([&] { return text().starts_with(L"Item 0"); }));
    CHECK(rich(EM_GETLINECOUNT) <= 1200 && text().find(L"Item 104999") == std::wstring::npos);
    command(documentEnd);
    CHECK(Wait([&] { return text().find(L"Item 104999") != std::wstring::npos; }));
    CHECK(rich(EM_GETFIRSTVISIBLELINE) > 0);
    command(documentStart);
    CHECK(Wait([&] { return text().starts_with(L"Item 0"); }));
    command(toggleMarkdown);
    DestroyWindow(parent);
    Scintilla_ReleaseResources();
    return 0;
}
