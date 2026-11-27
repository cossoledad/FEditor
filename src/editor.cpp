#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cwchar>
#include <future>
#include <limits>
#include <optional>
#include <string>
#include <utility>

#include "ILoader.h"
#include "Scintilla.h"
#include "document_format.h"
#include "resource.h"
#include "syntax.h"
#include "text_io.h"

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Position = Sci_Position;
using Path = std::filesystem::path;
constexpr wchar_t windowClass[] = L"FEditor.Main";
constexpr UINT_PTR loadTimer = 1, highlightTimer = 2, countTimer = 3, findTimer = 4;
constexpr UINT_PTR formatTimer = 5;
constexpr int matchIndicator = 8;
constexpr std::size_t automaticHighlightLimit = 16 * 1024 * 1024;
constexpr std::size_t longLineHighlightLimit = 256 * 1024;
constexpr std::size_t sectionedLineThreshold = 1024 * 1024;
constexpr Position sectionSize = 32 * 1024;
constexpr Position searchBlock = 64 * 1024;
constexpr int maxFindTextLength = 1024;

enum Command : WORD {
    newFile = 1001, openFile, reopenGb, saveFile, saveFileAs, exitApp, undo, redo,
    cut, copy, paste, selectAll, showFind, findNext, findPrevious, goToLine,
    toggleSyntax, toggleCount, hideFind, matchCase, findInput,
    previousSection, nextSection, documentStart, documentEnd, formatDocument
};

struct LineDialog {
    Position current;
    Position last;
    Position result = 0;
};

struct FindProgress {
    Position cursor = 0;
    bool forward = true;
    bool wrapped = false;
    bool firstSlice = true;
    bool canWrap = true;
};

INT_PTR CALLBACK LineDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        auto& line = *reinterpret_cast<LineDialog*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        SetDlgItemTextW(dialog, 100, std::to_wstring(line.current).c_str());
        SendDlgItemMessageW(dialog, 100, EM_SETSEL, 0, -1);
        return TRUE;
    }
    if (message != WM_COMMAND)
        return FALSE;
    if (LOWORD(wParam) == IDOK) {
        auto& line = *reinterpret_cast<LineDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
        wchar_t text[32]{};
        GetDlgItemTextW(dialog, 100, text, 32);
        wchar_t* end = nullptr;
        const auto value = std::wcstoll(text, &end, 10);
        if (end == text || *end || value < 1 || value > line.last) {
            const auto hint = L"Enter a line number between 1 and " + std::to_wstring(line.last) + L".";
            MessageBoxW(dialog, hint.c_str(), L"Go to Line", MB_OK | MB_ICONINFORMATION);
            return TRUE;
        }
        line.result = static_cast<Position>(value);
        EndDialog(dialog, IDOK);
        return TRUE;
    }
    if (LOWORD(wParam) == IDCANCEL) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

class Editor {
public:
    HWND window = nullptr;
    HINSTANCE instance = nullptr;

    LRESULT Dispatch(UINT message, WPARAM wParam, LPARAM lParam);
    void Open(Path file, bool gb = false);
    bool NavigateFindControls(const MSG& message);

private:
    HWND editor_ = nullptr;
    HWND storage_ = nullptr;
    HWND status_ = nullptr;
    std::array<std::wstring, 4> statusText_{};
    HWND queryBox_ = nullptr;
    HWND findLabel_ = nullptr;
    HWND caseBox_ = nullptr;
    HWND nextButton_ = nullptr;
    HWND previousButton_ = nullptr;
    HWND countButton_ = nullptr;
    HWND closeButton_ = nullptr;
    std::future<LoadResult> loading_;
    std::stop_source stopLoading_;
    std::future<FormatResult> formatting_;
    std::stop_source stopFormatting_;
    Path path_, pendingPath_, failedPath_;
    Encoding encoding_ = Encoding::utf8;
    bool findVisible_ = false;
    bool highlighted_ = false;
    bool syntaxEnabled_ = false;
    bool formatCopyLabel_ = false;
    bool closing_ = false;
    bool counting_ = false;
    Position countPosition_ = 0;
    std::uint64_t matchCount_ = 0;
    std::string query_;
    std::wstring searchStatus_;
    std::wstring formatStatus_;
    std::optional<FindProgress> finding_;
    Position sectionIndex_ = 0;
    Position segmentStart_ = 0;
    Position segmentEnd_ = 0;
    HFONT uiFont_ = nullptr;
    int marginDigits_ = 0;

    LRESULT Sci(UINT message, WPARAM wParam = 0, LPARAM lParam = 0) const {
        return SendMessageW(editor_, message, wParam, lParam);
    }
    LRESULT Doc(UINT message, WPARAM wParam = 0, LPARAM lParam = 0) const {
        return SendMessageW(storage_ ? storage_ : editor_, message, wParam, lParam);
    }
    bool Dirty() const { return Sci(SCI_GETMODIFY) != 0; }
    bool CreateControls();
    void UpdateDpi();
    void Layout();
    void UpdateStatus();
    void UpdateTitle();
    void UpdateMargin();
    void UpdateMenu();
    void ConfigureDocument();
    void CommandReceived(WORD command);
    void New();
    void FinishOpen();
    void BeginFormat();
    void FinishFormat();
    void InvalidateFormat();
    Language FormatLanguage() const;
    bool FormatAvailable() const;
    bool Save(bool as);
    bool ConfirmDiscard();
    void Close();
    void Drop(HDROP data);
    Path ChoosePath(bool save, const Path& suggestion = {});
    void Error(const std::wstring& text) const;
    void ShowFind(bool show, bool useSelection = false);
    std::wstring SelectedFindText() const;
    void QueryChanged();
    void QueueHighlight();
    void Highlight();
    Position Find(Position start, Position end, bool visible = false);
    void NavigateMatch(bool forward);
    void FindStep();
    void StopFind();
    void StopCount();
    void CountStep();
    void GoToLine();
    void ShowRange(Position start, Position end);
    void ShowSection(Position index, Position through = 0);
    void LeaveSectionedView();
    void JumpDocument(bool end);
};

void AddMenuItems(HMENU menu, std::initializer_list<std::pair<UINT, const wchar_t*>> items) {
    for (const auto& [id, label] : items)
        AppendMenuW(menu, id ? MF_STRING : MF_SEPARATOR, id, label);
}

