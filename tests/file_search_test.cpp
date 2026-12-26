#include "editor_tab.h"
#include "Scintilla.h"
#include "file_search_window.h"
#include "localization.h"
#include <utility>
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

struct Fixture {
    std::filesystem::path root = std::filesystem::temp_directory_path() /
        ("feditor-fs-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
    Fixture() {
        if (!std::filesystem::create_directory(root))
            throw std::runtime_error("Cannot create test directory");
    }
    void Write(std::wstring_view name, std::string_view data) {
        auto file = root / name;
        std::filesystem::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << data;
    }
    ~Fixture() {
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
    }
};
}

int main() {
    Fixture files;
    const auto root = files.root;
    const std::string line = "zero\r\n中文 ERROR ERROR\rjob-42\nTrace ✓\n";
    files.Write(L"one.log", line);
    files.Write(L"sub/one.LOG", "error errorless ERROR");
    files.Write(L"sub/sub2/ignore.log", "ERROR");
    files.Write(L"sub/build42/skip.log", "ERROR");
    files.Write(L"other.md", "ERROR");
    files.Write(L"binary.log", std::string("x\0ERROR", 7));
    CHECK(SaveText(root / L"测试.txt", "ERROR", Encoding::utf16BE).status == SaveStatus::saved);
    FileQuery q;
    q.folder = root;
    q.files = L" *.LOG ; *.tx? ";
    q.excluded = L"build*;sub/sub2";
    q.text = L"error";
    q.wholeWord = true;
    FileSearch found;
    CHECK(found.Run(q, {}, {}) == SearchOutcome::complete);
    const auto state = found.Progress();
    CHECK(state.files == 3 && state.skipped == 1 && state.matching == 3 && state.hits == 5 && state.rows == 3);
    bool unicode = false;
    for (std::size_t i = 0; i < state.rows; ++i) {
        const auto hit = found.At(i);
        CHECK(hit && !found.At(i, hit->count));
        if (hit->target.path == root / "one.log") {
            unicode = true;
            CHECK(hit->count == 2 && hit->line == 2 && hit->range.begin == line.find("ERROR"));
            CHECK(found.At(i, 1)->range.begin == line.rfind("ERROR"));
        }
    }
    CHECK(unicode && !found.At(3));
    q.recursive = false;
    q.mode = SearchMode::regex;
    q.text = L"job-\\d+\\RTrace .";
    FileSearch across;
    CHECK(across.Run(q, {}, {}) == SearchOutcome::complete && across.Progress().hits == 1);
    const auto span = across.At(0);
    CHECK(span && span->line == 3 && span->range.begin == line.find("job") && span->range.end == line.size() - 1);
    q.text = L"(";
    FileSearch invalid;
    CHECK(invalid.Run(q, {}, {}) == SearchOutcome::failed && !invalid.Error().empty());
    q.text = L"ER?OR";
    q.mode = SearchMode::wildcards;
    q.matchCase = true;
    FileSearch wildcard;
    CHECK(wildcard.Run(q, {}, {}) == SearchOutcome::complete && wildcard.Progress().hits == 3);
    q.mode = SearchMode::literal;
    q.files = L"*.big";
    q.wholeWord = false;
    q.text = L".*";
    std::string large;
    for (int i = 0; i < 120000; ++i)
        large += "text.*" + std::to_string(i) + "   .*.text\r\n";
    files.Write(L"many.big", large);
    FileSearch paged;
    auto running = std::async(std::launch::async, [&] { return paged.Run(q, {}, {}); });
    while (running.wait_for(std::chrono::milliseconds(1)) != std::future_status::ready) {
        const auto size = paged.Progress().rows;
        if (size > 10000)
            CHECK(paged.At(size - 1000)->line == size - 999);
    }
    CHECK(running.get() == SearchOutcome::complete && paged.Progress().hits == 240000);
    for (int row : {0, 8192, 8356, 8791, 62389, 119999, 10100}) {
        auto hit = paged.At(row, 1);
        CHECK(hit && hit->count == 2 && hit->line == static_cast<unsigned>(row + 1));
        CHECK(large.substr(hit->range.begin, hit->range.end - hit->range.begin) == ".*");
        CHECK(hit->excerpt.find(std::to_wstring(row)) != std::wstring::npos);
    }
    std::stop_source stop;
    stop.request_stop();
    FileSearch canceled;
    CHECK(canceled.Run(q, {}, stop.get_token()) == SearchOutcome::canceled);

    const auto instance = GetModuleHandleW(nullptr);
    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    CHECK(InitCommonControlsEx(&controls) && Scintilla_RegisterClasses(instance) && RegisterEditorTab(instance));
    const auto parent = CreateWindowW(L"STATIC", L"", WS_POPUP, -30000, -30000, 900, 700, nullptr, nullptr, instance, nullptr);
    EditorSettings settings;
    const auto first = CreateEditorTab(parent, instance, settings, 1);
    const auto second = CreateEditorTab(parent, instance, settings, 2);
    CHECK(first && second);
    for (auto tab : {first, second})
        MoveWindow(tab, 0, 0, 900, 700, FALSE);
    ShowWindow(parent, SW_SHOWNOACTIVATE);
    ShowWindow(first, SW_SHOWNOACTIVATE);
    const auto editor = [](HWND tab) { return FindWindowExW(tab, nullptr, L"Scintilla", nullptr); };
    const auto set = [&](HWND tab, const char* text) {
        SendMessageW(editor(tab), SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(text));
    };
    set(first, "abc abc");
    set(second, "line1\nabc");
    HWND active = first;
    FileSearchWindow pane;
    pane.Show(parent, L"abc", root, [&](bool) {
        return std::vector{EditorSearchBuffer(first), EditorSearchBuffer(second)};
    }, [&](const SearchTarget& target) {
        ShowWindow(active, SW_HIDE);
        active = target.tab;
        ShowWindow(active, SW_SHOWNOACTIVATE);
        return active;
    });
    const auto dialog = Popup(L"#32770");
    CHECK(dialog);
    const auto list = GetDlgItem(dialog, IDC_FS_LIST);
    CHECK(list && Header_GetItemCount(ListView_GetHeader(list)) == 5);
    const auto start = [&] { SendMessageW(dialog, WM_COMMAND, IDOK, 0); };
    start();
    CHECK(Wait([&] {return IsWindowEnabled(GetDlgItem(dialog, IDC_FS_QUERY)) && ListView_GetItemCount(list) == 2;}));
    SetUiLanguage(UiLanguage::simplifiedChinese);
    pane.Localize();
    wchar_t translated[256]{};
    GetDlgItemTextW(dialog, IDC_FS_STATUS, translated, 256);
    CHECK(std::wstring_view(translated).find(L"匹配") != std::wstring_view::npos);
    SetUiLanguage(UiLanguage::english);
    pane.Localize();
    GetDlgItemTextW(dialog, IDC_FS_STATUS, translated, 256);
    CHECK(std::wstring_view(translated).find(L"hits") != std::wstring_view::npos);
    wchar_t sample[128]{};
    ListView_GetItemText(list, 0, 3, sample, 128);
    CHECK(std::wstring_view(sample) == L"abc abc");
    pane.Step(false);
    CHECK(active == first && EditorTabSession(first).view.caret == 3);
    pane.Step(false);
    CHECK(active == first && EditorTabSession(first).view.anchor == 4);
    pane.Step(false);
    CHECK(active == second && EditorTabSession(second).view.anchor == 6);
    pane.Step(true);
    CHECK(active == first && EditorTabSession(first).view.anchor == 4);
    set(second, "different");
    pane.Step(false);
    CHECK(active == second && EditorTabSession(second).view.anchor == 0);
    SendMessageW(editor(first), SCI_SETSAVEPOINT, 0, 0);
    OpenInEditorTab(first, DocumentPath::Inspect(root / L"one.log"));
    CHECK(Wait([&] {return SendMessageW(editor(first), SCI_GETLENGTH, 0, 0) == static_cast<LRESULT>(line.size());}));
    CHECK(RevealEditorHit(first, *span) == RevealResult::shown);
    files.Write(L"one.log", "rotated");
    OpenInEditorTab(first, DocumentPath::Inspect(root / L"one.log"));
    CHECK(Wait([&] {return SendMessageW(editor(first), SCI_GETLENGTH, 0, 0) == 7;}));
    CHECK(RevealEditorHit(first, *span) == RevealResult::stale);
    set(first, "local unsaved");
    CHECK(RevealEditorHit(first, *span) == RevealResult::stale);
    q.files = L"*.log";
    q.text = L"unsaved";
    FileSearch overrideDisk;
    CHECK(overrideDisk.Run(q, {EditorSearchBuffer(first)}, {}) == SearchOutcome::complete);
    CHECK(overrideDisk.Progress().hits == 1 && overrideDisk.At(0)->target.tab == first);
    set(second, large.c_str());
    SetDlgItemTextW(dialog, IDC_FS_QUERY, L"text");
    start();
    start();
    CHECK(Wait([&] {return IsWindowEnabled(GetDlgItem(dialog, IDC_FS_QUERY));}));
    start();
    SendMessageW(dialog, WM_CLOSE, 0, 0);
    CHECK(Wait([&] {return !IsWindow(dialog);}));
    DestroyWindow(parent);
    Scintilla_ReleaseResources();
    return 0;
}
