#include "editor_tab.h"
#include "editor_fonts.h"

#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <uxtheme.h>

#include <algorithm>
#include <array>
#include <cwchar>
#include <iterator>
#include <span>
#include <unordered_map>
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
constexpr UINT updateTabButtons = WM_APP + 3;
constexpr UINT_PTR draftTimer = 1;
constexpr UINT_PTR updateTimer = 2;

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

HMENU WorkspaceMenu(HMENU& recent) {
    const auto menu = CreateMenu();
    const auto file = CreatePopupMenu();
    AddItems(file, {{newFile, Tr(L"&New Tab\tCtrl+N")}, {openFile, Tr(L"&Open…\tCtrl+O")}});
    recent = CreatePopupMenu();
    AddPopup(file, recent, Tr(L"Recent Files"));
    AddItems(file, {{openHistory, Tr(L"Open History…")}, {restoreSession, Tr(L"Restore Last Session")}});
    AddPopup(file, EncodingMenu(firstOpenEncoding), Tr(L"Open with &Encoding"));
    AddPopup(file, EncodingMenu(firstReopenEncoding), Tr(L"&Reopen with Encoding"));
    AddItems(file, {{openHex, Tr(L"Open as &Hexadecimal…")}, {0, nullptr},
                    {saveFile, Tr(L"&Save\tCtrl+S")}, {saveFileAs, Tr(L"Save &As…\tCtrl+Shift+S")}});
    AddPopup(file, EncodingMenu(firstSaveEncoding, saveEncodings), Tr(L"Save with Encoding"));
    AddItems(file, {{0, nullptr}, {fileInformation, Tr(L"File Information…")},
                    {openFolder, Tr(L"Open Containing Folder")}, {copyPath, Tr(L"Copy Full Path")}});
    AddItems(file, {{printDocument, Tr(L"&Print…\tCtrl+P")}, {printSelectedText, Tr(L"Print Selection…")}, {0, nullptr}});
    AddItems(file, {{closeTab, Tr(L"&Close Tab\tCtrl+W")}, {0, nullptr}, {exitApp, Tr(L"E&xit")}});
    AddPopup(menu, file, Tr(L"&File"));

    const auto edit = CreatePopupMenu();
    AddItems(edit, {{undo, Tr(L"&Undo\tCtrl+Z")}, {redo, Tr(L"&Redo\tCtrl+Y / Ctrl+Shift+Z")}, {0, nullptr},
                    {cut, Tr(L"Cu&t\tCtrl+X")}, {copy, Tr(L"&Copy\tCtrl+C")},
                    {paste, Tr(L"&Paste\tCtrl+V")}, {selectAll, Tr(L"Select &All\tCtrl+A")},
                    {0, nullptr}, {formatDocument, Tr(L"&Format Document\tShift+Alt+F")}});
    const auto endings = CreatePopupMenu();
    AddItems(endings, {{eolCrLf, L"Windows (CRLF)"}, {eolLf, L"Unix (LF)"}, {eolCr, Tr(L"Classic Mac (CR)")}});
    AddPopup(edit, endings, Tr(L"Convert Line Endings"));
    AddPopup(menu, edit, Tr(L"&Edit"));

    const auto search = CreatePopupMenu();
    AddItems(search, {{showFind, Tr(L"&Find…\tCtrl+F")}, {showReplace, Tr(L"&Replace…\tCtrl+H")},
                      {findNext, Tr(L"Find &Next\tF3")},
                      {findPrevious, Tr(L"Find &Previous\tShift+F3")}, {goToLine, Tr(L"&Go to Line / Byte Offset…\tCtrl+G")}});
    AddPopup(menu, search, Tr(L"&Search"));

    const auto view = CreatePopupMenu();
    AddItems(view, {{toggleWrap, Tr(L"&Wrap to Window")}, {toggleLineNumbers, Tr(L"&Line Numbers")},
                    {toggleEol, Tr(L"Show Line &Endings")}, {toggleWhitespace, Tr(L"Show Spaces and &Tabs")},
                    {toggleSyntax, Tr(L"&Syntax Highlighting")}, {0, nullptr},
                    {previousSection, Tr(L"Scroll Up\tCtrl+Page Up")},
                    {nextSection, Tr(L"Scroll Down\tCtrl+Page Down")}});
    const auto languages = CreatePopupMenu();
    AppendMenuW(languages, MF_STRING, languageAuto, Tr(L"Automatic"));
    for (std::size_t i = 0; i < std::size(editorLanguages); ++i)
        AppendMenuW(languages, MF_STRING, firstLanguage + i, LanguageName(editorLanguages[i]));
    AddPopup(view, languages, Tr(L"&Language"));
    AddPopup(menu, view, Tr(L"&View"));

    const auto tabs = CreatePopupMenu();
    AddItems(tabs, {{newFile, Tr(L"&New Tab\tCtrl+N")}, {closeTab, Tr(L"&Close Tab\tCtrl+W")},
                    {nextTab, Tr(L"Next Tab\tCtrl+Tab")}, {previousTab, Tr(L"Previous Tab\tCtrl+Shift+Tab")},
                    {moveTabLeft, Tr(L"Move Tab Left")}, {moveTabRight, Tr(L"Move Tab Right")}, {0, nullptr},
                    {tabsTop, Tr(L"Tabs at Top")}, {tabsBottom, Tr(L"Tabs at Bottom")}});
    AddPopup(menu, tabs, Tr(L"&Tabs"));
    const auto preferences = CreatePopupMenu();
    AddItems(preferences, {{chooseEditorFont, Tr(L"English Font…")}, {chooseChineseFont, Tr(L"Chinese Font…")}, {0, nullptr},
                           {toggleFloatingSearch, Tr(L"Find in Separate Window")}, {0, nullptr},
                           {shellRegister, Tr(L"Add Explorer Menu")},
                           {shellUnregister, Tr(L"Remove Explorer Menu")}, {0, nullptr}});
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
    AddItems(help, {{checkForUpdates, Tr(L"Check for &Updates…")}, {aboutApp, Tr(L"&About FEditor…")}});
    AddPopup(menu, help, Tr(L"&Help"));
    return menu;
}