HMENU EditorMenu() {
    const auto menu = CreateMenu();
    const auto file = CreatePopupMenu();
    AddMenuItems(file, {{newFile, L"&New\tCtrl+N"}, {openFile, L"&Open…\tCtrl+O"},
                        {reopenGb, L"Reopen as &GB18030"}, {0, nullptr},
                        {saveFile, L"&Save\tCtrl+S"}, {saveFileAs, L"Save &As…\tCtrl+Shift+S"},
                        {0, nullptr}, {exitApp, L"E&xit"}});
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(file), L"&File");
    const auto edit = CreatePopupMenu();
    AddMenuItems(edit, {{undo, L"&Undo\tCtrl+Z"}, {redo, L"&Redo\tCtrl+Y"}, {0, nullptr},
                        {cut, L"Cu&t\tCtrl+X"}, {copy, L"&Copy\tCtrl+C"},
                        {paste, L"&Paste\tCtrl+V"}, {selectAll, L"Select &All\tCtrl+A"},
                        {0, nullptr}, {formatDocument, L"&Format Document\tShift+Alt+F"}});
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(edit), L"&Edit");
    const auto search = CreatePopupMenu();
    AddMenuItems(search, {{showFind, L"&Find…\tCtrl+F"}, {findNext, L"Find &Next\tF3"},
                          {findPrevious, L"Find &Previous\tShift+F3"}, {goToLine, L"&Go to Line…\tCtrl+G"}});
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(search), L"&Search");
    const auto view = CreatePopupMenu();
    AddMenuItems(view, {{toggleSyntax, L"&Syntax Highlighting"}, {0, nullptr},
                        {previousSection, L"Previous File Section\tCtrl+Page Up"},
                        {nextSection, L"Next File Section\tCtrl+Page Down"}});
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(view), L"&View");
    return menu;
}

LRESULT CALLBACK FindSubclass(HWND control, UINT message, WPARAM wParam, LPARAM lParam,
                              UINT_PTR id, DWORD_PTR owner) {
    if (message == WM_KEYDOWN && wParam == VK_RETURN) {
        const auto command = GetKeyState(VK_SHIFT) < 0 ? findPrevious : findNext;
        SendMessageW(reinterpret_cast<HWND>(owner), WM_COMMAND, command, 0);
        return 0;
    }
    if (message == WM_CHAR && wParam == VK_RETURN)
        return 0;
    if (message == WM_NCDESTROY)
        RemoveWindowSubclass(control, FindSubclass, id);
    return DefSubclassProc(control, message, wParam, lParam);
}

bool Editor::CreateControls() {
    const auto create = [&](LPCWSTR type, LPCWSTR caption, DWORD style, HWND parent, int id = 0, DWORD ex = 0) {
        return CreateWindowExW(ex, type, caption, WS_CHILD | style, 0, 0, 0, 0, parent,
                               reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
    };
    editor_ = create(L"Scintilla", L"", WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS, window);
    status_ = create(STATUSCLASSNAMEW, L"", WS_VISIBLE | SBARS_SIZEGRIP, window);
    // Parent the controls to the main window so their commands arrive at the editor.
    findLabel_ = create(L"STATIC", L"Find", SS_CENTERIMAGE, window);
    queryBox_ = create(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, window, findInput, WS_EX_CLIENTEDGE);
    caseBox_ = create(L"BUTTON", L"Match case", WS_TABSTOP | BS_AUTOCHECKBOX, window, matchCase);
    previousButton_ = create(L"BUTTON", L"Previous", WS_TABSTOP, window, findPrevious);
    nextButton_ = create(L"BUTTON", L"Next", WS_TABSTOP, window, findNext);
    countButton_ = create(L"BUTTON", L"Count", WS_TABSTOP, window, toggleCount);
    closeButton_ = create(L"BUTTON", L"Close", WS_TABSTOP, window, hideFind);
    if (!editor_ || !status_ || !queryBox_ || !findLabel_ || !caseBox_ ||
        !nextButton_ || !previousButton_ || !countButton_ || !closeButton_)
        return false;
    SendMessageW(queryBox_, EM_SETLIMITTEXT, maxFindTextLength, 0);
    SetWindowSubclass(queryBox_, FindSubclass, 1, reinterpret_cast<DWORD_PTR>(window));
    Sci(SCI_SETTECHNOLOGY, SC_TECHNOLOGY_DIRECTWRITE);
    Sci(SCI_STYLESETFONT, STYLE_DEFAULT, reinterpret_cast<LPARAM>("Consolas"));
    Sci(SCI_STYLESETSIZE, STYLE_DEFAULT, 11);
    Sci(SCI_SETMARGINTYPEN, 0, SC_MARGIN_NUMBER);
    Sci(SCI_SETMARGINWIDTHN, 1, 0);
    Sci(SCI_SETMARGINWIDTHN, 2, 0);
    Sci(SCI_SETSCROLLWIDTHTRACKING, 1);
    Sci(SCI_SETSCROLLWIDTH, 1);
    Sci(SCI_SETLAYOUTCACHE, SC_CACHE_PAGE);
    Sci(SCI_SETWRAPMODE, SC_WRAP_NONE);
    Sci(SCI_SETTABWIDTH, jsonIndentWidth);
    Sci(SCI_SETINDENT, jsonIndentWidth);
    Sci(SCI_SETIDLESTYLING, SC_IDLESTYLING_TOVISIBLE);
    Sci(SCI_SETMODEVENTMASK, SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT);
    Sci(SCI_INDICSETSTYLE, matchIndicator, INDIC_STRAIGHTBOX);
    Sci(SCI_INDICSETFORE, matchIndicator, RGB(222, 139, 18));
    Sci(SCI_INDICSETALPHA, matchIndicator, 70);
    Sci(SCI_INDICSETUNDER, matchIndicator, 1);
    DragAcceptFiles(window, TRUE);
    UpdateDpi();
    ConfigureDocument();
    return true;
}

void Editor::UpdateDpi() {
    const auto dpi = GetDpiForWindow(window);
    const auto font = CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, 0, 0, 0, 0, L"Segoe UI");
    if (font) {
        for (const auto control : {status_, findLabel_, queryBox_, caseBox_, nextButton_,
                                  previousButton_, countButton_, closeButton_})
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        if (uiFont_)
            DeleteObject(uiFont_);
        uiFont_ = font;
    }
    marginDigits_ = 0;
    UpdateMargin();
    Layout();
}

