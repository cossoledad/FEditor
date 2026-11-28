#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <format>
#include <memory>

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
#include "binary_view.h"
#include "editor_tab.h"
#include "syntax.h"
#include "text_io.h"

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Position = Sci_Position;
using Path = std::filesystem::path;
constexpr wchar_t windowClass[] = L"FEditor.EditorTab";
constexpr UINT_PTR loadTimer = 1, highlightTimer = 2, countTimer = 3, findTimer = 4;
constexpr UINT_PTR formatTimer = 5, languageTimer = 6;
constexpr int matchIndicator = 8;
constexpr std::size_t automaticHighlightLimit = 16 * 1024 * 1024;
constexpr std::size_t longLineHighlightLimit = 256 * 1024;
constexpr std::size_t sectionedLineThreshold = 1024 * 1024;
constexpr Position sectionSize = 32 * 1024;
constexpr Position searchBlock = 64 * 1024;
constexpr int maxFindTextLength = 1024;
constexpr Position languageSampleSize = 8192;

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
    void Open(DocumentPath file, OpenOptions options = {}, bool discardConfirmed = false);
    bool MatchesFile(const DocumentPath& file) const { return document_.Matches(file); }
    void ApplySettings(const EditorSettings& settings);
    void Activate();
    bool IsEmpty() const;
    bool ConfirmClose();
    bool owned = false;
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
    HWND replacementLabel_ = nullptr;
    HWND replacementBox_ = nullptr;
    HWND replaceButton_ = nullptr;
    HWND replaceAllButton_ = nullptr;
    std::future<LoadResult> loading_;
    std::stop_source stopLoading_;
    std::future<FormatResult> formatting_;
    std::stop_source stopFormatting_;
    DocumentFile document_;
    bool findVisible_ = false;
    bool replaceVisible_ = false;
    bool highlighted_ = false;
    bool syntaxEnabled_ = false;
    bool automaticSyntax_ = true;
    std::optional<bool> syntaxOverride_;
    Language extensionLanguage_ = Language::plain;
    Language language_ = Language::plain;
    std::optional<std::uint64_t> binarySize_;
    std::wstring loadError_;
    EditorSettings settings_;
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
    void FinishOpen();
    void BeginFormat();
    void FinishFormat();
    void InvalidateFormat();
    void RefreshLanguage(bool force = false);
    bool FormatAvailable() const;
    bool Save(bool as);
    bool FileInOtherTab(const DocumentPath& file) const;
    bool ConfirmDiscard();
    void Close();
    Path ChoosePath(bool save, const Path& suggestion = {});
    void Error(const std::wstring& text) const;
    void ShowFind(bool show, bool useSelection = false, bool replacing = false);
    void ReplaceMatches(bool all);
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
    void PutReadOnlyPage(std::string_view bytes);
    std::uint64_t PageCount() const;
    HWND Owner() const { return GetParent(window); }
    const Path& FilePath() const { return document_.Current().path; }
    void JumpDocument(bool end);
};

LRESULT CALLBACK FindSubclass(HWND control, UINT message, WPARAM wParam, LPARAM lParam,
                              UINT_PTR id, DWORD_PTR owner) {
    if (message == WM_KEYDOWN && wParam == VK_RETURN) {
        const auto command = GetDlgCtrlID(control) == replacementInput ? replaceOne :
                             GetKeyState(VK_SHIFT) < 0 ? findPrevious : findNext;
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
    replacementLabel_ = create(L"STATIC", L"With", SS_CENTERIMAGE, window);
    replacementBox_ = create(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, window,
                             replacementInput, WS_EX_CLIENTEDGE);
    caseBox_ = create(L"BUTTON", L"Match case", WS_TABSTOP | BS_AUTOCHECKBOX, window, matchCase);
    previousButton_ = create(L"BUTTON", L"Previous", WS_TABSTOP, window, findPrevious);
    nextButton_ = create(L"BUTTON", L"Next", WS_TABSTOP, window, findNext);
    countButton_ = create(L"BUTTON", L"Count", WS_TABSTOP, window, toggleCount);
    closeButton_ = create(L"BUTTON", L"Close", WS_TABSTOP, window, hideFind);
    replaceButton_ = create(L"BUTTON", L"Replace", WS_TABSTOP, window, replaceOne);
    replaceAllButton_ = create(L"BUTTON", L"Replace All", WS_TABSTOP, window, replaceAll);
    if (!editor_ || !status_ || !queryBox_ || !findLabel_ || !caseBox_ ||
        !nextButton_ || !previousButton_ || !countButton_ || !closeButton_ ||
        !replacementLabel_ || !replacementBox_ || !replaceButton_ || !replaceAllButton_)
        return false;
    for (const auto field : {queryBox_, replacementBox_}) {
        SendMessageW(field, EM_SETLIMITTEXT, maxFindTextLength, 0);
        SetWindowSubclass(field, FindSubclass, 1, reinterpret_cast<DWORD_PTR>(window));
    }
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
                                  previousButton_, countButton_, closeButton_, replacementLabel_,
                                  replacementBox_, replaceButton_, replaceAllButton_})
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
    const int top = replaceVisible_ ? px(76) : findVisible_ ? px(42) : 0;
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
        if (replaceVisible_) {
            MoveWindow(replacementLabel_, px(12), px(42), px(32), px(26), TRUE);
            MoveWindow(replacementBox_, px(50), px(42), field, px(26), TRUE);
            MoveWindow(replaceButton_, px(59) + field, px(42), px(83), px(26), TRUE);
            MoveWindow(replaceAllButton_, px(145) + field, px(42), px(95), px(26), TRUE);
        }
    }
    QueueHighlight();
}