std::vector<Path> ChooseFiles(HWND owner) {
    std::vector<wchar_t> selected(32768);
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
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

LRESULT CALLBACK TabBarProc(HWND tabs, UINT message, WPARAM wParam, LPARAM lParam,
                            UINT_PTR id, DWORD_PTR) {
    if ((message == WM_COMMAND && LOWORD(wParam) == closeTabButton) || message == WM_DRAWITEM)
        return SendMessageW(GetParent(tabs), message, wParam, lParam);
    if (message == WM_NCDESTROY)
        RemoveWindowSubclass(tabs, TabBarProc, id);
    const auto result = DefSubclassProc(tabs, message, wParam, lParam);
    if (message == WM_HSCROLL)
        PostMessageW(GetParent(tabs), updateTabButtons, 0, 0);
    return result;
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

void DrawTabButton(const DRAWITEMSTRUCT& item) {
    const bool add = item.CtlID == newFile;
    const auto dpi = GetDpiForWindow(item.hwndItem);
    const auto& rect = item.rcItem;
    POINT cursor{};
    const bool hot = GetCursorPos(&cursor) && WindowFromPoint(cursor) == item.hwndItem;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    HIGHCONTRASTW settings{sizeof(settings)};
    const bool highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(settings), &settings, 0) &&
                              (settings.dwFlags & HCF_HIGHCONTRASTON);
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
    const auto pen = CreatePen(PS_SOLID, std::max(1, MulDiv(1, dpi, 96)), foreground);
    if (pen) {
        const auto previous = SelectObject(item.hDC, pen);
        const LONG x = (rect.left + rect.right) / 2;
        const LONG y = (rect.top + rect.bottom) / 2;
        const LONG radius = MulDiv(add ? 5 : 4, dpi, 96);
        const POINT first[]{add ? POINT{x - radius, y} : POINT{x - radius, y - radius},
                            add ? POINT{x + radius + 1, y} : POINT{x + radius + 1, y + radius + 1}};
        const POINT second[]{add ? POINT{x, y - radius} : POINT{x - radius, y + radius},
                             add ? POINT{x, y + radius + 1} : POINT{x + radius + 1, y - radius - 1}};
        Polyline(item.hDC, first, 2);
        Polyline(item.hDC, second, 2);
        SelectObject(item.hDC, previous);
        DeleteObject(pen);
    }
    if (item.itemState & ODS_FOCUS && !(item.itemState & ODS_NOFOCUSRECT)) {
        RECT focus = rect;
        InflateRect(&focus, -2, -2);
        DrawFocusRect(item.hDC, &focus);
    }
}

class Workspace {
public:
    Workspace() { SetUiLanguage(settings_.uiLanguage); SetChineseEditorFace(settings_.chineseFontFace); }
    HINSTANCE instance = nullptr;
    HWND window = nullptr;
    HWND Active() const { return active_; }
    LRESULT Dispatch(UINT message, WPARAM wParam, LPARAM lParam);
    HWND Open(const Path& path, OpenOptions options = {});
    HMENU BuildMenu() { return WorkspaceMenu(recentMenu_); }
    void RecoverDrafts();

private:
    HWND tabBar_ = nullptr;
    HWND addButton_ = nullptr;
    HFONT font_ = nullptr;
    HWND active_ = nullptr;
    std::vector<HWND> tabs_;
    std::unordered_map<HWND, HWND> closeButtons_;
    Path dataDirectory_ = PortableDataDirectory();
    EditorSettings settings_ = ReadEditorSettings(dataDirectory_);
    SessionStore session_{dataDirectory_.empty() ? Path{} : dataDirectory_ / L"Session"};
    std::vector<Path> recent_ = session_.ReadRecent();
    std::vector<SearchHistoryEntry> searchHistory_ = session_.ReadSearchHistory();
    HMENU recentMenu_ = nullptr;
    bool draftsDirty_ = false;
    int zoomWheel_ = 0;
    bool shuttingDown_ = false;
    enum class UpdateState { idle, checking, downloading };
    UpdateState updateState_ = UpdateState::idle;
    PortableUpdate update_;

    bool Create();
    HWND AddTab(unsigned preferredNumber = 0);
    unsigned UntitledNumber(unsigned preferred, HWND excluded = nullptr) const;
    void RemoveTab(HWND tab);
    void Activate(HWND tab);
    void Layout();
    void LayoutTabButtons();
    void UpdateDpi();
    void UpdateTab(HWND tab);
    void UpdateMenu();
    void CommandReceived(WORD command);
    void CycleTab(bool backwards);
    void MoveTab(bool left);
    void Drop(HDROP drop);
    void ShowTabMenu();
    void Close();
    void CheckForUpdates();
    void PollUpdate();
    void PersistSettings();
    void SetZoom(int percent);
    void ChooseEditorFont(bool chinese);
    void ShowOpenHistory();
    void SetLanguagePreference(UiLanguage language);
    void RememberSearch(const SearchHistoryEntry& entry);
    bool PickSearch(HWND button, SearchHistoryEntry& entry);
    HWND FindOpenTab(const DocumentPath& file) const;
    void Remember(const Path& path);
    void FillRecentMenu();
    void RestoreSession();
    void SaveSession(HWND selected);
    bool WriteDrafts(bool keepEmpty = false);
};

bool Workspace::Create() {
    tabBar_ = CreateWindowW(WC_TABCONTROLW, Tr(L"Documents"), WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN |
                            WS_CLIPSIBLINGS | TCS_HOTTRACK,
                            0, 0, 0, 0, window, nullptr, instance, nullptr);
    addButton_ = CreateTabButton(window, instance, newFile, Tr(L"New Tab (+)"));
    if (!tabBar_ || !addButton_ || !SetWindowSubclass(tabBar_, TabBarProc, 1, 0))
        return false;
    DragAcceptFiles(window, TRUE);
    FillRecentMenu();
    SetTimer(window, draftTimer, 1000, nullptr);
    UpdateDpi();
    return AddTab() != nullptr;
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
    const auto close = CreateTabButton(tabBar_, instance, closeTabButton, Tr(L"Close Tab"));
    if (!close) {
        DestroyWindow(tab);
        return nullptr;
    }
    TCITEMW item{};
    item.mask = TCIF_TEXT;
    auto untitled = TrFormat(L"Untitled {}", number);
    item.pszText = untitled.data();
    if (TabCtrl_InsertItem(tabBar_, static_cast<int>(tabs_.size()), &item) < 0) {
        DestroyWindow(close);
        DestroyWindow(tab);
        return nullptr;
    }
    tabs_.push_back(tab);
    draftsDirty_ = true;
    closeButtons_.emplace(tab, close);
    Activate(tab);
    return tab;
}

HWND Workspace::FindOpenTab(const DocumentPath& file) const {
    const auto existing = std::ranges::find_if(tabs_, [&](HWND tab) { return EditorTabMatchesFile(tab, file); });
    return existing == tabs_.end() ? nullptr : *existing;
}

HWND Workspace::Open(const Path& path, OpenOptions options) {
    const auto file = DocumentPath::Inspect(path);
    if (file.path.empty())
        return nullptr;
    if (const auto existing = FindOpenTab(file)) {
        Activate(existing);
        if (options.encoding || options.binary)
            OpenInEditorTab(existing, file, options);
        Remember(EditorTabSession(existing).path);
        return existing;
    }
    auto tab = active_;
    if (!tab || !EditorTabIsEmpty(tab))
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

void Workspace::RemoveTab(HWND tab) {
    const auto it = std::ranges::find(tabs_, tab);
    if (it == tabs_.end())
        return;
    const auto index = static_cast<std::size_t>(it - tabs_.begin());
    const bool wasActive = active_ == tab;
    DestroyWindow(closeButtons_.at(tab));
    closeButtons_.erase(tab);
    TabCtrl_DeleteItem(tabBar_, static_cast<int>(index));
    tabs_.erase(it);
    draftsDirty_ = true;
    if (!wasActive) {
        Activate(active_);
        return;
    }
    active_ = nullptr;
    if (tabs_.empty())
        AddTab();
    else
        Activate(tabs_[std::min(index, tabs_.size() - 1)]);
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

void Workspace::LayoutTabButtons() {
    RECT area{};
    GetClientRect(tabBar_, &area);
    const auto stripWidth = area.right;
    if (const auto scroll = FindWindowExW(tabBar_, nullptr, UPDOWN_CLASSW, nullptr);
        scroll && (GetWindowLongPtrW(scroll, GWL_STYLE) & WS_VISIBLE)) {
        RECT bounds{};
        GetWindowRect(scroll, &bounds);
        MapWindowPoints(HWND_DESKTOP, tabBar_, reinterpret_cast<POINT*>(&bounds), 2);
        area.right = std::min(area.right, bounds.left);
    }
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
    TabCtrl_SetPadding(tabBar_, MulDiv(24, dpi, 96), MulDiv(4, dpi, 96));
    for (const auto tab : tabs_)
        UpdateTab(tab);
    Layout();
}

void Workspace::UpdateTab(HWND tab) {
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
    if (IsWindowVisible(tabBar_))
        LayoutTabButtons();
    if (tab == active_)
        SetWindowTextW(window, (caption + L" — FEditor").c_str());
}

void Workspace::UpdateMenu() {
    const auto menu = GetMenu(window);
    const auto check = [&](UINT command, bool enabled) {
        CheckMenuItem(menu, command, MF_BYCOMMAND | (enabled ? MF_CHECKED : MF_UNCHECKED));
    };
    check(tabsTop, !settings_.tabsAtBottom);
    check(tabsBottom, settings_.tabsAtBottom);
    check(toggleFloatingSearch, settings_.floatingSearch);
    CheckMenuRadioItem(menu, firstEditorZoom, firstEditorZoom + (maxEditorZoom - minEditorZoom) / 10,
                       firstEditorZoom + (settings_.zoomPercent - minEditorZoom) / 10, MF_BYCOMMAND);
    check(toggleWrap, settings_.wrap);
    check(toggleLineNumbers, settings_.lineNumbers);
    check(toggleEol, settings_.showEol);
    check(toggleWhitespace, settings_.showWhitespace);
    check(shellRegister, ExplorerMenuInstalled());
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
    const auto neighbor = left ? std::prev(current) : std::next(current);
    std::iter_swap(current, neighbor);
    draftsDirty_ = true;
    UpdateTab(*current);
    Activate(active_);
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
    bool preferences = false;
    switch (command) {
    case editorZoomIn: SetZoom(settings_.zoomPercent + 10); return;
    case editorZoomOut: SetZoom(settings_.zoomPercent - 10); return;
    case resetEditorZoom: SetZoom(100); return;
    case chooseEditorFont: ChooseEditorFont(false); return;
    case chooseChineseFont: ChooseEditorFont(true); return;
    case openHistory: ShowOpenHistory(); return;
    case checkForUpdates: CheckForUpdates(); return;
    case uiSystem:
    case uiEnglish:
    case uiChinese: SetLanguagePreference(static_cast<UiLanguage>(command - uiSystem)); return;
    case shellRegister:
    case shellUnregister: {
        const auto status = SetExplorerMenu(command == shellRegister, ExecutablePath(), Tr(L"Open with FEditor"));
        if (status == ERROR_SUCCESS) {
            UpdateMenu();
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
        dialog.pszWindowTitle = Tr(L"About FEditor");
        dialog.pszMainIcon = MAKEINTRESOURCEW(IDI_EDITOR);
        dialog.pszMainInstruction = version.c_str();
        dialog.pszContent = text.c_str();
        dialog.pfCallback = AboutLink;
        dialog.lpCallbackData = reinterpret_cast<LONG_PTR>(folder.c_str());
        TaskDialogIndirect(&dialog, nullptr, nullptr, nullptr);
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
        for (const auto tab : tabs_)
            ApplyEditorTabSettings(tab, settings_);
        UpdateMenu();
        Layout();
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
    if (!SaveEditorSettings(dataDirectory_, settings_))
        MessageBoxW(window, Tr(L"Settings need a writable app folder."),
                    L"FEditor", MB_OK | MB_ICONWARNING);
}

void Workspace::SetZoom(int percent) {
    percent = std::clamp(percent, minEditorZoom, maxEditorZoom);
    if (settings_.zoomPercent == percent)
        return;
    settings_.zoomPercent = percent;
    for (const auto tab : tabs_)
        ApplyEditorTabSettings(tab, settings_);
    UpdateMenu();
    PersistSettings();
}

void Workspace::ChooseEditorFont(bool chinese) {
    LOGFONTW font{};
    font.lfHeight = -MulDiv(settings_.fontSize, GetDpiForWindow(window), 72);
    auto& face = chinese ? settings_.chineseFontFace : settings_.fontFace;
    lstrcpynW(font.lfFaceName, chinese && face.empty() ? L"Microsoft YaHei UI" : face.c_str(), LF_FACESIZE);
    CHOOSEFONTW dialog{sizeof(dialog)};
    dialog.hwndOwner = window;
    dialog.lpLogFont = &font;
    dialog.Flags = CF_SCREENFONTS | CF_INITTOLOGFONTSTRUCT | CF_LIMITSIZE |
                   (chinese ? CF_NOSIZESEL : CF_FIXEDPITCHONLY);
    dialog.nSizeMin = 6;
    dialog.nSizeMax = 72;
    if (!ChooseFontW(&dialog))
        return;
    face = font.lfFaceName;
    if (chinese)
        SetChineseEditorFace(face);
    else
        settings_.fontSize = (dialog.iPointSize + 5) / 10;
    PersistSettings();
    for (const auto tab : tabs_)
        ApplyEditorTabSettings(tab, settings_);
}

void Workspace::SetLanguagePreference(UiLanguage language) {
    if (language == settings_.uiLanguage)
        return;
    settings_.uiLanguage = language;
    SetUiLanguage(language);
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
    PersistSettings();
}

void Workspace::RememberSearch(const SearchHistoryEntry& entry) {
    if (auto persisted = session_.ReadSearchHistory(); !persisted.empty())
        searchHistory_ = std::move(persisted);
    if (entry.text.empty() || (!searchHistory_.empty() && searchHistory_.front() == entry))
        return;
    std::erase(searchHistory_, entry);
    searchHistory_.insert(searchHistory_.begin(), entry);
    if (searchHistory_.size() > searchHistoryLimit)
        searchHistory_.resize(searchHistoryLimit);
    session_.WriteSearchHistory(searchHistory_);
}

bool Workspace::PickSearch(HWND button, SearchHistoryEntry& entry) {
    if (auto persisted = session_.ReadSearchHistory(); !persisted.empty())
        searchHistory_ = std::move(persisted);
    const auto menu = CreatePopupMenu();
    if (searchHistory_.empty())
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 1, Tr(L"No search history"));
    for (std::size_t i = 0; i < searchHistory_.size(); ++i) {
        auto label = searchHistory_[i].text;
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
    if (!choice || choice > searchHistory_.size())
        return false;
    entry = searchHistory_[choice - 1];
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
    const auto command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, cursor.x, cursor.y, 0, window, nullptr);
    DestroyMenu(menu);
    if (command)
        CommandReceived(static_cast<WORD>(command));
}

INT_PTR CALLBACK OpenHistoryProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        const auto& paths = *reinterpret_cast<const std::vector<Path>*>(lParam);
        SetWindowTextW(dialog, Tr(L"Open History"));
        SetDlgItemTextW(dialog, IDOK, Tr(L"Open"));
        SetDlgItemTextW(dialog, IDCANCEL, Tr(L"Close"));
        int longest = 0;
        const auto list = GetDlgItem(dialog, IDC_HISTORY_FILES);
        const auto dc = GetDC(list);
        const auto font = reinterpret_cast<HFONT>(SendMessageW(list, WM_GETFONT, 0, 0));
        const auto old = font ? SelectObject(dc, font) : nullptr;
        for (const auto& path : paths) {
            SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(path.c_str()));
            SIZE width{};
            GetTextExtentPoint32W(dc, path.c_str(), static_cast<int>(path.native().size()), &width);
            longest = std::max(longest, static_cast<int>(width.cx));
        }
        if (old)
            SelectObject(dc, old);
        ReleaseDC(list, dc);
        SendMessageW(list, LB_SETHORIZONTALEXTENT, longest + 8, 0);
        SendMessageW(list, LB_SETCURSEL, 0, 0);
        EnableWindow(GetDlgItem(dialog, IDOK), !paths.empty());
        return TRUE;
    }
    if (message != WM_COMMAND)
        return FALSE;
    if (LOWORD(wParam) == IDCANCEL) {
        EndDialog(dialog, 0);
        return TRUE;
    }
    if (LOWORD(wParam) == IDOK || (LOWORD(wParam) == IDC_HISTORY_FILES && HIWORD(wParam) == LBN_DBLCLK)) {
        const auto selected = SendDlgItemMessageW(dialog, IDC_HISTORY_FILES, LB_GETCURSEL, 0, 0);
        if (selected != LB_ERR)
            EndDialog(dialog, selected + 1);
        return TRUE;
    }
    return FALSE;
}

void Workspace::ShowOpenHistory() {
    const auto paths = session_.ReadRecent();
    const auto selected = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_OPEN_HISTORY), window,
                                          OpenHistoryProc, reinterpret_cast<LPARAM>(&paths));
    if (selected > 0 && static_cast<std::size_t>(selected) <= paths.size())
        Open(paths[selected - 1]);
}