void Editor::Layout() {
    if (!status_)
        return;
    const auto dpi = GetDpiForWindow(window);
    const auto px = [dpi](int value) { return MulDiv(value, dpi, 96); };
    RECT area{}, footer{};
    GetClientRect(window, &area);
    SendMessageW(status_, WM_SIZE, 0, 0);
    const auto edge = [&](int inset) { return std::max(0L, area.right - px(inset)); };
    const int parts[]{edge(320), edge(162), edge(70), -1};
    SendMessageW(status_, SB_SETPARTS, std::size(parts), reinterpret_cast<LPARAM>(parts));
    GetWindowRect(status_, &footer);
    const int top = findVisible_ ? px(42) : 0;
    const int bottom = area.bottom - (footer.bottom - footer.top);
    MoveWindow(editor_, 0, top, area.right, std::max(0, bottom - top), TRUE);
    if (findVisible_) {
        MoveWindow(findLabel_, px(12), px(8), px(32), px(26), TRUE);
        const int field = std::max(px(75), static_cast<int>(area.right) - px(435));
        MoveWindow(queryBox_, px(50), px(8), field, px(26), TRUE);
        int x = px(59) + field;
        for (const auto& [control, width] : {std::pair{caseBox_, 100}, {previousButton_, 73},
                                            {nextButton_, 59}, {countButton_, 62}, {closeButton_, 56}}) {
            MoveWindow(control, x, px(8), px(width), px(26), TRUE);
            x += px(width + 3);
        }
    }
    QueueHighlight();
}

void Editor::UpdateTitle() {
    const auto name = path_.empty() ? L"Untitled" : path_.filename().wstring();
    const auto title = name + (Dirty() ? L" * — FEditor" : L" — FEditor");
    SetWindowTextW(window, title.c_str());
}

void Editor::UpdateStatus() {
    const auto position = segmentStart_ + Sci(SCI_GETCURRENTPOS);
    const auto line = Doc(SCI_LINEFROMPOSITION, position) + 1;
    const auto eol = Sci(SCI_GETEOLMODE);
    std::wstring location = L"Ln " + std::to_wstring(line);
    if (!storage_)
        location += L", Col " + std::to_wstring(Sci(SCI_GETCOLUMN, position) + 1);
    std::wstring detail;
    if (storage_) {
        const auto sections = (Doc(SCI_GETLENGTH) - 1) / sectionSize + 1;
        detail = L"Read-only · Section " + std::to_wstring(sectionIndex_ + 1) +
                 L"/" + std::to_wstring(sections);
    } else {
        const auto language = DetectLanguage(path_);
        detail = LanguageName(language);
        if (language != Language::plain && !syntaxEnabled_)
            detail += L" · Syntax off";
    }
    if (loading_.valid())
        detail += L"    ·    Opening " + pendingPath_.filename().wstring() + L"…";
    else {
        if (!searchStatus_.empty())
            detail += L"    ·    " + searchStatus_;
        if (!formatStatus_.empty())
            detail += L"    ·    " + formatStatus_;
    }
    std::array<std::wstring, 4> labels{std::move(detail), std::move(location), EncodingName(encoding_),
                                      eol == SC_EOL_LF ? L"LF" : eol == SC_EOL_CR ? L"CR" : L"CRLF"};
    for (std::size_t i = 0; i < labels.size(); ++i) {
        if (labels[i] != statusText_[i]) {
            statusText_[i] = std::move(labels[i]);
            SendMessageW(status_, SB_SETTEXTW, i, reinterpret_cast<LPARAM>(statusText_[i].c_str()));
        }
    }
}

void Editor::UpdateMargin() {
    if (storage_) {
        Sci(SCI_SETMARGINWIDTHN, 0, 0);
        return;
    }
    const auto digits = static_cast<int>(std::to_string(Sci(SCI_GETLINECOUNT)).size());
    if (digits == marginDigits_)
        return;
    marginDigits_ = digits;
    const auto sample = std::string(std::max(3, digits) + 1, '9');
    Sci(SCI_SETMARGINWIDTHN, 0, Sci(SCI_TEXTWIDTH, STYLE_LINENUMBER,
                                    reinterpret_cast<LPARAM>(sample.c_str())));
}

void Editor::UpdateMenu() {
    const auto menu = GetMenu(window);
    const auto enable = [&](UINT command, bool enabled) {
        EnableMenuItem(menu, command, MF_BYCOMMAND | (enabled ? MF_ENABLED : MF_GRAYED));
    };
    const bool ready = !loading_.valid();
    for (const auto command : {newFile, openFile, reopenGb})
        enable(command, ready);
    enable(saveFile, ready && !storage_);
    enable(saveFileAs, ready && !storage_);
    const auto formatCopy = storage_ && FormatLanguage() == Language::json;
    if (formatCopy != formatCopyLabel_) {
        formatCopyLabel_ = formatCopy;
        ModifyMenuW(menu, formatDocument, MF_BYCOMMAND | MF_STRING, formatDocument,
                    formatCopy ? L"&Format to Copy…\tShift+Alt+F" : L"&Format Document\tShift+Alt+F");
    }
    const auto formatReady = FormatAvailable();
    enable(formatDocument, formatReady);
    enable(toggleSyntax, !storage_ && HasSyntax(path_));
    enable(previousSection, storage_ && sectionIndex_ > 0);
    enable(nextSection, storage_ && (sectionIndex_ + 1) * sectionSize < Doc(SCI_GETLENGTH));
    CheckMenuItem(menu, toggleSyntax, MF_BYCOMMAND | (syntaxEnabled_ ? MF_CHECKED : MF_UNCHECKED));
}

void Editor::ConfigureDocument() {
    Sci(SCI_SETCODEPAGE, SC_CP_UTF8);
    Sci(SCI_SETUNDOCOLLECTION, 1);
    Sci(SCI_EMPTYUNDOBUFFER);
    Sci(SCI_SETSAVEPOINT);
    Sci(SCI_SETSEL, 0, 0);
    Sci(SCI_SETXOFFSET, 0);
    Sci(SCI_SETSCROLLWIDTH, 1);
    Sci(SCI_SETUSETABS, FormatLanguage() != Language::json);
    ApplySyntax(editor_, path_, syntaxEnabled_);
    marginDigits_ = 0;
    UpdateMargin();
    UpdateTitle();
    UpdateMenu();
    UpdateStatus();
    QueueHighlight();
}

