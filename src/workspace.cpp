#include "icon_manager.h"
#include "diagram_channel.h"
#include "editor_tab.h"
#include "compare_window.h"
#include "background_writer.h"
#include "editor_fonts.h"
#include "font_dialog.h"
#include "component_dialog.h"
#include "item_picker.h"
#include "file_search_window.h"

#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <cwchar>
#include <iterator>
#include <memory>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Scintilla.h"
#include "resource.h"
#include "syntax.h"
#include "localization.h"
#include "owned_window_chrome.h"
#include "portable.h"
#include "portable_update.h"
#include "shell_integration.h"

namespace {
using Path = std::filesystem::path;
constexpr wchar_t workspaceClass[] = L"FEditor.Workspace";
constexpr UINT draftProgress = WM_APP + 72;
constexpr UINT updateTabButtons = WM_APP + 3;
constexpr int tabPadding = 24;
constexpr UINT_PTR draftTimer = 1;
constexpr UINT_PTR updateTimer = 2;
constexpr UINT_PTR tabDragTimer = 3;
const UINT updateShutdown = RegisterWindowMessageW(L"FEditor.PreparePortableUpdate.v1");
enum class UpdateShutdown : WPARAM { prepare, close };

std::vector<HWND> OtherUpdateInstances() {
    struct Scan {
        Path executable = ExecutablePath();
        std::vector<DWORD> processes;
        std::vector<HWND> windows;
    } scan;
    EnumWindows([](HWND candidate, LPARAM data) -> BOOL {
        auto& state = *reinterpret_cast<Scan*>(data);
        wchar_t klass[32]{};
        if (!GetClassNameW(candidate, klass, std::size(klass)) || lstrcmpW(klass, workspaceClass) != 0)
            return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(candidate, &pid);
        if (!pid || pid == GetCurrentProcessId() || std::ranges::find(state.processes, pid) != state.processes.end())
            return TRUE;
        state.processes.push_back(pid);
        const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!process)
            return TRUE;
        wchar_t path[32768];
        DWORD size = std::size(path);
        const bool queried = QueryFullProcessImageNameW(process, 0, path, &size);
        CloseHandle(process);
        if (queried && CompareStringOrdinal(state.executable.c_str(), -1, path, -1, TRUE) == CSTR_EQUAL)
            state.windows.push_back(candidate);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&scan));
    return scan.windows;
}

HRESULT CALLBACK AboutLink(HWND dialog, UINT event, WPARAM, LPARAM detail, LONG_PTR folder) {
    if (event != TDN_HYPERLINK_CLICKED)
        return S_OK;
    const std::wstring_view link = reinterpret_cast<const wchar_t*>(detail);
    const auto target = link == L"project" ? L"https://github.com/cossoledad/FEditor" :
                        reinterpret_cast<const wchar_t*>(folder);
    if (!target || !*target ||
        reinterpret_cast<INT_PTR>(ShellExecuteW(dialog, L"open", target, nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
        MessageBoxW(dialog, Tr(L"Could not open the link."), L"FEditor", MB_OK | MB_ICONERROR);
    return S_OK;
}

void AddItems(HMENU menu, std::initializer_list<std::pair<UINT, const wchar_t*>> items) {
    for (const auto& [id, name] : items)
        AppendMenuW(menu, id ? MF_STRING : MF_SEPARATOR, id, name ? Tr(name) : nullptr);
}

void AddPopup(HMENU menu, HMENU child, const wchar_t* name) {
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(child), Tr(name));
}

HMENU EncodingMenu(UINT first, std::span<const Encoding> encodings = openEncodings) {
    const auto menu = CreatePopupMenu();
    for (std::size_t i = 0; i < encodings.size(); ++i)
        AppendMenuW(menu, MF_STRING, first + i, EncodingName(encodings[i]));
    return menu;
}

void AddTabActions(HMENU menu) {
    AddItems(menu, {{reopenClosed, Tr(L"Reopen Closed Tab\tCtrl+Shift+T")},
                    {pinTab, Tr(L"Pin Tab")},
                    {0, nullptr},
                    {closeOthers, Tr(L"Close Other Tabs")},
                    {closeRight, Tr(L"Close Tabs to the Right")},
                    {closeSaved, Tr(L"Close Saved Tabs")}});
}

HMENU WorkspaceMenu(HMENU& recent) {
    const auto menu = CreateMenu();
    const auto file = CreatePopupMenu();
    AddItems(file, {{newFile, Tr(L"&New Tab\tCtrl+N")}, {openFile, Tr(L"&Open…\tCtrl+O")}});
    recent = CreatePopupMenu();
    AddPopup(file, recent, Tr(L"Recent Files"));
    AddItems(file, {{openHistory, Tr(L"Open History…")}, {restoreSession, Tr(L"Restore Last Session")}});
    AddPopup(file, EncodingMenu(firstOpenEncoding), Tr(L"Open with &Encoding"));
    AddItems(file, {{compareFiles, Tr(L"Compare Files…")}, {compareDisk, Tr(L"Compare with Disk")},
                    {reloadFile, Tr(L"Reload from Disk\tF5")}});
    AddPopup(file, EncodingMenu(firstReopenEncoding), Tr(L"&Reopen with Encoding"));
    AddItems(file, {{openHex, Tr(L"Open as &Hexadecimal…")}, {0, nullptr},
                    {saveFile, Tr(L"&Save\tCtrl+S")}, {saveFileAs, Tr(L"Save &As…\tCtrl+Shift+S")}});
    AddItems(file, {{saveAll, Tr(L"Save All\tCtrl+Alt+S")}});
    AddPopup(file, EncodingMenu(firstSaveEncoding, saveEncodings), Tr(L"Save with Encoding"));
    AddItems(file, {{0, nullptr}, {fileInformation, Tr(L"File Information…")},
                    {openFolder, Tr(L"Open Containing Folder")}, {copyPath, Tr(L"Copy Full Path")}});
    AddItems(file, {{exportMarkdownPdf, Tr(L"Export Markdown as PDF…")}});
    AddItems(file, {{printDocument, Tr(L"&Print…\tCtrl+P")}, {printSelectedText, Tr(L"Print Selection…")}, {0, nullptr}});
    AddItems(file, {{closeTab, Tr(L"&Close Tab\tCtrl+W")}, {0, nullptr}, {exitApp, Tr(L"E&xit")}});
    AddPopup(menu, file, Tr(L"&File"));

    const auto edit = CreatePopupMenu();
    AddItems(edit, {{undo, Tr(L"&Undo\tCtrl+Z")}, {redo, Tr(L"&Redo\tCtrl+Y / Ctrl+Shift+Z")}, {0, nullptr},
                    {cut, Tr(L"Cu&t\tCtrl+X")}, {copy, Tr(L"&Copy\tCtrl+C")},
                    {paste, Tr(L"&Paste\tCtrl+V")}, {selectAll, Tr(L"Select &All\tCtrl+A")},
                    {0, nullptr}, {formatDocument, Tr(L"&Format Document\tShift+Alt+F")}});
    const auto lines = CreatePopupMenu();
    AddItems(lines, {{duplicateLines, Tr(L"Duplicate Lines\tCtrl+D")},
                     {deleteLines, Tr(L"Delete Lines\tCtrl+Shift+K")},
                     {moveLinesUp, Tr(L"Move Lines Up\tAlt+Up")},
                     {moveLinesDown, Tr(L"Move Lines Down\tAlt+Down")},
                     {0, nullptr},
                     {indentLines, Tr(L"Indent Lines\tTab")},
                     {unindentLines, Tr(L"Unindent Lines\tShift+Tab")},
                     {toggleComment, Tr(L"Toggle Line Comment\tCtrl+/")},
                     {0, nullptr},
                     {trimLines, Tr(L"Trim Trailing Whitespace")},
                     {removeBlankLines, Tr(L"Remove Blank Lines")},
                     {uniqueLines, Tr(L"Remove Duplicate Lines")},
                     {sortLines, Tr(L"Sort Ascending")},
                     {sortLinesDescending, Tr(L"Sort Descending")}});
    AddPopup(edit, lines, Tr(L"Line Operations"));
    const auto endings = CreatePopupMenu();
    AddItems(endings, {{eolCrLf, L"Windows (CRLF)"}, {eolLf, L"Unix (LF)"}, {eolCr, Tr(L"Classic Mac (CR)")}});
    AddPopup(edit, endings, Tr(L"Convert Line Endings"));
    AddPopup(menu, edit, Tr(L"&Edit"));

    const auto search = CreatePopupMenu();
    AddItems(search, {{showFind, Tr(L"&Find…\tCtrl+F")}, {showReplace, Tr(L"&Replace…\tCtrl+H")},
                      {findNext, Tr(L"Find &Next\tF3")},
                      {findPrevious, Tr(L"Find &Previous\tShift+F3")}, {goToLine, Tr(L"&Go to Line / Byte Offset…\tCtrl+G")}});
    AddItems(search, {{0, nullptr}, {findFiles, Tr(L"Find in Files…\tCtrl+Alt+F")},
                      {nextFileHit, Tr(L"Next File Match\tF4")}, {previousFileHit, Tr(L"Previous File Match\tShift+F4")}});
    const auto marks = CreatePopupMenu();
    AddItems(marks, {{toggleBookmark, Tr(L"Toggle Bookmark\tCtrl+F2")},
                     {nextBookmark, Tr(L"Next Bookmark\tF2")},
                     {previousBookmark, Tr(L"Previous Bookmark\tShift+F2")},
                     {clearBookmarks, Tr(L"Clear Bookmarks\tCtrl+Shift+F2")},
                     {0, nullptr},
                     {markMatches, Tr(L"Bookmark Matching Lines")},
                     {copyBookmarkedLines, Tr(L"Copy Bookmarked Lines")}});
    AddPopup(search, marks, Tr(L"Bookmarks"));
    AddItems(search, {{navigateBack, Tr(L"Back\tAlt+Left")}, {navigateForward, Tr(L"Forward\tAlt+Right")}});
    AddItems(search, {{filterLines, Tr(L"Filter Lines…\tCtrl+Shift+F")}});
    AddPopup(menu, search, Tr(L"&Search"));

    const auto view = CreatePopupMenu();
    AddItems(view, {{temporaryReadOnly, Tr(L"Read Only")}, {toggleWrap, Tr(L"&Wrap to Window")}, {toggleLineNumbers, Tr(L"&Line Numbers")},
                    {toggleEol, Tr(L"Show Line &Endings")}, {toggleWhitespace, Tr(L"Show Spaces and &Tabs")},
                    {toggleSyntax, Tr(L"&Syntax Highlighting")},
                    {toggleMarkdown, Tr(L"Markdown Preview\tCtrl+Shift+V")},
                    {enhancedPreview, Tr(L"Render Markdown Diagrams")}, {0, nullptr},
                    {previousSection, Tr(L"Scroll Up\tCtrl+Page Up")},
                    {nextSection, Tr(L"Scroll Down\tCtrl+Page Down")}});
    const auto folds = CreatePopupMenu();
    AddItems(folds, {{foldCurrent, Tr(L"Fold\tCtrl+Shift+[")}, {expandCurrent, Tr(L"Unfold\tCtrl+Shift+]")},
                     {0, nullptr}, {foldAll, Tr(L"Fold All")}, {expandAll, Tr(L"Unfold All")}});
    AddPopup(view, folds, Tr(L"Code Folding"));
    AddItems(view, {{0, nullptr}, {autoReload, Tr(L"Auto Reload")},
                    {followFile, Tr(L"Follow File End\tCtrl+Shift+L")},
                    {highlightLog, Tr(L"Highlight Logs")}, {0, nullptr}});
    const auto languages = CreatePopupMenu();
    AppendMenuW(languages, MF_STRING, languageAuto, Tr(L"Automatic"));
    for (std::size_t i = 0; i < std::size(editorLanguages); ++i)
        AppendMenuW(languages, MF_STRING, firstLanguage + i, LanguageName(editorLanguages[i]));
    AddPopup(view, languages, Tr(L"&Language"));
    AddPopup(menu, view, Tr(L"&View"));

    const auto tabs = CreatePopupMenu();
    AddItems(tabs, {{quickTabs, Tr(L"Switch Tab…\tCtrl+Shift+A")}, {newFile, Tr(L"&New Tab\tCtrl+N")}, {closeTab, Tr(L"&Close Tab\tCtrl+W")},
                    {nextTab, Tr(L"Next Tab\tCtrl+Tab")}, {previousTab, Tr(L"Previous Tab\tCtrl+Shift+Tab")},
                    {moveTabLeft, Tr(L"Move Tab Left")}, {moveTabRight, Tr(L"Move Tab Right")}, {0, nullptr},
                    {tabsTop, Tr(L"Tabs at Top")}, {tabsBottom, Tr(L"Tabs at Bottom")}});
    AppendMenuW(tabs, MF_SEPARATOR, 0, nullptr);
    AddTabActions(tabs);
    AddPopup(menu, tabs, Tr(L"&Tabs"));
    const auto preferences = CreatePopupMenu();
    const auto defaults = CreatePopupMenu();
    AddPopup(defaults, EncodingMenu(firstDefaultEncoding, saveEncodings), Tr(L"Encoding"));
    const auto defaultEndings = CreatePopupMenu();
    AddItems(defaultEndings, {{defaultCrLf, L"CRLF"}, {defaultLf, L"LF"}, {defaultCr, L"CR"}});
    AddPopup(defaults, defaultEndings, Tr(L"Line Ending"));
    const auto indent = CreatePopupMenu();
    for (int i = 1; i <= 8; ++i)
        AppendMenuW(indent, MF_STRING, firstDefaultIndent + i, std::to_wstring(i).c_str());
    AddPopup(defaults, indent, Tr(L"Indent Width"));
    AddItems(defaults, {{preferSpaces, Tr(L"Indent with Spaces")}});
    AddPopup(preferences, defaults, Tr(L"New Documents"));
    AddItems(preferences, {{manualPreview, Tr(L"Manual Markdown Preview Only")}});
    const auto histories = CreatePopupMenu();
    AddItems(histories, {{openHistory, Tr(L"Open History…")}, {manageSearch, Tr(L"Search History…")},
                         {0, nullptr}, {pauseRecent, Tr(L"Pause File History")}, {pauseSearch, Tr(L"Pause Search History")}});
    AddPopup(preferences, histories, Tr(L"History"));
    AddItems(preferences, {{chooseEditorFont, Tr(L"Editor &Font…")}, {0, nullptr},
                           {toggleFloatingSearch, Tr(L"Find in Separate Window")}, {0, nullptr},
                           {toggleExplorerMenu, Tr(L"Explorer Context Menu")}, {0, nullptr}});
    const auto zoom = CreatePopupMenu();
    AddItems(zoom, {{editorZoomIn, Tr(L"Zoom In")}, {editorZoomOut, Tr(L"Zoom Out")}, {0, nullptr}});
    for (int percent = minEditorZoom; percent <= maxEditorZoom; percent += 10) {
        const auto label = std::to_wstring(percent) + L"%";
        AppendMenuW(zoom, MF_STRING, firstEditorZoom + (percent - minEditorZoom) / 10, label.c_str());
    }
    AddPopup(preferences, zoom, Tr(L"Editor Zoom"));
    const auto uiLanguages = CreatePopupMenu();
    AddItems(uiLanguages, {{uiSystem, Tr(L"System Default")}, {uiEnglish, L"English"}, {uiChinese, L"简体中文"}});
    AddPopup(preferences, uiLanguages, Tr(L"Interface &Language"));
    AddPopup(menu, preferences, Tr(L"Se&ttings"));
    const auto help = CreatePopupMenu();
    AddItems(help, {{manageComponents, Tr(L"Components…")}, {checkForUpdates, Tr(L"Check for &Updates…")}, {aboutApp, Tr(L"&About FEditor…")}});
    AddPopup(menu, help, Tr(L"&Help"));
    return menu;
}

std::vector<Path> ChooseFiles(HWND owner, const wchar_t* title = nullptr) {
    std::vector<wchar_t> selected(32768);
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrTitle = title;
    const auto filter = std::wstring(Tr(L"All files")) + L'\0' + L"*.*" + L'\0';
    dialog.lpstrFilter = filter.c_str();
    dialog.lpstrFile = selected.data();
    dialog.nMaxFile = static_cast<DWORD>(selected.size());
    dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_FILEMUSTEXIST | OFN_ALLOWMULTISELECT | OFN_DONTADDTORECENT;
    if (!GetOpenFileNameW(&dialog)) {
        if (CommDlgExtendedError())
            MessageBoxW(owner, Tr(L"Could not open the file dialog."), L"FEditor", MB_OK | MB_ICONERROR);
        return {};
    }
    const Path first(selected.data());
    const auto* next = selected.data() + std::wcslen(selected.data()) + 1;
    if (!*next)
        return {first};
    std::vector<Path> files;
    while (*next) {
        files.push_back(first / next);
        next += std::wcslen(next) + 1;
    }
    return files;
}

LRESULT CALLBACK TabButtonProc(HWND button, UINT message, WPARAM wParam, LPARAM lParam,
                               UINT_PTR id, DWORD_PTR) {
    if (message == WM_MOUSEMOVE) {
        TRACKMOUSEEVENT events{sizeof(events), TME_LEAVE, button, 0};
        if (TrackMouseEvent(&events))
            InvalidateRect(button, nullptr, FALSE);
    } else if (message == WM_MOUSELEAVE) {
        InvalidateRect(button, nullptr, FALSE);
    } else if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(button, TabButtonProc, id);
    }
    return DefSubclassProc(button, message, wParam, lParam);
}

HWND CreateTabButton(HWND parent, HINSTANCE instance, WORD command, const wchar_t* label) {
    const auto button = CreateWindowW(L"BUTTON", label, WS_CHILD | WS_CLIPSIBLINGS | BS_OWNERDRAW,
                                      0, 0, 0, 0, parent,
                                      reinterpret_cast<HMENU>(static_cast<INT_PTR>(command)), instance, nullptr);
    if (button && !SetWindowSubclass(button, TabButtonProc, 1, 0)) {
        DestroyWindow(button);
        return nullptr;
    }
    return button;
}

bool HighContrast() {
    HIGHCONTRASTW settings{sizeof(settings)};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(settings), &settings, 0) &&
           (settings.dwFlags & HCF_HIGHCONTRASTON);
}