void Editor::UpdateTitle() {
    const auto& label = !FilePath().empty() ? FilePath() :
                        loading_.valid() ? document_.PendingPath() : document_.FailedPath();
    const auto caption = (label.empty() ? std::wstring(L"Untitled") : label.filename().wstring()) +
                         (Dirty() ? L" *" : L"");
    SetWindowTextW(window, caption.c_str());
    SendMessageW(Owner(), editorTabChanged, reinterpret_cast<WPARAM>(window), 0);
}

void Editor::UpdateStatus() {
    const auto position = segmentStart_ + Sci(SCI_GETCURRENTPOS);
    const auto line = Doc(SCI_LINEFROMPOSITION, position) + 1;
    const auto eol = Sci(SCI_GETEOLMODE);
    std::wstring location = L"Ln " + std::to_wstring(line);
    if (!storage_)
        location += L", Col " + std::to_wstring(Sci(SCI_GETCOLUMN, position) + 1);
    std::wstring detail;
    if (binarySize_) {
        location = std::format(L"Offset {:X}", sectionIndex_ * binaryPageSize);
        detail = L"Hexadecimal · Read-only · Page " + std::to_wstring(sectionIndex_ + 1) +
                 L"/" + std::to_wstring(PageCount());
    } else if (storage_) {
        detail = L"Read-only · Section " + std::to_wstring(sectionIndex_ + 1) +
                 L"/" + std::to_wstring(PageCount());
    } else {
        detail = LanguageName(language_);
        if (language_ != Language::plain && extensionLanguage_ == Language::plain)
            detail += L" (detected)";
        if (language_ != Language::plain && !syntaxEnabled_)
            detail += L" · Syntax off";
    }
    if (loading_.valid())
        detail += L"    ·    Opening " + document_.PendingPath().filename().wstring() + L"…";
    else {
        if (!searchStatus_.empty())
            detail += L"    ·    " + searchStatus_;
        if (!formatStatus_.empty())
            detail += L"    ·    " + formatStatus_;
    }
    std::array<std::wstring, 4> labels{std::move(detail), std::move(location),
                                      binarySize_ ? L"Binary" : EncodingName(document_.TextEncoding()),
                                      binarySize_ ? L"" : eol == SC_EOL_LF ? L"LF" : eol == SC_EOL_CR ? L"CR" : L"CRLF"};
    for (std::size_t i = 0; i < labels.size(); ++i) {
        if (labels[i] != statusText_[i]) {
            statusText_[i] = std::move(labels[i]);
            SendMessageW(status_, SB_SETTEXTW, i, reinterpret_cast<LPARAM>(statusText_[i].c_str()));
        }
    }
}

void Editor::UpdateMargin() {
    const auto digits = !settings_.lineNumbers || storage_ || binarySize_ ? 0 :
                        static_cast<int>(std::to_string(Sci(SCI_GETLINECOUNT)).size());
    if (digits == marginDigits_)
        return;
    marginDigits_ = digits;
    const auto sample = std::string(std::max(3, digits) + 1, '9');
    Sci(SCI_SETMARGINWIDTHN, 0, digits ? Sci(SCI_TEXTWIDTH, STYLE_LINENUMBER,
                                             reinterpret_cast<LPARAM>(sample.c_str())) : 0);
}