Path Editor::ChoosePath(bool save, const Path& suggestion) {
    std::wstring buffer(32768, L'\0');
    const auto name = suggestion.wstring();
    if (name.size() < buffer.size())
        std::copy(name.begin(), name.end(), buffer.begin());
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = window;
    dialog.lpstrFilter = L"Text and source files\0*.txt;*.log;*.c;*.cpp;*.h;*.hpp;*.py;*.sh;*.js;*.json;*.xml\0All files\0*.*\0";
    dialog.nFilterIndex = 2;
    dialog.lpstrFile = buffer.data();
    dialog.nMaxFile = static_cast<DWORD>(buffer.size());
    dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST |
                   (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    const auto selected = save ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog);
    if (!selected) {
        if (CommDlgExtendedError())
            Error(L"Windows could not show the file dialog.");
        return {};
    }
    return Path(buffer.c_str());
}

void Editor::Error(const std::wstring& text) const {
    MessageBoxW(window, text.c_str(), L"FEditor", MB_OK | MB_ICONERROR);
}

bool Editor::ConfirmDiscard() {
    if (!Dirty())
        return true;
    const auto choice = MessageBoxW(window, L"Save changes to the current document?",
                                    L"FEditor", MB_YESNOCANCEL | MB_ICONQUESTION);
    return choice == IDNO || (choice == IDYES && Save(false));
}

void Editor::New() {
    if (loading_.valid() || !ConfirmDiscard())
        return;
    InvalidateFormat();
    StopCount();
    StopFind();
    path_.clear();
    failedPath_.clear();
    encoding_ = Encoding::utf8;
    syntaxEnabled_ = false;
    highlighted_ = false;
    searchStatus_.clear();
    LeaveSectionedView();
    Sci(SCI_SETDOCPOINTER, 0, 0);
    Sci(SCI_SETEOLMODE, SC_EOL_CRLF);
    ConfigureDocument();
}

void Editor::Open(Path file, bool gb) {
    if (file.empty() || loading_.valid() || !ConfirmDiscard())
        return;
    std::error_code error;
    const auto size = std::filesystem::file_size(file, error);
    const bool largePositions = !error && size >= std::numeric_limits<int>::max() / 2u;
    const auto reserve = error ? 0 : std::min<std::uintmax_t>(size, 128 * 1024 * 1024);
    Loader loader(reinterpret_cast<Scintilla::ILoader*>(Sci(
        SCI_CREATELOADER, static_cast<WPARAM>(reserve),
        largePositions ? SC_DOCUMENTOPTION_TEXT_LARGE : SC_DOCUMENTOPTION_DEFAULT)));
    if (!loader) {
        Error(L"Could not allocate a document loader.");
        return;
    }
    stopLoading_ = std::stop_source{};
    pendingPath_ = std::move(file);
    try {
        loading_ = std::async(std::launch::async, LoadText, pendingPath_, std::move(loader),
                              gb, stopLoading_.get_token());
    } catch (const std::exception&) {
        Error(L"Could not start the file loading thread.");
        return;
    }
    InvalidateFormat();
    Sci(SCI_SETREADONLY, 1);
    UpdateMenu();
    UpdateStatus();
    SetTimer(window, loadTimer, 10, nullptr);
}

void Editor::FinishOpen() {
    if (loading_.wait_for(0ms) != std::future_status::ready)
        return;
    KillTimer(window, loadTimer);
    auto result = loading_.get();
    if (closing_) {
        DestroyWindow(window);
        return;
    }
    Sci(SCI_SETREADONLY, storage_ != nullptr);
    if (!result.loader) {
        failedPath_ = std::move(pendingPath_);
        UpdateMenu();
        UpdateStatus();
        Error(result.error);
        return;
    }
    StopCount();
    StopFind();
    const bool sectioned = result.longestLine >= sectionedLineThreshold;
    if (sectioned && !storage_) {
        storage_ = CreateWindowW(L"Scintilla", L"", WS_CHILD, 0, 0, 0, 0,
                                 window, nullptr, instance, nullptr);
        if (!storage_) {
            UpdateMenu();
            UpdateStatus();
            Error(L"Could not create the long-line view.");
            return;
        }
    } else if (!sectioned) {
        LeaveSectionedView();
    }
    path_ = std::move(pendingPath_);
    failedPath_.clear();
    encoding_ = result.encoding;
    syntaxEnabled_ = !sectioned && HasSyntax(path_) && result.length < automaticHighlightLimit &&
                     result.longestLine < longLineHighlightLimit;
    highlighted_ = false;
    searchStatus_.clear();
    const auto doc = reinterpret_cast<LPARAM>(result.loader.release()->ConvertToDocument());
    if (sectioned) {
        segmentStart_ = segmentEnd_ = sectionIndex_ = 0;
        Sci(SCI_SETDOCPOINTER, 0, 0);
        Doc(SCI_SETWRAPMODE, SC_WRAP_NONE);
    }
    Doc(SCI_SETDOCPOINTER, 0, doc);
    Doc(SCI_RELEASEDOCUMENT, 0, doc);
    Doc(SCI_SETCODEPAGE, SC_CP_UTF8);
    Sci(SCI_SETEOLMODE, result.eolMode);
    ConfigureDocument();
    if (sectioned)
        ShowSection(0);
}

Language Editor::FormatLanguage() const {
    return path_.empty() ? Language::json : DetectLanguage(path_);
}

bool Editor::FormatAvailable() const {
    const auto language = FormatLanguage();
    return !loading_.valid() && !formatting_.valid() && CanFormat(language) &&
           (!storage_ || language == Language::json);
}

void Editor::InvalidateFormat() {
    if (formatting_.valid())
        stopFormatting_.request_stop();
    formatStatus_.clear();
}

void Editor::BeginFormat() {
    if (!FormatAvailable())
        return;
    const auto language = FormatLanguage();
    const auto length = Doc(SCI_GETLENGTH);
    if (!length)
        return;
    const auto pointer = reinterpret_cast<const char*>(Doc(SCI_GETCHARACTERPOINTER));
    if (!pointer) {
        Error(L"Could not read the document to format it.");
        return;
    }
    const auto mode = Sci(SCI_GETEOLMODE);
    const std::string_view eol = mode == SC_EOL_LF ? "\n" : mode == SC_EOL_CR ? "\r" : "\r\n";
    try {
        stopFormatting_ = std::stop_source{};
        formatting_ = std::async(std::launch::async, ::FormatDocument, language, path_,
                                std::string(pointer, length), eol, stopFormatting_.get_token());
    } catch (const std::exception&) {
        Error(L"Could not start formatting.");
        return;
    }
    formatStatus_ = L"Formatting…";
    UpdateMenu();
    UpdateStatus();
    SetTimer(window, formatTimer, 10, nullptr);
}