void Workspace::CheckForUpdates() {
    if (updateState_ != UpdateState::idle)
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
    } else if (!WriteDrafts(true)) {
        MessageBoxW(window, Tr(L"Could not keep the workspace. Save your documents before updating."),
                    L"FEditor", MB_OK | MB_ICONWARNING);
    } else if (update_.Install(Tr(L"Could not install the update."))) {
        SaveSession(active_);
        shuttingDown_ = true;
        DestroyWindow(window);
        return;
    } else {
        MessageBoxW(window, Tr(L"Could not install the update."), L"FEditor", MB_OK | MB_ICONERROR);
    }
    KillTimer(window, updateTimer);
    update_.Reset();
}

void Workspace::Close() {
    const auto selected = active_;
    constexpr int stash = 100, closeNormally = 101;
    int choice = closeNormally;
    if (tabs_.size() > 1 || (active_ && !EditorTabIsEmpty(active_))) {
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
    if (path.empty() || (!recent_.empty() && recent_.front() == path))
        return;
    std::erase_if(recent_, [&](const Path& entry) {
        return CompareStringOrdinal(entry.c_str(), -1, path.c_str(), -1, TRUE) == CSTR_EQUAL;
    });
    recent_.insert(recent_.begin(), path);
    if (recent_.size() > recentFileLimit)
        recent_.resize(recentFileLimit);
    session_.WriteRecent(recent_);
    FillRecentMenu();
}

void Workspace::SaveSession(HWND selected) {
    WorkspaceSession session;
    for (const auto windowTab : tabs_) {
        auto tab = EditorTabSession(windowTab);
        if (tab.path.empty())
            continue;
        if (selected == windowTab)
            session.active = session.tabs.size();
        session.tabs.push_back(std::move(tab));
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
            ++opened;
            if (tab.language)
                SetEditorTabLanguage(restored, tab.language);
            if (i == session.active)
                selected = restored;
        }
    }
    if (selected)
        Activate(selected);
    if (!opened)
        MessageBoxW(window, Tr(L"No files to restore."), L"FEditor", MB_OK | MB_ICONINFORMATION);
}