void DrawTabButton(const DRAWITEMSTRUCT& item) {
    const bool add = item.CtlID == newFile;
    const auto dpi = GetDpiForWindow(item.hwndItem);
    const auto& rect = item.rcItem;
    POINT cursor{};
    const bool hot = GetCursorPos(&cursor) && WindowFromPoint(cursor) == item.hwndItem;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const bool highContrast = HighContrast();
    if (add || FAILED(DrawThemeParentBackground(item.hwndItem, item.hDC, &rect)))
        FillRect(item.hDC, &rect, GetSysColorBrush(COLOR_BTNFACE));
    if (hot || pressed) {
        const auto highlight = GetSysColor(COLOR_HIGHLIGHT);
        const auto background = GetSysColor(COLOR_WINDOW);
        const int weight = pressed ? 3 : 1;
        const auto mix = [weight](int base, int accent) { return (base * (8 - weight) + accent * weight) / 8; };
        const auto fill = highContrast ? highlight :
            RGB(mix(GetRValue(background), GetRValue(highlight)),
                mix(GetGValue(background), GetGValue(highlight)),
                mix(GetBValue(background), GetBValue(highlight)));
        const auto brush = CreateSolidBrush(fill);
        if (brush) {
            RECT hover = rect;
            InflateRect(&hover, -1, -1);
            FillRect(item.hDC, &hover, brush);
            DeleteObject(brush);
        }
    }
    const auto foreground = GetSysColor(highContrast && (hot || pressed) ? COLOR_HIGHLIGHTTEXT : COLOR_BTNTEXT);
    IconManager::Draw(item.hDC, rect, add ? IconId::add : IconId::close, MulDiv(16, dpi, 96), foreground);
    if (item.itemState & ODS_FOCUS && !(item.itemState & ODS_NOFOCUSRECT)) {
        RECT focus = rect;
        InflateRect(&focus, -2, -2);
        DrawFocusRect(item.hDC, &focus);
    }
}

class Workspace;
std::vector<Workspace*> workspaces;

class Workspace {
public:
    explicit Workspace(const Workspace* source) : createInitialTab_(!source),
        settings_(source ? source->settings_ : ReadEditorSettings(dataDirectory_)) {
        SetUiLanguage(settings_.uiLanguage);
        SetChineseEditorFace(settings_.chineseFontFace);
    }
    HINSTANCE instance = nullptr;
    HWND window = nullptr;
    HWND Active() const { return active_; }
    bool SearchMessage(MSG& message) { return fileSearch_.Translate(message); }
    static Workspace* FromWindow(HWND window);
    static Workspace* New(HINSTANCE instance, POINT position, SIZE size, const Workspace* source = nullptr);
    bool CancelTabDrag();
    LRESULT Dispatch(UINT message, WPARAM wParam, LPARAM lParam);
    HWND Open(const Path& path, OpenOptions options = {}, const FileSnapshot* expected = nullptr);
    HMENU BuildMenu() { return WorkspaceMenu(recentMenu_); }
    void RecoverDrafts();

private:
    bool createInitialTab_ = true;
    FileSearchWindow fileSearch_;
    void ShowFileSearch();
    HWND tabBar_ = nullptr;
    HWND addButton_ = nullptr;
    HFONT font_ = nullptr;
    HWND active_ = nullptr;
    std::vector<HWND> tabs_;
    std::vector<SessionTab> closed_;
    std::unordered_set<HWND> pinned_;
    std::wstring tabTip_;
    std::unordered_map<HWND, HWND> closeButtons_;
    Path dataDirectory_ = PortableDataDirectory();
    EditorSettings settings_;
    SessionStore session_{dataDirectory_.empty() ? Path{} : dataDirectory_ / L"Session"};
    std::vector<Path> recent_ = session_.ReadRecent();
    HMENU recentMenu_ = nullptr;
    bool draftsDirty_ = false, draftWarning_ = false;
    BackgroundWriter<bool> draftWriter_;
    int zoomWheel_ = 0;
    bool shuttingDown_ = false;
    enum class UpdateState { idle, checking, downloading, installing };
    UpdateState updateState_ = UpdateState::idle;
    PortableUpdate update_;
    ULONGLONG updatePreparedAt_ = 0;
    struct TabDrag {
        HWND tab = nullptr;
        HWND ghost = nullptr;
        POINT down{};
        SIZE ghostSize{};
        LONG grip = 0;
        bool started = false;
        int marker = -1;
        ULONGLONG lastScroll = 0;
    } drag_;

    static LRESULT CALLBACK TabBarProc(HWND tabs, UINT message, WPARAM wParam, LPARAM lParam,
                                       UINT_PTR id, DWORD_PTR data);
    bool Create();
    HWND AddTab(unsigned preferredNumber = 0);
    bool InsertTab(HWND tab);
    unsigned UntitledNumber(unsigned preferred, HWND excluded = nullptr) const;
    void RemoveTab(HWND tab, bool replaceLast = true);
    void Activate(HWND tab);
    void Layout();
    void LayoutTabButtons();
    void UpdateDpi();
    void UpdateTab(HWND tab, bool layoutButtons = true);
    void UpdateMenu();
    void CommandReceived(WORD command);
    void CycleTab(bool backwards);
    void MoveTab(bool left);
    void ReorderTab(HWND tab, std::size_t slot);
    void SplitTab(HWND tab, POINT drop);
    void TransferTab(HWND tab, Workspace* destination, std::size_t slot, bool created);
    void CloseTabs(WORD command);
    void ReopenClosed();
    void UpdateTabActions(HMENU menu) const;
    bool TrackTabPress(POINT point);
    void TrackTabDrag(POINT screen, bool timer);
    void DropTab(POINT screen);
    void PaintTabMarker();
    void PaintTabPins(HDC dc, const RECT& dirty);
    void MoveTabMarker(int x);
    RECT TabArea(HWND* overflow = nullptr) const;
    std::pair<std::size_t, int> TabDropSlot(LONG x) const;
    void Drop(HDROP drop);
    void ShowTabMenu();
    void Close();
    void CheckForUpdates();
    void PollUpdate();
    bool PrepareUpdateShutdown();
    void CloseForUpdate();
    LRESULT ReceiveUpdateShutdown(UpdateShutdown action);
    void PersistSettings();
    void SetZoom(int percent);
    void ChooseEditorFont();
    void ShowOpenHistory();
    void ShowSearchHistory();
    void SwitchTab();
    void SetLanguagePreference(UiLanguage language);
    void Relocalize();
    void RememberSearch(const SearchHistoryEntry& entry);
    bool PickSearch(HWND button, SearchHistoryEntry& entry);
    HWND FindOpenTab(const DocumentPath& file) const;
    void Remember(const Path& path);
    void FillRecentMenu();
    void RestoreSession();
    bool RestoreDraftWindow(SessionStore::Recovery& recovery);
    void SaveSession(HWND selected);
    bool WriteDrafts(bool keepEmpty = false, bool background = false);
    bool FinishDrafts(bool wait);
};