void Editor::FinishFormat() {
    if (!IsWindowEnabled(window) || formatting_.wait_for(0ms) != std::future_status::ready)
        return;
    KillTimer(window, formatTimer);
    FormatResult result;
    try {
        result = formatting_.get();
    } catch (const std::exception&) {
        result.error = L"Could not finish formatting the document.";
    }
    UpdateMenu();
    if (stopFormatting_.stop_requested() || loading_.valid())
        return;
    if (!result.error.empty()) {
        formatStatus_.clear();
        UpdateStatus();
        Error(result.error);
        return;
    }

    const auto length = Doc(SCI_GETLENGTH);
    const auto original = reinterpret_cast<const char*>(Doc(SCI_GETCHARACTERPOINTER));
    const std::string_view before(original ? original : "", original ? length : 0);
    if (!original || (result.text.empty() && before.find_first_not_of(" \t\r\n") != std::string_view::npos)) {
        formatStatus_.clear();
        UpdateStatus();
        Error(L"The formatter returned no text for this document.");
        return;
    }
    if (result.text.size() >= std::numeric_limits<int>::max()) {
        formatStatus_.clear();
        UpdateStatus();
        Error(L"The formatted document is too large.");
        return;
    }
    if (before == result.text) {
        formatStatus_ = L"Already formatted";
        UpdateStatus();
        return;
    }
    if (storage_) {
        formatStatus_.clear();
        UpdateStatus();
        const auto suggested = path_.stem().wstring() + L".formatted" + path_.extension().wstring();
        const auto destination = ChoosePath(true, suggested);
        if (destination.empty())
            return;
        std::error_code equivalentError;
        if (std::filesystem::equivalent(path_, destination, equivalentError)) {
            Error(L"Choose a different file for the formatted copy.");
            return;
        }
        const auto error = SaveText(destination, result.text, encoding_);
        if (!error.empty()) {
            Error(error);
            return;
        }
        Open(destination, encoding_ == Encoding::gb18030);
        return;
    }
    const auto location = [&](LRESULT position) {
        return std::pair{Sci(SCI_LINEFROMPOSITION, position), Sci(SCI_GETCOLUMN, position)};
    };
    const auto caret = location(Sci(SCI_GETCURRENTPOS));
    const auto anchor = location(Sci(SCI_GETANCHOR));
    const auto firstVisible = Sci(SCI_GETFIRSTVISIBLELINE);
    Sci(SCI_SETSTATUS, SC_STATUS_OK);
    Sci(SCI_BEGINUNDOACTION);
    Sci(SCI_SETTARGETRANGE, 0, length);
    Sci(SCI_REPLACETARGETMINIMAL, result.text.size(), reinterpret_cast<LPARAM>(result.text.data()));
    Sci(SCI_ENDUNDOACTION);
    const auto lastLine = Sci(SCI_GETLINECOUNT) - 1;
    const auto position = [&](std::pair<LRESULT, LRESULT> location) {
        return Sci(SCI_FINDCOLUMN, std::min(location.first, lastLine), location.second);
    };
    Sci(SCI_SETSEL, position(anchor), position(caret));
    Sci(SCI_SETFIRSTVISIBLELINE, std::min(firstVisible, lastLine));
    Sci(SCI_SETSCROLLWIDTH, 1);
    Sci(SCI_SETXOFFSET, 0);
    Sci(SCI_SCROLLCARET);
    if (Sci(SCI_GETSTATUS) != SC_STATUS_OK) {
        formatStatus_.clear();
        UpdateStatus();
        Error(L"Scintilla could not apply the formatting result.");
        return;
    }
    formatStatus_ = L"Formatted";
    UpdateStatus();
}

bool Editor::Save(bool as) {
    if (loading_.valid() || storage_)
        return false;
    auto destination = as || path_.empty() ? ChoosePath(true, path_.filename()) : path_;
    if (destination.empty())
        return false;
    const auto length = static_cast<std::size_t>(Sci(SCI_GETLENGTH));
    const auto pointer = reinterpret_cast<const char*>(Sci(SCI_GETCHARACTERPOINTER));
    if (!pointer && length) {
        Error(L"Could not read the document to save it.");
        return false;
    }
    const auto error = SaveText(destination, {pointer ? pointer : "", length}, encoding_);
    if (!error.empty()) {
        Error(error);
        return false;
    }
    const bool changedType = path_.extension() != destination.extension() || !HasSyntax(path_);
    if (path_ != destination)
        InvalidateFormat();
    path_ = std::move(destination);
    failedPath_.clear();
    if (changedType) {
        syntaxEnabled_ = HasSyntax(path_) && length < automaticHighlightLimit;
        Sci(SCI_SETUSETABS, FormatLanguage() != Language::json);
        ApplySyntax(editor_, path_, syntaxEnabled_);
    }
    Sci(SCI_SETSAVEPOINT);
    UpdateTitle();
    UpdateMenu();
    UpdateStatus();
    return true;
}

void Editor::Close() {
    if (loading_.valid()) {
        // The old document was already confirmed before starting the load.
        closing_ = true;
        stopLoading_.request_stop();
        return;
    }
    if (ConfirmDiscard()) {
        InvalidateFormat();
        DestroyWindow(window);
    }
}

void Editor::Drop(HDROP data) {
    const auto size = DragQueryFileW(data, 0, nullptr, 0);
    std::wstring file(size + 1, L'\0');
    if (size)
        DragQueryFileW(data, 0, file.data(), size + 1);
    DragFinish(data);
    if (size)
        Open(Path(file.c_str()));
}