bool Workspace::WriteDrafts(bool keepEmpty) {
    std::vector<RecoveryDraft> drafts;
    std::size_t active = 0;
    auto remaining = maxDraftBytes;
    for (const auto tab : tabs_) {
        if (!keepEmpty && tabs_.size() == 1 && EditorTabIsEmpty(tab))
            continue;
        if (tab == active_)
            active = drafts.size();
        if (const auto size = EditorDraftSize(tab)) {
            if (*size > remaining)
                return false;
            auto draft = CaptureEditorDraft(tab, remaining);
            if (!draft)
                return false;
            remaining -= *size;
            drafts.push_back(std::move(*draft));
        } else {
            auto state = EditorTabSession(tab);
            RecoveryDraft entry;
            entry.source = std::move(state.path);
            entry.language = state.language;
            entry.untitledNumber = EditorTabUntitledNumber(tab);
            entry.clean = true;
            entry.options = state.options;
            drafts.push_back(std::move(entry));
        }
    }
    const bool written = session_.WriteDrafts(drafts, active);
    draftsDirty_ = !written;
    return written;
}

void Workspace::RecoverDrafts() {
    auto recoveries = session_.ReadRecoveries();
    if (recoveries.empty())
        return;
    auto placeholder = active_ && EditorTabIsEmpty(active_) ? active_ : nullptr;
    HWND selected = nullptr;
    std::vector<SessionStore::Recovery*> restored;
    for (auto& recovery : recoveries) {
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
                    if (!file.path.empty())
                        OpenInEditorTab(tab, file, draft.options);
                    if (draft.language)
                        SetEditorTabLanguage(tab, draft.language);
                } else {
                    complete = RestoreEditorDraft(tab, std::move(draft)) && complete;
                }
            }
            if (i == recovery.active)
                selected = tab;
        }
        if (complete)
            restored.push_back(&recovery);
    }
    if (selected)
        Activate(selected);
    if (WriteDrafts()) {
        for (const auto recovery : restored)
            session_.RemoveRecovery(*recovery);
    }
}