void Editor::UpdateMenu() {
    if (!IsWindowVisible(window))
        return;
    const auto menu = GetMenu(Owner());
    const auto enable = [&](UINT command, bool enabled) {
        EnableMenuItem(menu, command, MF_BYCOMMAND | (enabled ? MF_ENABLED : MF_GRAYED));
    };
    const bool ready = !loading_.valid();
    for (std::size_t i = 0; i < std::size(openEncodings); ++i)
        enable(static_cast<UINT>(firstReopenEncoding + i),
               ready && (!FilePath().empty() || !document_.FailedPath().empty()));
    const bool editable = ready && !storage_ && !binarySize_;
    for (const auto command : {saveFile, saveFileAs, undo, redo, cut, paste, showReplace})
        enable(command, editable);
    const auto formatCopy = storage_ && language_ == Language::json;
    ModifyMenuW(menu, formatDocument, MF_BYCOMMAND | MF_STRING, formatDocument,
                formatCopy ? L"&Format to Copy…\tShift+Alt+F" : L"&Format Document\tShift+Alt+F");
    const auto formatReady = FormatAvailable();
    enable(formatDocument, formatReady);
    enable(toggleSyntax, editable && language_ != Language::plain);
    enable(previousSection, sectionIndex_ > 0);
    enable(nextSection, static_cast<std::uint64_t>(sectionIndex_ + 1) < PageCount());
    CheckMenuItem(menu, toggleSyntax, MF_BYCOMMAND | (syntaxEnabled_ ? MF_CHECKED : MF_UNCHECKED));
}

void Editor::ApplySettings(const EditorSettings& settings) {
    settings_ = settings;
    Sci(SCI_SETWRAPMODE, settings_.wrap && !binarySize_ ? SC_WRAP_WORD : SC_WRAP_NONE);
    Sci(SCI_SETVIEWEOL, settings_.showEol && !binarySize_);
    Sci(SCI_SETVIEWWS, settings_.showWhitespace && !binarySize_ ? SCWS_VISIBLEALWAYS : SCWS_INVISIBLE);
    UpdateMargin();
    QueueHighlight();
}

void Editor::Activate() {
    SetFocus(editor_);
    UpdateMenu();
    if (!loadError_.empty())
        Error(std::exchange(loadError_, {}));
}

bool Editor::IsEmpty() const {
    return FilePath().empty() && document_.FailedPath().empty() && !loading_.valid() && !Dirty();
}

bool Editor::ConfirmClose() {
    return loading_.valid() || ConfirmDiscard();
}

void Editor::ConfigureDocument() {
    Sci(SCI_SETCODEPAGE, SC_CP_UTF8);
    Sci(SCI_SETUNDOCOLLECTION, 1);
    Sci(SCI_EMPTYUNDOBUFFER);
    Sci(SCI_SETSAVEPOINT);
    Sci(SCI_SETSEL, 0, 0);
    Sci(SCI_SETXOFFSET, 0);
    Sci(SCI_SETSCROLLWIDTH, 1);
    RefreshLanguage(true);
    marginDigits_ = -1;
    ApplySettings(settings_);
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
    dialog.hwndOwner = Owner();
    dialog.lpstrFilter = L"Text and source files\0*.txt;*.log;*.c;*.cpp;*.h;*.hpp;*.py;*.sh;*.js;*.json;*.xml\0All files\0*.*\0";
    dialog.nFilterIndex = 2;
    dialog.lpstrFile = buffer.data();
    dialog.nMaxFile = static_cast<DWORD>(buffer.size());
    dialog.lpstrDefExt = save ? L"txt" : nullptr;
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
    MessageBoxW(Owner(), text.c_str(), L"FEditor", MB_OK | MB_ICONERROR);
}

bool Editor::ConfirmDiscard() {
    if (!Dirty())
        return true;
    const auto choice = MessageBoxW(Owner(), (L"Save changes to " + (FilePath().empty() ? std::wstring(L"Untitled") : FilePath().filename().wstring()) + L"?").c_str(),
                                    L"FEditor", MB_YESNOCANCEL | MB_ICONQUESTION);
    return choice == IDNO || (choice == IDYES && Save(false));
}

void Editor::Open(DocumentPath file, OpenOptions options, bool discardConfirmed) {
    if (file.path.empty() || loading_.valid())
        return;
    if (FileInOtherTab(file)) {
        Error(L"The file is already open in another tab.");
        return;
    }
    if (!discardConfirmed && !ConfirmDiscard())
        return;
    std::error_code error;
    const auto size = file.snapshot.status == FileStatus::present ?
        file.snapshot.version.size : std::filesystem::file_size(file.path, error);
    const bool largePositions = !error && size >= std::numeric_limits<int>::max() / 2u;
    const auto reserve = error || options.binary ? 0 : std::min<std::uintmax_t>(size, 128 * 1024 * 1024);
    Loader loader(reinterpret_cast<Scintilla::ILoader*>(Sci(
        SCI_CREATELOADER, static_cast<WPARAM>(reserve),
        largePositions ? SC_DOCUMENTOPTION_TEXT_LARGE : SC_DOCUMENTOPTION_DEFAULT)));
    if (!loader) {
        Error(L"Could not allocate a document loader.");
        return;
    }
    stopLoading_ = std::stop_source{};
    try {
        loading_ = std::async(std::launch::async, LoadText, file.path, std::move(loader),
                              options, stopLoading_.get_token());
    } catch (const std::exception&) {
        Error(L"Could not start the file loading thread.");
        return;
    }
    document_.BeginOpen(std::move(file), options);
    InvalidateFormat();
    Sci(SCI_SETREADONLY, 1);
    UpdateTitle();
    UpdateMenu();
    UpdateStatus();
    SetTimer(window, loadTimer, 10, nullptr);
}