std::wstring Editor::SelectedFindText() const {
    const auto start = Sci(SCI_GETSELECTIONSTART);
    const auto end = Sci(SCI_GETSELECTIONEND);
    const auto length = end - start;
    if (length <= 0 || length > maxFindTextLength * 4)
        return {};

    char bytes[maxFindTextLength * 4 + 1]{};
    Sci_TextRangeFull range{{start, end}, bytes};
    if (Sci(SCI_GETTEXTRANGEFULL, 0, reinterpret_cast<LPARAM>(&range)) != length)
        return {};
    const std::string_view text(bytes, static_cast<std::size_t>(length));
    if (text.find_first_of("\r\n") != std::string_view::npos || text.find('\0') != std::string_view::npos)
        return {};
    try {
        auto wide = ToWide(text);
        if (wide.size() <= maxFindTextLength)
            return wide;
    } catch (...) {
        // A byte selection may end inside a UTF-8 code point.
    }
    return {};
}

void Editor::ShowFind(bool show, bool useSelection) {
    if (show && useSelection && (!findVisible_ || GetFocus() == editor_)) {
        const auto selection = SelectedFindText();
        if (!selection.empty())
            SetWindowTextW(queryBox_, selection.c_str());
    }
    findVisible_ = show;
    for (const auto control : {findLabel_, queryBox_, caseBox_, previousButton_,
                              nextButton_, countButton_, closeButton_})
        ShowWindow(control, show ? SW_SHOW : SW_HIDE);
    Layout();
    if (show) {
        SetFocus(queryBox_);
        SendMessageW(queryBox_, EM_SETSEL, 0, -1);
    } else {
        SetFocus(editor_);
    }
}

void Editor::QueryChanged() {
    wchar_t text[maxFindTextLength + 1]{};
    const auto length = GetWindowTextW(queryBox_, text, static_cast<int>(std::size(text)));
    try {
        query_ = ToUtf8({text, static_cast<std::size_t>(length)});
    } catch (...) {
        query_.clear();
    }
    StopCount();
    StopFind();
    searchStatus_.clear();
    UpdateStatus();
    QueueHighlight();
}

void Editor::QueueHighlight() {
    if (editor_ && (highlighted_ || !query_.empty()))
        SetTimer(window, highlightTimer, 24, nullptr);
}