bool Workspace::Create() {
    tabBar_ = CreateWindowW(WC_TABCONTROLW, Tr(L"Documents"), WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN |
                            WS_CLIPSIBLINGS | TCS_HOTTRACK | TCS_TOOLTIPS,
                            0, 0, 0, 0, window, nullptr, instance, nullptr);
    addButton_ = CreateTabButton(window, instance, newFile, Tr(L"New Tab (+)"));
    if (!tabBar_ || !addButton_ || !SetWindowSubclass(tabBar_, TabBarProc, 1, reinterpret_cast<DWORD_PTR>(this)))
        return false;
    DragAcceptFiles(window, TRUE);
    FillRecentMenu();
    SetTimer(window, draftTimer, 1000, nullptr);
    UpdateDpi();
    return !createInitialTab_ || AddTab() != nullptr;
}

unsigned Workspace::UntitledNumber(unsigned preferred, HWND excluded) const {
    const auto available = [&](unsigned number) {
        return std::ranges::none_of(tabs_, [&](HWND tab) {
            return tab != excluded && EditorTabUntitledNumber(tab) == number;
        });
    };
    if (preferred && available(preferred))
        return preferred;
    unsigned number = 1;
    while (!available(number))
        ++number;
    return number;
}

HWND Workspace::AddTab(unsigned preferredNumber) {
    const auto number = UntitledNumber(preferredNumber);
    const auto tab = CreateEditorTab(window, instance, settings_, number);
    if (!tab)
        return nullptr;
    if (!InsertTab(tab)) {
        DestroyWindow(tab);
        return nullptr;
    }
    Activate(tab);
    return tab;
}

bool Workspace::InsertTab(HWND tab) {
    const auto close = CreateTabButton(tabBar_, instance, closeTabButton, Tr(L"Close Tab"));
    if (!close)
        return false;
    TCITEMW item{};
    wchar_t caption[] = L"";
    item.mask = TCIF_TEXT;
    item.pszText = caption;
    if (TabCtrl_InsertItem(tabBar_, static_cast<int>(tabs_.size()), &item) < 0) {
        DestroyWindow(close);
        return false;
    }
    tabs_.push_back(tab);
    draftsDirty_ = true;
    closeButtons_.emplace(tab, close);
    return true;
}

HWND Workspace::FindOpenTab(const DocumentPath& file) const {
    const auto existing = std::ranges::find_if(tabs_, [&](HWND tab) { return EditorTabMatchesFile(tab, file); });
    return existing == tabs_.end() ? nullptr : *existing;
}

HWND Workspace::Open(const Path& path, OpenOptions options, const FileSnapshot* expected) {
    const auto file = DocumentPath::Inspect(path);
    if (file.path.empty() || (expected && !expected->Matches(file.snapshot)))
        return nullptr;
    for (const auto workspace : workspaces) {
        const auto existing = workspace->FindOpenTab(file);
        if (!existing)
            continue;
        if (workspace != this) {
            if (IsIconic(workspace->window))
                ShowWindow(workspace->window, SW_RESTORE);
            SetForegroundWindow(workspace->window);
        }
        workspace->Activate(existing);
        if (options.encoding || options.binary)
            OpenInEditorTab(existing, file, options);
        workspace->Remember(EditorTabSession(existing).path);
        return existing;
    }
    auto tab = active_;
    if (!tab || pinned_.contains(tab) || !EditorTabIsEmpty(tab))
        tab = AddTab();
    if (tab)
        OpenInEditorTab(tab, file, options);
    return tab;
}

void Workspace::Activate(HWND tab) {
    const auto item = std::ranges::find(tabs_, tab);
    if (item == tabs_.end() || !IsWindow(tab))
        return;
    if (active_ && active_ != tab)
        ShowWindow(active_, SW_HIDE);
    if (active_ != tab)
        draftsDirty_ = true;
    active_ = tab;
    TabCtrl_SetCurSel(tabBar_, static_cast<int>(item - tabs_.begin()));
    Layout();
    ShowWindow(tab, SW_SHOW);
    UpdateTab(tab);
    UpdateMenu();
    ActivateEditorTab(tab);
}

void Workspace::RemoveTab(HWND tab, bool replaceLast) {
    const auto it = std::ranges::find(tabs_, tab);
    if (it == tabs_.end())
        return;
    if (drag_.tab == tab)
        CancelTabDrag();
    const auto index = static_cast<std::size_t>(it - tabs_.begin());
    const bool wasActive = active_ == tab;
    DestroyWindow(closeButtons_.at(tab));
    closeButtons_.erase(tab);
    TabCtrl_DeleteItem(tabBar_, static_cast<int>(index));
    tabs_.erase(it);
    pinned_.erase(tab);
    draftsDirty_ = true;
    if (!wasActive) {
        Activate(active_);
        return;
    }
    active_ = nullptr;
    if (!tabs_.empty())
        Activate(tabs_[std::min(index, tabs_.size() - 1)]);
    else if (replaceLast)
        AddTab();
}

void Workspace::Layout() {
    if (!tabBar_)
        return;
    RECT area{};
    GetClientRect(window, &area);
    const auto dpi = GetDpiForWindow(window);
    const auto scale = [dpi](int px) { return MulDiv(px, dpi, 96); };
    const int strip = scale(28);
    const int plusSpace = scale(28);
    const int height = static_cast<int>(area.bottom);
    const int y = settings_.tabsAtBottom ? std::max(0, height - strip) : 0;
    MoveWindow(tabBar_, 0, y, std::max(0, static_cast<int>(area.right) - plusSpace), strip, TRUE);
    LayoutTabButtons();
    if (active_)
        MoveWindow(active_, 0, settings_.tabsAtBottom ? 0 : strip, area.right, std::max(0, height - strip), TRUE);
}

RECT Workspace::TabArea(HWND* overflow) const {
    RECT area{};
    GetClientRect(tabBar_, &area);
    if (overflow)
        *overflow = nullptr;
    if (const auto scroll = FindWindowExW(tabBar_, nullptr, UPDOWN_CLASSW, nullptr);
        scroll && (GetWindowLongPtrW(scroll, GWL_STYLE) & WS_VISIBLE)) {
        RECT bounds{};
        GetWindowRect(scroll, &bounds);
        MapWindowPoints(HWND_DESKTOP, tabBar_, reinterpret_cast<POINT*>(&bounds), 2);
        area.right = std::min(area.right, bounds.left);
        if (overflow)
            *overflow = scroll;
    }
    return area;
}

