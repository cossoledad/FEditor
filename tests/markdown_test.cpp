#include "editor_tab.h"
#include "text_link.h"
#include "Scintilla.h"
#include "syntax.h"
#include "markdown_preview.h"
#include "diagram_channel.h"
#include <algorithm>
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

bool DividerPainted(HWND tab, HWND page, HWND pane) {
    RECT left{}, right{}, bar{};
    GetWindowRect(page, &left);
    GetWindowRect(pane, &right);
    POINT point{left.right, left.top + 5};
    ScreenToClient(tab, &point);
    const auto divider = ChildWindowFromPointEx(tab, point, CWP_SKIPINVISIBLE);
    GetWindowRect(divider, &bar);
    if (bar.left != left.right || bar.right != right.left || bar.right - bar.left < 3)
        return false;
    const auto screen = GetDC(tab);
    const auto dc = CreateCompatibleDC(screen);
    const auto bitmap = CreateCompatibleBitmap(screen, bar.right - bar.left, 20);
    const auto old = SelectObject(dc, bitmap);
    PatBlt(dc, 0, 0, bar.right - bar.left, 20, BLACKNESS);
    SendMessageW(divider, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
    bool clean = true;
    for (int x = 0; x < bar.right - bar.left; ++x) {
        const auto color = GetSysColor(x == (bar.right - bar.left) / 2 ? COLOR_3DSHADOW : COLOR_WINDOW);
        clean &= GetPixel(dc, x, 10) == color;
    }
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    ReleaseDC(tab, screen);
    return clean;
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

int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && std::wstring_view(argv[1]).starts_with(diagrams::hostFlag))
        return diagrams::RunHost(argv[1]);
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

    const auto raw = [&] {
        std::wstring result(16384, L'\0');
        GETTEXTEX options{static_cast<DWORD>(result.size() * sizeof(wchar_t)), GT_RAWTEXT, 1200};
        result.resize(rich(EM_GETTEXTEX, reinterpret_cast<WPARAM>(&options), reinterpret_cast<LPARAM>(result.data())));
        return result;
    };
    if (argc == 2 && std::wstring_view(argv[1]) == L"--live") {
        CHECK(diagrams::Installed(diagrams::Kind::mermaid) && diagrams::Installed(diagrams::Kind::plantuml));
        SetEditorTabLanguage(tab, Language::markdown);
        const std::string diagrams = "~~~mermaid\ngraph LR\n A-->B\n~~~\n\n~~~puml\nAlice -> Bob: Hi\n~~~\n\n"
            "~~~graphviz\ndigraph G { A -> B }\n~~~\n\n[after](https://example.org)";
        set(diagrams);
        sci(SCI_SETSAVEPOINT);
        sci(SCI_EMPTYUNDOBUFFER);
        if (!pane()) command(toggleMarkdown);
        CHECK(Wait([&] { return std::ranges::count(raw(), L'\xfffc') == 3; }));
        CHECK(raw().ends_with(L"after") && !sci(SCI_GETMODIFY) && !sci(SCI_CANUNDO));
        settings.enhancedPreview = false;
        ApplyEditorTabSettings(tab, settings);
        CHECK(Wait([&] { return raw().find(L"A-->B") != std::wstring::npos; }));
        settings.enhancedPreview = true;
        ApplyEditorTabSettings(tab, settings);
        CHECK(Wait([&] { return std::ranges::count(raw(), L'\xfffc') == 3; }));
        set("~~~mermaid\ngraph TD\n Z-->Y\n~~~\n");
        set("# Current");
        CHECK(Wait([&] { return text() == L"Current"; }));
        set(diagrams);
        CHECK(Wait([&] { return std::ranges::count(raw(), L'\xfffc') == 3; }));
        command(toggleMarkdown);
        CHECK(!pane());
        DestroyWindow(parent);
        Scintilla_ReleaseResources();
        return 0;
    }
    MarkdownFence fence;
    fence.Scan("plain\r\n  ~~");
    fence.Scan("~~python example\r\n~~~\n~~~~ not a close\n");
    CHECK(fence.Prefix() == "  ~~~~ python\n");
    fence.Scan("~~~~~\t\r\n    ```cpp\n```invalid`info\n");
    CHECK(fence.Prefix().empty());
    fence.Scan("````c++\n```\n");
    CHECK(fence.Prefix() == "```` c++\n");
    fence.Scan("````\n");
    CHECK(fence.Prefix().empty());
    const auto snippet = HighlightSnippet(Language::cpp, "int x = 5; /* hi\nend */");
    CHECK(snippet.bytes.size() == 23 && snippet.bytes[0] != snippet.bytes[4]);
    CHECK(snippet.bytes[14] == snippet.bytes[18] && snippet.bytes[14] != snippet.bytes[0]);
    const std::string sample = "# 标题 😀\r\n\r\n**Bold** &amp; ~~strike~~\n\n"
        "> Hello [link](https://example.org/) ![图](file:///x.png)\n\n"
        "- [x] task\n- item\n\n1. first\n2. second\n\n"
        "```cpp\n{\\rtf1\\object}\nint x;\n```\n\nA | B\n---|---\nX | Y\n\nAfter table";
    const MarkdownStyle style{L"Segoe UI", L"Consolas"};
    std::stop_source stop;
    stop.request_stop();
    CHECK(RenderMarkdown(sample, style, stop.get_token()).rtf.empty());
    const auto styled = RenderMarkdown("## Note\n\n> `code`\n\n---\n\nnext", style);
    CHECK(styled.rtf.find("\\highlight4") != std::string::npos && styled.rtf.find("\\brdrl") != std::string::npos);
    CHECK(styled.rtf.find("\\brdrb") != std::string::npos && styled.rtf.find("\\keepn") != std::string::npos);
    CHECK(styled.rtf.find("\\qc\\cf8\\ul") != std::string::npos);
    auto contrast = style;
    contrast.highContrast = true;
    CHECK(RenderMarkdown("`code`", contrast).rtf.find("\\highlight") == std::string::npos);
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
    const auto content = raw();
    CHECK(content.find(L'\x07') != std::wstring::npos && result.widthDependent);
    CHECK(content.find(L"After table") == result.Character(static_cast<unsigned>(sample.find("After table"))));
    CHECK(result.rtf.find("\\trowd") != std::string::npos && result.rtf.find("\\qc") != std::string::npos);
    CHECK(result.rtf.find("\\red25\\green58\\blue194;") != std::string::npos);
    CHECK(!sci(SCI_GETMODIFY) && !sci(SCI_CANUNDO));
    CHECK(width(page) > 400 && width(pane()) > 400);
    SendMessageW(tab, markdownResize, 0, 300);
    CHECK(width(page) < 310 && width(pane()) > 550);
    CHECK(DividerPainted(tab, page, pane()));
    // Exercise real mouse capture. Verify each intermediate layout before
    // releasing the button, including both directions and the clamp.
    POINT point{width(page) + 1, 10};
    const auto divider = ChildWindowFromPointEx(tab, point, CWP_SKIPINVISIBLE);
    CHECK(divider && divider != page && divider != pane());
    SendMessageW(divider, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(1, 10));
    CHECK(GetCapture() == divider);
    for (int x : {520, 705, 402, 350, 830, 420, 250, 519, 300}) {
        const int delta = x - width(page);
        SendMessageW(divider, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(1 + delta, 10));
        CHECK(DividerPainted(tab, page, pane()));
        CHECK(width(page) + width(divider) + width(pane()) == 900);
        CHECK(x == 830 ? width(page) < 770 : std::abs(width(page) - x) <= 1);
    }
    SendMessageW(divider, WM_LBUTTONUP, 0, MAKELPARAM(1, 10));
    CHECK(GetCapture() != divider);
    SendMessageW(divider, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(1, 10));
    CHECK(width(page) > 400);
    sci(SCI_INSERTTEXT, 0, reinterpret_cast<LPARAM>("# edit\n"));
    CHECK(Wait([&] { return text().starts_with(L"edit"); }));
    sci(SCI_UNDO);
    CHECK(Wait([&] { return text() == preview; }));

    // Hit-test real character coordinates in both controls. No external application is started.
    const std::string linked = "[章节](#中文-title)\n\n中文\n换行\n\nEnglish\nwords\n\n"
                               "A | B\n---|---\n1 | [内容](#中文-title)\n\n## 中文 Title\n";
    set(linked);
    CHECK(Wait([&] { return raw().find(L"中文 Title") != std::wstring::npos; }));
    const auto rendered = raw();
    CHECK(rendered.find(L"中文换行") != rendered.npos && rendered.find(L"English words") != rendered.npos);
    const auto composed = RenderMarkdown(linked, style);
    CHECK(composed.Link(static_cast<unsigned>(rendered.find(L"内容"))) == "#中文-title");
    CHECK(composed.Link(0) == "#中文-title" && composed.Link(2).empty());
    const auto heading = static_cast<LRESULT>(linked.find("##"));
    sci(SCI_SETSAVEPOINT);
    sci(SCI_EMPTYUNDOBUFFER);
    const auto pointAt = MAKELPARAM(sci(SCI_POINTXFROMPOSITION, 0, 1) + 2, sci(SCI_POINTYFROMPOSITION, 0, 1) + 5);
    sci(WM_LBUTTONDOWN, MK_CONTROL | MK_LBUTTON, pointAt);
    sci(WM_LBUTTONUP, MK_CONTROL, pointAt);
    CHECK(sci(SCI_GETCURRENTPOS) == heading);
    sci(SCI_GOTOPOS, 0);
    POINTL pos{};
    rich(EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&pos), 0);
    const auto previewPoint = MAKELPARAM(pos.x + 2, pos.y + 5);
    rich(WM_LBUTTONDOWN, MK_LBUTTON, previewPoint);
    rich(WM_LBUTTONUP, 0, previewPoint);
    CHECK(sci(SCI_GETCURRENTPOS) == 0);
    rich(WM_LBUTTONDOWN, MK_CONTROL | MK_LBUTTON, previewPoint);
    rich(WM_LBUTTONUP, MK_CONTROL, previewPoint);
    CHECK(sci(SCI_GETCURRENTPOS) == heading && !sci(SCI_GETMODIFY) && !sci(SCI_CANUNDO));
    set("[skip](#target)\n\n~~~cpp\n# Target\n~~~\n\n# Target");
    CHECK(Wait([&] { return text().starts_with(L"skip"); }));
    sci(WM_LBUTTONDOWN, MK_CONTROL | MK_LBUTTON, pointAt);
    sci(WM_LBUTTONUP, MK_CONTROL, pointAt);
    CHECK(sci(SCI_GETCURRENTPOS) == sci(SCI_GETLENGTH) - 8);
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
    MarkdownFences index;
    auto prefix = [&] {
        std::string value;
        for (int n = 0; n < 20; ++n)
            if (index.PrefixAt(page, sci(SCI_GETLENGTH), value))
                return value;
        return std::string("timeout");
    };
    CHECK(prefix().empty());
    sci(SCI_INSERTTEXT, 0, reinterpret_cast<LPARAM>("~~~json\n"));
    index.Invalidate(0);
    CHECK(prefix().starts_with("~~~ json\n"));
    set("# Pending");
    SendMessageW(tab, WM_TIMER, markdownTimer, 0);
    command(toggleMarkdown);
    CHECK(!pane());
    set("");
    sci(SCI_SETSAVEPOINT);
    const TestFile file;
    TestFile bitmap;
    bitmap.path.replace_extension();
    bitmap.path += L" image.bmp";
    constexpr int imageHeight = 180;
    {
        std::ofstream output(bitmap.path, std::ios::binary);
        constexpr int pixels = 4 * imageHeight; // 1 BGR pixel plus padding per row
        const BITMAPFILEHEADER header{0x4d42, 54 + pixels, 0, 0, 54};
        const BITMAPINFOHEADER info{sizeof(info), 1, imageHeight, 1, 24, BI_RGB, pixels};
        output.write(reinterpret_cast<const char*>(&header), sizeof(header));
        output.write(reinterpret_cast<const char*>(&info), sizeof(info));
        output << std::string(pixels, '\x33');
    }
    const auto image = "![local](" + file.path.stem().string() + "%20image.bmp)";
    auto local = style;
    local.directory = file.path.parent_path();
    CHECK(RenderMarkdown(image, local).rtf.find("\\dibitmap0") != std::string::npos);
    local.pictures = false;
    const auto fallback = RenderMarkdown(image, local);
    CHECK(fallback.rtf.find("[local]") != std::string::npos && fallback.rtf.find("\\slmult0") == std::string::npos);
    local.pictures = true;
    CHECK(RenderMarkdown("![web](https://server/icon.png) ![share](//server/icon.png)", local).rtf.find("\\pict") ==
          std::string::npos);
    {
        std::ofstream output(file.path, std::ios::binary);
        output << "# Item 0\n\n" << image << "\n\nAfter\n\n~~~~cpp\n";
        for (int i = 1; i < 105000; ++i)
            output << "# Item " << i << "\n";
        output << "~~~~\n# Done\n";
    }
    OpenInEditorTab(tab, DocumentPath::Inspect(file.path));
    CHECK(Wait([&] {
        const auto storage = FindWindowExW(tab, page, L"Scintilla", nullptr);
        return storage && SendMessageW(storage, SCI_GETLINECOUNT, 0, 0) == 105009;
    }));
    command(toggleMarkdown);
    CHECK(Wait([&] { return text().starts_with(L"Item 0"); }));
    const auto pageText = raw();
    const auto picture = pageText.find(L'\xfffc');
    const auto after = pageText.find(L"After");
    CHECK(picture != std::wstring::npos && after != std::wstring::npos && text().find(L"[local]") == std::wstring::npos);
    // Measure Rich Edit's actual layout. Paragraph spacing must not scale with image height.
    POINTL top{}, next{};
    rich(EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&top), picture);
    rich(EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&next), after);
    const auto gap = next.y - top.y - imageHeight;
    CHECK(gap >= -2 && gap <= MulDiv(40, GetDpiForWindow(pane()), 96));
    CHECK(rich(EM_GETLINECOUNT) <= 1200 && text().find(L"Item 104999") == std::wstring::npos);
    command(documentEnd);
    CHECK(Wait([&] { return text().find(L"Item 104999") != std::wstring::npos; }));
    CHECK(text().find(L"# Item 104999") != std::wstring::npos && text().ends_with(L"Done"));
    CHECK(text().find(L"~~~~") == std::wstring::npos && text().find(L"# Done") == std::wstring::npos);
    CHECK(rich(EM_GETFIRSTVISIBLELINE) > 0);
    command(documentStart);
    CHECK(Wait([&] { return text().starts_with(L"Item 0"); }));
    command(toggleMarkdown);
    DestroyWindow(parent);
    Scintilla_ReleaseResources();
    return 0;
}