Position Editor::Find(Position start, Position end, bool visible) {
    const auto target = visible || !storage_ ? editor_ : storage_;
    const bool exact = SendMessageW(caseBox_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    SendMessageW(target, SCI_SETSEARCHFLAGS, exact ? SCFIND_MATCHCASE : 0, 0);
    SendMessageW(target, SCI_SETTARGETRANGE, start, end);
    return SendMessageW(target, SCI_SEARCHINTARGET, query_.size(), reinterpret_cast<LPARAM>(query_.data()));
}

void Editor::Highlight() {
    const auto length = Sci(SCI_GETLENGTH);
    Sci(SCI_SETINDICATORCURRENT, matchIndicator);
    if (highlighted_)
        Sci(SCI_INDICATORCLEARRANGE, 0, length);
    highlighted_ = false;
    if (query_.empty())
        return;
    const auto first = Sci(SCI_GETFIRSTVISIBLELINE);
    const auto visible = Sci(SCI_LINESONSCREEN);
    const auto lineCount = Sci(SCI_GETLINECOUNT);
    const auto after = std::min(lineCount, first + visible + 1);
    const auto start = Sci(SCI_POSITIONFROMLINE, first);
    const auto end = after == lineCount ? length : Sci(SCI_POSITIONFROMLINE, after);
    if (start < 0 || end <= start)
        return;
    RECT area{};
    GetClientRect(editor_, &area);
    const auto margin = static_cast<int>(Sci(SCI_GETMARGINWIDTHN, 0) + Sci(SCI_GETMARGINLEFT));
    const auto lineHeight = std::max<LRESULT>(1, Sci(SCI_TEXTHEIGHT, 0));
    const auto deadline = Clock::now() + 12ms;
    int matches = 0;
    // Use per-row horizontal bounds for long rows to avoid searching their off-screen text.
    for (auto line = first; line < after && Clock::now() < deadline; ++line) {
        auto from = Sci(SCI_POSITIONFROMLINE, line);
        auto to = line + 1 == lineCount ? length : Sci(SCI_POSITIONFROMLINE, line + 1);
        if (to - from > searchBlock || Sci(SCI_GETXOFFSET) != 0) {
            const auto y = static_cast<LPARAM>((line - first) * lineHeight + lineHeight / 2);
            const auto left = Sci(SCI_POSITIONFROMPOINT, margin, y);
            const auto right = Sci(SCI_POSITIONFROMPOINT, area.right - 1, y);
            const auto overlap = static_cast<Position>(query_.size()) * 4;
            if (left >= from && left <= to)
                from = std::max(from, left - overlap);
            if (right >= from && right <= to)
                to = std::min(to, right + overlap);
        }
        to = std::min(to, from + searchBlock);
        while (from < to && matches < 4096 && Clock::now() < deadline) {
            const auto match = Find(from, to, true);
            if (match < 0)
                break;
            from = Sci(SCI_GETTARGETEND);
            Sci(SCI_INDICATORFILLRANGE, match, from - match);
            highlighted_ = true;
            ++matches;
        }
    }
}

void Editor::NavigateMatch(bool forward) {
    if (query_.empty()) {
        ShowFind(true);
        return;
    }
    StopCount();
    StopFind();
    const auto start = segmentStart_ + Sci(forward ? SCI_GETSELECTIONEND : SCI_GETSELECTIONSTART);
    finding_ = FindProgress{start, forward, false, true, start != (forward ? 0 : Doc(SCI_GETLENGTH))};
    FindStep();
    if (finding_)
        SetTimer(window, findTimer, 10, nullptr);
}

void Editor::StopFind() {
    if (finding_) {
        KillTimer(window, findTimer);
        finding_.reset();
    }
}

void Editor::FindStep() {
    auto& search = *finding_;
    const auto length = Doc(SCI_GETLENGTH);
    const auto limit = search.forward ? length : 0;
    const auto overlap = static_cast<Position>(query_.size()) * 4;
    const auto deadline = Clock::now() + 8ms;
    do {
        if (search.cursor == limit) {
            if (search.wrapped || !search.canWrap || !length) {
                StopFind();
                searchStatus_ = L"No matches";
                UpdateStatus();
                return;
            }
            search.cursor = search.forward ? 0 : length;
            search.wrapped = true;
            search.firstSlice = true;
        }
        const auto edge = search.forward ? std::min(search.cursor + searchBlock, length)
                                         : std::max<Position>(search.cursor - searchBlock, 0);
        const auto start = search.forward || search.firstSlice
            ? search.cursor : std::min(search.cursor + overlap, length);
        const auto end = search.forward ? std::min(edge + overlap, length) : edge;
        const auto match = Find(start, end);
        if (match >= 0) {
            const auto matchEnd = Doc(SCI_GETTARGETEND);
            searchStatus_ = search.wrapped ? L"Search wrapped" : L"";
            StopFind();
            ShowRange(match, matchEnd);
            UpdateStatus();
            QueueHighlight();
            return;
        }
        search.cursor = edge;
        search.firstSlice = false;
    } while (Clock::now() < deadline);
    searchStatus_ = L"Searching…";
    UpdateStatus();
}

void Editor::StopCount() {
    KillTimer(window, countTimer);
    counting_ = false;
    SetWindowTextW(countButton_, L"Count");
}

void Editor::CountStep() {
    const auto length = Doc(SCI_GETLENGTH);
    const auto deadline = Clock::now() + 8ms;
    while (countPosition_ < length && Clock::now() < deadline) {
        const auto edge = std::min(countPosition_ + searchBlock, length);
        const auto overlap = static_cast<Position>(query_.size()) * 4;
        const auto match = Find(countPosition_, std::min(edge + overlap, length));
        if (match < 0 || match >= edge) {
            // Round a slice boundary forward to a UTF-8 character start.
            countPosition_ = edge == length ? length : Doc(SCI_POSITIONAFTER, edge - 1);
        } else {
            countPosition_ = Doc(SCI_GETTARGETEND);
            ++matchCount_;
        }
    }
    const auto count = std::to_wstring(matchCount_);
    if (countPosition_ >= length) {
        StopCount();
        searchStatus_ = count + (matchCount_ == 1 ? L" match" : L" matches");
    } else {
        searchStatus_ = L"Counting… " + count;
    }
    UpdateStatus();
}

void Editor::GoToLine() {
    LineDialog line{Doc(SCI_LINEFROMPOSITION, segmentStart_ + Sci(SCI_GETCURRENTPOS)) + 1,
                    Doc(SCI_GETLINECOUNT)};
    if (DialogBoxParamW(instance, MAKEINTRESOURCEW(2), window, LineDialogProc,
                        reinterpret_cast<LPARAM>(&line)) == IDOK) {
        const auto position = Doc(SCI_POSITIONFROMLINE, line.result - 1);
        ShowRange(position, position);
        SetFocus(editor_);
    }
}

void Editor::ShowRange(Position start, Position end) {
    if (storage_ && (start < segmentStart_ || end > segmentEnd_)) {
        const auto last = (Doc(SCI_GETLENGTH) - 1) / sectionSize;
        ShowSection(std::min(start / sectionSize, last), end);
    }
    Sci(SCI_SETSEL, start - segmentStart_, end - segmentStart_);
    Sci(SCI_SCROLLCARET);
}

void Editor::ShowSection(Position index, Position through) {
    const auto length = Doc(SCI_GETLENGTH);
    if (!storage_ || index < 0 || index > (length - 1) / sectionSize)
        return;
    const auto align = [&](Position boundary) {
        return boundary > 0 && boundary < length ? Doc(SCI_POSITIONAFTER, boundary - 1) : boundary;
    };
    sectionIndex_ = index;
    segmentStart_ = align(index * sectionSize);
    segmentEnd_ = std::max(through, align(std::min(length, (index + 1) * sectionSize)));
    const auto span = segmentEnd_ - segmentStart_;
    const auto bytes = Doc(SCI_GETRANGEPOINTER, segmentStart_, span);
    SendMessageW(editor_, WM_SETREDRAW, FALSE, 0);
    Sci(SCI_SETMODEVENTMASK, 0);
    Sci(SCI_SETREADONLY, 0);
    Sci(SCI_SETUNDOCOLLECTION, 0);
    Sci(SCI_CLEARALL);
    if (bytes && span)
        Sci(SCI_ADDTEXT, span, bytes);
    Sci(SCI_SETSAVEPOINT);
    Sci(SCI_SETREADONLY, 1);
    Sci(SCI_SETMODEVENTMASK, SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT);
    Sci(SCI_SETSEL, 0, 0);
    Sci(SCI_SETXOFFSET, 0);
    Sci(SCI_SETSCROLLWIDTH, 1);
    SendMessageW(editor_, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(editor_, nullptr, FALSE);
    highlighted_ = false;
    UpdateMenu();
    UpdateStatus();
    QueueHighlight();
}

void Editor::LeaveSectionedView() {
    if (storage_) {
        DestroyWindow(storage_);
        storage_ = nullptr;
        segmentStart_ = segmentEnd_ = sectionIndex_ = 0;
    }
}

void Editor::JumpDocument(bool end) {
    if (storage_) {
        const auto position = end ? Doc(SCI_GETLENGTH) : 0;
        ShowRange(position, position);
    } else {
        Sci(end ? SCI_DOCUMENTEND : SCI_DOCUMENTSTART);
    }
}

void Editor::CommandReceived(WORD command) {
    switch (command) {
    case newFile: New(); break;
    case openFile:
        if (!loading_.valid()) Open(ChoosePath(false));
        break;
    case reopenGb:
        if (!loading_.valid())
            Open(!failedPath_.empty() ? failedPath_ : path_.empty() ? ChoosePath(false) : path_, true);
        break;
    case saveFile: Save(false); break;
    case saveFileAs: Save(true); break;
    case formatDocument: BeginFormat(); break;
    case exitApp: Close(); break;
    case undo: Sci(SCI_UNDO); break;
    case redo: Sci(SCI_REDO); break;
    case cut: Sci(SCI_CUT); break;
    case copy: Sci(SCI_COPY); break;
    case paste: Sci(SCI_PASTE); break;
    case selectAll: Sci(SCI_SELECTALL); break;
    case showFind: ShowFind(true, true); break;
    case hideFind: ShowFind(false); break;
    case findNext: NavigateMatch(true); break;
    case findPrevious: NavigateMatch(false); break;
    case goToLine: GoToLine(); break;
    case previousSection: ShowSection(sectionIndex_ - 1); break;
    case nextSection: ShowSection(sectionIndex_ + 1); break;
    case documentStart: JumpDocument(false); break;
    case documentEnd: JumpDocument(true); break;
    case toggleSyntax:
        if (!storage_ && HasSyntax(path_)) {
            syntaxEnabled_ = !syntaxEnabled_;
            ApplySyntax(editor_, path_, syntaxEnabled_);
            UpdateMenu();
            UpdateStatus();
            QueueHighlight();
        }
        break;
    case matchCase: QueryChanged(); break;
    case toggleCount:
        StopFind();
        if (counting_) {
            StopCount();
            searchStatus_ = L"Count canceled";
            UpdateStatus();
        } else if (!query_.empty()) {
            countPosition_ = 0;
            matchCount_ = 0;
            counting_ = true;
            SetWindowTextW(countButton_, L"Cancel");
            SetTimer(window, countTimer, 10, nullptr);
        }
        break;
    }
}

bool Editor::NavigateFindControls(const MSG& message) {
    if (!findVisible_ || message.message != WM_KEYDOWN)
        return false;
    if (message.wParam == VK_F6) {
        SetFocus(GetFocus() == editor_ ? queryBox_ : editor_);
        return true;
    }
    if (message.wParam == VK_TAB && message.hwnd != editor_ && GetParent(message.hwnd) == window &&
        GetKeyState(VK_CONTROL) >= 0) {
        SetFocus(GetNextDlgTabItem(window, message.hwnd, GetKeyState(VK_SHIFT) < 0));
        return true;
    }
    return false;
}

LRESULT Editor::Dispatch(UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE:
        return CreateControls() ? 0 : -1;
    case WM_SETFOCUS:
        SetFocus(editor_);
        return 0;
    case WM_SIZE: Layout(); return 0;
    case WM_GETMINMAXINFO:
        reinterpret_cast<MINMAXINFO*>(lParam)->ptMinTrackSize.x = MulDiv(550, GetDpiForWindow(window), 96);
        reinterpret_cast<MINMAXINFO*>(lParam)->ptMinTrackSize.y = MulDiv(270, GetDpiForWindow(window), 96);
        return 0;
    case WM_DPICHANGED: {
        const auto& area = *reinterpret_cast<RECT*>(lParam);
        SetWindowPos(window, nullptr, area.left, area.top, area.right - area.left, area.bottom - area.top,
                     SWP_NOACTIVATE | SWP_NOZORDER);
        UpdateDpi();
        return 0;
    }
    case WM_SYSCOLORCHANGE:
        if (editor_)
            ApplySyntax(editor_, path_, syntaxEnabled_);
        break;
    case WM_COMMAND:
        if (LOWORD(wParam) == findInput && HIWORD(wParam) == EN_CHANGE)
            QueryChanged();
        else
            CommandReceived(LOWORD(wParam));
        return 0;
    case WM_NOTIFY: {
        const auto& notification = *reinterpret_cast<const SCNotification*>(lParam);
        if (notification.nmhdr.hwndFrom != editor_)
            break;
        switch (notification.nmhdr.code) {
        case SCN_UPDATEUI:
            if (notification.updated & (SC_UPDATE_CONTENT | SC_UPDATE_SELECTION | SC_UPDATE_V_SCROLL |
                                        SC_UPDATE_H_SCROLL))
                UpdateStatus();
            if (notification.updated & (SC_UPDATE_CONTENT | SC_UPDATE_V_SCROLL | SC_UPDATE_H_SCROLL))
                QueueHighlight();
            break;
        case SCN_MODIFIED:
            if (notification.modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT)) {
                InvalidateFormat();
                StopCount();
                StopFind();
                searchStatus_.clear();
                UpdateMargin();
                QueueHighlight();
            }
            break;
        case SCN_SAVEPOINTLEFT:
        case SCN_SAVEPOINTREACHED:
            UpdateTitle();
            break;
        }
        return 0;
    }
    case WM_DROPFILES: Drop(reinterpret_cast<HDROP>(wParam)); return 0;
    case WM_TIMER:
        if (wParam == loadTimer && loading_.valid())
            FinishOpen();
        else if (wParam == formatTimer && formatting_.valid())
            FinishFormat();
        else if (wParam == highlightTimer) {
            KillTimer(window, highlightTimer);
            Highlight();
        } else if (wParam == countTimer && counting_) {
            CountStep();
        } else if (wParam == findTimer && finding_) {
            FindStep();
        }
        return 0;
    case WM_CLOSE: Close(); return 0;
    case WM_DESTROY:
        if (uiFont_)
            DeleteObject(uiFont_);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    auto app = reinterpret_cast<Editor*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        app = static_cast<Editor*>(reinterpret_cast<const CREATESTRUCTW*>(lParam)->lpCreateParams);
        app->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    return app ? app->Dispatch(message, wParam, lParam) : DefWindowProcW(window, message, wParam, lParam);
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);
    if (!Scintilla_RegisterClasses(instance))
        return 1;
    const auto smallIcon = static_cast<HICON>(LoadImageW(
        instance, MAKEINTRESOURCEW(IDI_EDITOR), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    const WNDCLASSEXW klass{sizeof(klass), CS_HREDRAW | CS_VREDRAW, WindowProc, 0, 0, instance,
                            LoadIconW(instance, MAKEINTRESOURCEW(IDI_EDITOR)), LoadCursorW(nullptr, IDC_ARROW),
                            reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1), nullptr, windowClass, smallIcon};
    if (!RegisterClassExW(&klass))
        return 1;
    Editor app;
    app.instance = instance;
    const auto window = CreateWindowW(windowClass, L"FEditor", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                      CW_USEDEFAULT, CW_USEDEFAULT, 1000, 720, nullptr, EditorMenu(),
                                      instance, &app);
    if (!window)
        return 1;
    ShowWindow(window, show);
    UpdateWindow(window);
    SetFocus(window);

    int argc = 0;
    if (const auto argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        if (argc > 1)
            app.Open(argv[1]);
        LocalFree(argv);
    }

    ACCEL shortcuts[] = {
        {FVIRTKEY | FCONTROL, 'N', newFile}, {FVIRTKEY | FCONTROL, 'O', openFile},
        {FVIRTKEY | FCONTROL, 'S', saveFile}, {FVIRTKEY | FCONTROL | FSHIFT, 'S', saveFileAs},
        {FVIRTKEY | FCONTROL, 'F', showFind}, {FVIRTKEY | FCONTROL, 'G', goToLine},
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
        if (!app.NavigateFindControls(message) && !TranslateAcceleratorW(window, accelerators, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    if (accelerators)
        DestroyAcceleratorTable(accelerators);
    Scintilla_ReleaseResources();
    return result < 0 ? 1 : static_cast<int>(message.wParam);
}