LRESULT Workspace::Dispatch(UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE: return Create() ? 0 : -1;
    case WM_SETFOCUS: if (active_) ActivateEditorTab(active_); return 0;
    case WM_SIZE: Layout(); return 0;
    case WM_DPICHANGED: {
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
    case WM_INITMENUPOPUP:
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
    case editorTabChanged: UpdateTab(reinterpret_cast<HWND>(wParam)); return 0;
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
    case editorRecordSearch: RememberSearch(*reinterpret_cast<const SearchHistoryEntry*>(lParam)); return 0;
    case editorChooseSearch:
        return PickSearch(reinterpret_cast<HWND>(wParam), *reinterpret_cast<SearchHistoryEntry*>(lParam));
    case editorFileOpened:
        Remember(EditorTabSession(reinterpret_cast<HWND>(wParam)).path);
        draftsDirty_ = true;
        return 0;
    case updateTabButtons: LayoutTabButtons(); return 0;
    case editorTabClosed:
        if (!shuttingDown_)
            RemoveTab(reinterpret_cast<HWND>(wParam));
        return 0;
    case editorFileInUse: {
        const auto requestingTab = reinterpret_cast<HWND>(wParam);
        const auto& file = *reinterpret_cast<const DocumentPath*>(lParam);
        return std::ranges::any_of(tabs_, [&](HWND tab) {
            return tab != requestingTab && EditorTabMatchesFile(tab, file);
        });
    }
    case WM_CLOSE: Close(); return 0;
    case WM_ACTIVATEAPP:
        if (!wParam && draftsDirty_ && !shuttingDown_)
            WriteDrafts();
        break;
    case WM_TIMER:
        if (wParam == draftTimer && draftsDirty_)
            WriteDrafts();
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
        if (font_)
            DeleteObject(font_);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

LRESULT CALLBACK WorkspaceProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    auto app = reinterpret_cast<Workspace*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        app = static_cast<Workspace*>(reinterpret_cast<const CREATESTRUCTW*>(lParam)->lpCreateParams);
        app->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    return app ? app->Dispatch(message, wParam, lParam) : DefWindowProcW(window, message, wParam, lParam);
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES | ICC_TAB_CLASSES};
    if (!InitCommonControlsEx(&controls) || !Scintilla_RegisterClasses(instance) || !RegisterEditorTab(instance))
        return 1;
    const auto smallIcon = static_cast<HICON>(LoadImageW(
        instance, MAKEINTRESOURCEW(IDI_EDITOR), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    const WNDCLASSEXW klass{sizeof(klass), CS_HREDRAW | CS_VREDRAW, WorkspaceProc, 0, 0, instance,
                            LoadIconW(instance, MAKEINTRESOURCEW(IDI_EDITOR)), LoadCursorW(nullptr, IDC_ARROW),
                            reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1), nullptr, workspaceClass, smallIcon};
    if (!RegisterClassExW(&klass))
        return 1;
    Workspace app;
    app.instance = instance;
    const auto window = CreateWindowW(workspaceClass, L"FEditor", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                      CW_USEDEFAULT, CW_USEDEFAULT, 1000, 720, nullptr, app.BuildMenu(),
                                      instance, &app);
    if (!window)
        return 1;
    const OwnedWindowChrome popupChrome(window);
    ShowWindow(window, show);
    UpdateWindow(window);
    ActivateEditorTab(app.Active());

    app.RecoverDrafts();

    int argc = 0;
    if (const auto argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        for (int i = 1; i < argc; ++i)
            app.Open(argv[i]);
        LocalFree(argv);
    }

    ACCEL shortcuts[] = {
        {FVIRTKEY | FCONTROL, 'N', newFile}, {FVIRTKEY | FCONTROL, 'T', newFile},
        {FVIRTKEY | FCONTROL, 'O', openFile}, {FVIRTKEY | FCONTROL, 'W', closeTab},
        {FVIRTKEY | FCONTROL, VK_TAB, nextTab}, {FVIRTKEY | FCONTROL | FSHIFT, VK_TAB, previousTab},
        {FVIRTKEY | FCONTROL, 'S', saveFile}, {FVIRTKEY | FCONTROL | FSHIFT, 'S', saveFileAs},
        {FVIRTKEY | FCONTROL, 'P', printDocument}, {FVIRTKEY | FCONTROL, '0', resetEditorZoom},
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
        if (!NavigateEditorTab(app.Active(), message) && !TranslateAcceleratorW(window, accelerators, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    if (accelerators)
        DestroyAcceleratorTable(accelerators);
    Scintilla_ReleaseResources();
    return result < 0 ? 1 : static_cast<int>(message.wParam);
}