void Workspace::LayoutTabButtons() {
    const auto area = TabArea();
    RECT strip{};
    GetClientRect(tabBar_, &strip);
    const auto stripWidth = strip.right;
    const auto dpi = GetDpiForWindow(window);
    const int side = MulDiv(18, dpi, 96);
    const int gap = MulDiv(4, dpi, 96);
    const int addSide = MulDiv(24, dpi, 96);
    int addX = stripWidth + gap / 2;
    int addY = (area.bottom - addSide) / 2;
    for (std::size_t i = 0; i < tabs_.size(); ++i) {
        RECT item{};
        const auto button = closeButtons_.at(tabs_[i]);
        const bool visible = TabCtrl_GetItemRect(tabBar_, static_cast<int>(i), &item) &&
                             item.right <= area.right && item.right - gap - side >= area.left;
        if (!visible) {
            ShowWindow(button, SW_HIDE);
            continue;
        }
        const int x = item.right - gap - side;
        const int y = (item.top + item.bottom - side) / 2;
        SetWindowPos(button, nullptr, x, y, side, side, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        InvalidateRect(button, nullptr, FALSE);
        if (i + 1 == tabs_.size()) {
            const auto available = area.right == stripWidth ? stripWidth + addSide : area.right;
            if (item.right + gap + addSide <= available) {
                addX = item.right + gap;
                addY = (item.top + item.bottom - addSide) / 2;
            }
        }
    }
    POINT addPosition{addX, addY};
    MapWindowPoints(tabBar_, window, &addPosition, 1);
    SetWindowPos(addButton_, HWND_TOP, addPosition.x, addPosition.y, addSide, addSide, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void Workspace::UpdateDpi() {
    const auto dpi = GetDpiForWindow(window);
    const auto font = CreateInterfaceFont(window);
    if (font) {
        SendMessageW(tabBar_, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        if (font_)
            DeleteObject(font_);
        font_ = font;
    }
    TabCtrl_SetPadding(tabBar_, MulDiv(tabPadding, dpi, 96), MulDiv(4, dpi, 96));
    for (const auto tab : tabs_)
        UpdateTab(tab);
    Layout();
}

void Workspace::UpdateTab(HWND tab, bool layoutButtons) {
    const auto it = std::ranges::find(tabs_, tab);
    if (it == tabs_.end())
        return;
    std::wstring caption(static_cast<std::size_t>(GetWindowTextLengthW(tab)) + 1, L'\0');
    caption.resize(GetWindowTextW(tab, caption.data(), static_cast<int>(caption.size())));
    if (caption.empty())
        caption = Tr(L"Untitled");
    auto tabCaption = caption;
    if (const auto dc = GetDC(tabBar_)) {
        const auto oldFont = font_ ? SelectObject(dc, font_) : nullptr;
        const auto suffix = caption.ends_with(L" *") ? std::wstring_view(L"… *") : std::wstring_view(L"…");
        const auto documentLength = static_cast<int>(caption.size() - (caption.ends_with(L" *") ? 2 : 0));
        const auto limit = MulDiv(230, GetDpiForWindow(window), 96);
        SIZE size{};
        if (GetTextExtentPoint32W(dc, caption.data(), static_cast<int>(caption.size()), &size) && size.cx > limit) {
            int fit = 0;
            if (GetTextExtentPoint32W(dc, suffix.data(), static_cast<int>(suffix.size()), &size) &&
                GetTextExtentExPointW(dc, caption.data(), documentLength, limit - size.cx, &fit, nullptr, &size)) {
                if (fit > 0 && caption[fit - 1] >= 0xD800 && caption[fit - 1] <= 0xDBFF)
                    --fit;
                tabCaption.resize(fit);
                tabCaption += suffix;
            }
        }
        if (oldFont)
            SelectObject(dc, oldFont);
        ReleaseDC(tabBar_, dc);
    }
    TCITEMW item{};
    item.mask = TCIF_TEXT;
    item.pszText = tabCaption.data();
    TabCtrl_SetItem(tabBar_, static_cast<int>(it - tabs_.begin()), &item);
    SetWindowTextW(closeButtons_.at(tab), (Tr(L"Close ") + caption).c_str());
    if (layoutButtons && IsWindowVisible(tabBar_))
        LayoutTabButtons();
    if (tab == active_)
        SetWindowTextW(window, (caption + L" — FEditor").c_str());
}

void Workspace::UpdateMenu() {
    const auto menu = GetMenu(window);
    const auto check = [&](UINT command, bool enabled) {
        CheckMenuItem(menu, command, MF_BYCOMMAND | (enabled ? MF_CHECKED : MF_UNCHECKED));
    };
    UpdateTabActions(menu);
    check(tabsTop, !settings_.tabsAtBottom);
    check(tabsBottom, settings_.tabsAtBottom);
    check(pauseRecent, settings_.pauseFiles);
    check(pauseSearch, settings_.pauseSearches);
    check(preferSpaces, settings_.spaces);
    check(manualPreview, settings_.manualPreview);
    check(enhancedPreview, settings_.enhancedPreview);
    check(defaultCrLf, settings_.newEol == 0);
    check(defaultCr, settings_.newEol == 1);
    check(defaultLf, settings_.newEol == 2);
    for (UINT i = 0; i < std::size(saveEncodings); ++i)
        check(firstDefaultEncoding + i, saveEncodings[i] == settings_.newEncoding);
    CheckMenuRadioItem(menu, firstDefaultIndent + 1, firstDefaultIndent + 8,
                       firstDefaultIndent + settings_.indentWidth, MF_BYCOMMAND);
    check(toggleFloatingSearch, settings_.floatingSearch);
    CheckMenuRadioItem(menu, firstEditorZoom, firstEditorZoom + (maxEditorZoom - minEditorZoom) / 10,
                       firstEditorZoom + (settings_.zoomPercent - minEditorZoom) / 10, MF_BYCOMMAND);
    check(toggleWrap, settings_.wrap);
    check(toggleLineNumbers, settings_.lineNumbers);
    check(toggleEol, settings_.showEol);
    check(toggleWhitespace, settings_.showWhitespace);
    check(toggleExplorerMenu, ExplorerMenuInstalled());
    const auto updateLabel = updateState_ == UpdateState::checking ? L"Checking for updates…" :
        updateState_ == UpdateState::downloading ? L"Downloading update…" : L"Check for &Updates…";
    ModifyMenuW(menu, checkForUpdates, MF_BYCOMMAND | MF_STRING |
                (updateState_ == UpdateState::idle ? MF_ENABLED : MF_GRAYED), checkForUpdates, Tr(updateLabel));
    CheckMenuRadioItem(menu, uiSystem, uiChinese, uiSystem + static_cast<UINT>(settings_.uiLanguage), MF_BYCOMMAND);
    const auto current = std::ranges::find(tabs_, active_);
    EnableMenuItem(menu, moveTabLeft, MF_BYCOMMAND | (current != tabs_.begin() ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, moveTabRight, MF_BYCOMMAND |
                   (current != tabs_.end() && std::next(current) != tabs_.end() ? MF_ENABLED : MF_GRAYED));
}

void Workspace::CycleTab(bool backwards) {
    const auto current = std::ranges::find(tabs_, active_);
    if (current == tabs_.end() || tabs_.size() < 2)
        return;
    const auto offset = static_cast<std::size_t>(current - tabs_.begin());
    Activate(tabs_[(offset + (backwards ? tabs_.size() - 1 : 1)) % tabs_.size()]);
}

void Workspace::MoveTab(bool left) {
    const auto current = std::ranges::find(tabs_, active_);
    if (current == tabs_.end() || (left ? current == tabs_.begin() : std::next(current) == tabs_.end()))
        return;
    const auto index = static_cast<std::size_t>(current - tabs_.begin());
    ReorderTab(active_, left ? index - 1 : index + 2);
}

void Workspace::ReorderTab(HWND tab, std::size_t slot) {
    const auto current = std::ranges::find(tabs_, tab);
    if (current == tabs_.end())
        return;
    const auto from = static_cast<std::size_t>(current - tabs_.begin());
    const auto target = slot > from ? slot - 1 : slot;
    const auto to = pinned_.contains(tab) ? std::min(target, pinned_.size() - 1) : std::max(target, pinned_.size());
    if (from != to) {
        const auto first = std::min(from, to);
        const auto last = std::max(from, to);
        auto begin = tabs_.begin() + first;
        std::rotate(begin, from < to ? begin + 1 : tabs_.begin() + from, tabs_.begin() + last + 1);
        draftsDirty_ = true;
        for (auto i = first; i <= last; ++i)
            UpdateTab(tabs_[i], false);
    }
    Activate(tab);
}

LRESULT CALLBACK Workspace::TabBarProc(HWND tabs, UINT message, WPARAM wParam, LPARAM lParam,
                                      UINT_PTR id, DWORD_PTR data) {
    auto& app = *reinterpret_cast<Workspace*>(data);
    POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    switch (message) {
    case WM_MBUTTONUP:
    case WM_LBUTTONDBLCLK: {
        TCHITTESTINFO hit{point};
        const auto index = TabCtrl_HitTest(tabs, &hit);
        if (message == WM_MBUTTONUP && index >= 0)
            SendMessageW(app.tabs_[index], WM_CLOSE, 0, 0);
        if (message == WM_LBUTTONDBLCLK && index < 0)
            app.AddTab();
        return 0;
    }
    case WM_LBUTTONDOWN:
        if (app.TrackTabPress(point))
            return 0;
        break;
    case WM_MOUSEMOVE:
    case WM_LBUTTONUP:
        if (app.drag_.tab) {
            ClientToScreen(tabs, &point);
            if (message == WM_MOUSEMOVE)
                app.TrackTabDrag(point, false);
            else
                app.DropTab(point);
            return 0;
        }
        break;
    case WM_CANCELMODE:
    case WM_CAPTURECHANGED:
        app.CancelTabDrag();
        break;
    case WM_COMMAND:
        if (LOWORD(wParam) == closeTabButton)
            return SendMessageW(app.window, message, wParam, lParam);
        break;
    case WM_DRAWITEM:
        return SendMessageW(app.window, message, wParam, lParam);
    case WM_NCDESTROY:
        app.CancelTabDrag();
        RemoveWindowSubclass(tabs, TabBarProc, id);
        break;
    }
    RECT dirty{};
    const bool paintPins = message == WM_PAINT && !app.pinned_.empty() && GetUpdateRect(tabs, &dirty, FALSE);
    const auto result = DefSubclassProc(tabs, message, wParam, lParam);
    if (paintPins) {
        if (const auto dc = GetDC(tabs)) {
            app.PaintTabPins(dc, dirty);
            ReleaseDC(tabs, dc);
        }
    } else if (message == WM_PRINTCLIENT && wParam && !app.pinned_.empty()) {
        app.PaintTabPins(reinterpret_cast<HDC>(wParam), app.TabArea());
    }
    if (message == WM_HSCROLL)
        PostMessageW(app.window, updateTabButtons, 0, 0);
    if (message == WM_PAINT && app.drag_.marker >= 0)
        app.PaintTabMarker();
    return result;
}

bool Workspace::TrackTabPress(POINT point) {
    TCHITTESTINFO hit{point};
    const auto index = TabCtrl_HitTest(tabBar_, &hit);
    RECT item{};
    if (index < 0 || static_cast<std::size_t>(index) >= tabs_.size() ||
        !TabCtrl_GetItemRect(tabBar_, index, &item))
        return false;

    drag_.tab = tabs_[index];
    drag_.grip = point.x - item.left;
    drag_.ghostSize = {item.right - item.left, item.bottom - item.top};
    ClientToScreen(tabBar_, &point);
    drag_.down = point;
    SetCapture(tabBar_);
    if (GetCapture() != tabBar_) {
        drag_ = {};
        return false;
    }
    return true;
}

bool Workspace::CancelTabDrag() {
    if (!drag_.tab)
        return false;
    const auto old = std::exchange(drag_, {});
    KillTimer(window, tabDragTimer);
    if (old.marker >= 0)
        InvalidateRect(tabBar_, nullptr, FALSE);
    if (old.ghost)
        DestroyWindow(old.ghost);
    if (GetCapture() == tabBar_)
        ReleaseCapture();
    return true;
}

std::pair<std::size_t, int> Workspace::TabDropSlot(LONG x) const {
    const auto area = TabArea();
    const auto clip = [&](LONG edge) { return std::clamp(edge, 0L, std::max(0L, area.right - 2)); };
    std::size_t slot = tabs_.size();
    int marker = 0;
    for (std::size_t i = 0; i < tabs_.size(); ++i) {
        RECT item{};
        if (!TabCtrl_GetItemRect(tabBar_, static_cast<int>(i), &item) || item.right <= area.left)
            continue;
        if (item.left >= area.right)
            break;
        if (x < item.left + (item.right - item.left) / 2)
            return {i, clip(item.left)};
        slot = i + 1;
        marker = clip(item.right);
    }
    return {slot, marker};
}

void Workspace::MoveTabMarker(int x) {
    if (drag_.marker == x)
        return;
    auto area = TabArea();
    const int padding = std::max(4, MulDiv(4, GetDpiForWindow(window), 96));
    for (const auto marker : {drag_.marker, x}) {
        if (marker < 0)
            continue;
        const RECT dirty{std::max(0, marker - padding), area.top, marker + padding, area.bottom};
        InvalidateRect(tabBar_, &dirty, FALSE);
    }
    drag_.marker = x;
}

void Workspace::PaintTabPins(HDC dc, const RECT& dirty) {
    const auto area = TabArea();
    RECT clip{};
    if (!IntersectRect(&clip, &dirty, &area))
        return;
    const auto saved = SaveDC(dc);
    if (!saved)
        return;
    IntersectClipRect(dc, clip.left, clip.top, clip.right, clip.bottom);
    const auto ink = HighContrast() ? GetSysColor(COLOR_BTNTEXT) : RGB(0, 103, 192);
    // Pinned tabs form a prefix. Use the existing left padding so pinning
    // never changes a tab's width or moves its close button.
    const int padding = MulDiv(tabPadding, GetDpiForWindow(window), 96);
    for (std::size_t i = 0; i < pinned_.size(); ++i) {
        RECT item{};
        if (!TabCtrl_GetItemRect(tabBar_, static_cast<int>(i), &item) || item.left >= clip.right)
            break;
        item.right = item.left + padding;
        if (RectVisible(dc, &item))
            IconManager::Draw(dc, item, IconId::pin, MulDiv(16, GetDpiForWindow(window), 96), ink);
    }
    RestoreDC(dc, saved);
}

void Workspace::PaintTabMarker() {
    const auto dc = GetDC(tabBar_);
    if (!dc)
        return;
    const auto area = TabArea();
    const int line = std::max(2, MulDiv(2, GetDpiForWindow(window), 96));
    const auto x = std::clamp<LONG>(drag_.marker, 0, std::max(0L, area.right - line));
    const RECT rect{x, area.top + line, x + line, area.bottom - line};
    FillRect(dc, &rect, GetSysColorBrush(COLOR_HIGHLIGHT));
    ReleaseDC(tabBar_, dc);
}

void Workspace::TrackTabDrag(POINT screen, bool timer) {
    const auto dpi = GetDpiForWindow(window);
    if (!drag_.started) {
        if (std::abs(screen.x - drag_.down.x) < GetSystemMetricsForDpi(SM_CXDRAG, dpi) &&
            std::abs(screen.y - drag_.down.y) < GetSystemMetricsForDpi(SM_CYDRAG, dpi))
            return;
        drag_.started = true;
        std::wstring caption(static_cast<std::size_t>(GetWindowTextLengthW(drag_.tab)) + 1, L'\0');
        GetWindowTextW(drag_.tab, caption.data(), static_cast<int>(caption.size()));
        drag_.ghost = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                     L"STATIC", caption.c_str(),
                                     WS_POPUP | WS_BORDER | SS_CENTER | SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX,
                                     0, 0, 0, 0, window, nullptr, instance, nullptr);
        if (drag_.ghost) {
            SendMessageW(drag_.ghost, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
            SetLayeredWindowAttributes(drag_.ghost, 0, 215, LWA_ALPHA);
        }
        SetTimer(window, tabDragTimer, 130, nullptr);
    }
    if (!timer && drag_.ghost)
        SetWindowPos(drag_.ghost, HWND_TOPMOST, screen.x - drag_.grip,
                     screen.y + MulDiv(12, dpi, 96), drag_.ghostSize.cx, drag_.ghostSize.cy,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);

    RECT bounds{};
    GetWindowRect(window, &bounds);
    if (!PtInRect(&bounds, screen)) {
        MoveTabMarker(-1);
        return;
    }

    auto point = screen;
    ScreenToClient(tabBar_, &point);
    HWND overflow = nullptr;
    const auto area = TabArea(&overflow);
    const auto margin = MulDiv(18, dpi, 96);
    const auto now = GetTickCount64();
    if (timer && overflow && point.y >= area.top && point.y < area.bottom && now - drag_.lastScroll >= 130) {
        const int step = point.x < margin ? -1 : point.x >= area.right - margin ? 1 : 0;
        if (step) {
            int low = 0, high = 0;
            SendMessageW(overflow, UDM_GETRANGE32, reinterpret_cast<WPARAM>(&low), reinterpret_cast<LPARAM>(&high));
            const auto position = static_cast<int>(SendMessageW(overflow, UDM_GETPOS32, 0, 0));
            const auto next = std::clamp(position + step, low, high);
            if (position != next) {
                SendMessageW(overflow, UDM_SETPOS32, 0, next);
                SendMessageW(tabBar_, WM_HSCROLL, MAKEWPARAM(SB_THUMBPOSITION, next), reinterpret_cast<LPARAM>(overflow));
                drag_.lastScroll = now;
            }
        }
    }
    if (!PtInRect(&area, point)) {
        MoveTabMarker(-1);
        return;
    }
    const auto [slot, marker] = TabDropSlot(point.x);
    const auto source = static_cast<std::size_t>(std::ranges::find(tabs_, drag_.tab) - tabs_.begin());
    MoveTabMarker(slot == source || slot == source + 1 ? -1 : marker);
}

void Workspace::DropTab(POINT screen) {
    const auto tab = drag_.tab;
    const bool started = drag_.started;
    CancelTabDrag();
    if (!started) {
        Activate(tab);
        return;
    }
    const auto target = GetAncestor(WindowFromPoint(screen), GA_ROOT);
    for (auto other : workspaces) {
        if (other == this || other->window != target || other->shuttingDown_ || !IsWindowEnabled(target))
            continue;
        auto point = screen;
        ScreenToClient(other->tabBar_, &point);
        const auto area = other->TabArea();
        if (PtInRect(&area, point)) {
            TransferTab(tab, other, other->TabDropSlot(point.x).first, false);
            return;
        }
    }
    RECT bounds{};
    GetWindowRect(window, &bounds);
    if (!PtInRect(&bounds, screen)) {
        SplitTab(tab, screen);
        return;
    }
    ScreenToClient(tabBar_, &screen);
    const auto area = TabArea();
    if (PtInRect(&area, screen))
        ReorderTab(tab, TabDropSlot(screen.x).first);
}

void Workspace::SplitTab(HWND tab, POINT drop) {
    RECT source{};
    GetWindowRect(window, &source);
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromPoint(drop, MONITOR_DEFAULTTONEAREST), &monitor))
        return;
    const auto& work = monitor.rcWork;
    const auto width = std::min(source.right - source.left, work.right - work.left);
    const auto height = std::min(source.bottom - source.top, work.bottom - work.top);
    const auto dpi = GetDpiForWindow(window);
    const auto left = std::clamp(drop.x - MulDiv(48, dpi, 96), work.left, work.right - width);
    const auto top = std::clamp(drop.y - (settings_.tabsAtBottom ? height - MulDiv(20, dpi, 96) :
                                        MulDiv(44, dpi, 96)), work.top, work.bottom - height);
    const auto destination = New(instance, {left, top}, {width, height}, this);
    if (!destination)
        return;
    TransferTab(tab, destination, 0, true);
}

void Workspace::TransferTab(HWND tab, Workspace* destination, std::size_t slot, bool created) {
    if (!destination->InsertTab(tab)) {
        if (created)
            DestroyWindow(destination->window);
        return;
    }
    const bool wasVisible = tab == active_;
    if (wasVisible)
        ShowWindow(tab, SW_HIDE);
    if (!SetParent(tab, destination->window)) {
        destination->RemoveTab(tab, false);
        if (created)
            DestroyWindow(destination->window);
        if (wasVisible)
            ShowWindow(tab, SW_SHOW);
        return;
    }
    if (pinned_.contains(tab))
        destination->pinned_.insert(tab);
    RemoveTab(tab, false);
    if (const auto number = EditorTabUntitledNumber(tab))
        SetEditorTabUntitledNumber(tab, destination->UntitledNumber(number, tab));
    EditorTabWorkspaceChanged(tab);
    if (!created)
        ApplyEditorTabSettings(tab, destination->settings_);
    destination->ReorderTab(tab, slot);
    // Journal the new owner before removing the moved document from the source journal.
    if (destination->WriteDrafts())
        WriteDrafts();
    if (created)
        ShowWindow(destination->window, SW_SHOWNORMAL);
    else
        SetForegroundWindow(destination->window);
    destination->Activate(tab);
    if (tabs_.empty())
        PostMessageW(window, WM_CLOSE, 0, 0);
}

void Workspace::UpdateTabActions(HMENU menu) const {
    CheckMenuItem(menu, pinTab, MF_BYCOMMAND | (pinned_.contains(active_) ? MF_CHECKED : MF_UNCHECKED));
    EnableMenuItem(menu, reopenClosed, MF_BYCOMMAND | (closed_.empty() ? MF_GRAYED : MF_ENABLED));
}

void Workspace::ReopenClosed() {
    if (closed_.empty())
        return;
    auto state = std::move(closed_.back());
    closed_.pop_back();
    UpdateTabActions(GetMenu(window));
    const auto file = DocumentPath::Inspect(state.path);
    for (auto workspace : workspaces) {
        if (workspace->FindOpenTab(file)) {
            Open(state.path);
            return;
        }
    }
    if (const auto tab = Open(state.path, state.options)) {
        SetEditorTabLanguage(tab, state.language);
        RestoreEditorView(tab, state.view);
    }
}

void Workspace::CloseTabs(WORD command) {
    const auto original = active_;
    const auto snapshot = tabs_;
    for (auto it = snapshot.rbegin(); it != snapshot.rend(); ++it) {
        const auto tab = *it;
        if (command == closeRight && tab == original)
            break;
        if ((command == closeOthers && tab == original) || pinned_.contains(tab) || !IsWindow(tab))
            continue;
        const bool dirty = EditorTabHasUnsavedChanges(tab);
        if (command == closeSaved && (dirty || EditorTabSession(tab).path.empty()))
            continue;
        if (dirty)
            Activate(tab);
        if (SendMessageW(tab, WM_CLOSE, 0, 0) != 0)
            return;
    }
    if (IsWindow(original))
        Activate(original);
}

void Workspace::CommandReceived(WORD command) {
    if (command >= firstRecentFile && command < firstRecentFile + recent_.size()) {
        const auto path = recent_[command - firstRecentFile];
        Open(path);
        return;
    }
    if (command >= firstEditorZoom && command <= firstEditorZoom + (maxEditorZoom - minEditorZoom) / 10) {
        SetZoom(minEditorZoom + (command - firstEditorZoom) * 10);
        return;
    }
    if (command >= firstDefaultEncoding && command < firstDefaultEncoding + std::size(saveEncodings)) {
        settings_.newEncoding = saveEncodings[command - firstDefaultEncoding];
        PersistSettings();
        return;
    }
    if (command > firstDefaultIndent && command <= firstDefaultIndent + 8) {
        settings_.indentWidth = command - firstDefaultIndent;
        PersistSettings();
        return;
    }
    bool preferences = false;
    switch (command) {
    case pauseRecent: settings_.pauseFiles = !settings_.pauseFiles; preferences = true; break;
    case pauseSearch: settings_.pauseSearches = !settings_.pauseSearches; preferences = true; break;
    case preferSpaces: settings_.spaces = !settings_.spaces; preferences = true; break;
    case enhancedPreview: settings_.enhancedPreview = !settings_.enhancedPreview; preferences = true; break;
    case manualPreview: settings_.manualPreview = !settings_.manualPreview; preferences = true; break;
    case defaultCrLf: case defaultCr: case defaultLf:
        settings_.newEol = command - defaultCrLf;
        preferences = true;
        break;
    case compareFiles: {
        const auto current = active_ ? EditorTabSession(active_).path : Path{};
        auto files = ChooseFiles(window, current.empty() ? Tr(L"Choose two files or the left file") :
                                 Tr(L"Choose two files or compare one with the current file on disk"));
        if (files.empty())
            return;
        if (files.size() == 1) {
            if (!current.empty()) {
                files.insert(files.begin(), current);
            } else {
                const auto other = ChooseFiles(window, Tr(L"Choose the right file"));
                if (other.empty())
                    return;
                files.insert(files.end(), other.begin(), other.end());
            }
        }
        if (files.size() != 2) {
            MessageBoxW(window, Tr(L"Choose two files."), L"FEditor", MB_ICONINFORMATION);
            return;
        }
        CompareRequest request{files[0], files[1], {}, {}, false, true};
        if (!ShowComparison(window, std::move(request), settings_))
            MessageBoxW(window, Tr(L"Comparison failed."), L"FEditor", MB_ICONERROR);
        return;
    }
    case reopenClosed: ReopenClosed(); return;
    case closeOthers: case closeRight: case closeSaved: CloseTabs(command); return;
    case pinTab:
        if (active_) {
            if (!pinned_.erase(active_))
                pinned_.insert(active_);
            ReorderTab(active_, pinned_.size());
            InvalidateRect(tabBar_, nullptr, FALSE);
        }
        return;
    case saveAll: {
        const auto original = active_;
        const auto snapshot = tabs_;
        for (const auto tab : snapshot) {
            if (!EditorTabHasUnsavedChanges(tab))
                continue;
            if (EditorTabSession(tab).path.empty())
                Activate(tab);
            if (!SaveEditorTab(tab))
                return;
        }
        if (active_ != original)
            Activate(original);
        return;
    }
    case editorZoomIn: SetZoom(settings_.zoomPercent + 10); return;
    case editorZoomOut: SetZoom(settings_.zoomPercent - 10); return;
    case resetEditorZoom: SetZoom(100); return;
    case chooseEditorFont: ChooseEditorFont(); return;
    case openHistory: ShowOpenHistory(); return;
    case quickTabs: SwitchTab(); return;
    case findFiles: ShowFileSearch(); return;
    case nextFileHit: case previousFileHit: fileSearch_.Step(command == previousFileHit); return;
    case manageSearch: ShowSearchHistory(); return;
    case manageComponents:
        ShowComponents(window);
        for (auto* workspace : workspaces)
            if (workspace->active_)
                SendMessageW(workspace->active_, WM_COMMAND, manageComponents, 0);
        return;
    case checkForUpdates: CheckForUpdates(); return;
    case uiSystem:
    case uiEnglish:
    case uiChinese: SetLanguagePreference(static_cast<UiLanguage>(command - uiSystem)); return;
    case toggleExplorerMenu: {
        const auto status = SetExplorerMenu(!ExplorerMenuInstalled(), ExecutablePath(), Tr(L"Open with FEditor"));
        if (status == ERROR_SUCCESS) {
            for (const auto workspace : workspaces)
                workspace->UpdateMenu();
        } else {
            const auto message = TrFormat(L"Explorer menu failed ({}).", status);
            MessageBoxW(window, message.c_str(), L"FEditor", MB_OK | MB_ICONERROR);
        }
        return;
    }
    case aboutApp: {
        const auto version = L"FEditor " + ToWide(FEDITOR_VERSION);
        const auto text = std::wstring(Tr(L"Portable text editor for Windows.")) +
            L"\n\n<a href=\"project\">" + Tr(L"GitHub") +
            L"</a>\n<a href=\"folder\">" + Tr(L"Open app folder") + L"</a>";
        const auto folder = ExecutablePath().parent_path();
        TASKDIALOGCONFIG dialog{sizeof(dialog)};
        dialog.hwndParent = window;
        dialog.hInstance = instance;
        dialog.dwFlags = TDF_ENABLE_HYPERLINKS | TDF_POSITION_RELATIVE_TO_WINDOW | TDF_ALLOW_DIALOG_CANCELLATION;
        dialog.dwCommonButtons = TDCBF_CLOSE_BUTTON;
        const TASKDIALOG_BUTTON tools{100, Tr(L"Components…")};
        dialog.cButtons = 1;
        dialog.pButtons = &tools;
        dialog.nDefaultButton = IDCLOSE;
        dialog.pszWindowTitle = Tr(L"About FEditor");
        dialog.pszMainIcon = MAKEINTRESOURCEW(IDI_EDITOR);
        dialog.pszMainInstruction = version.c_str();
        dialog.pszContent = text.c_str();
        dialog.pfCallback = AboutLink;
        dialog.lpCallbackData = reinterpret_cast<LONG_PTR>(folder.c_str());
        int choice = 0;
        if (SUCCEEDED(TaskDialogIndirect(&dialog, &choice, nullptr, nullptr)) && choice == tools.nButtonID)
            SendMessageW(window, WM_COMMAND, manageComponents, 0);
        return;
    }
    case newFile: AddTab(); return;
    case closeTab: if (active_) SendMessageW(active_, WM_CLOSE, 0, 0); return;
    case nextTab: CycleTab(false); return;
    case previousTab: CycleTab(true); return;
    case moveTabLeft: MoveTab(true); return;
    case moveTabRight: MoveTab(false); return;
    case exitApp: Close(); return;
    case restoreSession: RestoreSession(); return;
    case tabsTop: settings_.tabsAtBottom = false; preferences = true; break;
    case tabsBottom: settings_.tabsAtBottom = true; preferences = true; break;
    case toggleFloatingSearch: settings_.floatingSearch = !settings_.floatingSearch; preferences = true; break;
    case toggleWrap: settings_.wrap = !settings_.wrap; preferences = true; break;
    case toggleLineNumbers: settings_.lineNumbers = !settings_.lineNumbers; preferences = true; break;
    case toggleEol: settings_.showEol = !settings_.showEol; preferences = true; break;
    case toggleWhitespace: settings_.showWhitespace = !settings_.showWhitespace; preferences = true; break;
    }
    if (preferences) {
        PersistSettings();
    } else if (command == openFile || command == openHex ||
               (command >= firstOpenEncoding && command < firstOpenEncoding + std::size(openEncodings))) {
        OpenOptions options;
        options.binary = command == openHex;
        if (command >= firstOpenEncoding)
            options.encoding = openEncodings[command - firstOpenEncoding];
        for (const auto& file : ChooseFiles(window))
            Open(file, options);
    } else if (active_) {
        SendMessageW(active_, WM_COMMAND, command, 0);
    }
}

void Workspace::PersistSettings() {
    for (const auto workspace : workspaces) {
        const auto relocalize = workspace != this && workspace->settings_.uiLanguage != settings_.uiLanguage;
        workspace->settings_ = settings_;
        workspace->CancelTabDrag();
        for (const auto tab : workspace->tabs_)
            ApplyEditorTabSettings(tab, settings_);
        if (relocalize)
            workspace->Relocalize();
        else {
            workspace->UpdateMenu();
            workspace->Layout();
        }
    }
    if (!SaveEditorSettings(dataDirectory_, settings_))
        MessageBoxW(window, Tr(L"Settings need a writable app folder."),
                    L"FEditor", MB_OK | MB_ICONWARNING);
}

void Workspace::SetZoom(int percent) {
    percent = std::clamp(percent, minEditorZoom, maxEditorZoom);
    if (settings_.zoomPercent == percent)
        return;
    settings_.zoomPercent = percent;
    PersistSettings();
}

void Workspace::ChooseEditorFont() {
    if (!EditEditorFonts(window, instance, settings_))
        return;
    SetChineseEditorFace(settings_.chineseFontFace);
    PersistSettings();
}

void Workspace::SetLanguagePreference(UiLanguage language) {
    if (language == settings_.uiLanguage)
        return;
    settings_.uiLanguage = language;
    SetUiLanguage(language);
    Relocalize();
    PersistSettings();
}

void Workspace::Relocalize() {
    fileSearch_.Localize();
    const auto old = GetMenu(window);
    SetMenu(window, BuildMenu());
    DestroyMenu(old);
    FillRecentMenu();
    SetWindowTextW(addButton_, Tr(L"New Tab (+)"));
    SetWindowTextW(tabBar_, Tr(L"Documents"));
    for (const auto tab : tabs_)
        RelocalizeEditorTab(tab);
    UpdateMenu();
    if (active_)
        UpdateTab(active_);
    DrawMenuBar(window);
    Layout();
}

void Workspace::RememberSearch(const SearchHistoryEntry& entry) {
    if (settings_.pauseSearches)
        return;
    auto history = session_.ReadSearchHistory();
    if (entry.text.empty() || (!history.empty() && history.front() == entry))
        return;
    std::erase(history, entry);
    history.insert(history.begin(), entry);
    if (history.size() > searchHistoryLimit)
        history.resize(searchHistoryLimit);
    session_.WriteSearchHistory(history);
}

bool Workspace::PickSearch(HWND button, SearchHistoryEntry& entry) {
    auto history = session_.ReadSearchHistory();
    const auto menu = CreatePopupMenu();
    if (history.empty())
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 1, Tr(L"No search history"));
    for (std::size_t i = 0; i < history.size(); ++i) {
        auto label = history[i].text;
        std::ranges::replace_if(label, [](wchar_t ch) { return ch == L'\r' || ch == L'\n' || ch == L'\t'; }, L' ');
        if (label.size() > 75)
            label = label.substr(0, 75) + L"…";
        std::wstring escaped;
        for (const auto ch : label) {
            escaped += ch;
            if (ch == L'&')
                escaped += ch;
        }
        AppendMenuW(menu, MF_STRING, i + 1, escaped.c_str());
    }
    RECT anchor{};
    GetWindowRect(button, &anchor);
    const auto choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, anchor.left, anchor.bottom, 0, window, nullptr);
    DestroyMenu(menu);
    if (!choice || choice > history.size())
        return false;
    entry = history[choice - 1];
    return true;
}

void Workspace::Drop(HDROP drop) {
    const auto count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    std::vector<Path> files;
    for (UINT i = 0; i < count; ++i) {
        const auto length = DragQueryFileW(drop, i, nullptr, 0);
        std::wstring path(length + 1, L'\0');
        if (DragQueryFileW(drop, i, path.data(), length + 1))
            files.emplace_back(path.c_str());
    }
    DragFinish(drop);
    for (const auto& file : files)
        Open(file);
}

void Workspace::ShowTabMenu() {
    POINT cursor{};
    if (!GetCursorPos(&cursor))
        return;
    TCHITTESTINFO hit{};
    hit.pt = cursor;
    ScreenToClient(tabBar_, &hit.pt);
    const auto index = TabCtrl_HitTest(tabBar_, &hit);
    const auto menu = CreatePopupMenu();
    AddItems(menu, {{newFile, Tr(L"New Tab")}});
    if (index >= 0) {
        Activate(tabs_[index]);
        AddItems(menu, {{closeTab, Tr(L"Close Tab")}, {moveTabLeft, Tr(L"Move Tab Left")}, {moveTabRight, Tr(L"Move Tab Right")}});
        const auto saved = !EditorTabSession(active_).path.empty();
        AddItems(menu, {{0, nullptr}, {fileInformation, Tr(L"File Information…")},
                        {openFolder, Tr(L"Open Containing Folder")}, {copyPath, Tr(L"Copy Full Path")}});
        for (const auto command : {openFolder, copyPath})
            EnableMenuItem(menu, command, MF_BYCOMMAND | (saved ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(menu, moveTabLeft, MF_BYCOMMAND | (index > 0 ? MF_ENABLED : MF_GRAYED));
        EnableMenuItem(menu, moveTabRight, MF_BYCOMMAND |
                       (static_cast<std::size_t>(index + 1) < tabs_.size() ? MF_ENABLED : MF_GRAYED));
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AddTabActions(menu);
    UpdateTabActions(menu);
    const auto command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, cursor.x, cursor.y, 0, window, nullptr);
    DestroyMenu(menu);
    if (command)
        CommandReceived(static_cast<WORD>(command));
}

void Workspace::ShowFileSearch() {
    const auto directory = active_ ? EditorTabSession(active_).path.parent_path() : Path{};
    fileSearch_.Show(window, active_ ? EditorSearchSelection(active_) : std::wstring{}, directory,
        [this](bool folder) {
            std::vector<SearchBuffer> buffers;
            for (const auto workspace : workspaces) {
                if (!folder && workspace != this)
                    continue;
                for (const auto tab : workspace->tabs_)
                    buffers.push_back(EditorSearchBuffer(tab));
            }
            return buffers;
        },
        [this](const SearchTarget& target) -> HWND {
            if (!target.tab)
                return Open(target.path, {}, &target.version);
            for (const auto workspace : workspaces) {
                if (std::ranges::find(workspace->tabs_, target.tab) != workspace->tabs_.end()) {
                    if (workspace != this) {
                        if (IsIconic(workspace->window))
                            ShowWindow(workspace->window, SW_RESTORE);
                        SetForegroundWindow(workspace->window);
                    }
                    workspace->Activate(target.tab);
                    return target.tab;
                }
            }
            return nullptr;
        });
}

void Workspace::SwitchTab() {
    ItemPicker picker{Tr(L"Switch Tab")};
    const auto tabs = tabs_;
    for (const auto tab : tabs) {
        std::wstring caption(GetWindowTextLengthW(tab) + 1, L'\0');
        caption.resize(GetWindowTextW(tab, caption.data(), static_cast<int>(caption.size())));
        const auto path = EditorTabSession(tab).path;
        if (!path.empty())
            caption += L"    " + path.wstring();
        picker.labels.push_back(std::move(caption));
    }
    if (const auto choice = picker.Show(window); choice && std::ranges::find(tabs_, tabs[*choice]) != tabs_.end())
        Activate(tabs[*choice]);
}

void Workspace::ShowOpenHistory() {
    const auto paths = session_.ReadRecent();
    ItemPicker picker{Tr(L"Open History")};
    for (const auto& path : paths)
        picker.labels.push_back(path.wstring());
    picker.remove = [&](std::optional<std::size_t> index) {
        auto items = session_.ReadRecent();
        if (index)
            std::erase(items, paths[*index]);
        else
            items.clear();
        if (!session_.WriteRecent(items))
            return false;
        for (auto workspace : workspaces) {
            workspace->recent_ = items;
            workspace->FillRecentMenu();
        }
        return true;
    };
    if (const auto choice = picker.Show(window))
        Open(paths[*choice]);
}

void Workspace::ShowSearchHistory() {
    const auto entries = session_.ReadSearchHistory();
    ItemPicker picker{Tr(L"Search History")};
    for (const auto& entry : entries)
        picker.labels.push_back(entry.text);
    picker.remove = [&](std::optional<std::size_t> index) {
        auto items = session_.ReadSearchHistory();
        if (index)
            std::erase(items, entries[*index]);
        else
            items.clear();
        return session_.WriteSearchHistory(items);
    };
    if (const auto choice = picker.Show(window); choice && active_)
        UseEditorSearch(active_, entries[*choice]);
}

void Workspace::CheckForUpdates() {
    if (std::ranges::any_of(workspaces, [](const Workspace* workspace) {
        return workspace->updateState_ != UpdateState::idle;
    }))
        return;
    if (!SetTimer(window, updateTimer, 200, nullptr) || !update_.Check()) {
        KillTimer(window, updateTimer);
        update_.Reset();
        MessageBoxW(window, Tr(L"Could not check for updates."), L"FEditor", MB_OK | MB_ICONERROR);
        return;
    }
    updateState_ = UpdateState::checking;
    UpdateMenu();
}

void Workspace::PollUpdate() {
    const auto result = update_.Poll();
    if (!result)
        return;

    const auto completed = std::exchange(updateState_, UpdateState::idle);
    UpdateMenu();
    if (*result != 0) {
        const auto error = completed == UpdateState::checking ? L"Could not check for updates." :
            L"Could not download or verify the update.";
        MessageBoxW(window, Tr(error), L"FEditor", MB_OK | MB_ICONERROR);
    } else if (completed == UpdateState::checking) {
        const auto tag = update_.Tag();
        if (tag.empty()) {
            MessageBoxW(window, Tr(L"FEditor is up to date."), L"FEditor", MB_OK | MB_ICONINFORMATION);
        } else {
            const auto question = TrFormat(L"Install {}? FEditor will restart and restore your workspace.", tag);
            if (MessageBoxW(window, question.c_str(), L"FEditor",
                            MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES) {
                if (update_.Download()) {
                    updateState_ = UpdateState::downloading;
                    UpdateMenu();
                    return;
                }
                MessageBoxW(window, Tr(L"Could not download or verify the update."), L"FEditor", MB_OK | MB_ICONERROR);
            }
        }
    } else {
        updateState_ = UpdateState::installing;
        const auto peers = OtherUpdateInstances();
        const bool ready = PrepareUpdateShutdown() && std::ranges::all_of(peers, [](HWND peer) {
            DWORD_PTR accepted = 0;
            return !IsWindow(peer) || (updateShutdown && SendMessageTimeoutW(peer, updateShutdown,
                static_cast<WPARAM>(UpdateShutdown::prepare), 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 8000, &accepted) && accepted);
        });
        if (!ready) {
            MessageBoxW(window, Tr(L"Save your documents and close any other FEditor instances before updating."),
                        L"FEditor", MB_OK | MB_ICONWARNING);
        } else if (update_.Install(Tr(L"Could not install the update."))) {
            for (const auto peer : peers)
                PostMessageW(peer, updateShutdown, static_cast<WPARAM>(UpdateShutdown::close), 0);
            CloseForUpdate();
            return;
        } else {
            MessageBoxW(window, Tr(L"Could not install the update."), L"FEditor", MB_OK | MB_ICONERROR);
        }
        updateState_ = UpdateState::idle;
        UpdateMenu();
    }
    KillTimer(window, updateTimer);
    update_.Reset();
}

bool Workspace::PrepareUpdateShutdown() {
    return std::ranges::all_of(workspaces, [](Workspace* workspace) {
        return IsWindowEnabled(workspace->window) && std::ranges::all_of(workspace->tabs_, FlushEditorSave) &&
               workspace->WriteDrafts(true);
    });
}

void Workspace::CloseForUpdate() {
    SaveSession(active_);
    while (workspaces.size() > 1) {
        const auto other = workspaces.back() == this ? workspaces.front() : workspaces.back();
        other->shuttingDown_ = true;
        DestroyWindow(other->window);
    }
    shuttingDown_ = true;
    DestroyWindow(window);
}

LRESULT Workspace::ReceiveUpdateShutdown(UpdateShutdown action) {
    if (std::ranges::any_of(workspaces, [](Workspace* workspace) {
        return workspace->updateState_ != UpdateState::idle;
    }))
        return FALSE;
    if (action == UpdateShutdown::prepare) {
        updatePreparedAt_ = PrepareUpdateShutdown() ? GetTickCount64() : 0;
        return updatePreparedAt_ != 0;
    }
    const auto prepared = std::exchange(updatePreparedAt_, 0);
    if (action == UpdateShutdown::close && prepared && GetTickCount64() - prepared < 60000 &&
        PrepareUpdateShutdown()) {
        CloseForUpdate();
        return TRUE;
    }
    return FALSE;
}

void Workspace::Close() {
    CancelTabDrag();
    if (!std::ranges::all_of(tabs_, FlushEditorSave))
        return;
    const auto selected = active_;
    constexpr int stash = 100, closeNormally = 101;
    int choice = closeNormally;
    if (std::ranges::any_of(tabs_, EditorTabHasUnsavedChanges)) {
        const TASKDIALOG_BUTTON buttons[]{{stash, Tr(L"Keep Workspace")}, {closeNormally, Tr(L"Close Normally")}};
        TASKDIALOGCONFIG dialog{sizeof(dialog)};
        dialog.hwndParent = window;
        dialog.dwFlags = TDF_POSITION_RELATIVE_TO_WINDOW | TDF_ALLOW_DIALOG_CANCELLATION;
        dialog.dwCommonButtons = TDCBF_CANCEL_BUTTON;
        dialog.pszWindowTitle = L"FEditor";
        dialog.pszMainInstruction = Tr(L"Close FEditor?");
        dialog.pszContent = Tr(L"Keep the workspace to restore open tabs and unsaved changes next time.");
        dialog.cButtons = std::size(buttons);
        dialog.pButtons = buttons;
        dialog.nDefaultButton = stash;
        choice = IDCANCEL;
        if (FAILED(TaskDialogIndirect(&dialog, &choice, nullptr, nullptr)))
            return;
    }
    if (choice == stash) {
        if (!WriteDrafts(true)) {
            MessageBoxW(window, Tr(L"Could not keep the workspace. Save your documents before closing."),
                        L"FEditor", MB_OK | MB_ICONWARNING);
            return;
        }
    } else if (choice == closeNormally) {
        for (const auto tab : tabs_) {
            Activate(tab);
            if (!ConfirmEditorTabClose(tab))
                return;
        }
        FinishDrafts(true);
        session_.Finish();
    } else {
        return;
    }
    SaveSession(selected);
    shuttingDown_ = true;
    DestroyWindow(window);
}

void Workspace::FillRecentMenu() {
    while (GetMenuItemCount(recentMenu_) > 0)
        DeleteMenu(recentMenu_, 0, MF_BYPOSITION);
    if (recent_.empty()) {
        AppendMenuW(recentMenu_, MF_STRING | MF_GRAYED, firstRecentFile, Tr(L"No recent files"));
        return;
    }
    for (std::size_t i = 0; i < recent_.size(); ++i) {
        const auto label = recent_[i].filename().wstring() + L" — " + recent_[i].parent_path().filename().wstring();
        std::wstring escaped;
        for (const auto c : label) {
            escaped += c;
            if (c == L'&')
                escaped += c;
        }
        AppendMenuW(recentMenu_, MF_STRING, firstRecentFile + i, escaped.c_str());
    }
}

void Workspace::Remember(const Path& path) {
    if (settings_.pauseFiles)
        return;
    recent_ = session_.ReadRecent();
    if (path.empty() || (!recent_.empty() && recent_.front() == path))
        return;
    std::erase_if(recent_, [&](const Path& entry) {
        return CompareStringOrdinal(entry.c_str(), -1, path.c_str(), -1, TRUE) == CSTR_EQUAL;
    });
    recent_.insert(recent_.begin(), path);
    if (recent_.size() > recentFileLimit)
        recent_.resize(recentFileLimit);
    session_.WriteRecent(recent_);
    for (const auto workspace : workspaces) {
        if (workspace != this)
            workspace->recent_ = recent_;
        workspace->FillRecentMenu();
    }
}

void Workspace::SaveSession(HWND selected) {
    WorkspaceSession session;
    for (const auto workspace : workspaces) {
        for (const auto windowTab : workspace->tabs_) {
            auto tab = EditorTabSession(windowTab);
            if (tab.path.empty())
                continue;
            if (selected == windowTab)
                session.active = session.tabs.size();
            session.tabs.push_back(std::move(tab));
        }
    }
    session_.WriteSession(session);
}

void Workspace::RestoreSession() {
    const auto session = session_.ReadSession();
    HWND selected = nullptr;
    std::size_t opened = 0;
    for (std::size_t i = 0; i < session.tabs.size(); ++i) {
        const auto& tab = session.tabs[i];
        const auto file = DocumentPath::Inspect(tab.path);
        if (const auto existing = FindOpenTab(file)) {
            ++opened;
            if (i == session.active)
                selected = existing;
            continue;
        }
        if (file.snapshot.status != FileStatus::present)
            continue;
        if (const auto restored = Open(tab.path, tab.options)) {
            RestoreEditorView(restored, tab.view);
            ++opened;
            if (tab.language)
                SetEditorTabLanguage(restored, tab.language);
            if (i == session.active)
                selected = restored;
        }
    }
    if (selected) {
        const auto workspace = FromWindow(GetParent(selected));
        if (workspace && (workspace == this || GetForegroundWindow() == workspace->window))
            workspace->Activate(selected);
    }
    if (!opened)
        MessageBoxW(window, Tr(L"No files to restore."), L"FEditor", MB_OK | MB_ICONINFORMATION);
}

bool Workspace::FinishDrafts(bool wait) {
    if (!draftWriter_.Running())
        return true;
    if (!wait && !draftWriter_.Poll())
        return false;
    const bool saved = draftWriter_.Wait();
    draftsDirty_ |= !saved;
    if (draftWarning_ != !saved) {
        draftWarning_ = !saved;
        for (const auto tab : tabs_)
            EditorDraftWarning(tab, draftWarning_);
    }
    return saved;
}

bool Workspace::WriteDrafts(bool keepEmpty, bool background) {
    if (background && draftWriter_.Running())
        return false;
    FinishDrafts(true);
    try {
        std::vector<RecoveryDraft> drafts;
        std::size_t active = 0;
        for (const auto tab : tabs_) {
            if (!keepEmpty && tabs_.size() == 1 && EditorTabIsEmpty(tab))
                continue;
            if (tab == active_)
                active = drafts.size();
            drafts.push_back(CaptureEditorDraft(tab, session_));
        }
        // Each source is versioned. A changed or closed tab aborts only its own
        // snapshot. The next timer retries with the new revision.
        draftsDirty_ = false;
        draftWriter_.Start(window, draftProgress, [this, drafts = std::move(drafts), active]() mutable {
            for (auto& draft : drafts) {
                if (draft.snapshot.read) {
                    auto source = std::move(draft.snapshot);
                    draft.snapshot = {source.size, [this, source](std::size_t offset, std::span<char> bytes) {
                        return draftWriter_.Read(source, offset, bytes);
                    }};
                }
            }
            return session_.WriteDrafts(std::move(drafts), active);
        });
        return background || FinishDrafts(true);
    } catch (...) {
        draftsDirty_ = draftWarning_ = true;
        for (const auto tab : tabs_)
            EditorDraftWarning(tab, true);
        return false;
    }
}

void Workspace::RecoverDrafts() {
    // ReadRecoveries caps each batch so several large windows can be restored without
    // holding all of their journal buffers at the same time.
    bool first = true;
    bool complete = true;
    while (complete) {
        auto recoveries = session_.ReadRecoveries();
        if (recoveries.empty())
            break;
        for (auto& recovery : recoveries) {
            const auto target = first ? this : New(instance, {CW_USEDEFAULT, CW_USEDEFAULT}, {1000, 720}, this);
            first = false;
            if (!target) {
                complete = false;
                continue;
            }
            if (target->RestoreDraftWindow(recovery) && target->WriteDrafts())
                complete = session_.RemoveRecovery(recovery) && complete;
            else
                complete = false;
            if (target != this && target->tabs_.empty()) {
                target->session_.Finish();
                DestroyWindow(target->window);
            } else if (target != this) {
                ShowWindow(target->window, SW_SHOWNORMAL);
            }
        }
    }
}

bool Workspace::RestoreDraftWindow(SessionStore::Recovery& recovery) {
    auto placeholder = active_ && EditorTabIsEmpty(active_) ? active_ : nullptr;
    HWND selected = nullptr;
    bool complete = true;
    for (std::size_t i = 0; i < recovery.drafts.size(); ++i) {
        auto& draft = recovery.drafts[i];
        const auto file = draft.clean && !draft.source.empty() ? DocumentPath::Inspect(draft.source) : DocumentPath{};
        if (draft.clean && !draft.source.empty() && file.snapshot.status != FileStatus::present)
            continue;
        auto tab = file.path.empty() ? nullptr : FindOpenTab(file);
        if (!tab) {
            tab = std::exchange(placeholder, nullptr);
            if (tab)
                SetEditorTabUntitledNumber(tab, UntitledNumber(draft.untitledNumber, tab));
            else
                tab = AddTab(draft.untitledNumber);
            if (!tab) {
                complete = false;
                break;
            }
            if (draft.clean) {
                if (!file.path.empty()) {
                    OpenInEditorTab(tab, file, draft.options);
                    RestoreEditorView(tab, draft.view);
                }
                if (draft.language)
                    SetEditorTabLanguage(tab, draft.language);
            } else {
                complete = RestoreEditorDraft(tab, std::move(draft)) && complete;
            }
        }
        if (i == recovery.active)
            selected = tab;
    }
    if (selected)
        Activate(selected);
    return complete;
}

LRESULT Workspace::Dispatch(UINT message, WPARAM wParam, LPARAM lParam) {
    if (updateShutdown && message == updateShutdown)
        return ReceiveUpdateShutdown(static_cast<UpdateShutdown>(wParam));
    switch (message) {
    case WM_CREATE: return Create() ? 0 : -1;
    case WM_SETFOCUS: if (active_) ActivateEditorTab(active_); return 0;
    case WM_ACTIVATE:
        if (LOWORD(wParam) != WA_INACTIVE && active_)
            PostMessageW(active_, editorCheckFile, 0, 0);
        break;
    case WM_SIZE: Layout(); return 0;
    case WM_DPICHANGED: {
        CancelTabDrag();
        const auto& rect = *reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(window, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                     SWP_NOACTIVATE | SWP_NOZORDER);
        UpdateDpi();
        return 0;
    }
    case WM_GETMINMAXINFO:
        reinterpret_cast<MINMAXINFO*>(lParam)->ptMinTrackSize = {
            MulDiv(550, GetDpiForWindow(window), 96), MulDiv(295, GetDpiForWindow(window), 96)};
        return 0;
    case WM_INITMENU:
        CheckMenuItem(GetMenu(window), toggleExplorerMenu, MF_BYCOMMAND |
                      (ExplorerMenuInstalled() ? MF_CHECKED : MF_UNCHECKED));
        break;
    case WM_INITMENUPOPUP:
        if (!HIWORD(lParam)) {
            static constexpr std::pair<UINT, IconId> icons[]{
                {newFile, IconId::file}, {openFile, IconId::folder}, {saveFile, IconId::save},
                {undo, IconId::undo}, {redo, IconId::redo}, {showFind, IconId::search},
                {toggleBookmark, IconId::bookmark}, {manageComponents, IconId::download},
                {foldCurrent, IconId::fold}, {expandCurrent, IconId::expand}, {closeTab, IconId::close}};
            const auto popup = reinterpret_cast<HMENU>(wParam);
            const auto color = HighContrast() ? GetSysColor(COLOR_MENUTEXT) : RGB(45, 84, 125);
            for (int pos = 0; pos < GetMenuItemCount(popup); ++pos) {
                const auto command = GetMenuItemID(popup, pos);
                for (const auto& [id, icon] : icons) {
                    if (id != command)
                        continue;
                    MENUITEMINFOW info{sizeof(info)};
                    info.fMask = MIIM_BITMAP;
                    info.hbmpItem = IconManager::Bitmap(icon, MulDiv(16, GetDpiForWindow(window), 96), color);
                    SetMenuItemInfoW(popup, pos, TRUE, &info);
                    break;
                }
            }
        }
        if (reinterpret_cast<HMENU>(wParam) == recentMenu_) {
            recent_ = session_.ReadRecent();
            FillRecentMenu();
        }
        if (reinterpret_cast<HMENU>(wParam) == GetSubMenu(GetMenu(window), 1))
            UpdateEditorHistoryMenu(active_);
        break;
    case WM_COMMAND:
        if (LOWORD(wParam) == closeTabButton) {
            const auto button = reinterpret_cast<HWND>(lParam);
            for (const auto& [tab, close] : closeButtons_) {
                if (close == button) {
                    SendMessageW(tab, WM_CLOSE, 0, 0);
                    break;
                }
            }
        } else {
            CommandReceived(LOWORD(wParam));
        }
        return 0;
    case WM_DRAWITEM:
        if (wParam == newFile || wParam == closeTabButton) {
            DrawTabButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lParam));
            return TRUE;
        }
        break;
    case WM_NOTIFY: {
        const auto& notification = *reinterpret_cast<const NMHDR*>(lParam);
        if (notification.code == TTN_GETDISPINFOW && notification.hwndFrom == TabCtrl_GetToolTips(tabBar_) &&
            notification.idFrom < tabs_.size()) {
            tabTip_ = EditorTabSession(tabs_[notification.idFrom]).path.wstring();
            reinterpret_cast<NMTTDISPINFOW*>(lParam)->lpszText = tabTip_.data();
            return 0;
        }
        if (notification.hwndFrom == tabBar_) {
            if (notification.code == TCN_SELCHANGE) {
                const auto index = TabCtrl_GetCurSel(tabBar_);
                if (index >= 0)
                    Activate(tabs_[index]);
            } else if (notification.code == NM_RCLICK) {
                ShowTabMenu();
                return TRUE;
            }
        }
        break;
    }
    case WM_DROPFILES: Drop(reinterpret_cast<HDROP>(wParam)); return 0;
    case editorOpenLocalLink:
        if (active_ && reinterpret_cast<HWND>(wParam) == active_ && lParam)
            return Open(*reinterpret_cast<const Path*>(lParam)) != nullptr;
        return 0;
    case editorTabChanged: UpdateTab(reinterpret_cast<HWND>(wParam)); return 0;
    case draftProgress: FinishDrafts(false); return 0;
    case editorDraftChanged: draftsDirty_ = true; return 0;
    case WM_MOUSEWHEEL:
        if (GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL)
            return SendMessageW(window, editorZoomWheel, 0, GET_WHEEL_DELTA_WPARAM(wParam));
        break;
    case editorZoomWheel:
        zoomWheel_ += static_cast<int>(lParam);
        if (const auto steps = zoomWheel_ / WHEEL_DELTA) {
            zoomWheel_ %= WHEEL_DELTA;
            SetZoom(settings_.zoomPercent + steps * 10);
        }
        return 0;
    case editorNewResults: {
        const auto original = active_;
        const auto tab = AddTab();
        if (tab && LoadEditorResults(tab, *reinterpret_cast<const TextSource*>(lParam))) {
            draftsDirty_ = true;
            return TRUE;
        }
        if (tab)
            DestroyWindow(tab);
        Activate(original);
        return FALSE;
    }
    case editorRecordSearch: RememberSearch(*reinterpret_cast<const SearchHistoryEntry*>(lParam)); return 0;
    case editorChooseSearch:
        return PickSearch(reinterpret_cast<HWND>(wParam), *reinterpret_cast<SearchHistoryEntry*>(lParam));
    case editorFileOpened:
        Remember(EditorTabSession(reinterpret_cast<HWND>(wParam)).path);
        draftsDirty_ = true;
        return 0;
    case updateTabButtons: LayoutTabButtons(); return 0;
    case editorWillClose: {
        auto state = EditorTabSession(reinterpret_cast<HWND>(wParam));
        if (!state.path.empty()) {
            if (closed_.size() >= 20)
                closed_.erase(closed_.begin());
            closed_.push_back(std::move(state));
            UpdateTabActions(GetMenu(window));
        }
        return 0;
    }
    case editorTabClosed:
        if (!shuttingDown_)
            RemoveTab(reinterpret_cast<HWND>(wParam));
        return 0;
    case editorFileInUse: {
        const auto requestingTab = reinterpret_cast<HWND>(wParam);
        const auto& file = *reinterpret_cast<const DocumentPath*>(lParam);
        return std::ranges::any_of(workspaces, [&](const Workspace* workspace) {
            const auto tab = workspace->FindOpenTab(file);
            return tab && tab != requestingTab;
        });
    }
    case WM_CLOSE: Close(); return 0;
    case WM_ACTIVATEAPP:
        if (!wParam && draftsDirty_ && !shuttingDown_)
            WriteDrafts(false, true);
        break;
    case WM_TIMER:
        if (wParam == tabDragTimer && drag_.started) {
            POINT cursor{};
            if (GetCursorPos(&cursor))
                TrackTabDrag(cursor, true);
        }
        if (wParam == draftTimer && !shuttingDown_) {
            FinishDrafts(false);
            if (draftsDirty_ && !drag_.started)
                WriteDrafts(false, true);
        }
        if (wParam == updateTimer)
            PollUpdate();
        return 0;
    case WM_ENDSESSION:
        if (wParam) {
            SaveSession(active_);
            WriteDrafts();
        }
        return 0;
    case WM_DESTROY:
        shuttingDown_ = true;
        FinishDrafts(true);
        CancelTabDrag();
        if (font_)
            DeleteObject(font_);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

LRESULT CALLBACK WorkspaceProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    auto app = Workspace::FromWindow(window);
    if (message == WM_NCCREATE) {
        app = static_cast<Workspace*>(reinterpret_cast<const CREATESTRUCTW*>(lParam)->lpCreateParams);
        app->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    const auto result = app ? app->Dispatch(message, wParam, lParam) : DefWindowProcW(window, message, wParam, lParam);
    if (message == WM_NCDESTROY && app) {
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        if (std::erase(workspaces, app)) {
            delete app;
            if (workspaces.empty())
                PostQuitMessage(0);
        }
    }
    return result;
}

Workspace* Workspace::FromWindow(HWND window) {
    return reinterpret_cast<Workspace*>(GetWindowLongPtrW(window, GWLP_USERDATA));
}

Workspace* Workspace::New(HINSTANCE instance, POINT position, SIZE size, const Workspace* source) {
    auto app = std::make_unique<Workspace>(source);
    app->instance = instance;
    const auto menu = app->BuildMenu();
    if (!CreateWindowW(workspaceClass, L"FEditor", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                       position.x, position.y, size.cx, size.cy, nullptr, menu, instance, app.get())) {
        if (IsMenu(menu))
            DestroyMenu(menu);
        return nullptr;
    }
    workspaces.push_back(app.get());
    return app.release();
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int show) {
    if (std::wstring_view(commandLine).starts_with(diagrams::hostFlag))
        return diagrams::RunHost(commandLine);
    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES | ICC_TAB_CLASSES | ICC_LISTVIEW_CLASSES};
    if (!InitCommonControlsEx(&controls) || !Scintilla_RegisterClasses(instance) || !RegisterEditorTab(instance))
        return 1;
    std::vector<std::wstring> arguments;
    int argc = 0;
    if (const auto argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        for (int i = 1; i < argc; ++i)
            arguments.emplace_back(argv[i]);
        LocalFree(argv);
    }
    const std::vector<std::wstring_view> views(arguments.begin(), arguments.end());
    if (auto comparison = ParseCompareCommand(views))
        return RunComparison(std::move(*comparison));

    const auto smallIcon = static_cast<HICON>(LoadImageW(
        instance, MAKEINTRESOURCEW(IDI_EDITOR), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    const WNDCLASSEXW klass{sizeof(klass), CS_HREDRAW | CS_VREDRAW, WorkspaceProc, 0, 0, instance,
                            LoadIconW(instance, MAKEINTRESOURCEW(IDI_EDITOR)), LoadCursorW(nullptr, IDC_ARROW),
                            reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1), nullptr, workspaceClass, smallIcon};
    if (!RegisterClassExW(&klass))
        return 1;
    const auto app = Workspace::New(instance, {CW_USEDEFAULT, CW_USEDEFAULT}, {1000, 720});
    if (!app)
        return 1;
    const auto window = app->window;
    const OwnedWindowChrome popupChrome;
    ShowWindow(window, show);
    UpdateWindow(window);
    ActivateEditorTab(app->Active());

    app->RecoverDrafts();

    for (const auto& file : arguments)
        app->Open(file);

    ACCEL shortcuts[] = {
        {FVIRTKEY | FCONTROL | FALT, 'F', findFiles},
        {FVIRTKEY, VK_F4, nextFileHit}, {FVIRTKEY | FSHIFT, VK_F4, previousFileHit},
        {FVIRTKEY | FCONTROL | FSHIFT, 'A', quickTabs},
        {FVIRTKEY | FALT, VK_LEFT, navigateBack}, {FVIRTKEY | FALT, VK_RIGHT, navigateForward},
        {FVIRTKEY | FCONTROL | FSHIFT, 'V', toggleMarkdown},
        {FVIRTKEY | FCONTROL | FSHIFT, 'F', filterLines}, {FVIRTKEY | FCONTROL | FSHIFT, 'L', followFile},
        {FVIRTKEY | FCONTROL | FSHIFT, 'T', reopenClosed}, {FVIRTKEY | FCONTROL | FALT, 'S', saveAll},
        {FVIRTKEY, VK_F5, reloadFile}, {FVIRTKEY | FCONTROL, VK_F2, toggleBookmark},
        {FVIRTKEY, VK_F2, nextBookmark}, {FVIRTKEY | FSHIFT, VK_F2, previousBookmark},
        {FVIRTKEY | FCONTROL | FSHIFT, VK_F2, clearBookmarks},
        {FVIRTKEY | FCONTROL, 'N', newFile}, {FVIRTKEY | FCONTROL, 'T', newFile},
        {FVIRTKEY | FCONTROL, 'O', openFile}, {FVIRTKEY | FCONTROL, 'W', closeTab},
        {FVIRTKEY | FCONTROL, VK_TAB, nextTab}, {FVIRTKEY | FCONTROL | FSHIFT, VK_TAB, previousTab},
        {FVIRTKEY | FCONTROL, 'S', saveFile}, {FVIRTKEY | FCONTROL | FSHIFT, 'S', saveFileAs},
        {FVIRTKEY | FCONTROL, 'P', printDocument}, {FVIRTKEY | FCONTROL, '0', resetEditorZoom},
        {FVIRTKEY | FCONTROL | FSHIFT, VK_OEM_4, foldCurrent},
        {FVIRTKEY | FCONTROL | FSHIFT, VK_OEM_6, expandCurrent},
        {FVIRTKEY | FCONTROL, VK_ADD, editorZoomIn}, {FVIRTKEY | FCONTROL, VK_SUBTRACT, editorZoomOut},
        {FVIRTKEY | FCONTROL, 'F', showFind}, {FVIRTKEY | FCONTROL, 'H', showReplace},
        {FVIRTKEY | FCONTROL, 'G', goToLine},
        {FVIRTKEY | FALT | FSHIFT, 'F', formatDocument},
        {FVIRTKEY | FCONTROL, VK_PRIOR, previousSection}, {FVIRTKEY | FCONTROL, VK_NEXT, nextSection},
        {FVIRTKEY | FCONTROL, VK_HOME, documentStart}, {FVIRTKEY | FCONTROL, VK_END, documentEnd},
        {FVIRTKEY, VK_F3, findNext}, {FVIRTKEY | FSHIFT, VK_F3, findPrevious},
        {FVIRTKEY, VK_ESCAPE, hideFind}
    };
    const auto accelerators = CreateAcceleratorTableW(shortcuts, static_cast<int>(std::size(shortcuts)));
    MSG message{};
    BOOL result;
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        if (CompareMessage(message))
            continue;
        const auto owner = GetAncestor(message.hwnd, GA_ROOTOWNER);
        const auto target = std::ranges::find(workspaces, owner, &Workspace::window);
        const auto workspace = target == workspaces.end() ? nullptr : *target;
        if (workspace && workspace->SearchMessage(message))
            continue;
        if (workspace && message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE && workspace->CancelTabDrag())
            continue;
        if (!workspace || (!NavigateEditorTab(workspace->Active(), message) &&
                           !TranslateAcceleratorW(owner, accelerators, &message))) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    if (accelerators)
        DestroyAcceleratorTable(accelerators);
    Scintilla_ReleaseResources();
    return result < 0 ? 1 : static_cast<int>(message.wParam);
}