void Editor::FinishOpen() {
    if (!IsWindowEnabled(Owner()) || loading_.wait_for(0ms) != std::future_status::ready)
        return;
    KillTimer(window, loadTimer);
    auto result = loading_.get();
    if (closing_) {
        DestroyWindow(window);
        return;
    }
    Sci(SCI_SETREADONLY, storage_ || binarySize_);
    if ((result.loader || result.binarySize) && FileInOtherTab({document_.PendingPath(), result.source})) {
        result.loader.reset();
        result.binarySize.reset();
        result.error = L"The file is already open in another tab.";
    }
    if (!result.loader && !result.binarySize) {
        document_.OpenFailed();
        UpdateTitle();
        UpdateMenu();
        UpdateStatus();
        if (IsWindowVisible(window))
            Error(result.error);
        else
            loadError_ = std::move(result.error);
        return;
    }
    StopCount();
    StopFind();
    const bool sectioned = result.longestLine >= sectionedLineThreshold;
    if (sectioned && !storage_) {
        storage_ = CreateWindowW(L"Scintilla", L"", WS_CHILD, 0, 0, 0, 0,
                                 window, nullptr, instance, nullptr);
        if (!storage_) {
            document_.OpenFailed();
            UpdateMenu();
            UpdateStatus();
            Error(L"Could not create the long-line view.");
            return;
        }
    } else if (!sectioned) {
        LeaveSectionedView();
    }
    document_.Opened(result);
    loadError_.clear();
    binarySize_ = result.binarySize;
    sectionIndex_ = segmentStart_ = segmentEnd_ = 0;
    automaticSyntax_ = result.longestLine < longLineHighlightLimit;
    syntaxOverride_.reset();
    extensionLanguage_ = DetectLanguage(FilePath());
    if ((binarySize_ || sectioned) && replaceVisible_)
        ShowFind(true);
    highlighted_ = false;
    searchStatus_.clear();
    if (binarySize_) {
        Sci(SCI_SETDOCPOINTER, 0, 0);
        Sci(SCI_SETREADONLY, 1);
        ConfigureDocument();
        ShowSection(0);
        return;
    }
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

void Editor::RefreshLanguage(bool force) {
    KillTimer(window, languageTimer);
    if (loading_.valid())
        return;
    auto detected = binarySize_ ? Language::plain : extensionLanguage_;
    const auto length = Doc(SCI_GETLENGTH);
    if (detected == Language::plain && length > 0 && !storage_ && !binarySize_) {
        char sample[languageSampleSize + 1]{};
        const auto end = std::min<Position>(length, languageSampleSize);
        Sci_TextRangeFull range{{0, end}, sample};
        if (Sci(SCI_GETTEXTRANGEFULL, 0, reinterpret_cast<LPARAM>(&range)) == end)
            detected = GuessLanguage({sample, static_cast<std::size_t>(end)});
    }
    const bool enabled = !storage_ && detected != Language::plain && syntaxOverride_.value_or(
        automaticSyntax_ && length < automaticHighlightLimit);
    if (!force && detected == language_ && enabled == syntaxEnabled_)
        return;
    language_ = detected;
    syntaxEnabled_ = enabled;
    Sci(SCI_SETUSETABS, language_ != Language::json);
    ApplySyntax(editor_, syntaxEnabled_ ? language_ : Language::plain);
    marginDigits_ = -1;
    UpdateMargin();
    UpdateMenu();
    UpdateStatus();
    QueueHighlight();
}

bool Editor::FormatAvailable() const {
    const auto language = language_;
    return !loading_.valid() && !formatting_.valid() && !binarySize_ && CanFormat(language) &&
           (!storage_ || language == Language::json);
}

void Editor::InvalidateFormat() {
    if (formatting_.valid())
        stopFormatting_.request_stop();
    formatStatus_.clear();
}

void Editor::BeginFormat() {
    RefreshLanguage();
    if (!FormatAvailable())
        return;
    const auto language = language_;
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
        formatting_ = std::async(std::launch::async, ::FormatDocument, language, FilePath(),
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
    if (!IsWindowVisible(window) || !IsWindowEnabled(Owner()) || formatting_.wait_for(0ms) != std::future_status::ready)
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
        const auto suggested = FilePath().stem().wstring() + L".formatted" + FilePath().extension().wstring();
        auto destination = DocumentPath::Inspect(ChoosePath(true, suggested));
        if (destination.path.empty())
            return;
        if (document_.Current().SameFile(destination) || FileInOtherTab(destination)) {
            Error(L"Choose a different file for the formatted copy.");
            return;
        }
        const auto saved = SaveText(destination.path, result.text, document_.TextEncoding(),
                                    document_.HasBom(), &destination.snapshot);
        if (saved.status != SaveStatus::saved) {
            Error(saved.status == SaveStatus::conflict ? L"The destination changed on disk. Choose the file again." :
                                                        saved.error);
            return;
        }
        Open(std::move(destination), OpenOptions{document_.TextEncoding()});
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

enum class ConflictChoice : int { reload = 100, saveAs, overwrite };

int AskSaveConflict(HWND owner, const DocumentPath& destination, FileStatus status, bool canReload) {
    const TASKDIALOG_BUTTON buttons[]{
        {static_cast<int>(ConflictChoice::reload), L"Reload from Disk"},
        {static_cast<int>(ConflictChoice::saveAs), L"Save As…"},
        {static_cast<int>(ConflictChoice::overwrite), L"Overwrite"}
    };
    std::wstring details = destination.path.wstring() + L"\n\n";
    if (status == FileStatus::missing)
        details += L"The file is no longer at this location. Overwrite will recreate it.";
    else if (status == FileStatus::unavailable)
        details += L"The file's current version could not be verified. It may be locked or inaccessible.";
    else
        details += L"Another program or editor changed the file. Overwrite will replace the current disk contents.";
    if (canReload)
        details += L" Reloading replaces your edits if it succeeds.";
    TASKDIALOGCONFIG dialog{};
    dialog.cbSize = sizeof(dialog);
    dialog.hwndParent = owner;
    dialog.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    dialog.pszWindowTitle = L"FEditor — Save Conflict";
    dialog.pszMainIcon = TD_WARNING_ICON;
    dialog.pszMainInstruction = L"The document could not be saved safely.";
    dialog.pszContent = details.c_str();
    dialog.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    dialog.nDefaultButton = IDCANCEL;
    dialog.pButtons = buttons + (canReload ? 0 : 1);
    dialog.cButtons = static_cast<UINT>(std::size(buttons) - (canReload ? 0 : 1) -
                                        (status == FileStatus::unavailable ? 1 : 0));
    int choice = IDCANCEL;
    if (FAILED(TaskDialogIndirect(&dialog, &choice, nullptr, nullptr))) {
        MessageBoxW(owner, details.c_str(), dialog.pszWindowTitle, MB_OK | MB_ICONWARNING);
        return IDCANCEL;
    }
    return choice;
}

bool Editor::FileInOtherTab(const DocumentPath& file) const {
    return SendMessageW(Owner(), editorFileInUse, reinterpret_cast<WPARAM>(window),
                        reinterpret_cast<LPARAM>(&file)) != 0;
}

bool Editor::Save(bool as) {
    if (loading_.valid() || storage_ || binarySize_)
        return false;
    const auto suggestion = FilePath().empty() ? Path(L"Untitled.txt") : FilePath().filename();
    const auto chooseDestination = [&] { return DocumentPath::Inspect(ChoosePath(true, suggestion)); };
    auto destination = as || FilePath().empty() ? chooseDestination() : DocumentPath::Inspect(FilePath());
    std::optional<FileSnapshot> confirmed;
    while (!destination.path.empty()) {
        if (FileInOtherTab(destination)) {
            Error(L"The destination is already open in another tab. Choose a different file.");
            return false;
        }
        const auto length = static_cast<std::size_t>(Sci(SCI_GETLENGTH));
        const auto pointer = reinterpret_cast<const char*>(Sci(SCI_GETCHARACTERPOINTER));
        if (!pointer && length) {
            Error(L"Could not read the document to save it.");
            return false;
        }
        const bool pathChanged = FilePath() != destination.path;
        const auto saved = document_.Save(destination, {pointer ? pointer : "", length},
                                          confirmed ? &*confirmed : nullptr);
        if (saved.status == SaveStatus::saved) {
            if (pathChanged)
                InvalidateFormat();
            extensionLanguage_ = DetectLanguage(FilePath());
            RefreshLanguage();
            Sci(SCI_SETSAVEPOINT);
            UpdateTitle();
            UpdateMenu();
            UpdateStatus();
            return true;
        }
        if (saved.status == SaveStatus::failed) {
            Error(saved.error);
            return false;
        }
        const bool canReload = document_.Current().SameFile(destination);
        switch (static_cast<ConflictChoice>(AskSaveConflict(Owner(), destination, saved.snapshot.status, canReload))) {
        case ConflictChoice::reload:
            Open(DocumentPath::Inspect(FilePath()), document_.CurrentOptions(), true);
            return false;
        case ConflictChoice::saveAs:
            destination = chooseDestination();
            confirmed.reset();
            break;
        case ConflictChoice::overwrite:
            destination.snapshot = saved.snapshot;
            confirmed = saved.snapshot;
            break;
        default:
            return false;
        }
    }
    return false;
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

void Editor::ShowFind(bool show, bool useSelection, bool replacing) {
    if (show && useSelection && (!findVisible_ || GetFocus() == editor_)) {
        const auto selection = SelectedFindText();
        if (!selection.empty())
            SetWindowTextW(queryBox_, selection.c_str());
    }
    findVisible_ = show;
    replaceVisible_ = show && replacing;
    for (const auto control : {findLabel_, queryBox_, caseBox_, previousButton_,
                              nextButton_, countButton_, closeButton_})
        ShowWindow(control, show ? SW_SHOW : SW_HIDE);
    for (const auto control : {replacementLabel_, replacementBox_, replaceButton_, replaceAllButton_})
        ShowWindow(control, replaceVisible_ ? SW_SHOW : SW_HIDE);
    Layout();
    if (show) {
        SetFocus(queryBox_);
        SendMessageW(queryBox_, EM_SETSEL, 0, -1);
    } else {
        SetFocus(editor_);
    }
}

void Editor::ReplaceMatches(bool all) {
    if (!replaceVisible_ || query_.empty() || loading_.valid() || Sci(SCI_GETREADONLY))
        return;
    StopCount();
    StopFind();
    const Position length = Sci(SCI_GETLENGTH);
    const Position anchor = Sci(SCI_GETANCHOR), caret = Sci(SCI_GETCURRENTPOS);
    Position newAnchor = anchor, newCaret = caret;
    Position start = 0, end = length;
    std::uint64_t count = 0;
    std::string output;
    try {
        wchar_t text[maxFindTextLength + 1]{};
        const auto size = GetWindowTextW(replacementBox_, text, static_cast<int>(std::size(text)));
        const auto replacement = ToUtf8({text, static_cast<std::size_t>(size)});
        if (all) {
            const auto bytes = reinterpret_cast<const char*>(Sci(SCI_GETCHARACTERPOINTER));
            if (!bytes)
                return;
            Position cursor = 0;
            while (cursor < length) {
                const auto match = Find(cursor, length);
                if (match < 0)
                    break;
                output.append(bytes + cursor, match - cursor);
                output += replacement;
                cursor = Sci(SCI_GETTARGETEND);
                const auto newEnd = static_cast<Position>(output.size());
                const auto track = [match, cursor, newEnd](Position original, Position& updated) {
                    if (original >= cursor)
                        updated = newEnd + (original - cursor);
                    else if (original > match)
                        updated = newEnd;
                };
                track(anchor, newAnchor);
                track(caret, newCaret);
                ++count;
                if (output.size() >= std::numeric_limits<int>::max())
                    throw std::length_error("Replacement result too large");
            }
            if (count)
                output.append(bytes + cursor, length - cursor);
        } else {
            const auto selection = Sci(SCI_GETSELECTIONSTART);
            start = Find(selection, length);
            if (start < 0 && selection > 0)
                start = Find(0, length);
            if (start >= 0) {
                end = Sci(SCI_GETTARGETEND);
                output = replacement;
                count = 1;
            }
        }
        if (output.size() >= std::numeric_limits<int>::max())
            throw std::length_error("Replacement result too large");
    } catch (...) {
        Error(L"Could not prepare the replacement. The document was unchanged.");
        return;
    }
    if (count) {
        const auto line = Sci(SCI_GETFIRSTVISIBLELINE);
        Sci(SCI_BEGINUNDOACTION);
        Sci(SCI_SETTARGETRANGE, start, end);
        Sci(SCI_SETSTATUS, SC_STATUS_OK);
        Sci(SCI_REPLACETARGETMINIMAL, output.size(), reinterpret_cast<LPARAM>(output.c_str()));
        Sci(SCI_ENDUNDOACTION);
        if (Sci(SCI_GETSTATUS) != SC_STATUS_OK) {
            Error(L"Could not apply the replacement.");
            return;
        }
        if (all) {
            Sci(SCI_SETSEL, newAnchor, newCaret);
            Sci(SCI_SETFIRSTVISIBLELINE, line);
        } else {
            const auto position = start + static_cast<Position>(output.size());
            Sci(SCI_SETSEL, position, position);
        }
        SetFocus(editor_);
    }
    searchStatus_ = count == 0 ? L"No matches" : count == 1 ? L"Replaced 1 match" :
                    L"Replaced " + std::to_wstring(count) + L" matches";
    UpdateStatus();
    QueueHighlight();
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
    RECT area{};
    GetClientRect(editor_, &area);
    const auto margin = static_cast<int>(Sci(SCI_GETMARGINWIDTHN, 0) + Sci(SCI_GETMARGINLEFT));
    const auto deadline = Clock::now() + 12ms;
    int matches = 0;
    const auto highlightRange = [&](Position from, Position to) {
        to = std::min(to, from + searchBlock);
        while (from >= 0 && from < to && matches < 4096 && Clock::now() < deadline) {
            const auto match = Find(from, to, true);
            if (match < 0)
                break;
            from = Sci(SCI_GETTARGETEND);
            Sci(SCI_INDICATORFILLRANGE, match, from - match);
            highlighted_ = true;
            ++matches;
        }
    };
    const auto first = Sci(SCI_GETFIRSTVISIBLELINE);
    const auto visible = Sci(SCI_LINESONSCREEN);
    const auto lineCount = Sci(SCI_GETLINECOUNT);
    if (Sci(SCI_GETWRAPMODE) != SC_WRAP_NONE) {
        const auto from = Sci(SCI_POSITIONFROMPOINT, margin, 0);
        const auto lastLine = Sci(SCI_DOCLINEFROMVISIBLE, first + visible);
        const auto last = lastLine >= lineCount - 1 ? length : Sci(SCI_POSITIONFROMLINE, lastLine + 1);
        const auto to = Sci(SCI_POSITIONFROMPOINT, area.right - 1, area.bottom - 1);
        highlightRange(from, to > from ? to : last);
        return;
    }
    const auto after = std::min(lineCount, first + visible + 1);
    const auto start = Sci(SCI_POSITIONFROMLINE, first);
    const auto end = after == lineCount ? length : Sci(SCI_POSITIONFROMLINE, after);
    if (start < 0 || end <= start)
        return;
    const auto lineHeight = std::max<LRESULT>(1, Sci(SCI_TEXTHEIGHT, 0));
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
        highlightRange(from, to);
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
    if (DialogBoxParamW(instance, MAKEINTRESOURCEW(2), Owner(), LineDialogProc,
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
    if (index < 0 || static_cast<std::uint64_t>(index) >= PageCount())
        return;
    if (binarySize_) {
        std::string text;
        if (!ReadHexPage(FilePath(), static_cast<std::uint64_t>(index) * binaryPageSize, text)) {
            if (IsWindowVisible(window))
                Error(L"Could not read this page of the binary file.");
            else
                loadError_ = L"Could not read this page of the binary file.";
            return;
        }
        StopCount();
        StopFind();
        searchStatus_.clear();
        sectionIndex_ = index;
        PutReadOnlyPage(text);
        return;
    }
    const auto length = Doc(SCI_GETLENGTH);
    const auto align = [&](Position boundary) {
        return boundary > 0 && boundary < length ? Doc(SCI_POSITIONAFTER, boundary - 1) : boundary;
    };
    sectionIndex_ = index;
    segmentStart_ = align(index * sectionSize);
    segmentEnd_ = std::max(through, align(std::min(length, (index + 1) * sectionSize)));
    const auto span = segmentEnd_ - segmentStart_;
    const auto bytes = reinterpret_cast<const char*>(Doc(SCI_GETRANGEPOINTER, segmentStart_, span));
    PutReadOnlyPage(bytes ? std::string_view(bytes, span) : std::string_view{});
}

std::uint64_t Editor::PageCount() const {
    if (binarySize_)
        return *binarySize_ ? (*binarySize_ - 1) / binaryPageSize + 1 : 1;
    return storage_ ? (Doc(SCI_GETLENGTH) - 1) / sectionSize + 1 : 0;
}

void Editor::PutReadOnlyPage(std::string_view bytes) {
    SendMessageW(editor_, WM_SETREDRAW, FALSE, 0);
    Sci(SCI_SETMODEVENTMASK, 0);
    Sci(SCI_SETREADONLY, 0);
    Sci(SCI_SETUNDOCOLLECTION, 0);
    Sci(SCI_CLEARALL);
    if (!bytes.empty())
        Sci(SCI_ADDTEXT, bytes.size(), reinterpret_cast<LPARAM>(bytes.data()));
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
    if (binarySize_) {
        ShowSection(end ? static_cast<Position>(PageCount() - 1) : 0);
        Sci(end ? SCI_DOCUMENTEND : SCI_DOCUMENTSTART);
    } else if (storage_) {
        const auto position = end ? Doc(SCI_GETLENGTH) : 0;
        ShowRange(position, position);
    } else {
        Sci(end ? SCI_DOCUMENTEND : SCI_DOCUMENTSTART);
    }
}

void Editor::CommandReceived(WORD command) {
    if (command >= firstReopenEncoding && command < firstReopenEncoding + std::size(openEncodings)) {
        const auto& file = document_.FailedPath().empty() ? FilePath() : document_.FailedPath();
        Open(DocumentPath::Inspect(file), OpenOptions{openEncodings[command - firstReopenEncoding]});
        return;
    }
    switch (command) {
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
    case showReplace:
        if (!loading_.valid() && !Sci(SCI_GETREADONLY))
            ShowFind(true, true, true);
        break;
    case replaceOne: ReplaceMatches(false); break;
    case replaceAll: ReplaceMatches(true); break;
    case hideFind: ShowFind(false); break;
    case findNext: NavigateMatch(true); break;
    case findPrevious: NavigateMatch(false); break;
    case goToLine: GoToLine(); break;
    case previousSection: ShowSection(sectionIndex_ - 1); break;
    case nextSection: ShowSection(sectionIndex_ + 1); break;
    case documentStart: JumpDocument(false); break;
    case documentEnd: JumpDocument(true); break;
    case toggleSyntax:
        if (!loading_.valid() && !storage_ && !binarySize_ && language_ != Language::plain) {
            syntaxOverride_ = !syntaxEnabled_;
            RefreshLanguage();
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
    case WM_SYSCOLORCHANGE:
        if (editor_)
            ApplySyntax(editor_, syntaxEnabled_ ? language_ : Language::plain);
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
                if (!storage_ && !binarySize_)
                    SetTimer(window, languageTimer, 150, nullptr);
            }
            break;
        case SCN_SAVEPOINTLEFT:
        case SCN_SAVEPOINTREACHED:
            UpdateTitle();
            break;
        }
        return 0;
    }
    case WM_TIMER:
        if (wParam == loadTimer && loading_.valid())
            FinishOpen();
        else if (wParam == formatTimer && formatting_.valid())
            FinishFormat();
        else if (wParam == highlightTimer) {
            KillTimer(window, highlightTimer);
            Highlight();
        } else if (wParam == languageTimer) {
            RefreshLanguage();
        } else if (wParam == countTimer && counting_) {
            CountStep();
        } else if (wParam == findTimer && finding_) {
            FindStep();
        }
        return 0;
    case WM_DROPFILES:
        SendMessageW(Owner(), message, wParam, lParam);
        return 0;
    case WM_CLOSE: Close(); return 0;
    case WM_DPICHANGED_AFTERPARENT: UpdateDpi(); return 0;
    case WM_DESTROY:
        stopLoading_.request_stop();
        stopFormatting_.request_stop();
        if (uiFont_)
            DeleteObject(uiFont_);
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
    if (message == WM_NCDESTROY && app) {
        const auto owner = GetParent(window);
        const bool owned = app->owned;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        const auto result = DefWindowProcW(window, message, wParam, lParam);
        if (owned) {
            delete app;
            PostMessageW(owner, editorTabClosed, reinterpret_cast<WPARAM>(window), 0);
        }
        return result;
    }
    return app ? app->Dispatch(message, wParam, lParam) : DefWindowProcW(window, message, wParam, lParam);
}
}

namespace {
Editor* TabController(HWND tab) {
    return tab ? reinterpret_cast<Editor*>(GetWindowLongPtrW(tab, GWLP_USERDATA)) : nullptr;
}
}

bool RegisterEditorTab(HINSTANCE instance) {
    const WNDCLASSW definition{CS_HREDRAW | CS_VREDRAW, WindowProc, 0, 0, instance, nullptr,
                              LoadCursorW(nullptr, IDC_ARROW),
                              reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1), nullptr, windowClass};
    return RegisterClassW(&definition) != 0;
}

HWND CreateEditorTab(HWND parent, HINSTANCE instance, const EditorSettings& settings) {
    auto editor = std::make_unique<Editor>();
    editor->instance = instance;
    const auto window = CreateWindowW(windowClass, L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                                      0, 0, 0, 0, parent, nullptr, instance, editor.get());
    if (window) {
        editor->owned = true;
        editor.release()->ApplySettings(settings);
    }
    return window;
}

void OpenInEditorTab(HWND tab, const DocumentPath& file, OpenOptions options) {
    if (const auto editor = TabController(tab))
        editor->Open(file, options);
}

bool EditorTabMatchesFile(HWND tab, const DocumentPath& file) {
    const auto editor = TabController(tab);
    return editor && editor->MatchesFile(file);
}

void ApplyEditorTabSettings(HWND tab, const EditorSettings& settings) {
    if (const auto editor = TabController(tab))
        editor->ApplySettings(settings);
}

void ActivateEditorTab(HWND tab) {
    if (const auto editor = TabController(tab))
        editor->Activate();
}

bool EditorTabIsEmpty(HWND tab) {
    const auto editor = TabController(tab);
    return editor && editor->IsEmpty();
}

bool ConfirmEditorTabClose(HWND tab) {
    const auto editor = TabController(tab);
    return !editor || editor->ConfirmClose();
}

bool NavigateEditorTab(HWND tab, const MSG& message) {
    const auto editor = TabController(tab);
    return editor && editor->NavigateFindControls(message);
}
