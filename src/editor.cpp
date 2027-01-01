#include "icon_manager.h"
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <windowsx.h>
#include <imm.h>
#include <format>
#include <memory>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <future>
#include <limits>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include "ILoader.h"
#include "Scintilla.h"
#include "document_format.h"
#include "scratch_text.h"
#include "binary_view.h"
#include "background_writer.h"
#include "editor_tab.h"
#include "compare_window.h"
#include "file_search.h"
#include "text_link.h"
#include "navigation_history.h"
#include "markdown_preview.h"
#include "markdown_pdf.h"
#include "bookmarks.h"
#include "line_edit.h"
#include "log_analysis.h"
#include "file_monitor.h"
#include "editor_fonts.h"
#include "utf8_unit.h"
#include "match_list.h"
#include "multiline_regex.h"
#include "scroll_range.h"
#include "search_matches.h"
#include "replacement_plan.h"
#include "localization.h"
#include "portable.h"
#include "print_document.h"
#include "resource.h"
#include "search_pattern.h"
#include "syntax.h"
#include "text_io.h"
#include "undo_grouping.h"

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Position = Sci_Position;
using Path = std::filesystem::path;
constexpr wchar_t windowClass[] = L"FEditor.EditorTab";
constexpr wchar_t findWindowClass[] = L"FEditor.FindWindow";
constexpr UINT saveProgress = WM_APP + 71;
constexpr UINT formatProgress = WM_APP + 74;
constexpr UINT findWindowLayout = WM_APP + 70;
constexpr UINT refreshEditedLanguage = WM_APP + 73;

LRESULT CALLBACK FindWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE)
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LPARAM>(
            reinterpret_cast<const CREATESTRUCTW*>(lParam)->lpCreateParams));
    const auto tab = reinterpret_cast<HWND>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_COMMAND)
        return SendMessageW(tab, message, wParam, lParam);
    if (message == WM_CLOSE)
        return SendMessageW(tab, WM_COMMAND, hideFind, 0);
    if (message == WM_KEYDOWN && wParam == VK_ESCAPE)
        return SendMessageW(tab, WM_COMMAND, hideFind, 0);
    if (message == WM_DPICHANGED) {
        const auto& frame = *reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(hwnd, nullptr, frame.left, frame.top, frame.right - frame.left, frame.bottom - frame.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (message == WM_DPICHANGED || message == WM_SIZE)
        PostMessageW(tab, findWindowLayout, 0, 0);
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

constexpr UINT_PTR loadTimer = 1, highlightTimer = 2, countTimer = 3, findTimer = 4;
constexpr UINT_PTR formatTimer = 5;
constexpr UINT_PTR replaceTimer = 7, binarySearchTimer = 8;
constexpr UINT_PTR viewportTimer = 9, binaryIndexTimer = 10, bookmarkTimer = 11;
constexpr UINT_PTR fileTimer = 12, logStyleTimer = 13, headingTimer = 15, linkHintTimer = 16;
constexpr UINT_PTR linkPaintTimer = 17;
constexpr int matchIndicator = 8, linkColor = 9, linkUnderline = 10;
constexpr int viewportEolStyle = 254;
constexpr int viewportChineseStyle = 255;
constexpr int eolHistoryToken = 0x100;
constexpr int bulkHistoryToken = 0x200;
constexpr Position automaticHighlightLimit = 16 * 1024 * 1024;
constexpr Position longLineHighlightLimit = 256 * 1024;
constexpr std::size_t sectionedLineThreshold = 1024 * 1024;
constexpr std::size_t sectionedDocumentThreshold = 8 * 1024 * 1024;
constexpr std::size_t sectionedLineCount = 100'000;
constexpr Position maxViewportRowBytes = 8192;
constexpr Position searchBlock = 64 * 1024;
constexpr int compactFindWidth = 530;
constexpr int FindPanelHeight(bool narrow, bool replace) {
    return 153 + (narrow ? 91 : 0) + (replace ? 32 : 0);
}
constexpr int maxFindTextLength = 1024;
constexpr Position languageSampleSize = 8192;

struct LineDialog {
    std::uint64_t current;
    std::uint64_t last;
    bool byteOffset = false;
    std::uint64_t result = 0, column = 1;
};

struct ReplaceProgress {
    Position limit;
    Position cursor;
    Position first = -1;
    Position last = 0;
    std::uint64_t count = 0;
    std::string replacement;
    std::string output;
    ReplacementPlan plan;
};

struct FindProgress {
    Position cursor = 0;
    bool forward = true;
    bool wrapped = false;
    bool firstSlice = true;
};

struct ViewportLine {
    Position begin, end, local;
    std::size_t number;
    const char* eol;
};

bool LogExtension(const Path& file) {
    const auto ext = file.extension().wstring();
    return !_wcsicmp(ext.c_str(), L".log") || !_wcsicmp(ext.c_str(), L".trace") || !_wcsicmp(ext.c_str(), L".out");
}

std::wstring DisplayBytes(std::uint64_t bytes) {
    if (bytes >= 1024ull * 1024 * 1024)
        return std::format(L"{:.1f} GiB", bytes / (1024.0 * 1024 * 1024));
    if (bytes >= 1024 * 1024)
        return std::format(L"{:.1f} MiB", bytes / (1024.0 * 1024));
    if (bytes >= 1024)
        return std::format(L"{:.1f} KiB", bytes / 1024.0);
    return std::format(L"{} B", bytes);
}

bool CopyUnicode(HWND owner, const std::wstring& text) {
    const auto size = (text.size() + 1) * sizeof(wchar_t);
    const auto memory = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!memory)
        return false;
    const auto buffer = GlobalLock(memory);
    if (!buffer) {
        GlobalFree(memory);
        return false;
    }
    std::memcpy(buffer, text.c_str(), size);
    GlobalUnlock(memory);
    bool copied = false;
    if (OpenClipboard(owner)) {
        copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory);
        CloseClipboard();
    }
    if (!copied)
        GlobalFree(memory);
    return copied;
}

class UndoTransaction {
public:
    explicit UndoTransaction(HWND control) : control_(control) { SendMessageW(control_, SCI_BEGINUNDOACTION, 0, 0); }
    ~UndoTransaction() { SendMessageW(control_, SCI_ENDUNDOACTION, 0, 0); }
    UndoTransaction(const UndoTransaction&) = delete;
    UndoTransaction& operator=(const UndoTransaction&) = delete;

private:
    HWND control_;
};

INT_PTR CALLBACK LineDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        auto& line = *reinterpret_cast<LineDialog*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        SetWindowTextW(dialog, line.byteOffset ? Tr(L"Go to Byte Offset") : Tr(L"Go to Line"));
        SetDlgItemTextW(dialog, 101, line.byteOffset ? Tr(L"Offset (decimal or 0x):") : Tr(L"Line or line,column"));
        SetDlgItemTextW(dialog, IDOK, Tr(L"Go"));
        SetDlgItemTextW(dialog, IDCANCEL, Tr(L"Cancel"));
        const auto current = line.byteOffset ? std::format(L"0x{:X}", line.current) : std::to_wstring(line.current);
        SetDlgItemTextW(dialog, 100, current.c_str());
        SendDlgItemMessageW(dialog, 100, EM_SETLIMITTEXT, 30, 0);
        SendDlgItemMessageW(dialog, 100, EM_SETSEL, 0, -1);
        return TRUE;
    }
    if (message != WM_COMMAND)
        return FALSE;
    if (LOWORD(wParam) == IDOK) {
        auto& line = *reinterpret_cast<LineDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
        wchar_t text[32]{};
        GetDlgItemTextW(dialog, 100, text, 32);
        std::wstring_view input(text);
        std::optional<std::uint64_t> column = 1;
        if (!line.byteOffset) {
            const auto split = input.find_first_of(L",:，");
            if (split != input.npos) {
                column = ParseByteOffset(input.substr(split + 1));
                input = input.substr(0, split);
            }
        }
        const auto value = ParseByteOffset(input);
        if (!column || !*column || *column > INT_MAX || !value || *value < (line.byteOffset ? 0u : 1u) || *value > line.last) {
            const auto hint = line.byteOffset ? TrFormat(L"Offset: 0–0x{:X}.", line.last) :
                TrFormat(L"Line number: 1–{}.", line.last);
            MessageBoxW(dialog, hint.c_str(), L"FEditor", MB_OK | MB_ICONINFORMATION);
            return TRUE;
        }
        line.column = *column;
        line.result = *value;
        EndDialog(dialog, IDOK);
        return TRUE;
    }
    if (LOWORD(wParam) == IDCANCEL) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

// Unique within this UI thread. Each workspace uses a separate journal namespace.
std::uint64_t nextDraftId = 0;

class Editor {
public:
    HWND window = nullptr;
    HINSTANCE instance = nullptr;

    LRESULT Dispatch(UINT message, WPARAM wParam, LPARAM lParam);
    void Open(DocumentPath file, OpenOptions options = {}, bool discardConfirmed = false);
    bool MatchesFile(const DocumentPath& file) const {
        return document_.Matches(file) || (saving_.Running() && savingTo_.SameFile(file));
    }
    bool FlushSave() { return !saving_.Running() || FinishSave(true); }
    SessionTab Session() const;
    SearchBuffer SearchInput() const;
    RevealResult RevealHit(const FileHit& hit);
    std::wstring SearchSelection() { return !loading_.valid() && !binarySize_ ? SelectedFindText() : std::wstring{}; }
    RecoveryDraft CaptureDraft(const SessionStore& store);
    void RestoreView(ViewPosition view);
    void DraftWarning(bool failed) { draftWarning_ = failed; UpdateStatus(); }
    bool RestoreDraft(RecoveryDraft draft, const TextSource* results = nullptr);
    void SetLanguage(std::optional<Language> language);
    void UseSearch(SearchHistoryEntry entry);
    void UpdateHistoryMenu();
    void Relocalize();
    LRESULT EditorInput(HWND control, UINT message, WPARAM wParam, LPARAM lParam);
    void ApplySettings(const EditorSettings& settings);
    void InitializeDocument(const EditorSettings& settings) {
        const auto encoding = settings.newEncoding;
        document_.SetDraftEncoding(encoding, encoding == Encoding::utf8Bom || encoding == Encoding::utf16LE ||
                                             encoding == Encoding::utf16BE);
        indentWidth_ = settings.indentWidth;
        spaces_ = settings.spaces;
        Sci(SCI_SETEOLMODE, settings.newEol);
        ApplySettings(settings);
        RefreshLanguage(true);
    }
    void WorkspaceChanged();
    void Activate();
    bool IsEmpty() const;
    bool Dirty() const { return recovered_ || Doc(SCI_GETMODIFY) != 0; }
    unsigned UntitledNumber() const { return untitledNumber_; }
    void SetUntitledNumber(unsigned number) { untitledNumber_ = number; UpdateTitle(); }
    bool ConfirmClose();
    bool SaveChanges() { return !Dirty() || saving_.Running() || Save(false); }
    bool owned = false;
    bool NavigateControls(const MSG& message);
    void InsertSearchText(HWND field, std::wstring_view text);
    void RejectSearchInput(HWND field);

private:
    HWND editor_ = nullptr;
    HWND storage_ = nullptr;
    HWND verticalBar_ = nullptr, horizontalBar_ = nullptr;
    HWND status_ = nullptr;
    std::wstring linkHint_;
    HWND linkControl_ = nullptr;
    void LinkHint(HWND control, std::wstring text);
    std::array<std::wstring, 4> statusText_{};
    HWND queryBox_ = nullptr;
    bool invalidFind_ = false, invalidReplacement_ = false;
    HWND findHost_ = nullptr, resultButton_ = nullptr, findStatus_ = nullptr;
    HWND findLabel_ = nullptr;
    HWND caseBox_ = nullptr;
    HWND wholeWordBox_ = nullptr, modeLabel_ = nullptr, modeBox_ = nullptr, selectionBox_ = nullptr, hexBox_ = nullptr;
    HWND escapesBox_ = nullptr;
    HWND historyButton_ = nullptr, expandReplaceButton_ = nullptr;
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
    BackgroundWriter<FormatResult> formatting_;
    std::stop_source stopFormatting_;
    DocumentFile document_;
    LogCursor logCursor_;
    std::future<FileUpdate> fileCheck_;
    std::uint64_t monitorGeneration_ = 0, checkGeneration_ = 0;
    DiskChange external_ = DiskChange::unchanged;
    bool reloadEnabled_ = false, following_ = false, appending_ = false, automaticOpen_ = false;
    bool resumeEnd_ = false, logColors_ = false;
    std::optional<bool> logOverride_;
    bool AtBottom() const;
    void PollFile();
    void StopMonitoring();
    void ApplyFileUpdate(FileUpdate update);
    void LogPalette();
    void PaintVisibleLog();
    void QueueLogPaint();
    struct SaveOutcome { SaveResult result; DocumentFile document; bool copy = false; };
    BackgroundWriter<SaveOutcome> saving_;
    DocumentPath savingTo_;
    std::optional<Encoding> savingEncoding_;
    std::shared_ptr<std::uint64_t> revision_ = std::make_shared<std::uint64_t>(0);
    TextSource Source() const;
    const std::uint64_t documentId_ = ++nextDraftId;
    DraftBase draftBase_;
    bool draftWarning_ = false;
    std::optional<ViewPosition> pendingView_;
    std::optional<ViewportRows::Location> restoreAnchor_;
    bool reverseSelection_ = false;
    ViewPosition View() const;
    NavigationHistory navigation_;
    void RememberJump();
    void NavigateHistory(bool back);
    void JumpRange(Position start, Position end) {
        RememberJump();
        ShowRange(start, end);
    }
    void StatusClick(int part);
    bool FollowLink(bool preview, bool click, LPARAM point);
    using LinkSpan = std::pair<Position, Position>;
    std::vector<LinkSpan> linkSpans_;
    bool linksQueued_ = false, linksDirty_ = true;
    void QueueLinks(bool reset = false);
    void PaintLinks();
    std::wstring LinkText(Position from, Position to) const;
    struct HeadingSearch {
        std::wstring key;
        TextSource source;
        MarkdownFence fence;
        std::string line;
        std::size_t start = 0, offset = 0;
    };
    std::optional<HeadingSearch> headingSearch_;
    void HeadingStep();
    void Changed(const SCNotification& change);
    void ShiftBookmarks(const SCNotification& change);
    bool AttachDocument(LoadResult result, RecoveryDraft* draft);
    bool FinishSave(bool wait);
    void CompareDisk(const Path& path, bool modal);
    bool StartSave(DocumentPath destination, std::optional<Encoding> conversion,
                   std::optional<FileSnapshot> confirmed = {}, std::optional<FormatResult> copy = {});
    unsigned untitledNumber_ = 1;
    bool recovered_ = false;
    Path recoveredSource_;
    bool findVisible_ = false;
    bool replaceVisible_ = false;
    bool highlighted_ = false;
    bool syntaxEnabled_ = false;
    Language folding_ = Language::plain;
    void Fold(Command command);
    void Reveal(Position start, Position end);
    bool automaticSyntax_ = true;
    bool languageQueued_ = false;
    std::optional<bool> syntaxOverride_;
    std::optional<Language> languageOverride_;
    Language extensionLanguage_ = Language::plain;
    Language language_ = Language::plain;
    std::optional<std::uint64_t> binarySize_;
    std::wstring loadError_;
    EditorSettings settings_;
    bool spaces_ = false, readOnly_ = false;
    int indentWidth_ = jsonIndentWidth;
    bool closing_ = false;
    bool counting_ = false;
    Position countPosition_ = 0;

    bool matchIndexReady_ = false, matchWrapped_ = false;
    std::optional<Position> rankedMatch_;
    struct IndexedNavigation { Position boundary; bool forward; };
    std::optional<IndexedNavigation> pendingPatternNavigation_;
    std::shared_ptr<SearchMatches> matches_;
    std::future<PatternScanState> patternWorker_;
    std::stop_source stopPattern_;
    std::uint64_t highlightedPatternCount_ = 0;
    bool highlightQueued_ = false;
    MatchListWindow matchList_{
        [this](std::uint64_t row) { return MatchExcerpt(row); },
        [this](std::uint64_t row) { JumpToMatch(row); },
        [this](std::size_t line) { RevealLine(line); }};
    MatchListWindow filter_{{}, {}, [this](std::size_t line) { RevealLine(line); }};
    void RevealLine(std::size_t line) {
        const auto pos = Doc(SCI_POSITIONFROMLINE, line);
        JumpRange(pos, pos);
        SetFocus(editor_);
    }
    std::string query_;
    SearchMode searchMode_ = SearchMode::literal;
    MultilineRegex multilineRegex_;
    std::optional<RegexMatch> regexMatch_;
    int searchFlags_ = SCFIND_NONE;
    bool regexSearchFailed_ = false;
    std::wstring searchStatus_, displayedFindStatus_;
    std::wstring formatStatus_;
    std::optional<FindProgress> finding_;
    std::optional<ReplaceProgress> replacing_;
    std::optional<std::pair<Position, Position>> searchScope_;
    std::optional<Position> emptyMatch_;
    std::optional<std::pair<Position, Position>> lastSearchSelection_;
    std::future<BinarySearchResult> binarySearch_;
    std::stop_source stopBinarySearch_;
    std::future<BinaryMatchIndex> binaryIndexing_;
    std::stop_source stopBinaryIndex_;
    std::optional<BinaryMatchIndex> binaryIndex_;
    std::size_t binaryMatchLength_ = 0;
    std::optional<std::uint64_t> binaryMatch_;
    std::uint64_t renderedHexRow_ = 0;
    std::shared_ptr<TextViewportIndex> viewport_;
    TextViewportIndex::Read viewportRead_ = [this](std::size_t start, std::size_t size) {
        const auto bytes = size ? reinterpret_cast<const char*>(Doc(SCI_GETRANGEPOINTER, start, size)) : nullptr;
        return bytes ? std::string_view(bytes, size) : std::string_view{};
    };
    ViewportRows viewportRows_;
    std::future<ViewportRows> viewportReflow_;
    std::shared_ptr<const TextViewportIndex> reflowSource_;
    std::vector<ViewportLine> displayed_;
    std::uint64_t topRow_ = 0, leftColumn_ = 0;
    int rowsOnScreen_ = 1, columnsOnScreen_ = 1;
    int wheelY_ = 0, wheelX_ = 0;
    bool paintingViewport_ = false;
    bool bulkEdit_ = false, convertingEol_ = false, rebuildIndex_ = false;
    bool viewportDirty_ = false;
    std::optional<std::pair<Position, Position>> viewportSelection_;
    std::pair<Position, Position> projectedSelection_{};
    struct EditedLines { std::size_t first, last; Position begin, end; };
    std::optional<EditedLines> editedLines_;
    wchar_t pendingHighSurrogate_ = 0;
    HFONT uiFont_ = nullptr;
    int marginDigits_ = 0;
    UndoGrouping undoGrouping_;
    Position typingCaret_ = 0;
    bool imeComposing_ = false;

    LRESULT Sci(UINT message, WPARAM wParam = 0, LPARAM lParam = 0) const {
        return SendMessageW(editor_, message, wParam, lParam);
    }
    LRESULT Doc(UINT message, WPARAM wParam = 0, LPARAM lParam = 0) const {
        return SendMessageW(storage_ ? storage_ : editor_, message, wParam, lParam);
    }
    bool CreateControls();
    void UpdateDpi();
    void Layout();
    void SyncFindHost();
    void LayoutFind(RECT area, UINT dpi);
    void UpdateStatus();
    void UpdateTitle();
    std::wstring UntitledName() const;
    void UpdateMargin();
    void UpdateMenu();
    void BreakTyping();
    void ConfigureDocument();
    void CommandReceived(WORD command);
    Bookmarks bookmarks_, pendingMarks_;
    std::optional<std::size_t> marking_;
    void BookmarkCommand(WORD command, Position position);
    void MarkStep();
    void ProjectBookmarks();
    void ShowFileInformation();
    PrintContent CapturePrintContent(std::wstring title, bool selectionOnly);
    void FinishOpen();
    void BeginFormat();
    void FinishFormat();
    void InvalidateFormat();
    std::unique_ptr<MarkdownPreview> preview_;
    int previewSplit_ = 500;
    bool previewEnabled_ = false;
    bool previewManual_ = false;
    std::optional<std::uint64_t> previewScrollRow_;
    void ShowPreview(bool show);
    bool CanExportPdf() const {
        return !loading_.valid() && !saving_.Running() && !binarySize_ && (preview_ || language_ == Language::markdown) &&
               document_.TextEncoding() != Encoding::mixedUtf8 && Doc(SCI_GETLENGTH);
    }
    MarkdownLocation MarkdownTop() const;
    void ScrollFromPreview();
    void FollowEditor();
    HWND syntaxBuffer_ = nullptr;
    void ConfigureSyntax();
    void StyleViewport(std::vector<char>& styles);
    void RefreshLanguage(bool force = false);
    bool FormatAvailable() const;
    bool Save(bool as, std::optional<Encoding> conversion = {});
    void ConvertEol(int mode);
    bool FileInOtherTab(const DocumentPath& file) const;
    bool ConfirmDiscard();
    bool Close();
    Path ChoosePath(bool save, const Path& suggestion = {});
    void Error(const std::wstring& text) const;
    void ShowFind(bool show, bool useSelection = false, bool replacing = false);
    void ReplaceMatches(bool all);
    void ReplaceStep();
    void StopReplace();
    void ApplyReplacement(Position start, Position end, std::string_view text, std::uint64_t count, bool all,
                          ReplacementPlan* plan = nullptr);
    std::string ExpandReplacement(std::string_view replacement);
    void UpdateSearchControls();
    void ToggleSearchScope();
    bool Checked(HWND box) const { return SendMessageW(box, BM_GETCHECK, 0, 0) == BST_CHECKED; }
    bool PatternSearch() const { return searchMode_ != SearchMode::literal; }
    bool MultilineSearch() const { return searchMode_ == SearchMode::regex; }
    std::wstring ReadSearchField(HWND field) const;
    std::wstring_view SearchEol() const;
    std::pair<Position, Position> Selection();
    std::pair<Position, Position> SearchRange() const;
    Position SearchEdge(Position cursor, Position limit, bool forward);
    Position FindForwardSlice(Position cursor, Position limit, Position& edge);
    Position AfterMatch(Position start, Position end, Position limit) const;
    void StartBinarySearch(bool backwards, bool countAll);
    void FinishBinarySearch();
    void BeginBinaryIndex(std::string pattern, bool exact);
    void FinishBinaryIndex();
    void UpdateBinaryMatchStatus();
    std::uint64_t BinaryCaret() const;
    void GoToByte(std::uint64_t offset, std::size_t length = 1);
    std::wstring SelectedFindText();
    void QueryChanged();
    void QueueHighlight();
    void ClearSearchHighlight();
    void RecordSearch();
    void PickSearch();
    void Highlight();
    Position Find(Position start, Position end, bool visible = false, Position* resume = nullptr);
    bool ReportRegexFailure();
    void NavigateMatch(bool forward);
    void FindStep();
    void StopFind();
    void StopCount();
    void BeginMatchScan();
    void ResetMatchIndex();
    void UpdateMatchStatus();
    void NavigateIndexedPattern();
    std::wstring MatchExcerpt(std::uint64_t row) const;
    void JumpToMatch(std::uint64_t row);
    void PatternCountStep();
    void CountStep();
    Position MatchCountAdvance(Position start, Position end, Position limit) const;
    void GoToLine();
    void ShowRange(Position start, Position end, bool reverse = false);
    void RenderHexWindow();
    void UpdateScrollbars();
    void LeaveSectionedView();
    void PutReadOnlyPage(std::string_view bytes);
    void ResizeViewport();
    void UpdateViewport();
    void RenderViewport();
    void ScrollViewport(bool horizontal, int command);
    void MoveViewport(bool horizontal, std::int64_t amount);
    std::uint64_t ScrollLimit(bool horizontal) const;
    Position SourcePosition(Position local) const;
    Position LocalPosition(Position source) const;
    std::uint64_t RowAtPosition(Position source) const;
    void CaptureViewportSelection();
    void CopyViewportSelection();
    void EditViewport(UINT message, WPARAM command = 0, std::string_view replacement = {});
    void ViewportModified(const SCNotification& notification);
    ViewPosition BeginViewportEdit(bool keepScope = false);
    void EndViewportEdit(std::optional<ViewPosition> view = {});
    void ReplaceViewport(ReplacementPlan& plan, bool all, bool bulk);
    bool ViewportInput(UINT message, WPARAM wParam, LPARAM lParam);
    HWND Owner() const { return GetParent(window); }
    const Path& FilePath() const { return document_.Current().path; }
    void JumpDocument(bool end);
};

LRESULT CALLBACK EditingSubclass(HWND control, UINT message, WPARAM wParam, LPARAM lParam,
                                 UINT_PTR id, DWORD_PTR context) {
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(control, EditingSubclass, id);
        return DefSubclassProc(control, message, wParam, lParam);
    }
    return reinterpret_cast<Editor*>(context)->EditorInput(control, message, wParam, lParam);
}

void Editor::BreakTyping() {
    if (undoGrouping_.Reset() && Sci(SCI_GETUNDOSEQUENCE) == 0) {
        const UndoTransaction boundary(editor_);
    }
}

void Editor::HeadingStep() {
    KillTimer(window, headingTimer);
    auto& job = *headingSearch_;
    const auto deadline = Clock::now() + 4ms;
    std::string block(65536, '\0');
    while (job.offset < job.source.size) {
        const auto size = std::min(block.size(), job.source.size - job.offset);
        if (loading_.valid() || !IsWindowVisible(window) ||
            !job.source.read(job.offset, std::span(block).first(size))) {
            headingSearch_.reset();
            return;
        }
        std::string_view chunk(block.data(), size);
        while (!chunk.empty()) {
            const auto eol = chunk.find_first_of("\r\n");
            const auto part = chunk.substr(0, eol);
            const auto bytes = part.size() + (eol != chunk.npos);
            job.line.append(part.substr(0, 8192 - job.line.size()));
            job.offset += bytes;
            if (eol != chunk.npos || job.offset == job.source.size) {
                auto title = std::string_view(job.line);
                const auto indent = title.find_first_not_of(' ');
                title.remove_prefix(indent <= 3 ? indent : 0);
                const auto hashes = title.find_first_not_of('#');
                if (!job.fence.Active() && hashes >= 1 && hashes <= 6 && job.line.size() < 8192 &&
                    (title[hashes] == ' ' || title[hashes] == '\t') && HeadingKey(ToWide(title.substr(hashes))) == job.key) {
                    const auto start = job.start;
                    headingSearch_.reset();
                    filter_.Close();
                    JumpRange(start, start);
                    SetFocus(editor_);
                    return;
                }
                job.line.clear();
                job.start = job.offset;
            }
            job.fence.Scan(chunk.substr(0, bytes));
            chunk.remove_prefix(bytes);
        }
        if (Clock::now() >= deadline && job.offset < job.source.size) {
            if (SetTimer(window, headingTimer, 1, nullptr))
                return;
            break;
        }
    }
    headingSearch_.reset();
    Error(Tr(L"Cannot open this link."));
}

void Editor::LinkHint(HWND control, std::wstring text) {
    if (linkHint_ == text && linkControl_ == control)
        return;
    linkControl_ = control;
    linkHint_ = std::move(text);
    if (!linkHint_.empty())
        SetTimer(window, linkHintTimer, 100, nullptr);
    else
        KillTimer(window, linkHintTimer);
    const auto label = linkHint_.empty() ? statusText_[0].c_str() : linkHint_.c_str();
    SendMessageW(status_, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(label));
    SendMessageW(status_, SB_SETTIPTEXTW, 0, reinterpret_cast<LPARAM>(label));
}

std::wstring Editor::LinkText(Position from, Position to) const {
    if (to <= from)
        return {};
    std::string bytes(to - from + 1, '\0');
    Sci_TextRangeFull range{{from, to}, bytes.data()};
    if (Doc(SCI_GETTEXTRANGEFULL, 0, reinterpret_cast<LPARAM>(&range)) != to - from)
        return {};
    bytes.pop_back();
    return ToWide(bytes);
}

void Editor::QueueLinks(bool reset) {
    linksDirty_ |= reset;
    if (!linksQueued_ && !binarySize_ && editor_)
        linksQueued_ = SetTimer(window, linkPaintTimer, 24, nullptr) != 0;
}

void Editor::PaintLinks() try {
    KillTimer(window, linkPaintTimer);
    linksQueued_ = false;
    if (!IsWindowVisible(window) || binarySize_ || loading_.valid())
        return;
    const auto directory = (recovered_ ? recoveredSource_ : FilePath()).parent_path();
    std::vector<LinkSpan> spans;
    Position budget = 256 * 1024;
    const auto scan = [&](Position begin, Position end) {
        if (budget <= 0 || begin >= end || spans.size() >= 2048)
            return;
        const auto line = Doc(SCI_LINEFROMPOSITION, begin);
        const auto first = Doc(SCI_POSITIONFROMLINE, line);
        const auto last = Doc(SCI_GETLINEENDPOSITION, line);
        const auto from = begin - first > 8192 ? Doc(SCI_POSITIONAFTER, begin - 8193) : first;
        const auto to = last - end > 8192 ? Doc(SCI_POSITIONBEFORE, end + 8193) : last;
        if (to <= from || to - from > 65536)
            return;
        budget -= to - from;
        const auto text = LinkText(from, to);
        // Convert sorted UTF-16 spans to Scintilla's UTF-8 byte offsets once.
        std::size_t index = 0;
        auto byte = from;
        const auto advance = [&](std::size_t pos) {
            if (pos > index)
                byte += WideCharToMultiByte(CP_UTF8, 0, text.data() + index,
                    static_cast<int>(pos - index), nullptr, 0, nullptr, nullptr);
            index = pos;
            return byte;
        };
        for (const auto& link : LinkRanges(text)) {
            if (spans.size() >= 2048)
                break;
            if ((!link.first && from != first) || (link.end == text.size() && to != last) ||
                !ResolveLink(link.target, directory))
                continue;
            auto a = std::max(begin, advance(link.first));
            auto b = std::min(end, advance(link.end));
            if (a < b) {
                if (viewport_) {
                    a = LocalPosition(a);
                    b = LocalPosition(b - 1) + 1;
                }
                spans.emplace_back(a, b);
            }
        }
    };
    if (viewport_) {
        for (size_t i = 0; i < displayed_.size();) {
            const auto start = displayed_[i].begin;
            auto end = displayed_[i++].end;
            while (i < displayed_.size() && displayed_[i].begin == end && displayed_[i].end - start < 32768)
                end = displayed_[i++].end;
            scan(start, end);
        }
    } else {
        const auto top = Sci(SCI_GETFIRSTVISIBLELINE);
        const auto rows = Sci(SCI_LINESONSCREEN);
        const auto height = Sci(SCI_TEXTHEIGHT, 0);
        RECT client{};
        GetClientRect(editor_, &client);
        const auto left = Sci(SCI_GETMARGINWIDTHN, 0) + Sci(SCI_GETMARGINWIDTHN, 1) +
                          Sci(SCI_GETMARGINWIDTHN, 2) + Sci(SCI_GETMARGINLEFT);
        for (Position row = 0; row <= rows && budget > 0; ++row) {
            const auto line = Sci(SCI_DOCLINEFROMVISIBLE, top + row);
            if (line < 0 || line >= Sci(SCI_GETLINECOUNT))
                break;
            auto start = Sci(SCI_POSITIONFROMLINE, line);
            auto end = Sci(SCI_GETLINEENDPOSITION, line);
            const auto lastRow = std::min(top + rows, Sci(SCI_VISIBLEFROMDOCLINE, line) + Sci(SCI_WRAPCOUNT, line) - 1);
            if (end - start > 16384) {
                start = Sci(SCI_POSITIONFROMPOINT, left, row * height);
                end = Sci(SCI_POSITIONFROMPOINT, client.right - 1, (lastRow - top) * height);
                if (start < 0 || end < start)
                    continue;
            }
            scan(start, end);
            row = std::max(row, lastRow - top);
        }
    }
    // Indicator changes themselves generate UI notifications. Do not redraw
    // unchanged ranges or interfere with the search indicator.
    if (!linksDirty_ && linkSpans_ == spans)
        return;
    const auto previous = Sci(SCI_GETINDICATORCURRENT);
    for (const auto indicator : {linkColor, linkUnderline}) {
        Sci(SCI_SETINDICATORCURRENT, indicator);
        if (!linkSpans_.empty())
            Sci(SCI_INDICATORCLEARRANGE, 0, Sci(SCI_GETLENGTH));
        for (const auto& [from, end] : spans)
            Sci(SCI_INDICATORFILLRANGE, from, end - from);
    }
    Sci(SCI_SETINDICATORCURRENT, previous);
    linkSpans_ = std::move(spans);
    linksDirty_ = false;
} catch (const std::exception&) {
    linksDirty_ = true;
}

bool Editor::FollowLink(bool preview, bool click, LPARAM point) try {
    const POINT pt{GET_X_LPARAM(point), GET_Y_LPARAM(point)};
    std::wstring destination;
    if (preview && preview_) {
        destination = preview_->LinkAt(pt);
    } else if (!preview) {
        const auto local = Sci(SCI_CHARPOSITIONFROMPOINTCLOSE, pt.x, pt.y);
        if (local < 0)
            return false;
        const auto at = SourcePosition(local);
        const auto line = Doc(SCI_LINEFROMPOSITION, at);
        const auto begin = Doc(SCI_POSITIONFROMLINE, line);
        const auto end = Doc(SCI_GETLINEENDPOSITION, line);
        if (at >= end)
            return false;
        const auto from = at - begin > 8192 ? Doc(SCI_POSITIONAFTER, at - 8193) : begin;
        const auto to = end - at > 8192 ? Doc(SCI_POSITIONBEFORE, at + 8193) : end;
        const auto text = LinkText(from, to);
        const auto offset = LinkText(from, at).size();
        for (const auto& range : LinkRanges(text)) {
            if (range.first <= offset && offset < range.end &&
                (from == begin || range.first) && (to == end || range.end < text.size())) {
                destination = range.target;
                break;
            }
        }
    }
    if (destination.empty())
        return false;
    const auto link = ResolveLink(destination, (recovered_ ? recoveredSource_ : FilePath()).parent_path());
    if (!link)
        return false;
    if (!click) {
        LinkHint(preview ? preview_->Pane() : editor_, link->destination);
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return true;
    }
    LinkHint(nullptr, {});
    bool opened = false;
    if (link->kind == LinkKind::external) {
        opened = reinterpret_cast<INT_PTR>(ShellExecuteW(Owner(), L"open", link->destination.c_str(),
                                                        nullptr, nullptr, SW_SHOWNORMAL)) > 32;
    } else if (link->kind == LinkKind::heading) {
        headingSearch_.emplace(HeadingSearch{link->destination, Source(), {}, {}});
        HeadingStep();
        return true;
    } else {
        const Path path(link->destination);
        std::error_code ec;
        if (std::filesystem::is_regular_file(path, ec))
            opened = SendMessageW(Owner(), editorOpenLocalLink, reinterpret_cast<WPARAM>(window),
                                  reinterpret_cast<LPARAM>(&path)) != 0;
    }
    if (!opened)
        Error(Tr(L"Cannot open this link."));
    return true;
} catch (...) {
    return false;
}

LRESULT Editor::EditorInput(HWND control, UINT message, WPARAM wParam, LPARAM lParam) {
    const auto next = [&] { return DefSubclassProc(control, message, wParam, lParam); };
    if (message == WM_IME_STARTCOMPOSITION) {
        BreakTyping();
        imeComposing_ = true;
    } else if (message == WM_IME_ENDCOMPOSITION) {
        imeComposing_ = false;
        BreakTyping();
    } else if (message == WM_KILLFOCUS || message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN ||
               message == WM_CONTEXTMENU || message == SCI_SETDOCPOINTER || message == SCI_UNDO ||
               message == SCI_REDO || message == SCI_SETREADONLY) {
        BreakTyping();
    }
    if (message == WM_MOUSEWHEEL && (GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL)) {
        SendMessageW(Owner(), editorZoomWheel, 0, GET_WHEEL_DELTA_WPARAM(wParam));
        return 0;
    }
    if ((imeComposing_ && !viewport_) || !editor_ || loading_.valid())
        return next();

    if (!binarySize_ && (message == WM_LBUTTONDOWN || message == WM_MOUSEMOVE) && (wParam & MK_CONTROL) &&
        FollowLink(false, message == WM_LBUTTONDOWN, lParam))
        return 0;
    if (message == WM_MOUSEMOVE && !linkHint_.empty())
        LinkHint(nullptr, {});
    if (binarySize_ && (message == WM_MOUSEWHEEL ||
        (message == WM_KEYDOWN && (wParam == VK_PRIOR || wParam == VK_NEXT) && GetKeyState(VK_CONTROL) >= 0))) {
        if (message == WM_MOUSEWHEEL) {
            wheelY_ -= GET_WHEEL_DELTA_WPARAM(wParam);
            MoveViewport(false, 3 * (wheelY_ / WHEEL_DELTA));
            wheelY_ %= WHEEL_DELTA;
        } else {
            MoveViewport(false, wParam == VK_PRIOR ? -rowsOnScreen_ : rowsOnScreen_);
        }
        return 0;
    }
    if (viewport_) {
        if (ViewportInput(message, wParam, lParam))
            return 0;
        if (message == WM_CONTEXTMENU) {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (point.x == -1 && point.y == -1) {
                point = {12, 12};
                ClientToScreen(editor_, &point);
            }
            const auto menu = CreatePopupMenu();
            for (const auto& [command, name] : {std::pair{undo, Tr(L"Undo")}, {redo, Tr(L"Redo")},
                 {cut, Tr(L"Cut")}, {copy, Tr(L"Copy")}, {paste, Tr(L"Paste")}, {selectAll, Tr(L"Select All")}})
                AppendMenuW(menu, MF_STRING, command, name);
            if (readOnly_) {
                EnableMenuItem(menu, cut, MF_GRAYED);
                EnableMenuItem(menu, paste, MF_GRAYED);
            }
            if (readOnly_ || !Doc(SCI_CANUNDO))
                EnableMenuItem(menu, undo, MF_GRAYED);
            if (readOnly_ || !Doc(SCI_CANREDO))
                EnableMenuItem(menu, redo, MF_GRAYED);
            CaptureViewportSelection();
            if (!viewportSelection_ || viewportSelection_->first == viewportSelection_->second) {
                EnableMenuItem(menu, cut, MF_GRAYED);
                EnableMenuItem(menu, copy, MF_GRAYED);
            }
            const auto command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                                point.x, point.y, 0, window, nullptr);
            DestroyMenu(menu);
            if (command)
                CommandReceived(static_cast<WORD>(command));
            return 0;
        }
        const bool ctrl = GetKeyState(VK_CONTROL) < 0;
        const bool shift = GetKeyState(VK_SHIFT) < 0;
        if (message == WM_COPY || message == SCI_COPY ||
            (message == WM_KEYDOWN && ctrl && (wParam == 'C' || wParam == VK_INSERT))) {
            CopyViewportSelection();
            return 0;
        }
        if ((message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL) && !ctrl) {
            const bool horizontal = message == WM_MOUSEHWHEEL || shift;
            auto& wheel = horizontal ? wheelX_ : wheelY_;
            wheel += GET_WHEEL_DELTA_WPARAM(wParam) * (message == WM_MOUSEHWHEEL ? 1 : -1);
            UINT step = 3;
            SystemParametersInfoW(horizontal ? SPI_GETWHEELSCROLLCHARS : SPI_GETWHEELSCROLLLINES, 0, &step, 0);
            MoveViewport(horizontal, static_cast<std::int64_t>(wheel / WHEEL_DELTA) *
                         (step == WHEEL_PAGESCROLL ? (horizontal ? columnsOnScreen_ : rowsOnScreen_) : step));
            wheel %= WHEEL_DELTA;
            return 0;
        }
        if (message == WM_KEYDOWN && !ctrl && !shift && (wParam == VK_PRIOR || wParam == VK_NEXT)) {
            MoveViewport(false, wParam == VK_PRIOR ? -rowsOnScreen_ : rowsOnScreen_);
            return 0;
        }
        if (message == WM_KEYDOWN && !ctrl && !shift &&
            ((wParam == VK_UP && Sci(SCI_LINEFROMPOSITION, Sci(SCI_GETCURRENTPOS)) == 0 && topRow_) ||
             (wParam == VK_DOWN && Sci(SCI_LINEFROMPOSITION, Sci(SCI_GETCURRENTPOS)) + 1 >=
                                   static_cast<Position>(displayed_.size()) && topRow_ < ScrollLimit(false)))) {
            MoveViewport(false, wParam == VK_UP ? -1 : 1);
            return 0;
        }
    }

    bool atomic = message == SCI_CUT || message == SCI_PASTE || message == SCI_CLEAR ||
                  message == WM_CUT || message == WM_PASTE || message == WM_CLEAR;
    std::optional<EditRun> kind;
    bool separator = false;
    if (message == WM_KEYDOWN) {
        const bool ctrl = GetKeyState(VK_CONTROL) < 0;
        const bool shift = GetKeyState(VK_SHIFT) < 0;
        const bool alt = GetKeyState(VK_MENU) < 0;
        if (!alt && (wParam == VK_BACK || wParam == VK_DELETE)) {
            if (ctrl || (shift && wParam == VK_DELETE))
                atomic = true;
            else
                kind = wParam == VK_BACK ? EditRun::backspace : EditRun::forwardDelete;
        } else if (!alt && ((!ctrl && (wParam == VK_RETURN || wParam == VK_TAB)) ||
            (shift && wParam == VK_INSERT) || (ctrl && (wParam == 'X' || wParam == 'V')))) {
            atomic = true;
        } else if ((wParam >= VK_PRIOR && wParam <= VK_DOWN) || wParam == VK_INSERT ||
                   (ctrl && !alt && wParam >= 'A' && wParam <= 'Z')) {
            BreakTyping();
        }
    } else if ((message == WM_CHAR || message == WM_UNICHAR) && wParam >= 32 &&
               wParam != 0x7f && wParam != 0xffff && !(wParam >= 0xd800 && wParam <= 0xdbff)) {
        kind = EditRun::typing;
        if (wParam < 0xd800 || (wParam > 0xdfff && wParam <= 0xffff)) {
            const auto ch = static_cast<wchar_t>(wParam);
            WORD type = 0;
            separator = ch != L'_' && GetStringTypeW(CT_CTYPE1, &ch, 1, &type) &&
                        (type & (C1_SPACE | C1_PUNCT));
        }
    }
    if ((!atomic && !kind) || Sci(SCI_GETREADONLY))
        return next();
    if (atomic || !Sci(SCI_GETSELECTIONEMPTY)) {
        BreakTyping();
        const UndoTransaction operation(editor_);
        return next();
    }
    if (Sci(SCI_GETCURRENTPOS) != typingCaret_)
        BreakTyping();
    if (undoGrouping_.StartsNewRun(*kind, separator, Clock::now())) {
        const UndoTransaction boundary(editor_);
    }
    const auto result = next();
    typingCaret_ = Sci(SCI_GETCURRENTPOS);
    return result;
}

std::optional<std::wstring> ClipboardSearchText(HWND control) {
    if (!OpenClipboard(control))
        return std::nullopt;
    struct Clipboard {
        ~Clipboard() { CloseClipboard(); }
    } clipboard;
    const auto data = GetClipboardData(CF_UNICODETEXT);
    if (!data)
        return std::nullopt;
    const auto raw = static_cast<const wchar_t*>(GlobalLock(data));
    if (!raw)
        return std::nullopt;
    struct ClipboardText {
        HGLOBAL handle;
        ~ClipboardText() { GlobalUnlock(handle); }
    } clipboardText{data};
    const auto capacity = std::min<std::size_t>(GlobalSize(data) / sizeof(wchar_t), maxFindTextLength + 1);
    const std::wstring_view buffer(raw, capacity);
    return std::wstring(buffer.substr(0, buffer.find(L'\0')));
}

LRESULT CALLBACK FindSubclass(HWND control, UINT message, WPARAM wParam, LPARAM lParam,
                              UINT_PTR id, DWORD_PTR owner) {
    const auto editor = reinterpret_cast<Editor*>(owner);
    const bool keyboardPaste = message == WM_KEYDOWN && GetKeyState(VK_MENU) >= 0 &&
        ((wParam == 'V' && GetKeyState(VK_CONTROL) < 0) ||
         (wParam == VK_INSERT && GetKeyState(VK_SHIFT) < 0 && GetKeyState(VK_CONTROL) >= 0));
    if (message == WM_PASTE || keyboardPaste) {
        try {
            if (const auto text = ClipboardSearchText(control)) {
                editor->InsertSearchText(control, *text);
                return 0;
            }
        } catch (...) {}
        editor->RejectSearchInput(control);
        return 0;
    }
    if (message == WM_KEYDOWN && wParam == VK_RETURN) {
        if (GetKeyState(VK_CONTROL) < 0) {
            try {
                editor->InsertSearchText(control, L"\n");
            } catch (...) {
                editor->RejectSearchInput(control);
            }
            return 0;
        }
        const auto command = GetDlgCtrlID(control) == replacementInput ? replaceOne :
                             GetKeyState(VK_SHIFT) < 0 ? findPrevious : findNext;
        SendMessageW(editor->window, WM_COMMAND, command, 0);
        return 0;
    }
    if (message == WM_CHAR && (wParam == VK_RETURN || wParam == L'\n' || wParam == 0x16))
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
    verticalBar_ = create(L"SCROLLBAR", L"", SBS_VERT, window);
    horizontalBar_ = create(L"SCROLLBAR", L"", SBS_HORZ, window);
    status_ = create(STATUSCLASSNAMEW, L"", WS_VISIBLE | SBARS_SIZEGRIP | SBARS_TOOLTIPS, window);
    // Parent the controls to the main window so their commands arrive at the editor.
    findLabel_ = create(L"STATIC", Tr(L"Find"), SS_CENTERIMAGE, window);
    constexpr DWORD searchFieldStyle = WS_TABSTOP | ES_AUTOHSCROLL;
    queryBox_ = create(L"EDIT", L"", searchFieldStyle, window, findInput, WS_EX_CLIENTEDGE);
    replacementLabel_ = create(L"STATIC", Tr(L"With"), SS_CENTERIMAGE, window);
    replacementBox_ = create(L"EDIT", L"", searchFieldStyle, window,
                             replacementInput, WS_EX_CLIENTEDGE);
    caseBox_ = create(L"BUTTON", Tr(L"Match case"), WS_TABSTOP | BS_AUTOCHECKBOX, window, matchCase);
    wholeWordBox_ = create(L"BUTTON", Tr(L"Whole word"), WS_TABSTOP | BS_AUTOCHECKBOX, window, wholeWord);
    modeLabel_ = create(L"STATIC", Tr(L"Mode"), SS_CENTERIMAGE, window);
    modeBox_ = create(L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, window, searchPatternMode);
    selectionBox_ = create(L"BUTTON", Tr(L"In selection"), WS_TABSTOP | BS_AUTOCHECKBOX, window, inSelection);
    escapesBox_ = create(L"BUTTON", Tr(L"Escapes"), WS_TABSTOP | BS_AUTOCHECKBOX, window, searchEscapes);
    findStatus_ = create(L"STATIC", L"", SS_CENTERIMAGE | SS_ENDELLIPSIS, window);
    resultButton_ = create(L"BUTTON", Tr(L"Matches"), WS_TABSTOP, window, searchResults);
    historyButton_ = create(L"BUTTON", Tr(L"History"), WS_TABSTOP, window, showSearchHistory);
    expandReplaceButton_ = create(L"BUTTON", Tr(L"Replace"), WS_TABSTOP, window, toggleReplacePane);
    hexBox_ = create(L"BUTTON", Tr(L"Hex bytes"), WS_TABSTOP | BS_AUTOCHECKBOX, window, hexQuery);
    previousButton_ = create(L"BUTTON", Tr(L"Previous"), WS_TABSTOP, window, findPrevious);
    nextButton_ = create(L"BUTTON", Tr(L"Next"), WS_TABSTOP, window, findNext);
    countButton_ = create(L"BUTTON", Tr(L"Count"), WS_TABSTOP, window, toggleCount);
    closeButton_ = create(L"BUTTON", Tr(L"Close"), WS_TABSTOP, window, hideFind);
    replaceButton_ = create(L"BUTTON", Tr(L"Replace"), WS_TABSTOP, window, replaceOne);
    replaceAllButton_ = create(L"BUTTON", Tr(L"Replace All"), WS_TABSTOP, window, replaceAll);
    if (!editor_ || !verticalBar_ || !horizontalBar_ || !status_ || !queryBox_ || !findLabel_ || !caseBox_ ||
        !nextButton_ || !previousButton_ || !countButton_ || !closeButton_ ||
        !replacementLabel_ || !replacementBox_ || !replaceButton_ || !replaceAllButton_ ||
        !wholeWordBox_ || !modeLabel_ || !modeBox_ || !selectionBox_ || !escapesBox_ || !hexBox_ ||
        !historyButton_ || !expandReplaceButton_ || !resultButton_ || !findStatus_)
        return false;
    Relocalize();
    if (!SetWindowSubclass(editor_, EditingSubclass, 1, reinterpret_cast<DWORD_PTR>(this)))
        return false;
    for (const auto field : {queryBox_, replacementBox_}) {
        SendMessageW(field, EM_SETLIMITTEXT, maxFindTextLength, 0);
        SetWindowSubclass(field, FindSubclass, 1, reinterpret_cast<DWORD_PTR>(this));
    }
    Sci(SCI_SETTECHNOLOGY, SC_TECHNOLOGY_DIRECTWRITE);
    Sci(SCI_STYLESETFONT, STYLE_DEFAULT, reinterpret_cast<LPARAM>("Consolas"));
    Sci(SCI_STYLESETSIZE, STYLE_DEFAULT, 11);
    Sci(SCI_SETMARGINTYPEN, 0, SC_MARGIN_NUMBER);
    Sci(SCI_SETMARGINMASKN, 1, 1);
    Sci(SCI_SETMARGINSENSITIVEN, 1, 1);
    Sci(SCI_SETMARGINCURSORN, 1, SC_CURSORARROW);
    Sci(SCI_SETMARGINTYPEN, 2, SC_MARGIN_SYMBOL);
    Sci(SCI_SETMARGINMASKN, 2, SC_MASK_FOLDERS);
    Sci(SCI_SETMARGINSENSITIVEN, 2, 1);
    Sci(SCI_SETMARGINCURSORN, 2, SC_CURSORARROW);
    Sci(SCI_SETMARGINWIDTHN, 2, 0);
    Sci(SCI_ASSIGNCMDKEY, 'Z' | ((SCMOD_CTRL | SCMOD_SHIFT) << 16), SCI_REDO);
    Sci(SCI_SETSCROLLWIDTHTRACKING, 1);
    Sci(SCI_SETSCROLLWIDTH, 1);
    Sci(SCI_SETLAYOUTCACHE, SC_CACHE_PAGE);
    Sci(SCI_SETWRAPMODE, SC_WRAP_NONE);
    Sci(SCI_SETTABWIDTH, jsonIndentWidth);
    Sci(SCI_SETINDENT, jsonIndentWidth);
    Sci(SCI_SETMODEVENTMASK, SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT | SC_MOD_CONTAINER);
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
    const auto font = CreateInterfaceFont(window);
    if (font) {
        for (const auto control : {status_, findLabel_, queryBox_, caseBox_, nextButton_,
                                  previousButton_, countButton_, closeButton_, replacementLabel_,
                                  replacementBox_, replaceButton_, replaceAllButton_, wholeWordBox_,
                                  modeLabel_, modeBox_, selectionBox_, escapesBox_, hexBox_,
                                  historyButton_, expandReplaceButton_, resultButton_, findStatus_})
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        if (uiFont_)
            DeleteObject(uiFont_);
        uiFont_ = font;
    }
    HIGHCONTRASTW hc{sizeof(hc)};
    const bool high = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) &&
                      (hc.dwFlags & HCF_HIGHCONTRASTON);
    IconManager::Marker(editor_, 0, IconId::bookmark, MulDiv(12, GetDpiForWindow(window), 96),
                        high ? GetSysColor(COLOR_WINDOWTEXT) : RGB(0, 103, 192));
    if (folding_ != Language::plain)
        ConfigureFolding(editor_, folding_);
    marginDigits_ = -1;
    UpdateMargin();
    Layout();
}

void Editor::ShowPreview(bool show) {
    if (preview_ && GetFocus() == preview_->Pane())
        SetFocus(editor_);
    previewScrollRow_.reset();
    previewEnabled_ = show;
    if (show) {
        preview_ = std::make_unique<MarkdownPreview>(window);
        if (!preview_->Pane()) {
            preview_.reset();
            previewEnabled_ = false;
            Error(Tr(L"Markdown preview unavailable."));
        }
    } else {
        preview_.reset();
    }
    Layout();
    UpdateMenu();
}

MarkdownLocation Editor::MarkdownTop() const {
    if (viewport_) {
        const auto byte = displayed_.empty() ? 0 : displayed_.front().begin;
        return {static_cast<std::size_t>(byte), topRow_ > 0 && topRow_ >= ScrollLimit(false)};
    }
    const auto first = Sci(SCI_GETFIRSTVISIBLELINE);
    const auto line = Sci(SCI_DOCLINEFROMVISIBLE, first);
    const auto start = Sci(SCI_POSITIONFROMLINE, line);
    const auto subrow = first - Sci(SCI_VISIBLEFROMDOCLINE, line);
    auto byte = std::max<Position>(0, start);
    if (subrow > 0)
        byte += (Sci(SCI_GETLINEENDPOSITION, line) - start) * subrow / std::max<Position>(1, Sci(SCI_WRAPCOUNT, line));
    const auto last = Sci(SCI_GETLINECOUNT) - 1;
    return {static_cast<std::size_t>(byte), first > 0 && first + Sci(SCI_LINESONSCREEN) >=
        Sci(SCI_VISIBLEFROMDOCLINE, last) + Sci(SCI_WRAPCOUNT, last)};
}

void Editor::FollowEditor() {
    if (!preview_ || loading_.valid())
        return;
    // Do not snap a partially visible preview paragraph back to its start.
    if (previewScrollRow_) {
        const auto row = viewport_ ? topRow_ : static_cast<std::uint64_t>(Sci(SCI_GETFIRSTVISIBLELINE));
        if (*previewScrollRow_ == row)
            return;
        previewScrollRow_.reset();
    }
    preview_->Follow(MarkdownTop());
}

void Editor::ScrollFromPreview() {
    const auto target = preview_->ReadScroll();
    if (!target)
        return;
    const auto byte = std::min(static_cast<Position>(target->byte), Doc(SCI_GETLENGTH));
    if (viewport_) {
        topRow_ = target->bottom ? ScrollLimit(false) : std::min(RowAtPosition(byte), ScrollLimit(false));
        previewScrollRow_ = topRow_;
        restoreAnchor_.reset();
        viewportDirty_ = true;
        UpdateViewport();
    } else {
        const auto line = Sci(SCI_LINEFROMPOSITION, byte);
        auto row = Sci(SCI_VISIBLEFROMDOCLINE, line);
        if (target->bottom) {
            const auto last = Sci(SCI_GETLINECOUNT) - 1;
            row = Sci(SCI_VISIBLEFROMDOCLINE, last) + Sci(SCI_WRAPCOUNT, last);
        } else if (settings_.wrap) {
            const auto start = Sci(SCI_POSITIONFROMLINE, line);
            const auto width = std::max<Position>(1, Sci(SCI_GETLINEENDPOSITION, line) - start);
            const auto count = std::max<Position>(1, Sci(SCI_WRAPCOUNT, line));
            row += std::min(count - 1, (byte - start) * count / width);
        }
        Sci(SCI_SETFIRSTVISIBLELINE, row);
        previewScrollRow_ = Sci(SCI_GETFIRSTVISIBLELINE);
    }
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
    const int parts[]{edge(358), edge(266), edge(113), -1};
    SendMessageW(status_, SB_SETPARTS, std::size(parts), reinterpret_cast<LPARAM>(parts));
    for (std::size_t i = 0; i < statusText_.size(); ++i)
        SendMessageW(status_, SB_SETTEXTW, i, reinterpret_cast<LPARAM>(statusText_[i].c_str()));
    GetWindowRect(status_, &footer);
    const int top = !findVisible_ || GetParent(queryBox_) == findHost_ ? 0 :
        px(FindPanelHeight(area.right < px(compactFindWidth), replaceVisible_));
    const int bottom = area.bottom - (footer.bottom - footer.top);
    const int verticalWidth = viewport_ || binarySize_ ? GetSystemMetricsForDpi(SM_CXVSCROLL, dpi) : 0;
    const int horizontalHeight = viewport_ && !settings_.wrap ? GetSystemMetricsForDpi(SM_CYHSCROLL, dpi) : 0;
    const int sourceWidth = preview_ ? preview_->Place(editor_, area.right, top, std::max(0, bottom - top),
        previewSplit_, verticalWidth, horizontalHeight) : static_cast<int>(area.right);
    const int editorWidth = std::max(0, sourceWidth - verticalWidth);
    const int height = std::max(0, bottom - top - horizontalHeight);
    if (!preview_)
        MoveWindow(editor_, 0, top, editorWidth, height, TRUE);
    filter_.PlaceFilter(sourceWidth, bottom);
    ShowWindow(verticalBar_, viewport_ || binarySize_ ? SW_SHOWNA : SW_HIDE);
    ShowWindow(horizontalBar_, horizontalHeight ? SW_SHOWNA : SW_HIDE);
    if (viewport_ || binarySize_) {
        MoveWindow(verticalBar_, editorWidth, top, verticalWidth, height, TRUE);
        if (horizontalHeight)
            MoveWindow(horizontalBar_, 0, top + height, editorWidth, horizontalHeight, TRUE);
        if (binarySize_) {
            rowsOnScreen_ = static_cast<int>(std::clamp<LRESULT>(Sci(SCI_LINESONSCREEN), 1, binaryPageSize / hexRowBytes));
            viewportDirty_ = true;
            SetTimer(window, viewportTimer, 16, nullptr);
        } else {
            ResizeViewport();
        }
    }
    QueueLogPaint();
    FollowEditor();
    if (findVisible_ && GetParent(queryBox_) == window)
        LayoutFind(area, dpi);
    QueueHighlight();
}

void Editor::LayoutFind(RECT area, UINT dpi) {
    const auto px = [dpi](int value) { return MulDiv(value, dpi, 96); };
    const int left = px(10), right = std::min(static_cast<int>(area.right) - left, px(740));
    const int gap = px(6), span = std::max(1, right - left);
    const bool narrow = area.right < px(compactFindWidth);
    int y = 8;
    const auto place = [&](HWND control, int x, int width, int height = 26) {
        MoveWindow(control, x, px(y), std::max(1, width), px(height), TRUE);
    };
    const auto field = [&](HWND label, HWND input) {
        const auto inputX = left + px(58);
        place(label, left, inputX - left - gap);
        place(input, inputX, right - inputX);
        y += 32;
    };
    field(findLabel_, queryBox_);
    if (replaceVisible_)
        field(replacementLabel_, replacementBox_);

    const auto cell = [&](HWND control, int column, int count, int columns, int height = 26) {
        const int start = left + (span + gap) * column / columns;
        const int end = left + (span + gap) * (column + count) / columns;
        place(control, start, end - start - gap, height);
    };
    const int optionColumns = narrow ? 2 : 4;
    cell(caseBox_, 0, 1, optionColumns);
    cell(wholeWordBox_, 1, 1, optionColumns);
    cell(hexBox_, 1, 1, optionColumns);
    if (narrow)
        y += 27;
    cell(selectionBox_, narrow ? 0 : 2, 1, optionColumns);
    cell(escapesBox_, narrow ? 1 : 3, 1, optionColumns);
    y += 30;

    place(modeLabel_, left, px(45));
    const auto modeStart = left + px(48);
    const auto toolsStart = left + (span + gap) / 2;
    place(modeBox_, modeStart, (narrow ? right : toolsStart - gap) - modeStart, 135);
    if (narrow)
        y += 32;
    const int actionColumns = narrow ? 3 : 6;
    const int toolsColumn = narrow ? 0 : 3;
    cell(historyButton_, toolsColumn, 1, actionColumns);
    cell(resultButton_, toolsColumn + 1, 1, actionColumns);
    cell(expandReplaceButton_, toolsColumn + 2, 1, actionColumns);
    y += 32;

    cell(previousButton_, 0, 1, actionColumns);
    cell(nextButton_, 1, 1, actionColumns);
    cell(countButton_, 2, 1, actionColumns);
    if (narrow)
        y += 32;
    cell(replaceButton_, narrow ? 0 : 3, 1, actionColumns);
    cell(replaceAllButton_, narrow ? 1 : 4, 1, actionColumns);
    cell(closeButton_, narrow ? 2 : 5, 1, actionColumns);
    y += 30;
    place(findStatus_, left, span, 19);
}

void Editor::SyncFindHost() {
    if (!queryBox_)
        return;
    if (settings_.floatingSearch && findVisible_ && !findHost_) {
        findHost_ = CreateWindowExW(WS_EX_TOOLWINDOW, findWindowClass, L"",
            WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
            CW_USEDEFAULT, CW_USEDEFAULT, 0, 0, Owner(), nullptr, instance, window);
    }
    const auto parent = settings_.floatingSearch && findHost_ ? findHost_ : window;
    for (const auto control : {findLabel_, queryBox_, caseBox_, previousButton_, nextButton_,
         countButton_, closeButton_, historyButton_, expandReplaceButton_, resultButton_, findStatus_,
         replacementLabel_, replacementBox_, replaceButton_, replaceAllButton_, wholeWordBox_,
         modeLabel_, modeBox_, selectionBox_, escapesBox_, hexBox_}) {
        if (GetParent(control) != parent)
            SetParent(control, parent);
    }
    if (!findHost_)
        return;
    if (!findVisible_ || parent == window || !IsWindowVisible(window)) {
        ShowWindow(findHost_, SW_HIDE);
        return;
    }
    const bool newWindow = GetWindowTextLengthW(findHost_) == 0;
    const auto dpi = GetDpiForWindow(newWindow ? window : findHost_);
    RECT previous{}, owner{};
    GetWindowRect(findHost_, &previous);
    GetWindowRect(Owner(), &owner);
    MONITORINFO monitor{sizeof(MONITORINFO)};
    GetMonitorInfoW(MonitorFromWindow(newWindow ? Owner() : findHost_, MONITOR_DEFAULTTONEAREST), &monitor);
    const auto& work = monitor.rcWork;
    const auto clientWidth = std::min<long>(MulDiv(540, dpi, 96), work.right - work.left - MulDiv(16, dpi, 96));
    const bool narrow = clientWidth < MulDiv(compactFindWidth, dpi, 96);
    RECT frame{0, 0, clientWidth, MulDiv(FindPanelHeight(narrow, replaceVisible_), dpi, 96)};
    AdjustWindowRectExForDpi(&frame, WS_POPUP | WS_CAPTION | WS_SYSMENU, FALSE, WS_EX_TOOLWINDOW, dpi);
    const auto width = frame.right - frame.left;
    const auto height = frame.bottom - frame.top;
    const auto x = newWindow ? owner.left + (owner.right - owner.left - width) / 2 : previous.left;
    const auto y = newWindow ? owner.top + MulDiv(55, dpi, 96) : previous.top;
    SetWindowTextW(findHost_, Tr(replaceVisible_ ? L"Find and Replace" : L"Find"));
    SetWindowPos(findHost_, nullptr, std::clamp(x, work.left, std::max(work.left, work.right - width)),
        std::clamp(y, work.top, std::max(work.top, work.bottom - height)), width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    RECT area{};
    GetClientRect(findHost_, &area);
    LayoutFind(area, GetDpiForWindow(findHost_));
    ShowWindow(findHost_, SW_SHOWNOACTIVATE);
}

std::wstring Editor::UntitledName() const {
    return TrFormat(L"Untitled {}", untitledNumber_);
}

void Editor::UpdateTitle() {
    const auto& label = !FilePath().empty() ? FilePath() :
                        loading_.valid() ? document_.PendingPath() : document_.FailedPath();
    const auto base = !label.empty() ? label.filename().wstring() :
        recoveredSource_.empty() ? UntitledName() : Tr(L"Recovered — ") + recoveredSource_.filename().wstring();
    // An empty untitled buffer has no backing file, but needs no save prompt.
    const bool untitled = label.empty() && recoveredSource_.empty();
    const auto caption = base + (untitled || Dirty() ? L" *" : L"");
    SetWindowTextW(window, caption.c_str());
    SendMessageW(Owner(), editorTabChanged, reinterpret_cast<WPARAM>(window), 0);
}

bool Editor::AtBottom() const {
    if (viewport_)
        return topRow_ >= ScrollLimit(false) &&
            (!viewportSelection_ || viewportSelection_->first == viewportSelection_->second);
    const auto last = Sci(SCI_GETLINECOUNT) - 1;
    return Sci(SCI_GETSELECTIONEMPTY) && Sci(SCI_GETFIRSTVISIBLELINE) + Sci(SCI_LINESONSCREEN) >=
        Sci(SCI_VISIBLEFROMDOCLINE, last) + Sci(SCI_WRAPCOUNT, last);
}

void Editor::StopMonitoring() {
    reloadEnabled_ = following_ = false;
    ++monitorGeneration_;
    if (!fileCheck_.valid())
        KillTimer(window, fileTimer);
}

void Editor::PollFile() {
    KillTimer(window, fileTimer);
    const auto defer = [&](UINT ms) { SetTimer(window, fileTimer, ms, nullptr); };
    if (FilePath().empty() || loading_.valid() || saving_.Running() || binarySize_ ||
        !(GetWindowLongPtrW(window, GWL_STYLE) & WS_VISIBLE))
        return;
    if (filter_.Visible() || matchList_.Visible()) {
        if (reloadEnabled_)
            defer(450);
        return;
    }
    if (!IsWindowEnabled(Owner()) || viewportReflow_.valid() || replacing_) {
        defer(200);
        return;
    }
    try {
        if (!fileCheck_.valid()) {
            checkGeneration_ = monitorGeneration_;
            std::packaged_task<FileUpdate()> job([path = FilePath(), cursor = logCursor_,
                encoding = document_.TextEncoding(), append = reloadEnabled_ && !Dirty()] {
                return CheckFile(path, cursor, encoding, append);
            });
            fileCheck_ = job.get_future();
            std::thread(std::move(job)).detach();
            defer(30);
            return;
        }
        if (fileCheck_.wait_for(0ms) != std::future_status::ready) {
            defer(30);
            return;
        }
        auto change = fileCheck_.get();
        if (checkGeneration_ == monitorGeneration_) {
            const bool more = change.more;
            ApplyFileUpdate(std::move(change));
            if (more && reloadEnabled_ && !loading_.valid()) {
                defer(10);
                return;
            }
        } else if (reloadEnabled_) {
            defer(10);
            return;
        }
    } catch (...) {
        external_ = DiskChange::unavailable;
        UpdateStatus();
    }
    if (reloadEnabled_ && !loading_.valid())
        defer(450);
}

void Editor::ApplyFileUpdate(FileUpdate update) {
    const bool live = reloadEnabled_ && !Dirty();
    const bool scroll = following_ && AtBottom();
    if (live && update.change == DiskChange::appended) {
        const auto length = Doc(SCI_GETLENGTH);
        const auto newLength = static_cast<std::size_t>(length) + update.text.size();
        const bool switchView = !viewport_ && (newLength >= sectionedDocumentThreshold ||
            Doc(SCI_GETLINECOUNT) + std::ranges::count(update.text, '\n') >= sectionedLineCount ||
            newLength - Doc(SCI_POSITIONFROMLINE, Doc(SCI_GETLINECOUNT) - 1) >= sectionedLineThreshold);
        if (switchView || Doc(SCI_CANUNDO) || Doc(SCI_CANREDO)) {
            update.change = DiskChange::reload;
        } else {
            StopFind();
            ResetMatchIndex();
            InvalidateFormat();
            emptyMatch_.reset();
            searchStatus_.clear();
            appending_ = true;
            if (readOnly_)
                Doc(SCI_SETREADONLY, 0);
            Doc(SCI_SETUNDOCOLLECTION, 0);
            Doc(SCI_APPENDTEXT, update.text.size(), reinterpret_cast<LPARAM>(update.text.data()));
            Doc(SCI_SETUNDOCOLLECTION, 1);
            Doc(SCI_SETSAVEPOINT);
            if (readOnly_)
                Doc(SCI_SETREADONLY, 1);
            appending_ = false;
            if (static_cast<std::size_t>(Doc(SCI_GETLENGTH)) != newLength) {
                StopMonitoring();
                external_ = DiskChange::unavailable;
            } else {
                logCursor_ = std::move(update.cursor);
                external_ = DiskChange::unchanged;
            }
            UpdateMargin();
            if (viewport_) {
                viewportDirty_ = true;
                ResizeViewport();
                UpdateViewport();
            }
            if (scroll)
                JumpDocument(true);
            UpdateTitle();
            UpdateStatus();
            return;
        }
    }
    if (live && update.change == DiskChange::reload) {
        const auto view = View();
        Open({FilePath(), update.cursor.source}, OpenOptions{document_.TextEncoding()}, true);
        if (loading_.valid()) {
            automaticOpen_ = true;
            resumeEnd_ = scroll;
            if (!scroll)
                pendingView_ = view;
        }
        return;
    }
    if (external_ != update.change || reloadEnabled_) {
        external_ = update.change;
        UpdateStatus();
    }
}

void Editor::LogPalette() {
    if (!logColors_)
        return;
    HIGHCONTRASTW contrast{sizeof(contrast)};
    const bool high = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON);
    constexpr COLORREF colors[]{RGB(145, 0, 24), RGB(210, 22, 30), RGB(177, 83, 0), RGB(0, 88, 190),
                                RGB(98, 105, 116), RGB(0, 119, 56), RGB(0, 110, 131), RGB(121, 56, 166)};
    for (std::size_t i = 0; i < std::size(colors); ++i) {
        const auto style = static_cast<unsigned>(LogStyle::critical) + i;
        Sci(SCI_STYLESETFORE, style, high ? GetSysColor(COLOR_WINDOWTEXT) : colors[i]);
        Sci(SCI_STYLESETBOLD, style, !i || (high && i < 3));
    }
    QueueLogPaint();
}

void Editor::QueueLogPaint() {
    if (logColors_ && !viewport_ && !binarySize_)
        SetTimer(window, logStyleTimer, 16, nullptr);
}

void Editor::PaintVisibleLog() {
    KillTimer(window, logStyleTimer);
    if (!logColors_ || viewport_ || binarySize_ || loading_.valid())
        return;
    const auto first = Sci(SCI_GETFIRSTVISIBLELINE);
    const auto from = Sci(SCI_POSITIONFROMLINE, Sci(SCI_DOCLINEFROMVISIBLE, first));
    const auto last = Sci(SCI_DOCLINEFROMVISIBLE, first + Sci(SCI_LINESONSCREEN) + 1);
    const auto end = last < 0 || last >= Sci(SCI_GETLINECOUNT) ? Sci(SCI_GETLENGTH) :
        Sci(SCI_GETLINEENDPOSITION, last);
    if (end <= from || from < 0)
        return;
    try {
        const auto length = static_cast<std::size_t>(end - from);
        std::vector<char> styles(length);
        const auto text = reinterpret_cast<const char*>(Sci(SCI_GETRANGEPOINTER, from, length));
        if (text) {
            StyleLog({text, length}, styles);
            Sci(SCI_STARTSTYLING, from);
            Sci(SCI_SETSTYLINGEX, length, reinterpret_cast<LPARAM>(styles.data()));
        }
    } catch (const std::bad_alloc&) {
        // Highlighting is optional when memory is tight.
    }
}

void Editor::UpdateStatus() {
    const auto position = SourcePosition(Sci(SCI_GETCURRENTPOS));
    const auto line = Doc(SCI_LINEFROMPOSITION, position) + 1;
    const auto eol = Sci(SCI_GETEOLMODE);
    std::wstring location = Tr(L"Ln ") + std::to_wstring(line);
    if (!binarySize_) {
        const auto column = viewport_ ? viewport_->ColumnAtByte(viewportRead_, Doc(SCI_POSITIONFROMLINE, line - 1),
            std::min(position, Doc(SCI_GETLINEENDPOSITION, line - 1))) : Sci(SCI_GETCOLUMN, position);
        location += Tr(L", Col ") + std::to_wstring(column + 1);
    }
    std::wstring type = LanguageName(language_);
    std::wstring detail = DisplayBytes(binarySize_.value_or(Doc(SCI_GETLENGTH)));
    const auto lines = Doc(SCI_GETLINECOUNT);
    if (binarySize_) {
        location = TrFormat(L"Offset 0x{:X}", BinaryCaret());
        type = Tr(L"Binary");

    } else {
        detail += L"  ·  " + TrFormat(L"{} lines", lines);
        const auto selection = viewport_ ? viewportSelection_.value_or(std::pair<Position, Position>{}) :
            std::pair{Sci(SCI_GETSELECTIONSTART), Sci(SCI_GETSELECTIONEND)};
        if (selection.second > selection.first)
            detail += L"  ·  " + TrFormat(L"{} selected", DisplayBytes(selection.second - selection.first));
    }
    if (saving_.Running())
        detail += Tr(L"    ·    Saving…");
    else if (loading_.valid())
        detail += Tr(L"    ·    Opening ") + document_.PendingPath().filename().wstring() + L"…";
    else {
        if (!searchStatus_.empty())
            detail += L"    ·    " + searchStatus_;
        if (!formatStatus_.empty())
            detail += L"    ·    " + formatStatus_;
    }
    if (external_ != DiskChange::unchanged) {
        const auto label = external_ == DiskChange::missing ? Tr(L"File missing") :
            external_ == DiskChange::invalid ? Tr(L"Check encoding") :
            external_ == DiskChange::unavailable ? Tr(L"File unavailable") : Tr(L"Changed on disk · F5");
        detail = std::wstring(label) + L"  ·  " + detail;
    } else if (reloadEnabled_) {
        const auto label = filter_.Visible() || matchList_.Visible() ? Tr(L"Refresh paused") :
            !following_ ? Tr(L"Auto Reload") : AtBottom() ? Tr(L"Following") : Tr(L"Scroll paused");
        detail = std::wstring(label) + L"  ·  " + detail;
    }
    if (draftWarning_)
        detail += std::wstring(L"    ·    ") + Tr(L"Draft not saved");
    const auto encoding = binarySize_ ? std::wstring{} : std::wstring(EncodingName(document_.TextEncoding())) +
        L"  ·  " + (eol == SC_EOL_LF ? L"LF" : eol == SC_EOL_CR ? L"CR" : L"CRLF");
    if (readOnly_ && !binarySize_)
        detail = std::wstring(Tr(L"Read-only")) + L"  ·  " + detail;
    matchList_.Update(matches_, matchIndexReady_, searchStatus_);
    const auto warning = invalidFind_ ? Tr(L"Input rejected. Edit the search text (max 1024).") :
        invalidReplacement_ && replaceVisible_ ? Tr(L"Input rejected. Edit the replacement (max 1024).") : nullptr;
    const std::wstring_view message = warning ? std::wstring_view(warning) : std::wstring_view(searchStatus_);
    if (findVisible_ && displayedFindStatus_ != message) {
        displayedFindStatus_ = message;
        SetWindowTextW(findStatus_, displayedFindStatus_.c_str());
    }
    std::array<std::wstring, 4> labels{std::move(detail), std::move(type), std::move(location), encoding};
    for (std::size_t i = 0; i < labels.size(); ++i) {
        if (labels[i] != statusText_[i]) {
            statusText_[i] = std::move(labels[i]);
            if (i == 0 && !linkHint_.empty())
                continue;
            SendMessageW(status_, SB_SETTEXTW, i, reinterpret_cast<LPARAM>(statusText_[i].c_str()));
            SendMessageW(status_, SB_SETTIPTEXTW, i, reinterpret_cast<LPARAM>(statusText_[i].c_str()));
        }
    }
}

void Editor::UpdateMargin() {
    const auto digits = !settings_.lineNumbers || binarySize_ ? 0 :
                        static_cast<int>(std::to_string(Doc(SCI_GETLINECOUNT)).size());
    if (digits == marginDigits_)
        return;
    marginDigits_ = digits;
    Sci(SCI_SETMARGINWIDTHN, 2, folding_ == Language::plain ? 0 : MulDiv(15, GetDpiForWindow(window), 96));
    Sci(SCI_SETMARGINWIDTHN, 1, binarySize_ ? 0 : MulDiv(12, GetDpiForWindow(window), 96));
    const auto sample = std::string(std::max(3, digits) + 1, '9');
    Sci(SCI_SETMARGINWIDTHN, 0, digits ? Sci(SCI_TEXTWIDTH, STYLE_LINENUMBER,
                                             reinterpret_cast<LPARAM>(sample.c_str())) : 0);
}

void Editor::StatusClick(int part) {
    if (loading_.valid() || saving_.Running())
        return;
    if (part == 0 || part == 2) {
        CommandReceived(part == 2 ? goToLine : (readOnly_ && !binarySize_ ? temporaryReadOnly : fileInformation));
        return;
    }
    if (binarySize_ || (part != 1 && part != 3))
        return;
    const auto menu = CreatePopupMenu();
    if (!menu)
        return;
    const auto add = [&](HMENU target, UINT id, const wchar_t* label) {
        const auto state = GetMenuState(GetMenu(Owner()), id, MF_BYCOMMAND);
        AppendMenuW(target, MF_STRING | (state == UINT(-1) ? 0 : state & (MF_GRAYED | MF_DISABLED | MF_CHECKED)),
                    id, label);
    };
    if (part == 1) {
        add(menu, languageAuto, Tr(L"Automatic"));
        for (UINT i = 0; i < std::size(editorLanguages); ++i)
            add(menu, firstLanguage + i, LanguageName(editorLanguages[i]));
    } else {
        const auto encodings = [&](UINT first, std::span<const Encoding> values, const wchar_t* label) {
            const auto popup = CreatePopupMenu();
            for (UINT i = 0; i < values.size(); ++i)
                add(popup, first + i, EncodingName(values[i]));
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(popup), label);
        };
        if (!FilePath().empty())
            encodings(firstReopenEncoding, openEncodings, Tr(L"&Reopen with Encoding"));
        if (!readOnly_ && document_.TextEncoding() != Encoding::mixedUtf8)
            encodings(firstSaveEncoding, saveEncodings, Tr(L"Save with Encoding"));
        if (GetMenuItemCount(menu))
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        add(menu, eolCrLf, L"CRLF");
        add(menu, eolLf, L"LF");
        add(menu, eolCr, L"CR");
    }
    RECT bounds{};
    SendMessageW(status_, SB_GETRECT, part, reinterpret_cast<LPARAM>(&bounds));
    POINT point{bounds.left, bounds.top};
    ClientToScreen(status_, &point);
    const auto id = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_BOTTOMALIGN | TPM_NONOTIFY,
                                   point.x, point.y, 0, window, nullptr);
    DestroyMenu(menu);
    if (id)
        CommandReceived(static_cast<WORD>(id));
}

void Editor::UpdateMenu() {
    if (!IsWindowVisible(window))
        return;
    const auto menu = GetMenu(Owner());
    const auto enable = [&](UINT command, bool enabled) {
        EnableMenuItem(menu, command, MF_BYCOMMAND | (enabled ? MF_ENABLED : MF_GRAYED));
    };
    const bool ready = !loading_.valid() && !saving_.Running();
    enable(printDocument, ready);
    enable(exportMarkdownPdf, CanExportPdf());
    enable(compareDisk, ready && !binarySize_ && !FilePath().empty());
    enable(reloadFile, ready && !FilePath().empty());
    const bool monitor = ready && !binarySize_ && !FilePath().empty() &&
        document_.TextEncoding() != Encoding::mixedUtf8 && !Dirty();
    enable(autoReload, monitor);
    enable(followFile, monitor);
    enable(highlightLog, ready && !binarySize_);
    enable(filterLines, ready && !binarySize_ && document_.TextEncoding() != Encoding::mixedUtf8);
    CheckMenuItem(menu, autoReload, MF_BYCOMMAND | (reloadEnabled_ ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, followFile, MF_BYCOMMAND | (following_ ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, highlightLog, MF_BYCOMMAND | (logColors_ ? MF_CHECKED : MF_UNCHECKED));
    const auto selected = viewport_ ? viewportSelection_.value_or(std::pair<Position, Position>{}) :
        std::pair{Sci(SCI_GETSELECTIONSTART), Sci(SCI_GETSELECTIONEND)};
    enable(printSelectedText, ready && selected.first < selected.second);
    enable(fileInformation, ready);
    enable(openFolder, ready && !FilePath().empty());
    enable(copyPath, ready && !FilePath().empty());
    for (std::size_t i = 0; i < std::size(openEncodings); ++i)
        enable(static_cast<UINT>(firstReopenEncoding + i),
               ready && (!FilePath().empty() || !document_.FailedPath().empty()));
    const bool editable = ready && !binarySize_ && !readOnly_;
    enable(temporaryReadOnly, ready && !binarySize_);
    CheckMenuItem(menu, temporaryReadOnly, MF_BYCOMMAND | (readOnly_ ? MF_CHECKED : MF_UNCHECKED));
    for (const auto command : {saveFile, saveFileAs})
        enable(command, ready && !binarySize_);
    for (const auto command : {cut, paste})
        enable(command, editable);
    for (UINT command = duplicateLines; command <= sortLinesDescending; ++command)
        enable(command, editable);
    for (UINT command = toggleBookmark; command <= markMatches; ++command)
        enable(command, ready && !binarySize_);
    enable(toggleComment, editable && !LineComment(language_).empty());
    enable(showReplace, editable);
    EnableWindow(expandReplaceButton_, editable);
    UpdateHistoryMenu();
    for (std::size_t i = 0; i < std::size(saveEncodings); ++i)
        enable(static_cast<UINT>(firstSaveEncoding + i), editable && document_.TextEncoding() != Encoding::mixedUtf8);
    for (const auto command : {eolCrLf, eolLf, eolCr})
        enable(command, editable);
    const auto eol = Sci(SCI_GETEOLMODE);
    CheckMenuRadioItem(menu, eolCrLf, eolCr, eol == SC_EOL_LF ? eolLf : eol == SC_EOL_CR ? eolCr : eolCrLf,
                       MF_BYCOMMAND);
    enable(languageAuto, ready && !binarySize_);
    for (std::size_t i = 0; i < std::size(editorLanguages); ++i) {
        const auto command = static_cast<UINT>(firstLanguage + i);
        enable(command, ready && !binarySize_);
        CheckMenuItem(menu, command, MF_BYCOMMAND | (languageOverride_ == editorLanguages[i] ? MF_CHECKED : MF_UNCHECKED));
    }
    CheckMenuItem(menu, languageAuto, MF_BYCOMMAND | (languageOverride_ ? MF_UNCHECKED : MF_CHECKED));
    const auto formatCopy = storage_ && (language_ == Language::json || HasLayoutFormatter(language_));
    ModifyMenuW(menu, formatDocument, MF_BYCOMMAND | MF_STRING, formatDocument,
                formatCopy ? Tr(L"&Format to Copy…\tShift+Alt+F") : Tr(L"&Format Document\tShift+Alt+F"));
    const auto formatReady = FormatAvailable();
    enable(formatDocument, formatReady);
    enable(toggleMarkdown, !loading_.valid() && !binarySize_ && document_.TextEncoding() != Encoding::mixedUtf8);
    CheckMenuItem(menu, toggleMarkdown, MF_BYCOMMAND | (previewEnabled_ ? MF_CHECKED : MF_UNCHECKED));
    for (const auto id : {foldCurrent, expandCurrent, foldAll, expandAll})
        enable(id, ready && folding_ != Language::plain && !filter_.Visible());
    enable(toggleSyntax, ready && !binarySize_ && language_ != Language::plain);
    enable(previousSection, (viewport_ || binarySize_) && topRow_ > 0);
    enable(nextSection, (viewport_ || binarySize_) && topRow_ < ScrollLimit(false));
    CheckMenuItem(menu, toggleSyntax, MF_BYCOMMAND | (syntaxEnabled_ ? MF_CHECKED : MF_UNCHECKED));
}

void Editor::UpdateHistoryMenu() {
    if (!IsWindowVisible(window))
        return;
    const auto menu = GetMenu(Owner());
    const bool editable = !loading_.valid() && !Doc(SCI_GETREADONLY);
    EnableMenuItem(menu, navigateBack, MF_BYCOMMAND | (navigation_.CanGoBack() ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, navigateForward, MF_BYCOMMAND | (navigation_.CanGoForward() ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, undo, MF_BYCOMMAND | (editable && Doc(SCI_CANUNDO) ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, redo, MF_BYCOMMAND | (editable && Doc(SCI_CANREDO) ? MF_ENABLED : MF_GRAYED));
}

void Editor::ApplySettings(const EditorSettings& settings) {
    const bool previewPolicyChanged = settings_.manualPreview != settings.manualPreview;
    const bool moveFind = settings_.floatingSearch != settings.floatingSearch;
    const bool fontChanged = settings_.fontFace != settings.fontFace || settings_.fontSize != settings.fontSize ||
                             settings_.chineseFontFace != settings.chineseFontFace;
    if (preview_ && settings_.enhancedPreview != settings.enhancedPreview)
        preview_->ReloadComponents();
    if (preview_ && (fontChanged || settings_.zoomPercent != settings.zoomPercent))
        preview_->Changed(1);
    settings_ = settings;
    if (previewPolicyChanged)
        RefreshLanguage();
    if (fontChanged) {
        const auto font = ToUtf8(settings_.fontFace);
        Sci(SCI_STYLESETFONT, STYLE_DEFAULT, reinterpret_cast<LPARAM>(font.c_str()));
        Sci(SCI_STYLESETSIZE, STYLE_DEFAULT, settings_.fontSize);
        ConfigureSyntax();
        LogPalette();
        marginDigits_ = -1;
    }
    Sci(SCI_SETVSCROLLBAR, !viewport_ && !binarySize_);
    Sci(SCI_SETZOOM, MulDiv(settings_.fontSize, settings_.zoomPercent, 100) - settings_.fontSize);
    Sci(SCI_SETWRAPMODE, settings_.wrap && !binarySize_ && !viewport_ ? SC_WRAP_WORD : SC_WRAP_NONE);
    Sci(SCI_SETVIEWEOL, settings_.showEol && !binarySize_ && !viewport_);
    Sci(SCI_SETVIEWWS, settings_.showWhitespace && !binarySize_ ? SCWS_VISIBLEALWAYS : SCWS_INVISIBLE);
    UpdateMargin();
    if (viewport_) {
        Sci(SCI_STYLESETFONT, viewportEolStyle, reinterpret_cast<LPARAM>("Segoe UI Symbol"));
        Sci(SCI_STYLESETSIZE, viewportEolStyle, settings_.fontSize);
        Sci(SCI_STYLESETFORE, viewportEolStyle, Sci(SCI_STYLEGETFORE, STYLE_LINENUMBER));
        const auto chinese = ToUtf8(settings_.chineseFontFace);
        if (!chinese.empty()) {
            Sci(SCI_STYLESETFONT, viewportChineseStyle, reinterpret_cast<LPARAM>(chinese.c_str()));
            if (syntaxEnabled_) {
                for (int style = 0; style < 126; ++style) {
                    Sci(SCI_STYLESETFONT, 128 + style, reinterpret_cast<LPARAM>(chinese.c_str()));
                    Sci(SCI_STYLESETFORE, 128 + style, Sci(SCI_STYLEGETFORE, style));
                    Sci(SCI_STYLESETBOLD, 128 + style, Sci(SCI_STYLEGETBOLD, style));
                }
            }
        }
        Sci(SCI_STYLESETSIZE, viewportChineseStyle, settings_.fontSize);
        viewportDirty_ = true;
    }
    if (moveFind)
        SyncFindHost();
    Layout();
}

void Editor::Relocalize() {
    matchList_.Relocalize();
    filter_.Relocalize();
    const auto selection = std::max<LRESULT>(0, SendMessageW(modeBox_, CB_GETCURSEL, 0, 0));
    SendMessageW(modeBox_, CB_RESETCONTENT, 0, 0);
    for (const auto label : {Tr(L"Literal"), Tr(L"Wildcards"), Tr(L"Regular expression")})
        SendMessageW(modeBox_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(Tr(label)));
    SendMessageW(modeBox_, CB_SETCURSEL, selection, 0);
    for (const auto& [control, label] : {std::pair{findLabel_, Tr(L"Find")}, {replacementLabel_, Tr(L"With")},
         {caseBox_, Tr(L"Match case")}, {wholeWordBox_, Tr(L"Whole word")}, {modeLabel_, Tr(L"Mode")},
         {selectionBox_, Tr(L"In selection")}, {escapesBox_, Tr(L"Escapes")}, {hexBox_, Tr(L"Hex bytes")},
         {historyButton_, Tr(L"History")}, {resultButton_, Tr(L"Matches")}, {previousButton_, Tr(L"Previous")}, {nextButton_, Tr(L"Next")},
         {countButton_, counting_ || binaryIndexing_.valid() ? Tr(L"Cancel") : Tr(L"Count")}, {closeButton_, Tr(L"Close")},
         {replaceButton_, Tr(L"Replace")}, {replaceAllButton_, replacing_ ? Tr(L"Cancel") : Tr(L"Replace All")},
         {expandReplaceButton_, replaceVisible_ ? Tr(L"Hide Replace") : Tr(L"Replace")}})
        SetWindowTextW(control, Tr(label));
    if (findHost_)
        SetWindowTextW(findHost_, Tr(replaceVisible_ ? L"Find and Replace" : L"Find"));
    searchStatus_.clear();
    formatStatus_.clear();
    UpdateTitle();
    UpdateStatus();
    UpdateMenu();
}

void Editor::Activate() {
    QueueLinks();
    if (filter_.Visible())
        filter_.Focus();
    else
        SetFocus(editor_);
    PostMessageW(window, editorCheckFile, 0, 0);
    UpdateMenu();
    if (!loadError_.empty())
        Error(std::exchange(loadError_, {}));
}

void Editor::WorkspaceChanged() {
    if (findHost_)
        SetWindowLongPtrW(findHost_, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(Owner()));
    matchList_.SetOwner(Owner());
    UpdateDpi();
}

bool Editor::IsEmpty() const {
    return FilePath().empty() && document_.FailedPath().empty() && !loading_.valid() && !saving_.Running() && !Dirty();
}

bool Editor::ConfirmClose() {
    return loading_.valid() || ConfirmDiscard();
}

ViewPosition Editor::View() const {
    if (pendingView_)
        return *pendingView_;
    const auto get = [&](UINT command) { return static_cast<std::uint64_t>(Sci(command)); };
    if (viewport_) {
        const auto here = SourcePosition(Sci(SCI_GETCURRENTPOS));
        const auto [start, end] = viewportSelection_.value_or(std::pair{here, here});
        auto top = viewportRows_.Locate(*viewport_, topRow_);
        if (!viewportRows_.WrapColumns())
            top.column = leftColumn_;
        if (restoreAnchor_)
            top = *restoreAnchor_;
        return {static_cast<std::uint64_t>(reverseSelection_ ? end : start),
                static_cast<std::uint64_t>(reverseSelection_ ? start : end), top.line, top.column};
    }
    if (binarySize_)
        return {get(SCI_GETANCHOR), get(SCI_GETCURRENTPOS), topRow_, get(SCI_GETXOFFSET)};
    const auto row = get(SCI_GETFIRSTVISIBLELINE);
    const auto line = static_cast<std::uint64_t>(Sci(SCI_DOCLINEFROMVISIBLE, row));
    const auto subline = row - Sci(SCI_VISIBLEFROMDOCLINE, line);
    return {get(SCI_GETANCHOR), get(SCI_GETCURRENTPOS), line, get(SCI_GETXOFFSET), subline};
}

void Editor::RestoreView(ViewPosition view) {
    if (loading_.valid()) {
        pendingView_ = view;
        return;
    }
    pendingView_.reset();
    if (binarySize_) {
        topRow_ = std::min(view.top, ScrollLimit(false));
        RenderHexWindow();
    }
    const auto length = static_cast<std::uint64_t>(Doc(SCI_GETLENGTH));
    const auto start = static_cast<Position>(std::min(view.anchor, length));
    const auto end = static_cast<Position>(std::min(view.caret, length));
    if (viewport_) {
        viewportSelection_ = std::minmax(start, end);
        reverseSelection_ = start > end;
        const auto line = std::min<std::size_t>(view.top, viewport_->Lines() - 1);
        leftColumn_ = viewportRows_.WrapColumns() ? 0 : std::min(view.left, viewport_->MaxWidth());
        topRow_ = viewportRows_.Row(*viewport_, line, view.left);
        if (settings_.wrap && !viewportRows_.WrapColumns())
            restoreAnchor_ = ViewportRows::Location{line, view.left};
        RenderViewport();
    } else {
        Reveal(start, end);
        Sci(SCI_SETSEL, start, end);
        if (!binarySize_)
            Sci(SCI_SCROLLVERTICAL, std::min<std::uint64_t>(view.top, Sci(SCI_GETLINECOUNT) - 1),
                std::min(view.subline, length));
        Sci(SCI_SETXOFFSET, std::min<std::uint64_t>(view.left, INT_MAX));
    }
    UpdateStatus();
}

SearchBuffer Editor::SearchInput() const {
    SearchBuffer buffer;
    auto& target = buffer.target;
    target.path = loading_.valid() ? document_.PendingPath() : FilePath();
    target.label = target.path.empty() ? UntitledName() : target.path.filename().wstring();
    target.tab = window;
    target.document = documentId_;
    target.revision = *revision_;
    target.encoding = document_.TextEncoding();
    if (!loading_.valid() && !binarySize_ && target.encoding != Encoding::mixedUtf8)
        buffer.text = Source();
    return buffer;
}

RevealResult Editor::RevealHit(const FileHit& hit) {
    const auto& target = hit.target;
    if (loading_.valid())
        return RevealResult::waiting;
    // Never apply an old byte range to a new revision, even if Windows
    // has recycled a closed tab's HWND or a path now names another file.
    if (target.tab) {
        if (target.tab != window || target.document != documentId_ || target.revision != *revision_)
            return RevealResult::stale;
    } else if (Dirty() || !target.version.Matches(document_.Current().snapshot) ||
               target.encoding != document_.TextEncoding() || external_ != DiskChange::unchanged ||
               (reloadEnabled_ && !target.version.Matches(logCursor_.source))) {
        return RevealResult::stale;
    }
    if (binarySize_ || hit.range.end > static_cast<std::size_t>(Doc(SCI_GETLENGTH)))
        return RevealResult::stale;
    StopFind();
    pendingPatternNavigation_.reset();
    filter_.Close();
    JumpRange(hit.range.begin, hit.range.end);
    SetFocus(editor_);
    return RevealResult::shown;
}

SessionTab Editor::Session() const {
    return loading_.valid() ? SessionTab{document_.PendingPath(), document_.PendingOptions(), languageOverride_,
                                         pendingView_.value_or(ViewPosition{})} :
        SessionTab{FilePath(), document_.CurrentOptions(), languageOverride_, View()};
}

void Editor::Changed(const SCNotification& change) {
    QueueLinks(true);
    ++*revision_;
    if (!appending_ && change.length > 0) {
        const auto line = change.linesAdded ? Doc(SCI_LINEFROMPOSITION, change.position) : 0;
        navigation_.Modified(change.position, change.length, (change.modificationType & SC_MOD_INSERTTEXT) != 0,
                             line, change.linesAdded);
    } else if (!change.length) {
        // A bulk operation invalidates arbitrary byte positions.
        navigation_ = {};
    }
    // Coalesce the delete/insert pair of a paste, and never switch lexers
    // inside SCN_MODIFIED. The viewport and the normal editor share this path.
    if (!languageQueued_ && !binarySize_ && !loading_.valid()) {
        const auto length = Doc(SCI_GETLENGTH);
        const auto previous = length + ((change.modificationType & SC_MOD_INSERTTEXT) ? -change.length : change.length);
        const bool crossedLimit = (length < automaticHighlightLimit) != (previous < automaticHighlightLimit) ||
            (!automaticSyntax_ && (length < longLineHighlightLimit) != (previous < longLineHighlightLimit));
        if (crossedLimit || (!languageOverride_ && extensionLanguage_ == Language::plain &&
                             change.position < languageSampleSize))
            languageQueued_ = PostMessageW(window, refreshEditedLanguage, 0, 0) != FALSE;
    }
    if (preview_) {
        previewScrollRow_.reset();
        preview_->Edited(change.position);
    }
    if (!appending_) {
        filter_.Close();
        if (reloadEnabled_)
            StopMonitoring();
        else
            ++monitorGeneration_;
    }
    QueueLogPaint();
    if (viewport_ && change.linesAdded)
        ShiftBookmarks(change);
    if (draftBase_.id)
        draftBase_.Edit(change.position, change.modificationType & SC_MOD_INSERTTEXT ? change.length : 0,
                        Doc(SCI_GETLENGTH));
}

void Editor::ShiftBookmarks(const SCNotification& change) {
    const auto line = Doc(SCI_LINEFROMPOSITION, change.position);
    const bool atStart = Doc(SCI_POSITIONFROMLINE, line) == change.position;
    bookmarks_.Shift(line + (atStart ? 0 : 1), change.linesAdded);
}

RecoveryDraft Editor::CaptureDraft(const SessionStore& store) {
    RecoveryDraft draft;
    draft.documentId = documentId_;
    const auto session = Session();
    draft.source = session.path;
    draft.options = session.options;
    draft.language = session.language;
    draft.view = session.view;
    draft.untitledNumber = session.path.empty() ? untitledNumber_ : 0;
    if (!Dirty() || binarySize_) {
        draft.clean = true;
        return draft;
    }
    draft.source = FilePath().empty() ? recoveredSource_ : FilePath();
    draft.encoding = document_.TextEncoding();
    draft.hasBom = document_.HasBom();
    draft.eol = static_cast<int>(Sci(SCI_GETEOLMODE));
    const auto source = Source();
    if (source.size <= inlineDraftLimit) {
        draftBase_ = {};
    } else {
        auto base = draftBase_;
        base.suffix = std::min(base.suffix, base.size - base.prefix);
        if (!store.HasBase(base.id) || base.prefix + base.suffix > source.size ||
            source.size - base.prefix - base.suffix > inlineDraftLimit) {
            draftBase_ = {++nextDraftId, source.size, source.size, source.size};
            draft.base = {draftBase_.id, source.size, source.size, 0};
            draft.snapshot = source;
            return draft;
        }
        draft.base = base;
    }
    draft.text.resize(source.size - draft.base.prefix - draft.base.suffix);
    if (!source.read(draft.base.prefix, draft.text))
        throw std::runtime_error("Draft snapshot unavailable");
    return draft;
}

bool Editor::RestoreDraft(RecoveryDraft draft, const TextSource* results) {
    if (!IsEmpty())
        return false;
    try {
        const auto size = results ? results->size : draft.Size();
        const auto flags = (size >= INT_MAX / 2u ? SC_DOCUMENTOPTION_TEXT_LARGE : 0) |
                           (size >= sectionedDocumentThreshold ? SC_DOCUMENTOPTION_STYLES_NONE : 0);
        Loader loader(reinterpret_cast<Scintilla::ILoader*>(Sci(SCI_CREATELOADER, 0, flags)));
        if (!loader)
            return false;
        auto result = results ? LoadSnapshot(*results, std::move(loader)) : LoadDraft(draft, std::move(loader));
        if (!result.loader)
            return false;
        if (!results)
            result.eolMode = draft.eol;
        pendingView_ = draft.view;
        return AttachDocument(std::move(result), &draft);
    } catch (...) {
        return false;
    }
}

void Editor::SetLanguage(std::optional<Language> language) {
    InvalidateFormat();
    languageOverride_ = language;
    logOverride_.reset();
    syntaxOverride_.reset();
    RefreshLanguage(true);
    SendMessageW(Owner(), editorDraftChanged, 0, 0);
}

void Editor::ConfigureDocument() {
    folding_ = Language::plain;
    navigation_ = {};
    undoGrouping_.Reset();
    Sci(SCI_SETCODEPAGE, SC_CP_UTF8);
    Sci(SCI_SETUNDOCOLLECTION, 1);
    Sci(SCI_EMPTYUNDOBUFFER);
    Sci(SCI_SETUNDOSELECTIONHISTORY, binarySize_ || storage_ ? SC_UNDO_SELECTION_HISTORY_DISABLED :
        SC_UNDO_SELECTION_HISTORY_ENABLED | SC_UNDO_SELECTION_HISTORY_SCROLL);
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
    const auto filter = std::wstring(Tr(L"Text and source files")) + L'\0' +
        L"*.txt;*.log;*.c;*.cpp;*.h;*.hpp;*.py;*.sh;*.js;*.json;*.xml;*.ts;*.tsx;*.cs;*.go;*.rs;*.css;*.yaml;*.yml;*.toml;*.ini;*.md;*.html;*.sql;*.java;*.vb;*.ps1" + L'\0' +
        Tr(L"All files") + L'\0' + L"*.*" + L'\0';
    dialog.lpstrFilter = filter.c_str();
    dialog.nFilterIndex = 2;
    dialog.lpstrFile = buffer.data();
    dialog.nMaxFile = static_cast<DWORD>(buffer.size());
    dialog.lpstrDefExt = save ? L"txt" : nullptr;
    dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | OFN_DONTADDTORECENT |
                   (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    const auto selected = save ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog);
    if (!selected) {
        if (CommDlgExtendedError())
            Error(Tr(L"Could not open the file dialog."));
        return {};
    }
    return Path(buffer.c_str());
}

void Editor::Error(const std::wstring& text) const {
    MessageBoxW(Owner(), text.c_str(), L"FEditor", MB_OK | MB_ICONERROR);
}

bool Editor::ConfirmDiscard() {
    if (!FlushSave())
        return false;
    if (!Dirty())
        return true;
    const auto& path = FilePath().empty() ? recoveredSource_ : FilePath();
    const auto prompt = TrFormat(L"Save changes to {}?", path.empty() ? UntitledName() : path.filename().wstring());
    const auto choice = MessageBoxW(Owner(), prompt.c_str(),
                                    L"FEditor", MB_YESNOCANCEL | MB_ICONQUESTION);
    return choice == IDNO || (choice == IDYES && Save(false) && FlushSave());
}

void Editor::Open(DocumentPath file, OpenOptions options, bool discardConfirmed) {
    if (file.path.empty() || loading_.valid() || saving_.Running())
        return;
    if (FileInOtherTab(file)) {
        Error(Tr(L"File already open."));
        return;
    }
    if (!discardConfirmed && !ConfirmDiscard())
        return;
    filter_.Close();
    matchList_.Close();
    std::error_code error;
    const auto size = file.snapshot.status == FileStatus::present ?
        file.snapshot.version.size : std::filesystem::file_size(file.path, error);
    const bool largePositions = !error && size >= std::numeric_limits<int>::max() / 2u;
    // For large inputs, let AddData allocate on the loader thread.
    const auto reserve = error || options.binary || size >= sectionedDocumentThreshold ? 0 : size;
    // Even UTF-16 ASCII decodes to at least half the input bytes, excluding its BOM.
    constexpr auto unstyledThreshold = sectionedDocumentThreshold * 2 + 4;
    const bool unstyled = !error && size >= unstyledThreshold;
    const auto optionsMask = (largePositions ? SC_DOCUMENTOPTION_TEXT_LARGE : SC_DOCUMENTOPTION_DEFAULT) |
        (unstyled ? SC_DOCUMENTOPTION_STYLES_NONE : 0);
    Loader loader(reinterpret_cast<Scintilla::ILoader*>(Sci(SCI_CREATELOADER, reserve, optionsMask)));
    if (!loader) {
        Error(Tr(L"Could not allocate a document loader."));
        return;
    }
    stopLoading_ = std::stop_source{};
    try {
        loading_ = std::async(std::launch::async, LoadText, file.path, std::move(loader),
                              options, stopLoading_.get_token(), !options.binary, unstyled ? unstyledThreshold : 0,
                              (reloadEnabled_ || LogExtension(file.path)) && !options.binary &&
                              options.encoding != Encoding::mixedUtf8);
    } catch (const std::exception&) {
        Error(Tr(L"Could not start the file loading thread."));
        return;
    }
    if (!document_.Current().SameFile(file)) {
        languageOverride_.reset();
        logOverride_.reset();
        StopMonitoring();
    }
    ++monitorGeneration_;
    StopReplace();
    document_.BeginOpen(std::move(file), options);
    InvalidateFormat();
    stopBinarySearch_.request_stop();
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
    const bool automatic = std::exchange(automaticOpen_, false);
    const bool toEnd = std::exchange(resumeEnd_, false);
    if (closing_) {
        DestroyWindow(window);
        return;
    }
    Sci(SCI_SETREADONLY, readOnly_ || storage_ || binarySize_);
    if ((result.loader || result.binarySize) && FileInOtherTab({document_.PendingPath(), result.source})) {
        result.loader.reset();
        result.binarySize.reset();
        result.error = Tr(L"File already open.");
    }
    if (!result.loader && !result.binarySize) {
        document_.OpenFailed();
        pendingView_.reset();
        UpdateTitle();
        UpdateMenu();
        UpdateStatus();
        if (automatic) {
            external_ = DiskChange::unavailable;
            UpdateStatus();
            SetTimer(window, fileTimer, 1000, nullptr);
        } else if (IsWindowVisible(window))
            Error(result.error);
        else
            loadError_ = std::move(result.error);
        return;
    }
    if (AttachDocument(std::move(result), nullptr)) {
        if (toEnd && following_)
            JumpDocument(true);
        if (reloadEnabled_)
            SetTimer(window, fileTimer, 400, nullptr);
    }
}

bool Editor::AttachDocument(LoadResult result, RecoveryDraft* draft) {
    ResetMatchIndex();
    StopFind();
    StopReplace();
    stopBinarySearch_.request_stop();
    searchScope_.reset();
    SendMessageW(selectionBox_, BM_SETCHECK, BST_UNCHECKED, 0);
    emptyMatch_.reset();
    binaryMatch_.reset();
    Bookmarks retained;
    if (!draft && !result.binarySize && !binarySize_ && !FilePath().empty() &&
        document_.PendingPath() == FilePath()) {
        if (viewport_) {
            retained = std::move(bookmarks_);
        } else {
            for (auto line = Sci(SCI_MARKERNEXT, 0, 1); line >= 0; line = Sci(SCI_MARKERNEXT, line + 1, 1))
                retained.Append(line);
        }
    }
    const bool sectioned = result.longestLine >= sectionedLineThreshold ||
                           result.length >= sectionedDocumentThreshold || result.lineCount >= sectionedLineCount;
    if (sectioned && !storage_) {
        storage_ = CreateWindowW(L"Scintilla", L"", WS_CHILD, 0, 0, 0, 0,
                                 window, nullptr, instance, nullptr);
        if (!storage_) {
            document_.OpenFailed();
            UpdateMenu();
            UpdateStatus();
            Error(Tr(L"Could not create the large file view."));
            return false;
        }
    } else if (!sectioned) {
        LeaveSectionedView();
    }
    ++*revision_;
    bookmarks_ = {};
    draftBase_ = {};
    restoreAnchor_.reset();
    reverseSelection_ = false;
    recovered_ = draft != nullptr;
    if (draft) {
        recoveredSource_ = draft->source;
        document_.SetDraftEncoding(draft->encoding, draft->hasBom);
        languageOverride_ = draft->language;
    } else {
        document_.Opened(result);
        recoveredSource_.clear();
    }
    loadError_.clear();
    binarySize_ = result.binarySize;
    indentWidth_ = jsonIndentWidth;
    spaces_ = false;
    previewScrollRow_.reset();
    if (binarySize_ || document_.TextEncoding() == Encoding::mixedUtf8) {
        preview_.reset();
        previewEnabled_ = false;
        previewManual_ = false;
    } else if (preview_) {
        preview_->Edited(0, 1);
    }
    logCursor_ = {result.source, std::move(result.rawTail)};
    external_ = DiskChange::unchanged;
    if (binarySize_ || document_.TextEncoding() == Encoding::mixedUtf8)
        StopMonitoring();
    topRow_ = renderedHexRow_ = 0;
    automaticSyntax_ = result.longestLine < longLineHighlightLimit;
    syntaxOverride_.reset();
    extensionLanguage_ = DetectLanguage(draft ? recoveredSource_ : FilePath());
    if (!draft)
        SendMessageW(Owner(), editorFileOpened, reinterpret_cast<WPARAM>(window), 0);
    if (binarySize_ && replaceVisible_)
        ShowFind(true);
    highlighted_ = false;
    searchStatus_.clear();
    if (binarySize_) {
        Sci(SCI_SETTECHNOLOGY, SC_TECHNOLOGY_DEFAULT);
        Sci(SCI_SETDOCPOINTER, 0, 0);
        Sci(SCI_SETREADONLY, 1);
        ConfigureDocument();
        Sci(SCI_SETVSCROLLBAR, 0);
        Layout();
        RenderHexWindow();
        if (pendingView_)
            RestoreView(*pendingView_);
        QueryChanged();
        return true;
    }
    const auto doc = reinterpret_cast<LPARAM>(result.loader.release()->ConvertToDocument());
    if (sectioned) {
        Sci(SCI_SETDOCPOINTER, 0, 0);
        Doc(SCI_SETWRAPMODE, SC_WRAP_NONE);
    }
    Sci(SCI_SETTECHNOLOGY, sectioned ? SC_TECHNOLOGY_DEFAULT : SC_TECHNOLOGY_DIRECTWRITE);
    Doc(SCI_SETDOCPOINTER, 0, doc);
    Doc(SCI_RELEASEDOCUMENT, 0, doc);
    Doc(SCI_SETCODEPAGE, SC_CP_UTF8);
    if (sectioned) {
        Doc(SCI_SETUNDOCOLLECTION, 1);
        Doc(SCI_SETMODEVENTMASK, SC_MOD_BEFOREINSERT | SC_MOD_BEFOREDELETE | SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT | SC_MOD_CONTAINER);
        Doc(SCI_SETEOLMODE, result.eolMode);
        Doc(SCI_SETUNDOSELECTIONHISTORY, SC_UNDO_SELECTION_HISTORY_ENABLED);
        viewport_ = std::move(result.viewport);
        viewportRows_ = ViewportRows(*viewport_, 0);
        displayed_.clear();
        viewportSelection_.reset();
        topRow_ = leftColumn_ = 0;
        Sci(SCI_SETTECHNOLOGY, SC_TECHNOLOGY_DEFAULT);
        Sci(SCI_SETVSCROLLBAR, 0);
        Sci(SCI_SETHSCROLLBAR, 0);
        Sci(SCI_SETMARGINTYPEN, 0, SC_MARGIN_RTEXT);
        Sci(SCI_MARGINSETSTYLEOFFSET, 0);
        Sci(SCI_EOLANNOTATIONSETSTYLEOFFSET, 0);
        Sci(SCI_EOLANNOTATIONSETVISIBLE, EOLANNOTATION_STANDARD);
        viewportDirty_ = true;
    }
    Sci(SCI_SETEOLMODE, result.eolMode);
    Doc(SCI_SETREADONLY, readOnly_);
    retained.Truncate(Doc(SCI_GETLINECOUNT));
    if (sectioned)
        bookmarks_ = std::move(retained);
    else
        for (auto line = retained.Find(0, false); line >= 0; line = retained.Find(line + 1, false))
            Sci(SCI_MARKERADD, line, 0);
    ConfigureDocument();
    if (sectioned)
        UpdateViewport();
    if (pendingView_)
        RestoreView(*pendingView_);
    QueryChanged();
    return true;
}

void Editor::ConfigureSyntax() {
    // A plain document has no lexer to advance SCI_GETENDSTYLED. Repeated
    // idle styling after a long scroll would starve the UI's refresh timers.
    Sci(SCI_SETIDLESTYLING, syntaxEnabled_ && !viewport_ ? SC_IDLESTYLING_TOVISIBLE : SC_IDLESTYLING_NONE);
    const auto syntax = syntaxEnabled_ ? language_ : Language::plain;
    const auto next = !viewport_ && !binarySize_ && SupportsFolding(syntax) ? syntax : Language::plain;
    const bool keep = next != Language::plain && next == folding_;
    if (!keep && folding_ != Language::plain)
        Sci(SCI_FOLDALL, SC_FOLDACTION_EXPAND);
    folding_ = next;
    ApplySyntax(editor_, syntax, keep);
    ConfigureFolding(editor_, folding_);
    HIGHCONTRASTW contrast{sizeof(contrast)};
    const bool highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
                              (contrast.dwFlags & HCF_HIGHCONTRASTON);
    for (const auto id : {linkColor, linkUnderline}) {
        Sci(SCI_INDICSETSTYLE, id, id == linkColor ? INDIC_TEXTFORE : INDIC_PLAIN);
        Sci(SCI_INDICSETFORE, id, highContrast ? GetSysColor(COLOR_HOTLIGHT) : RGB(0, 102, 204));
        Sci(SCI_INDICSETHOVERFORE, id, highContrast ? GetSysColor(COLOR_HOTLIGHT) : RGB(0, 74, 153));
    }
    QueueLinks(true);
    if (syntaxEnabled_ && !viewport_ && Sci(SCI_GETLENGTH) <= languageSampleSize)
        Sci(SCI_COLOURISE, 0, -1);
    if (syntaxBuffer_)
        DestroyWindow(std::exchange(syntaxBuffer_, nullptr));
    if (!viewport_ || !syntaxEnabled_)
        return;

    // Keep the palette on the projection, but never give the lexer soft wraps.
    Sci(SCI_SETILEXER, 0, 0);
    syntaxBuffer_ = CreateWindowW(L"Scintilla", L"", WS_CHILD, 0, 0, 0, 0, window, nullptr, instance, nullptr);
    if (syntaxBuffer_) {
        SendMessageW(syntaxBuffer_, SCI_SETMODEVENTMASK, 0, 0);
        SendMessageW(syntaxBuffer_, SCI_SETUNDOCOLLECTION, 0, 0);
        SendMessageW(syntaxBuffer_, SCI_SETCODEPAGE, SC_CP_UTF8, 0);
        ApplySyntax(syntaxBuffer_, language_);
    }
}

void Editor::StyleViewport(std::vector<char>& styles) {
    // Lex real source bytes with bounded look-behind. Split horizontally clipped
    // lines into separate runs so gaps of many megabytes are never materialized.
    constexpr Position context = 16 * 1024;
    constexpr Position runLimit = 64 * 1024;
    const auto length = Doc(SCI_GETLENGTH);
    std::vector<char> pairs;
    for (std::size_t first = 0; first < displayed_.size();) {
        const auto start = displayed_[first].begin;
        auto last = first + 1;
        while (last < displayed_.size() && displayed_[last].end - start <= runLimit &&
               displayed_[last].begin - displayed_[last - 1].end <= 1024)
            ++last;
        const auto lookback = first == 0 ? context : 2048;
        const auto line = Doc(SCI_LINEFROMPOSITION, start);
        auto begin = Doc(SCI_POSITIONFROMLINE, std::max<Position>(0, line - 64));
        if (start - begin > lookback)
            begin = Doc(SCI_POSITIONAFTER, start - lookback - 1);
        const auto end = displayed_[last - 1].end;
        const auto bytes = viewportRead_(begin, std::min(length, end + 256) - begin);
        if (end > start && !bytes.empty()) {
            SendMessageW(syntaxBuffer_, SCI_CLEARALL, 0, 0);
            SendMessageW(syntaxBuffer_, SCI_ADDTEXT, bytes.size(), reinterpret_cast<LPARAM>(bytes.data()));
            // Stop before artificial EOF so an open string keeps its token style.
            const auto clipped = bytes.size() < static_cast<std::size_t>(length - begin);
            SendMessageW(syntaxBuffer_, SCI_COLOURISE, 0, clipped ? end - begin + 128 : -1);
            pairs.resize(2 * (end - start + 1));
            Sci_TextRangeFull range{{start - begin, end - begin}, pairs.data()};
            SendMessageW(syntaxBuffer_, SCI_GETSTYLEDTEXTFULL, 0, reinterpret_cast<LPARAM>(&range));
            for (auto i = first; i < last; ++i) {
                const auto& row = displayed_[i];
                for (auto pos = row.begin; pos < row.end; ++pos)
                    styles[row.local + pos - row.begin] = pairs[2 * (pos - start) + 1];
            }
        }
        first = last;
    }
}

void Editor::RefreshLanguage(bool force) {
    languageQueued_ = false;
    if (loading_.valid())
        return;
    auto detected = binarySize_ ? Language::plain : languageOverride_.value_or(extensionLanguage_);
    bool log = logOverride_.value_or(!languageOverride_ && LogExtension(FilePath()));
    const auto length = Doc(SCI_GETLENGTH);
    bool strongMarkdown = false;
    if (!languageOverride_ && detected == Language::plain && length > 0 && !binarySize_) {
        char sample[languageSampleSize + 1];
        const auto end = std::min<Position>(length, languageSampleSize);
        Sci_TextRangeFull range{{0, end}, sample};
        if (Doc(SCI_GETTEXTRANGEFULL, 0, reinterpret_cast<LPARAM>(&range)) == end) {
            const std::string_view head(sample, static_cast<std::size_t>(end));
            detected = GuessLanguage(head, &strongMarkdown);
            if (!logOverride_ && !log && detected == Language::plain)
                log = LooksLikeLog(head);
        }
    }
    log = log && !binarySize_;
    const bool automatic = viewport_ || length < longLineHighlightLimit ||
                           (automaticSyntax_ && length < automaticHighlightLimit);
    const bool enabled = !log && document_.TextEncoding() != Encoding::mixedUtf8 &&
                         detected != Language::plain && syntaxOverride_.value_or(automatic);
    const bool wantPreview = !log && detected == Language::markdown &&
        !settings_.manualPreview && (languageOverride_ || strongMarkdown ||
            (extensionLanguage_ == Language::markdown && previewEnabled_));
    const bool autoPreview = !previewManual_ && !binarySize_ && document_.TextEncoding() != Encoding::mixedUtf8;
    if (!force && detected == language_ && enabled == syntaxEnabled_ && log == logColors_ &&
        (!autoPreview || wantPreview == previewEnabled_))
        return;
    logColors_ = log;
    language_ = detected;
    syntaxEnabled_ = enabled;
    // Auto-preview inferred Markdown, but keep explicit per-tab choices.
    // Opening a named .md file retains the existing opt-in split view.
    if (autoPreview && wantPreview != previewEnabled_) {
        if (IsWindowVisible(window))
            ShowPreview(wantPreview);
        else
            previewEnabled_ = wantPreview;
    }
    Doc(SCI_SETUSETABS, !spaces_ && language_ != Language::json);
    Doc(SCI_SETINDENT, indentWidth_);
    Doc(SCI_SETTABWIDTH, indentWidth_);
    ConfigureSyntax();
    LogPalette();
    marginDigits_ = -1;
    if (viewport_)
        ApplySettings(settings_);
    else
        UpdateMargin();
    UpdateMenu();
    UpdateStatus();
    QueueHighlight();
}

bool Editor::FormatAvailable() const {
    const auto language = language_;
    return !loading_.valid() && !saving_.Running() && !readOnly_ && !formatting_.Running() && !binarySize_ &&
           document_.TextEncoding() != Encoding::mixedUtf8 && CanFormat(language) &&
           (!storage_ || language == Language::json || HasLayoutFormatter(language));
}

void Editor::InvalidateFormat() {
    if (formatting_.Running())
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
    const auto mode = Sci(SCI_GETEOLMODE);
    const std::string_view eol = mode == SC_EOL_LF ? "\n" : mode == SC_EOL_CR ? "\r" : "\r\n";
    try {
        stopFormatting_ = std::stop_source{};
        formatting_.Start(window, formatProgress,
            [this, language, path = FilePath(), source = Source(), eol, indent = indentWidth_,
             toCopy = storage_ != nullptr, stop = stopFormatting_.get_token()]() -> FormatResult {
                // Only the UI reads Scintilla, in bounded revision-checked
                // chunks. Large layout jobs spill both input and output.
                if (toCopy && HasLayoutFormatter(language)) {
                    ScratchText snapshot;
                    std::string block(256 * 1024, '\0');
                    for (std::size_t i = 0; i < source.size; i += block.size()) {
                        const auto count = std::min(block.size(), source.size - i);
                        if (stop.stop_requested() || !formatting_.Read(source, i, std::span(block).first(count)))
                            return {{}, Tr(L"Could not read the document to format it.")};
                        snapshot.Append(std::string_view(block).substr(0, count));
                    }
                    return FormatLayout(language, snapshot.Text(), eol, stop, indent, true);
                }
                std::string text(source.size, '\0');
                for (std::size_t i = 0; i < source.size; i += 256 * 1024) {
                    const auto count = std::min<std::size_t>(256 * 1024, source.size - i);
                    if (stop.stop_requested() || !formatting_.Read(source, i, std::span(text).subspan(i, count)))
                        return {{}, Tr(L"Could not read the document to format it.")};
                }
                return FormatDocument(language, path, std::move(text), eol, stop, indent);
            });
    } catch (const std::exception&) {
        Error(Tr(L"Could not start formatting."));
        return;
    }
    formatStatus_ = Tr(L"Formatting…");
    UpdateMenu();
    UpdateStatus();
    SetTimer(window, formatTimer, 10, nullptr);
}

void Editor::FinishFormat() {
    if (!IsWindowVisible(window) || !IsWindowEnabled(Owner()) || !formatting_.Poll())
        return;
    KillTimer(window, formatTimer);
    FormatResult result;
    try {
        result = formatting_.Wait();
    } catch (const std::exception&) {
        result.error = Tr(L"Could not finish formatting the document.");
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
    bool unchanged = result.unchanged;
    bool valid = true;
    if (result.snapshot) {
        // The worker already compared the streamed bytes. Do not move
        // the document gap or touch every page on the UI thread.
        valid = storage_ && !result.snapshot->Text().empty();
    } else {
        const auto original = reinterpret_cast<const char*>(Doc(SCI_GETCHARACTERPOINTER));
        const std::string_view before(original ? original : "", original ? length : 0);
        valid = original && (!result.text.empty() || before.find_first_not_of(" \t\r\n") == before.npos);
        unchanged = before == result.text;
    }
    if (!valid) {
        formatStatus_.clear();
        UpdateStatus();
        Error(Tr(L"Formatter returned no text."));
        return;
    }
    if (result.text.size() >= std::numeric_limits<int>::max()) {
        formatStatus_.clear();
        UpdateStatus();
        Error(Tr(L"The formatted document is too large."));
        return;
    }
    if (unchanged) {
        formatStatus_ = Tr(L"Already formatted");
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
            Error(Tr(L"Choose a different file for the formatted copy."));
            return;
        }
        StartSave(std::move(destination), {}, {}, std::move(result));
        return;
    }
    const auto location = [&](LRESULT position) {
        return std::pair{Sci(SCI_LINEFROMPOSITION, position), Sci(SCI_GETCOLUMN, position)};
    };
    const auto caret = location(Sci(SCI_GETCURRENTPOS));
    const auto anchor = location(Sci(SCI_GETANCHOR));
    const auto firstVisible = Sci(SCI_GETFIRSTVISIBLELINE);
    Sci(SCI_SETSTATUS, SC_STATUS_OK);
    const UndoTransaction operation(editor_);
    Sci(SCI_SETTARGETRANGE, 0, length);
    Sci(SCI_REPLACETARGETMINIMAL, result.text.size(), reinterpret_cast<LPARAM>(result.text.data()));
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
        Error(Tr(L"Scintilla could not apply the formatting result."));
        return;
    }
    formatStatus_ = Tr(L"Formatted");
    UpdateStatus();
}

void Editor::CompareDisk(const Path& path, bool modal) {
    if (loading_.valid() || saving_.Running() || binarySize_ || path.empty())
        return;
    try {
        CompareRequest request;
        request.left = path;
        request.leftTitle = std::wstring(Tr(L"On disk")) + L" — " + path.wstring();
        request.rightTitle = std::wstring(Tr(L"Editing")) + L" — " +
            (FilePath().empty() ? UntitledName() : FilePath().wstring());
        request.valid = true;
        request.rightEncoding = document_.TextEncoding();
        if (path == FilePath())
            request.leftOptions = document_.CurrentOptions();
        const auto source = Source();
        auto& bytes = request.rightBytes.emplace();
        bytes.resize(source.size);
        if ((!bytes.empty() && !source.read(0, std::span<char>(bytes))) ||
            !ShowComparison(Owner(), std::move(request), settings_, modal))
            Error(Tr(L"Comparison failed."));
    } catch (...) {
        Error(Tr(L"Comparison failed."));
    }
}

enum class ConflictChoice : int { compare = 99, reload, saveAs, overwrite };

int AskSaveConflict(HWND owner, const DocumentPath& destination, FileStatus status, bool canReload) {
    TASKDIALOG_BUTTON buttons[4]{};
    UINT count = 0;
    if (status == FileStatus::present)
        buttons[count++] = {static_cast<int>(ConflictChoice::compare), Tr(L"Compare")};
    if (canReload && status == FileStatus::present)
        buttons[count++] = {static_cast<int>(ConflictChoice::reload), Tr(L"Reload from Disk")};
    buttons[count++] = {static_cast<int>(ConflictChoice::saveAs), Tr(L"Save As…")};
    if (status != FileStatus::unavailable)
        buttons[count++] = {static_cast<int>(ConflictChoice::overwrite), Tr(L"Overwrite")};
    std::wstring details = destination.path.wstring() + L"\n\n";
    if (status == FileStatus::missing)
        details += Tr(L"File missing. Overwrite recreates it.");
    else if (status == FileStatus::unavailable)
        details += Tr(L"File version unavailable.");
    else
        details += Tr(L"File changed on disk. Overwrite replaces it.");
    if (canReload && status == FileStatus::present)
        details += Tr(L" Reload discards edits.");
    TASKDIALOGCONFIG dialog{};
    dialog.cbSize = sizeof(dialog);
    dialog.hwndParent = owner;
    dialog.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    dialog.pszWindowTitle = Tr(L"FEditor — Save Conflict");
    dialog.pszMainIcon = TD_WARNING_ICON;
    dialog.pszMainInstruction = Tr(L"Save conflict");
    dialog.pszContent = details.c_str();
    dialog.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    dialog.nDefaultButton = IDCANCEL;
    dialog.pButtons = buttons;
    dialog.cButtons = count;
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

TextSource Editor::Source() const {
    // Never pass a gap-buffer pointer to a worker or move the gap to take a snapshot.
    return {static_cast<std::size_t>(Doc(SCI_GETLENGTH)),
        [this, alive = std::weak_ptr(revision_), version = *revision_](std::size_t offset, std::span<char> data) {
            const auto current = alive.lock();
            if (!current || *current != version)
                return false;
            const auto gap = static_cast<std::size_t>(Doc(SCI_GETGAPPOSITION));
            while (!data.empty()) {
                const auto size = offset < gap ? std::min(gap - offset, data.size()) : data.size();
                const auto bytes = reinterpret_cast<const char*>(Doc(SCI_GETRANGEPOINTER, offset, size));
                if (!bytes)
                    return false;
                std::memcpy(data.data(), bytes, size);
                offset += size;
                data = data.subspan(size);
            }
            return true;
        }};
}

bool Editor::Save(bool as, std::optional<Encoding> conversion) {
    if (saving_.Running() || loading_.valid() || binarySize_ || (conversion && document_.TextEncoding() == Encoding::mixedUtf8))
        return false;
    const auto suggestion = !FilePath().empty() ? FilePath().filename() :
        recovered_ && !recoveredSource_.empty() ? Path(Tr(L"Recovered ") + recoveredSource_.filename().wstring()) :
        Path(UntitledName() + L".txt");
    auto destination = DocumentPath::Inspect(as || FilePath().empty() ? ChoosePath(true, suggestion) : FilePath());
    return StartSave(std::move(destination), conversion);
}

bool Editor::StartSave(DocumentPath destination, std::optional<Encoding> conversion,
                       std::optional<FileSnapshot> confirmed, std::optional<FormatResult> copy) {
    if (destination.path.empty())
        return false;
    if (FileInOtherTab(destination)) {
        Error(Tr(L"Destination already open."));
        return false;
    }
    StopReplace();
    InvalidateFormat();
    savingTo_ = destination;
    savingEncoding_ = conversion;
    Doc(SCI_SETREADONLY, 1);
    try {
        saving_.Start(window, saveProgress,
            [this, document = document_, source = Source(), destination = std::move(destination),
             confirmed, conversion, copy = std::move(copy)]() mutable {
                if (copy) {
                    const auto text = copy->snapshot ? copy->snapshot->Text() : std::string_view(copy->text);
                    auto result = SaveText(destination.path, text, document.TextEncoding(),
                                           document.HasBom(), &destination.snapshot);
                    return SaveOutcome{std::move(result), {}, true};
                }
                TextSource stream{source.size, [&](std::size_t offset, std::span<char> data) {
                    return saving_.Read(source, offset, data);
                }};
                auto result = document.SaveFrom(destination, stream, confirmed ? &*confirmed : nullptr, conversion);
                return SaveOutcome{std::move(result), std::move(document)};
            });
    } catch (...) {
        Doc(SCI_SETREADONLY, readOnly_);
        Error(Tr(L"Could not save the document."));
        return false;
    }
    UpdateMenu();
    UpdateStatus();
    return true;
}

bool Editor::FinishSave(bool wait) {
    while (saving_.Running()) {
        if (!wait && !saving_.Poll())
            return false;
        auto [saved, document, copy] = saving_.Wait();
        Doc(SCI_SETREADONLY, readOnly_);
        const auto destination = std::exchange(savingTo_, {});
        const auto conversion = savingEncoding_;
        if (copy) {
            UpdateMenu();
            UpdateStatus();
            if (saved.status != SaveStatus::saved) {
                Error(saved.status == SaveStatus::conflict ? Tr(L"Destination changed. Choose it again.") : saved.error);
                return false;
            }
            if (!wait)
                Open(destination, OpenOptions{document_.TextEncoding()});
            return true;
        }
        if (saved.status == SaveStatus::saved) {
            document_ = std::move(document);
            ++monitorGeneration_;
            logCursor_ = {document_.Current().snapshot, {}};
            external_ = DiskChange::unchanged;
            recovered_ = false;
            recoveredSource_.clear();
            if (preview_)
                preview_->Changed(1);
            extensionLanguage_ = DetectLanguage(FilePath());
            RefreshLanguage();
            Doc(SCI_SETSAVEPOINT);
            UpdateTitle();
            UpdateMenu();
            UpdateStatus();
            SendMessageW(Owner(), editorFileOpened, reinterpret_cast<WPARAM>(window), 0);
            return true;
        }
        UpdateMenu();
        UpdateStatus();
        if (saved.status == SaveStatus::failed) {
            Error(saved.error.empty() ? Tr(L"Could not save the document.") : saved.error);
            return false;
        }
        const bool canReload = document_.Current().SameFile(destination);
        ConflictChoice choice;
        do {
            choice = static_cast<ConflictChoice>(AskSaveConflict(Owner(), destination, saved.snapshot.status, canReload));
            if (choice == ConflictChoice::compare)
                CompareDisk(destination.path, true);
            // Keep the original snapshot. SaveFrom rechecks it even if the file
            // changes again while the comparison is open.
        } while (choice == ConflictChoice::compare);
        switch (choice) {
        case ConflictChoice::reload:
            Open(DocumentPath::Inspect(FilePath()), document_.CurrentOptions(), true);
            return false;
        case ConflictChoice::saveAs:
            if (!Save(true, conversion))
                return false;
            break;
        case ConflictChoice::overwrite:
            if (!StartSave({destination.path, saved.snapshot}, conversion, saved.snapshot))
                return false;
            break;
        default:
            return false;
        }
    }
    return true;
}

void Editor::ConvertEol(int mode) {
    if (loading_.valid() || binarySize_ || Doc(SCI_GETREADONLY))
        return;
    const auto previous = Doc(SCI_GETEOLMODE);
    if (viewport_) {
        if (previous == mode) {
            const auto bytes = viewportRead_(0, Doc(SCI_GETLENGTH));
            const auto breaks = Doc(SCI_GETLINECOUNT) - 1;
            const bool uniform = mode == SC_EOL_CRLF ?
                std::ranges::count(bytes, '\r') == breaks && std::ranges::count(bytes, '\n') == breaks :
                bytes.find(mode == SC_EOL_CR ? '\n' : '\r') == bytes.npos;
            if (uniform)
                return;
        }
        auto view = BeginViewportEdit();
        undoGrouping_.Reset();
        const auto anchorLine = Doc(SCI_LINEFROMPOSITION, view.anchor);
        const auto caretLine = Doc(SCI_LINEFROMPOSITION, view.caret);
        view.anchor -= Doc(SCI_POSITIONFROMLINE, anchorLine);
        view.caret -= Doc(SCI_POSITIONFROMLINE, caretLine);
        const auto token = bulkHistoryToken | eolHistoryToken | previous | (mode << 2);
        {
            const UndoTransaction operation(storage_);
            convertingEol_ = bulkEdit_ = true;
            Doc(SCI_ADDUNDOACTION, token, UNDO_NONE);
            Doc(SCI_CONVERTEOLS, mode);
            Doc(SCI_ADDUNDOACTION, token, UNDO_NONE);
            Doc(SCI_SETEOLMODE, mode);
            Sci(SCI_SETEOLMODE, mode);
            view.anchor += Doc(SCI_POSITIONFROMLINE, anchorLine);
            view.caret += Doc(SCI_POSITIONFROMLINE, caretLine);
            Doc(SCI_SETSEL, view.anchor, view.caret);
        }
        EndViewportEdit(view);
        return;
    }
    const UndoTransaction operation(editor_);
    Sci(SCI_CONVERTEOLS, mode);
    if (previous != mode)
        Sci(SCI_ADDUNDOACTION, eolHistoryToken | previous | (mode << 2), UNDO_NONE);
    Sci(SCI_SETEOLMODE, mode);
    QueryChanged();
    UpdateMenu();
    UpdateStatus();
    SendMessageW(Owner(), editorDraftChanged, 0, 0);
}

bool Editor::Close() {
    if (loading_.valid()) {
        // The old document was already confirmed before starting the load.
        closing_ = true;
        stopLoading_.request_stop();
        return true;
    }
    if (!ConfirmDiscard())
        return false;
    SendMessageW(Owner(), editorWillClose, reinterpret_cast<WPARAM>(window), 0);
    InvalidateFormat();
    return DestroyWindow(window) != FALSE;
}

std::wstring Editor::SelectedFindText() {
    const auto [start, end] = Selection();
    const auto length = end - start;
    if (length <= 0 || length > maxFindTextLength * 4)
        return {};

    char bytes[maxFindTextLength * 4 + 1]{};
    Sci_TextRangeFull range{{start, end}, bytes};
    if (Doc(SCI_GETTEXTRANGEFULL, 0, reinterpret_cast<LPARAM>(&range)) != length)
        return {};
    const std::string_view text(bytes, static_cast<std::size_t>(length));
    if (text.find('\0') != std::string_view::npos)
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
    if (show)
        filter_.Close();
    if (show && useSelection && (!findVisible_ || GetFocus() == editor_)) {
        const auto selection = SelectedFindText();
        const auto [from, to] = Selection();
        if (selection.empty() && to > from && !binarySize_)
            RejectSearchInput(queryBox_);
        if (!selection.empty() && (!binarySize_ || selection.find_first_of(L"\r\n") == std::wstring::npos)) {
            const bool hasBreak = selection.find_first_of(L"\r\n") != std::wstring::npos;
            const auto mode = hasBreak && searchMode_ == SearchMode::wildcards ? SearchMode::literal : searchMode_;
            const bool escaped = !binarySize_ && mode == SearchMode::literal && (hasBreak || Checked(escapesBox_));
            const auto quoted = escaped ? EscapeSearchText(selection) : QuoteSearchSelection(mode, selection);
            if (quoted.size() <= maxFindTextLength) {
                SendMessageW(modeBox_, CB_SETCURSEL, static_cast<WPARAM>(mode), 0);
                if (escaped)
                    SendMessageW(escapesBox_, BM_SETCHECK, BST_CHECKED, 0);
                SetWindowTextW(queryBox_, quoted.c_str());
                QueryChanged();
            } else {
                RejectSearchInput(queryBox_);
            }
        }
    }
    if (replaceVisible_ && !replacing)
        StopReplace();
    findVisible_ = show;
    replaceVisible_ = show && replacing;
    if (!show) {
        StopFind();
        StopReplace();
        stopBinarySearch_.request_stop();
        searchStatus_.clear();
        ClearSearchHighlight();
        matchList_.Close();
        const auto selected = viewport_ ? viewportSelection_ :
            std::optional(std::pair<Position, Position>{Sci(SCI_GETSELECTIONSTART), Sci(SCI_GETSELECTIONEND)});
        if (lastSearchSelection_ && lastSearchSelection_ == selected) {
            const auto caret = Sci(SCI_GETCURRENTPOS);
            if (viewport_) {
                viewportSelection_ = {SourcePosition(caret), SourcePosition(caret)};
                projectedSelection_ = {caret, caret};
            }
            Sci(SCI_SETSEL, caret, caret);
        }
        ResetMatchIndex();
        UpdateStatus();
    }
    for (const auto control : {findLabel_, queryBox_, caseBox_, previousButton_,
                              nextButton_, countButton_, closeButton_, historyButton_, expandReplaceButton_, resultButton_, findStatus_})
        ShowWindow(control, show ? SW_SHOW : SW_HIDE);
    for (const auto control : {replacementLabel_, replacementBox_, replaceButton_, replaceAllButton_})
        ShowWindow(control, replaceVisible_ ? SW_SHOW : SW_HIDE);
    UpdateSearchControls();
    SyncFindHost();
    UpdateStatus();
    SetWindowTextW(expandReplaceButton_, replaceVisible_ ? Tr(L"Hide Replace") : Tr(L"Replace"));
    EnableWindow(expandReplaceButton_, !loading_.valid() && !binarySize_ && !Doc(SCI_GETREADONLY));
    Layout();
    if (show) {
        SetFocus(queryBox_);
        SendMessageW(queryBox_, EM_SETSEL, 0, -1);
    } else {
        SetFocus(editor_);
    }
}

void Editor::RecordSearch() {
    wchar_t text[maxFindTextLength + 1]{};
    const auto length = GetWindowTextW(queryBox_, text, static_cast<int>(std::size(text)));
    SearchHistoryEntry entry{std::wstring(text, length), searchMode_, Checked(caseBox_), Checked(wholeWordBox_),
                             Checked(escapesBox_), binarySize_ && Checked(hexBox_)};
    SendMessageW(Owner(), editorRecordSearch, 0, reinterpret_cast<LPARAM>(&entry));
}

void Editor::PickSearch() {
    SearchHistoryEntry entry;
    if (!SendMessageW(Owner(), editorChooseSearch, reinterpret_cast<WPARAM>(historyButton_),
                      reinterpret_cast<LPARAM>(&entry)))
        return;
    UseSearch(std::move(entry));
}

void Editor::UseSearch(SearchHistoryEntry entry) {
    if (!findVisible_)
        ShowFind(true);
    if (entry.text.find_first_of(L"\r\n") != entry.text.npos) {
        if (entry.hexBytes) {
            entry.text = NormalizeSearchFieldBreaks(entry.text, L" ");
        } else if (entry.mode == SearchMode::regex || (entry.mode == SearchMode::literal && entry.escapes)) {
            entry.text = EscapeSearchFieldBreaks(entry.text, SearchEol());
        } else {
            entry.mode = SearchMode::literal;
            entry.escapes = true;
            entry.text = EscapeSearchText(NormalizeSearchFieldBreaks(entry.text, SearchEol()));
        }
        if (entry.text.size() > maxFindTextLength)
            return RejectSearchInput(queryBox_);
    }
    SendMessageW(modeBox_, CB_SETCURSEL, static_cast<WPARAM>(entry.mode), 0);
    SendMessageW(caseBox_, BM_SETCHECK, entry.matchCase ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(wholeWordBox_, BM_SETCHECK, entry.wholeWord ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(escapesBox_, BM_SETCHECK, entry.escapes ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(hexBox_, BM_SETCHECK, entry.hexBytes ? BST_CHECKED : BST_UNCHECKED, 0);
    SetWindowTextW(queryBox_, entry.text.c_str());
    QueryChanged();
    SetFocus(queryBox_);
}

std::wstring_view Editor::SearchEol() const {
    const auto mode = Doc(SCI_GETEOLMODE);
    return mode == SC_EOL_LF ? L"\n" : mode == SC_EOL_CR ? L"\r" : L"\r\n";
}

void Editor::RejectSearchInput(HWND field) {
    if (field == queryBox_)
        invalidFind_ = true;
    else
        invalidReplacement_ = true;
    StopReplace();
    StopFind();
    ResetMatchIndex();
    searchStatus_.clear();
    ClearSearchHighlight();
    UpdateStatus();
}

void Editor::InsertSearchText(HWND field, std::wstring_view text) {
    // Clipboard reads are bounded to limit + 1. Never normalize a partial read.
    if (text.size() > maxFindTextLength)
        return RejectSearchInput(field);
    const bool hasBreaks = text.find_first_of(L"\r\n") != text.npos;
    const bool hex = binarySize_ && Checked(hexBox_);
    const bool makeLiteral = hasBreaks && field == queryBox_ && searchMode_ == SearchMode::wildcards;
    const bool enableEscapes = hasBreaks && !hex && !MultilineSearch() && !Checked(escapesBox_);
    const bool escapeField = enableEscapes || makeLiteral;
    const auto read = [](HWND input) {
        wchar_t buffer[maxFindTextLength + 1]{};
        const auto size = GetWindowTextW(input, buffer, static_cast<int>(std::size(buffer)));
        return std::wstring(buffer, size);
    };
    DWORD start = 0, end = 0;
    SendMessageW(field, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    const auto current = read(field);
    auto prefix = current.substr(0, start);
    auto suffix = current.substr(end);
    if (escapeField) {
        prefix = EscapeSearchText(prefix);
        suffix = EscapeSearchText(suffix);
    }
    auto inserted = !hasBreaks ? std::wstring(text) :
        hex ? NormalizeSearchFieldBreaks(text, L" ") :
        escapeField ? EscapeSearchText(NormalizeSearchFieldBreaks(text, SearchEol())) :
                        EscapeSearchFieldBreaks(text, SearchEol());
    if (prefix.size() + inserted.size() + suffix.size() > maxFindTextLength)
        return RejectSearchInput(field);
    if (inserted.empty())
        return;
    if (escapeField) {
        // Keep the other field's literal text when escapes are enabled for the pair.
        const auto other = field == queryBox_ ? replacementBox_ : queryBox_;
        const auto otherText = enableEscapes && (searchMode_ == SearchMode::literal || makeLiteral) ?
            EscapeSearchText(read(other)) : std::wstring{};
        if (otherText.size() > maxFindTextLength)
            return RejectSearchInput(field);
        if (makeLiteral)
            SendMessageW(modeBox_, CB_SETCURSEL, static_cast<WPARAM>(SearchMode::literal), 0);
        SendMessageW(escapesBox_, BM_SETCHECK, BST_CHECKED, 0);
        if (!otherText.empty())
            SetWindowTextW(other, otherText.c_str());
        const auto combined = prefix + inserted + suffix;
        SetWindowTextW(field, combined.c_str());
        SendMessageW(field, EM_SETSEL, prefix.size() + inserted.size(), prefix.size() + inserted.size());
        QueryChanged();
    } else {
        SendMessageW(field, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(inserted.c_str()));
    }
}

std::wstring Editor::ReadSearchField(HWND field) const {
    wchar_t buffer[maxFindTextLength + 1]{};
    const auto length = GetWindowTextW(field, buffer, static_cast<int>(std::size(buffer)));
    const std::wstring_view text(buffer, static_cast<std::size_t>(length));
    const bool useEscapes = !MultilineSearch() && Checked(escapesBox_) && !(binarySize_ && Checked(hexBox_)) &&
        (searchMode_ == SearchMode::literal || field == replacementBox_);
    return useEscapes ? DecodeSearchEscapes(text) : std::wstring(text);
}

void Editor::StopReplace() {
    if (!replacing_)
        return;
    replacing_.reset();
    KillTimer(window, replaceTimer);
    SetWindowTextW(replaceAllButton_, Tr(L"Replace All"));
    if (searchStatus_.starts_with(Tr(L"Preparing replacement")))
        searchStatus_ = Tr(L"Replace canceled");
}

std::string Editor::ExpandReplacement(std::string_view replacement) {
    if (!MultilineSearch() || !regexMatch_)
        return std::string(replacement);
    return ExpandRegexReplacement(replacement, [this](unsigned group, std::string& output) {
        const auto range = group == 0 ? std::optional(regexMatch_->entire) : regexMatch_->groups[group - 1];
        if (!range || range->end == range->begin)
            return;
        const auto length = range->end - range->begin;
        const auto bytes = reinterpret_cast<const char*>(Doc(SCI_GETRANGEPOINTER, range->begin, length));
        if (!bytes)
            throw std::runtime_error("Could not read replacement capture");
        output.append(bytes, length);
    });
}

void Editor::ReplaceViewport(ReplacementPlan& plan, bool all, bool bulk) {
    plan.Prepare();
    auto view = BeginViewportEdit(true);
    undoGrouping_.Reset();
    const auto undoStart = Doc(SCI_GETUNDOCURRENT);
    auto savedMarks = bookmarks_;
    Position delta = 0, caret = static_cast<Position>(view.caret);
    try {
        const UndoTransaction operation(storage_);
        Doc(SCI_SETSTATUS, SC_STATUS_OK);
        Position begin, end;
        std::string text;
        while (plan.Next(begin, end, text)) {
            begin += delta;
            end += delta;
            const auto after = begin + static_cast<Position>(text.size());
            if (!all)
                caret = after;
            else if (caret > begin)
                caret = caret >= end ? caret + after - end : after;
            if (after == end && viewportRead_(begin, end - begin) == text)
                continue;
            if (bulk && !bulkEdit_) {
                bulkEdit_ = true;
                Doc(SCI_ADDUNDOACTION, bulkHistoryToken, UNDO_NONE);
            }
            Doc(SCI_SETTARGETRANGE, begin, end);
            Doc(SCI_REPLACETARGETMINIMAL, text.size(), reinterpret_cast<LPARAM>(text.data()));
            if (Doc(SCI_GETSTATUS) != SC_STATUS_OK)
                throw std::runtime_error("Cannot apply replacement");
            delta += after - end;
        }
        if (bulkEdit_)
            Doc(SCI_ADDUNDOACTION, bulkHistoryToken, UNDO_NONE);
        Doc(SCI_SETSEL, caret, caret);
    } catch (...) {
        if (Doc(SCI_GETUNDOCURRENT) != undoStart)
            Doc(SCI_UNDO);
        bookmarks_ = std::move(savedMarks);
        EndViewportEdit(view);
        throw;
    }
    if (searchScope_)
        searchScope_->second += delta;
    view.anchor = view.caret = caret;
    EndViewportEdit(all ? std::optional(view) : std::nullopt);
    SetFocus(editor_);
}

void Editor::ApplyReplacement(Position start, Position end, std::string_view text, std::uint64_t count, bool all,
                              ReplacementPlan* plan) {
    if (count && viewport_) {
        ReplacementPlan single;
        if (!plan)
            single.Add(start, end, {}, text);
        // A few sparse edits can update just the touched index blocks.
        constexpr std::uint64_t incrementalLimit = 8;
        ReplaceViewport(plan ? *plan : single, all, count > incrementalLimit);
    } else if (count) {
        const auto originalScope = searchScope_;
        const auto line = Sci(SCI_GETFIRSTVISIBLELINE);
        const auto caret = Sci(SCI_GETCURRENTPOS);
        const auto insertionEnd = start + static_cast<Position>(text.size());
        const UndoTransaction operation(editor_);
        Sci(SCI_SETTARGETRANGE, start, end);
        Sci(SCI_SETSTATUS, SC_STATUS_OK);
        Sci(SCI_REPLACETARGETMINIMAL, text.size(), reinterpret_cast<LPARAM>(text.data()));
        if (Sci(SCI_GETSTATUS) != SC_STATUS_OK) {
            Error(Tr(L"Could not apply the replacement."));
            return;
        }
        if (originalScope) {
            searchScope_ = {originalScope->first, originalScope->second + insertionEnd - end};
            SendMessageW(selectionBox_, BM_SETCHECK, BST_CHECKED, 0);
        }
        const auto next = all ? (caret <= start ? caret : caret >= end ? caret + insertionEnd - end : insertionEnd) :
            insertionEnd;
        Sci(SCI_SETSEL, next, next);
        if (all)
            Sci(SCI_SETFIRSTVISIBLELINE, line);
        SetFocus(editor_);
    }
    searchStatus_ = count == 0 ? Tr(L"No matches") : count == 1 ? Tr(L"Replaced 1 match") :
                    TrFormat(L"Replaced {} matches", count);
    UpdateStatus();
    QueueHighlight();
}

void Editor::ReplaceMatches(bool all) {
    if (replacing_) {
        StopReplace();
        searchStatus_ = Tr(L"Replace canceled");
        UpdateStatus();
        return;
    }
    if (invalidFind_ || invalidReplacement_ || !replaceVisible_ || query_.empty() ||
        loading_.valid() || binarySize_ || Doc(SCI_GETREADONLY))
        return;
    RecordSearch();
    ResetMatchIndex();
    StopFind();
    try {
        auto replacement = ToUtf8(ReadSearchField(replacementBox_));
        const auto [start, end] = SearchRange();
        if (all) {
            replacing_.emplace(ReplaceProgress{end, start, -1, 0, 0, std::move(replacement), {}, {}});
            SetWindowTextW(replaceAllButton_, Tr(L"Cancel"));
            SetTimer(window, replaceTimer, 10, nullptr);
            ReplaceStep();
            return;
        }
        auto selection = std::clamp<Position>(Selection().first, start, end);
        if (emptyMatch_ == selection)
            selection = AfterMatch(selection, selection, end);
        auto match = selection <= end ? Find(selection, end) : -1;
        if (ReportRegexFailure())
            return;
        if (match < 0 && selection > start)
            match = Find(start, end);
        if (ReportRegexFailure())
            return;
        if (match < 0) {
            ApplyReplacement(0, 0, "", 0, false);
        } else {
            const auto matchEnd = Doc(SCI_GETTARGETEND);
            const auto output = ExpandReplacement(replacement);
            ApplyReplacement(match, matchEnd, output, 1, false);
            if (match == matchEnd)
                emptyMatch_ = match + static_cast<Position>(output.size());
        }
    } catch (...) {
        Error(Tr(L"Replacement failed. No changes made."));
    }
}

void Editor::ReplaceStep() {
    auto& task = *replacing_;
    const auto deadline = Clock::now() + 8ms;
    try {
        while ((task.cursor < task.limit || (PatternSearch() && task.cursor == task.limit)) && Clock::now() < deadline) {
            Position edge = task.cursor;
            const auto match = FindForwardSlice(task.cursor, task.limit, edge);
            if (ReportRegexFailure())
                return;
            if (match < 0) {
                task.cursor = edge == task.limit ? edge + 1 : edge;
                continue;
            }
            const auto end = Doc(SCI_GETTARGETEND);
            if (viewport_) {
                std::string expanded;
                if (MultilineSearch())
                    expanded = ExpandReplacement(task.replacement);
                const auto gap = match - task.last;
                const auto join = task.count && gap <= ReplacementPlan::maxGap;
                const auto bytes = join ? viewportRead_(task.last, gap) : std::string_view{};
                if (join && bytes.size() != static_cast<std::size_t>(gap))
                    throw std::runtime_error("Could not read replacement range");
                task.plan.Add(match, end, bytes, MultilineSearch() ? expanded : task.replacement);
            } else {
                if (task.first < 0) {
                    task.first = match;
                } else if (match > task.last) {
                    const auto gap = match - task.last;
                    const auto bytes = reinterpret_cast<const char*>(Sci(SCI_GETRANGEPOINTER, task.last, gap));
                    if (!bytes)
                        throw std::runtime_error("Could not read replacement range");
                    task.output.append(bytes, static_cast<std::size_t>(gap));
                }
                if (searchMode_ == SearchMode::regex)
                    task.output += ExpandReplacement(task.replacement);
                else
                    task.output += task.replacement;
                if (task.output.size() >= std::numeric_limits<int>::max())
                    throw std::length_error("Replacement result too large");
            }
            task.last = end;
            task.cursor = AfterMatch(match, end, task.limit);
            ++task.count;
        }
        if (task.cursor > task.limit || (!PatternSearch() && task.cursor == task.limit)) {
            auto completed = std::move(task);
            StopReplace();
            ApplyReplacement(completed.first, completed.last, completed.output, completed.count, true, &completed.plan);
        } else {
            searchStatus_ = Tr(L"Preparing replacement… ") + std::to_wstring(task.count);
            UpdateStatus();
        }
    } catch (...) {
        StopReplace();
        Error(Tr(L"Replacement failed. No changes made."));
    }
}

void Editor::QueryChanged() {
    ResetMatchIndex();
    StopFind();
    StopReplace();
    stopBinarySearch_.request_stop();
    binaryMatch_.reset();
    emptyMatch_.reset();
    searchStatus_.clear();
    const auto selection = SendMessageW(modeBox_, CB_GETCURSEL, 0, 0);
    searchMode_ = !binarySize_ && document_.TextEncoding() != Encoding::mixedUtf8 && selection >= 0 && selection <= static_cast<int>(SearchMode::regex) ?
        static_cast<SearchMode>(selection) : SearchMode::literal;
    searchFlags_ = Checked(caseBox_) ? SCFIND_MATCHCASE : SCFIND_NONE;
    regexSearchFailed_ = false;
    if (searchMode_ == SearchMode::wildcards)
        searchFlags_ |= SCFIND_REGEXP | SCFIND_CXX11REGEX;
    else if (!MultilineSearch() && Checked(wholeWordBox_))
        searchFlags_ |= SCFIND_WHOLEWORD;
    query_.clear();
    regexMatch_.reset();
    try {
        if (const auto pattern = PrepareSearchPattern(searchMode_, ReadSearchField(queryBox_), storage_ != nullptr)) {
            query_ = ToUtf8(*pattern);
            if ((MultilineSearch() || (storage_ && PatternSearch())) && !query_.empty()) {
                const auto error = multilineRegex_.Compile(query_, Checked(caseBox_));
                if (!error.empty()) {
                    query_.clear();
                    searchStatus_ = searchMode_ == SearchMode::wildcards ? Tr(L"Invalid wildcard pattern") :
                        Tr(L"Invalid regular expression: ") + ToWide(error);
                }
            }
        } else {
            searchStatus_ = searchMode_ == SearchMode::wildcards ? Tr(L"Invalid wildcard pattern") :
                                                                  Tr(L"Invalid regular expression");
        }
    } catch (...) {
        query_.clear();
        searchStatus_ = Tr(L"Could not prepare the search pattern");
    }
    UpdateSearchControls();
    UpdateStatus();
    QueueHighlight();
}

void Editor::UpdateSearchControls() {
    const bool textOptions = findVisible_ && !binarySize_;
    const bool showMode = textOptions && document_.TextEncoding() != Encoding::mixedUtf8;
    ShowWindow(modeLabel_, showMode ? SW_SHOW : SW_HIDE);
    ShowWindow(modeBox_, showMode ? SW_SHOW : SW_HIDE);
    ShowWindow(wholeWordBox_, findVisible_ && !binarySize_ ? SW_SHOW : SW_HIDE);
    ShowWindow(selectionBox_, textOptions ? SW_SHOW : SW_HIDE);
    ShowWindow(escapesBox_, findVisible_ && !(binarySize_ && Checked(hexBox_)) &&
               (searchMode_ == SearchMode::literal || (replaceVisible_ && searchMode_ == SearchMode::wildcards))
               ? SW_SHOW : SW_HIDE);
    ShowWindow(hexBox_, findVisible_ && binarySize_ ? SW_SHOW : SW_HIDE);
    EnableWindow(resultButton_, !binarySize_ && !query_.empty());
    EnableWindow(wholeWordBox_, !PatternSearch());
    EnableWindow(caseBox_, !(binarySize_ && Checked(hexBox_)));
}

std::pair<Position, Position> Editor::Selection() {
    if (viewport_) {
        CaptureViewportSelection();
        if (viewportSelection_)
            return *viewportSelection_;
    }
    return {SourcePosition(Sci(SCI_GETSELECTIONSTART)), SourcePosition(Sci(SCI_GETSELECTIONEND))};
}

void Editor::ToggleSearchScope() {
    const bool wanted = Checked(selectionBox_);
    searchScope_.reset();
    if (wanted) {
        const auto [start, end] = Selection();
        if (start != end)
            searchScope_ = {start, end};
        else
            SendMessageW(selectionBox_, BM_SETCHECK, BST_UNCHECKED, 0);
    }
    QueryChanged();
    if (wanted && !searchScope_) {
        searchStatus_ = Tr(L"Select some text first");
        UpdateStatus();
    }
}

std::pair<Position, Position> Editor::SearchRange() const {
    return searchScope_.value_or(std::pair<Position, Position>{0, Doc(SCI_GETLENGTH)});
}

Position Editor::SearchEdge(Position cursor, Position limit, bool forward) {
    const auto edge = forward ? std::min(cursor + searchBlock, limit) : std::max(cursor - searchBlock, limit);
    if (edge == limit)
        return edge;
    if (searchMode_ == SearchMode::wildcards) {
        const auto line = Doc(SCI_LINEFROMPOSITION, edge);
        if (!forward)
            return std::max<Position>(Doc(SCI_POSITIONFROMLINE, line), limit);
        const auto following = Doc(SCI_POSITIONFROMLINE, line + 1);
        return following > edge ? std::min<Position>(following, limit) : limit;
    }
    return Doc(SCI_POSITIONAFTER, edge - 1);
}

Position Editor::FindForwardSlice(Position cursor, Position limit, Position& edge) {
    if (storage_ && PatternSearch()) {
        // Repeated small offset limits can make PCRE2 rescan a long suffix.
        // Let it skip directly to a candidate, yielding on expensive scans.
        edge = limit;
        return Find(cursor, limit, false, &edge);
    }
    edge = SearchEdge(cursor, limit, true);
    const auto overlap = PatternSearch() ? 0 : static_cast<Position>(query_.size()) * 4;
    const auto match = Find(cursor, std::min(edge + overlap, limit));
    return match >= 0 && (match < edge || edge == limit) ? match : -1;
}

Position Editor::AfterMatch(Position start, Position end, Position limit) const {
    if (end > start)
        return end;
    return end < limit ? Doc(SCI_POSITIONAFTER, end) : limit + 1;
}

void Editor::QueueHighlight() {
    if (editor_ && findVisible_ && !invalidFind_ && (highlighted_ || !query_.empty()) && !highlightQueued_)
        highlightQueued_ = SetTimer(window, highlightTimer, 24, nullptr) != 0;
}

void Editor::ClearSearchHighlight() {
    KillTimer(window, highlightTimer);
    highlightQueued_ = false;
    if (highlighted_) {
        Sci(SCI_SETINDICATORCURRENT, matchIndicator);
        Sci(SCI_INDICATORCLEARRANGE, 0, Sci(SCI_GETLENGTH));
        highlighted_ = false;
    }
}

Position Editor::Find(Position start, Position end, bool visible, Position* resume) {
    const auto target = visible || !storage_ ? editor_ : storage_;
    if (MultilineSearch() || (storage_ && PatternSearch())) {
        const auto [scope, upper] = SearchRange();
        const auto base = storage_ ? scope : 0;
        const auto length = storage_ ? upper - base : Doc(SCI_GETLENGTH);
        const auto lower = std::min(start, end);
        if (lower < base || upper < lower)
            return -1;
        try {
            const auto bytes = reinterpret_cast<const char*>(Doc(SCI_GETRANGEPOINTER, base, length));
            if (!bytes && length)
                throw std::bad_alloc();
            std::size_t next = upper - base;
            regexMatch_ = multilineRegex_.Find({bytes ? bytes : "", static_cast<std::size_t>(length)},
                lower - base, std::min(std::max(start, end), upper) - base, upper - base, start > end,
                {}, resume ? &next : nullptr);
            if (resume)
                *resume = base + next;
            if (regexMatch_) {
                auto& span = regexMatch_->entire;
                span.begin += base;
                span.end += base;
                for (auto& group : regexMatch_->groups) {
                    if (group) {
                        group->begin += base;
                        group->end += base;
                    }
                }
                Doc(SCI_SETTARGETRANGE, span.begin, span.end);
                return static_cast<Position>(span.begin);
            }
        } catch (...) {
            regexSearchFailed_ = true;
        }
        return -1;
    }
    SendMessageW(target, SCI_SETSEARCHFLAGS, searchFlags_, 0);
    SendMessageW(target, SCI_SETTARGETRANGE, start, end);
    if (PatternSearch())
        SendMessageW(target, SCI_SETSTATUS, SC_STATUS_OK, 0);
    const auto found = SendMessageW(target, SCI_SEARCHINTARGET, query_.size(), reinterpret_cast<LPARAM>(query_.data()));
    if (PatternSearch() && found < 0 && SendMessageW(target, SCI_GETSTATUS, 0, 0) != SC_STATUS_OK)
        regexSearchFailed_ = true;
    return found;
}

bool Editor::ReportRegexFailure() {
    if (!regexSearchFailed_)
        return false;
    regexSearchFailed_ = false;
    query_.clear();
    StopFind();
    ResetMatchIndex();
    StopReplace();
    searchStatus_ = searchMode_ == SearchMode::wildcards ? Tr(L"Wildcard pattern could not be evaluated") :
                                                          Tr(L"Regular expression could not be evaluated");
    UpdateStatus();
    return true;
}

void Editor::Highlight() {
    if (!findVisible_)
        return;
    const auto length = Sci(SCI_GETLENGTH);
    Sci(SCI_SETINDICATORCURRENT, matchIndicator);
    if (highlighted_)
        Sci(SCI_INDICATORCLEARRANGE, 0, length);
    highlighted_ = false;
    if (query_.empty() || binarySize_)
        return;
    if (viewport_) {
        const auto deadline = Clock::now() + 8ms;
        if (PatternSearch()) {
            if (!matches_)
                return;
            for (const auto& line : displayed_) {
                const auto first = matches_->LowerBound(line.begin);
                for (auto index = first ? first - 1 : 0; Clock::now() < deadline; ++index) {
                    const auto hit = matches_->At(index);
                    if (!hit || hit->begin >= static_cast<std::size_t>(line.end))
                        break;
                    const auto begin = std::max<Position>(line.begin, hit->begin);
                    const auto end = std::min<Position>(line.end, hit->end);
                    if (end > begin) {
                        Sci(SCI_INDICATORFILLRANGE, line.local + begin - line.begin, end - begin);
                        highlighted_ = true;
                    }
                }
            }
            return;
        }
        const auto offset = static_cast<Position>(query_.size()) * 4;
        const auto [lower, upper] = SearchRange();
        for (const auto& line : displayed_) {
            if (line.begin == line.end)
                continue;
            auto from = std::max(lower, line.begin - offset);
            if (from)
                from = Doc(SCI_POSITIONAFTER, from - 1);
            const auto limit = std::min(line.end + offset, upper);
            while (from < limit && from < line.end && Clock::now() < deadline) {
                const auto match = Find(from, limit);
                if (match < 0 || match >= line.end)
                    break;
                const auto end = Doc(SCI_GETTARGETEND);
                const auto start = std::max(match, line.begin);
                const auto finish = std::min(end, line.end);
                if (start < finish) {
                    Sci(SCI_INDICATORFILLRANGE, line.local + start - line.begin, finish - start);
                    highlighted_ = true;
                }
                from = end;
            }
        }
        return;
    }
    RECT area{};
    GetClientRect(editor_, &area);
    const auto margin = static_cast<int>(Sci(SCI_GETMARGINWIDTHN, 0) + Sci(SCI_GETMARGINWIDTHN, 1) + Sci(SCI_GETMARGINWIDTHN, 2) + Sci(SCI_GETMARGINLEFT));
    const auto deadline = Clock::now() + 12ms;
    int matches = 0;
    const auto highlightRange = [&](Position from, Position to) {
        if (query_.empty())
            return;
        if (searchScope_) {
            from = std::max(from, searchScope_->first);
            to = std::min(to, searchScope_->second);
        }
        to = std::min(to, from + searchBlock);
        while (from >= 0 && from < to && matches < 4096 && Clock::now() < deadline) {
            const auto searchEnd = searchMode_ == SearchMode::literal ?
                std::min(to + static_cast<Position>(query_.size()) * 4, SearchRange().second) : to;
            const auto match = Find(from, searchEnd, true);
            if (ReportRegexFailure())
                break;
            if (match < 0 || match >= to)
                break;
            const auto end = Sci(SCI_GETTARGETEND);
            from = AfterMatch(match, end, to);
            const auto paintEnd = MultilineSearch() ? std::min(end, to) : end;
            Sci(SCI_INDICATORFILLRANGE, match, paintEnd - match);
            highlighted_ = true;
            ++matches;
        }
    };
    const auto first = Sci(SCI_GETFIRSTVISIBLELINE);
    const auto visible = Sci(SCI_LINESONSCREEN);
    const auto lineCount = Sci(SCI_GETLINECOUNT);
    if (MultilineSearch()) {
        const auto firstLine = Sci(SCI_DOCLINEFROMVISIBLE, first);
        const auto lastLine = Sci(SCI_DOCLINEFROMVISIBLE, first + visible);
        const auto to = lastLine >= lineCount - 1 ? length : Sci(SCI_POSITIONFROMLINE, lastLine + 1);
        highlightRange(Sci(SCI_POSITIONFROMLINE, firstLine), to);
        return;
    }
    if (Sci(SCI_GETWRAPMODE) != SC_WRAP_NONE) {
        const auto from = Sci(SCI_POSITIONFROMPOINT, margin, 0);
        const auto lastLine = Sci(SCI_DOCLINEFROMVISIBLE, first + visible);
        const auto last = lastLine >= lineCount - 1 ? length : Sci(SCI_POSITIONFROMLINE, lastLine + 1);
        const auto to = Sci(SCI_POSITIONFROMPOINT, area.right - 1, area.bottom - 1);
        highlightRange(from, to > from ? to : last);
        return;
    }
    const auto lineHeight = std::max<LRESULT>(1, Sci(SCI_TEXTHEIGHT, 0));
    // Display rows can skip arbitrarily large collapsed ranges.
    for (auto row = first; row <= first + visible && Clock::now() < deadline; ++row) {
        const auto line = Sci(SCI_DOCLINEFROMVISIBLE, row);
        if (line < 0 || line >= lineCount)
            break;
        auto from = Sci(SCI_POSITIONFROMLINE, line);
        auto to = line + 1 == lineCount ? length : Sci(SCI_POSITIONFROMLINE, line + 1);
        if (to - from > searchBlock || Sci(SCI_GETXOFFSET) != 0) {
            const auto y = static_cast<LPARAM>((row - first) * lineHeight + lineHeight / 2);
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
    RecordSearch();
    if (binarySize_) {
        StartBinarySearch(!forward, false);
        return;
    }
    StopReplace();
    StopFind();
    const auto [lower, upper] = SearchRange();
    const auto selected = Selection();
    auto current = forward ? selected.second : selected.first;
    if (!PatternSearch() && selected.first < selected.second && lastSearchSelection_ == selected)
        current = forward ? Doc(SCI_POSITIONAFTER, selected.first) : Doc(SCI_POSITIONBEFORE, selected.second);
    auto start = std::clamp<Position>(current, lower, upper);
    if (PatternSearch()) {
        // The forward scan also defines the order for reverse navigation and zero-width matches.
        if (forward && emptyMatch_ == start && lastSearchSelection_ == selected)
            start = AfterMatch(start, start, upper);
        pendingPatternNavigation_ = IndexedNavigation{start, forward};
        BeginMatchScan();
        NavigateIndexedPattern();
        if (matches_)
            UpdateMatchStatus();
        return;
    }
    if (emptyMatch_ == start)
        start = forward ? AfterMatch(start, start, upper) :
                start > lower ? Doc(SCI_POSITIONBEFORE, start) : lower - 1;
    finding_ = FindProgress{start, forward, false, true};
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
    const auto [lower, upper] = SearchRange();
    const auto limit = search.forward ? upper : lower;
    const auto overlap = static_cast<Position>(query_.size()) * 4;
    const auto deadline = Clock::now() + 8ms;
    do {
        const bool past = search.forward ? search.cursor > limit : search.cursor < limit;
        if (past || search.cursor == limit) {
            if (search.wrapped || lower == upper) {
                StopFind();
                searchStatus_ = Tr(L"No matches");
                UpdateStatus();
                return;
            }
            search.cursor = search.forward ? lower : upper;
            search.wrapped = true;
            search.firstSlice = true;
        }
        const auto edge = SearchEdge(search.cursor, limit, search.forward);
        const auto start = search.forward || search.firstSlice
            ? search.cursor : std::min(search.cursor + overlap, upper);
        const auto end = search.forward ? std::min(edge + overlap, upper) : edge;
        const auto match = Find(start, end);
        if (match >= 0) {
            const auto matchEnd = Doc(SCI_GETTARGETEND);
            emptyMatch_ = match == matchEnd ? std::optional<Position>(match) : std::nullopt;
            matchWrapped_ = search.wrapped;
            StopFind();
            JumpRange(match, matchEnd);
            lastSearchSelection_ = viewport_ ? std::pair{match, matchEnd} :
                std::pair{Sci(SCI_GETSELECTIONSTART), Sci(SCI_GETSELECTIONEND)};
            rankedMatch_ = match;
            BeginMatchScan();
            if (matches_)
                UpdateMatchStatus();
            QueueHighlight();
            return;
        }
        search.cursor = edge == limit ? limit + (search.forward ? 1 : -1) : edge;
        search.firstSlice = false;
    } while (Clock::now() < deadline);
    searchStatus_ = Tr(L"Searching…");
    UpdateStatus();
}

void Editor::StopCount() {
    KillTimer(window, countTimer);
    counting_ = false;
    stopPattern_.request_stop();
    // The worker borrows storage_ bytes. Finish before an edit, live append,
    // document swap or destruction can move the gap or free the buffer.
    if (patternWorker_.valid()) {
        patternWorker_.wait();
        patternWorker_ = {};
    }
    SetWindowTextW(countButton_, Tr(L"Count"));
}

void Editor::ResetMatchIndex() {
    KillTimer(window, bookmarkTimer);
    marking_.reset();
    pendingMarks_ = {};
    StopCount();
    matchIndexReady_ = false;
    matchWrapped_ = false;
    pendingPatternNavigation_.reset();
    rankedMatch_.reset();
    lastSearchSelection_.reset();
    matches_.reset();
    highlightedPatternCount_ = 0;
    matchList_.Update({}, false, L"");
    stopBinaryIndex_.request_stop();
    binaryIndex_.reset();
}

void Editor::BeginMatchScan() {
    if (counting_ || matchIndexReady_ || query_.empty() || loading_.valid())
        return;
    try {
        matches_ = std::make_shared<SearchMatches>();
    } catch (...) {
        searchStatus_ = Tr(L"Could not allocate search results.");
        UpdateStatus();
        return;
    }
    countPosition_ = SearchRange().first;
    counting_ = true;
    SetWindowTextW(countButton_, Tr(L"Cancel"));
    SetTimer(window, countTimer, 10, nullptr);
}

void Editor::UpdateMatchStatus() {
    const auto count = matches_ ? matches_->Size() : 0;
    if (rankedMatch_ && matches_) {
        const auto index = matches_->LowerBound(*rankedMatch_);
        const auto hit = matches_->At(index);
        if (hit && hit->begin == static_cast<std::size_t>(*rankedMatch_)) {
            searchStatus_ = matchIndexReady_ ? TrFormat(L"Match {} / {}", index + 1, count) :
                                              TrFormat(L"Match {} / …", index + 1);
            if (matchWrapped_)
                searchStatus_ += Tr(L" (wrapped)");
            UpdateStatus();
            return;
        }
    }
    searchStatus_ = !matchIndexReady_ ? Tr(L"Counting… ") + std::to_wstring(count) :
        count ? std::to_wstring(count) + (count == 1 ? Tr(L" match") : Tr(L" matches")) : Tr(L"No matches");
    UpdateStatus();
}

void Editor::NavigateIndexedPattern() {
    if (!pendingPatternNavigation_ || !matches_)
        return;
    const auto [boundary, forward] = *pendingPatternNavigation_;
    const auto count = matches_->Size();
    const auto preceding = matches_->LowerBound(boundary);
    const bool wrapped = forward ? preceding >= count : preceding == 0;
    if (!matchIndexReady_ && (wrapped || (!forward && preceding >= count)))
        return;
    pendingPatternNavigation_.reset();
    if (!count)
        return;
    const auto index = forward ? (wrapped ? 0 : preceding) : (wrapped ? count - 1 : preceding - 1);
    JumpToMatch(index);
    matchWrapped_ = wrapped;
}

std::wstring Editor::MatchExcerpt(std::uint64_t row) const {
    const auto hit = matches_ ? matches_->At(row) : std::nullopt;
    if (!hit)
        return {};
    const auto start = static_cast<Position>(hit->begin);
    const auto line = Doc(SCI_LINEFROMPOSITION, start);
    const auto before = std::max(Doc(SCI_POSITIONFROMLINE, line), start - 48);
    const auto begin = before ? Doc(SCI_POSITIONAFTER, before - 1) : 0;
    const auto finish = std::min(Doc(SCI_GETLINEENDPOSITION, line), begin + 180);
    const auto length = static_cast<int>(finish - begin);
    std::wstring excerpt;
    if (length > 0) {
        char bytes[181]{};
        Sci_TextRangeFull range{{begin, finish}, bytes};
        Doc(SCI_GETTEXTRANGEFULL, 0, reinterpret_cast<LPARAM>(&range));
        excerpt.resize(length);
        excerpt.resize(MultiByteToWideChar(CP_UTF8, 0, bytes, length, excerpt.data(), length));
        for (auto& character : excerpt)
            if (character < L' ')
                character = L' ';
    }
    return TrFormat(L"{}   Line {}    {}", row + 1, line + 1, excerpt);
}

void Editor::JumpToMatch(std::uint64_t row) {
    const auto hit = matches_ ? matches_->At(row) : std::nullopt;
    if (!hit)
        return;
    const auto start = static_cast<Position>(hit->begin), end = static_cast<Position>(hit->end);
    JumpRange(start, end);
    lastSearchSelection_ = {start, end};
    emptyMatch_ = start == end ? std::optional(start) : std::nullopt;
    rankedMatch_ = start;
    matchWrapped_ = false;
    UpdateMatchStatus();
    QueueHighlight();
}

Position Editor::MatchCountAdvance(Position start, Position end, Position limit) const {
    return AfterMatch(start, PatternSearch() ? end : start, limit);
}

void Editor::PatternCountStep() {
    using namespace std::chrono_literals;
    try {
        if (!patternWorker_.valid()) {
            const auto [base, upper] = SearchRange();
            // Place the gap at EOF once. All viewport reads then stay contiguous,
            // even when the worker is searching only a selection. No HWND calls
            // or pointers into the projected page are used on the worker.
            const auto bytes = reinterpret_cast<const char*>(Doc(SCI_GETCHARACTERPOINTER));
            if (!bytes)
                throw std::bad_alloc();
            const std::string_view text(bytes + base, upper - base);
            stopPattern_ = std::stop_source{};
            patternWorker_ = std::async(std::launch::async,
                [text, query = query_, matchCase = Checked(caseBox_),
                 results = matches_, stop = stopPattern_.get_token(), base] {
                    return ScanPattern(text, query, matchCase, *results, stop, base);
                });
        }
        if (patternWorker_.wait_for(0ms) == std::future_status::ready) {
            bool complete = false;
            try {
                complete = patternWorker_.get() == PatternScanState::complete;
            } catch (...) {
                // Match limits and allocation errors also propagate through the worker.
            }
            if (!complete) {
                regexSearchFailed_ = true;
                ReportRegexFailure();
                return;
            }
            StopCount();
            matchIndexReady_ = true;
        }
    } catch (...) {
        ResetMatchIndex();
        searchStatus_ = Tr(L"Could not allocate search results.");
        UpdateStatus();
    }
}

void Editor::CountStep() {
    if (storage_ && PatternSearch()) {
        PatternCountStep();
        if (!matches_)
            return;
        const auto count = matches_->Size();
        if (highlightedPatternCount_ != count) {
            highlightedPatternCount_ = count;
            QueueHighlight();
        }
    } else {
        const auto length = SearchRange().second;
        const auto deadline = Clock::now() + 6ms;
        std::array<RegexSpan, 256> batch;
        std::size_t used = 0;
        try {
            while ((countPosition_ < length || (PatternSearch() && countPosition_ == length)) &&
                    Clock::now() < deadline) {
                Position edge = countPosition_;
                const auto match = FindForwardSlice(countPosition_, length, edge);
                if (ReportRegexFailure())
                    return;
                if (match < 0) {
                    countPosition_ = edge == length ? edge + 1 : edge;
                } else {
                    const auto end = Doc(SCI_GETTARGETEND);
                    batch[used++] = {static_cast<std::size_t>(match), static_cast<std::size_t>(end)};
                    countPosition_ = MatchCountAdvance(match, end, length);
                    if (used == batch.size()) {
                        matches_->Append(batch);
                        used = 0;
                    }
                }
            }
            matches_->Append(std::span(batch).first(used));
        } catch (...) {
            ResetMatchIndex();
            searchStatus_ = Tr(L"Could not allocate search results.");
            UpdateStatus();
            return;
        }
        if (countPosition_ > length || (!PatternSearch() && countPosition_ == length)) {
            StopCount();
            matchIndexReady_ = true;
        }
    }
    NavigateIndexedPattern();
    UpdateMatchStatus();
}

void Editor::RememberJump() {
    if (!loading_.valid()) {
        navigation_.Remember(View());
        UpdateHistoryMenu();
    }
}

void Editor::NavigateHistory(bool back) {
    if (loading_.valid())
        return;
    StopFind();
    pendingPatternNavigation_.reset();
    stopBinarySearch_.request_stop();
    const auto current = View();
    const auto edit = back ? navigation_.ReturnToEdit(current) : std::nullopt;
    if (edit)
        ShowRange(*edit, *edit);
    else if (const auto target = navigation_.Move(back, current))
        RestoreView(*target);
    SetFocus(editor_);
    UpdateHistoryMenu();
}

void Editor::GoToLine() {
    if (binarySize_ == 0)
        return;
    LineDialog line{binarySize_ ? BinaryCaret() : static_cast<std::uint64_t>(
                        Doc(SCI_LINEFROMPOSITION, SourcePosition(Sci(SCI_GETCURRENTPOS))) + 1),
                    binarySize_ ? *binarySize_ - 1 : static_cast<std::uint64_t>(Doc(SCI_GETLINECOUNT)),
                    binarySize_.has_value()};
    if (DialogBoxParamW(instance, MAKEINTRESOURCEW(2), Owner(), LineDialogProc,
                        reinterpret_cast<LPARAM>(&line)) == IDOK) {
        if (binarySize_) {
            RememberJump();
            GoToByte(line.result);
        } else {
            const auto row = line.result - 1;
            const auto position = viewport_ ?
                static_cast<Position>(viewport_->ByteAtColumn(viewportRead_, row, Doc(SCI_POSITIONFROMLINE, row),
                    Doc(SCI_GETLINEENDPOSITION, row), line.column - 1)) :
                Doc(SCI_FINDCOLUMN, row, line.column - 1);
            JumpRange(position, position);
        }
        SetFocus(editor_);
        binaryMatch_.reset();
    }
}

std::uint64_t Editor::BinaryCaret() const {
    if (!binarySize_ || !*binarySize_)
        return 0;
    return std::min(*binarySize_ - 1, renderedHexRow_ * hexRowBytes +
        HexCellOffset(static_cast<std::size_t>(Sci(SCI_GETCURRENTPOS))));
}

void Editor::GoToByte(std::uint64_t offset, std::size_t length) {
    if (!binarySize_ || offset >= *binarySize_)
        return;
    const auto row = offset / hexRowBytes;
    if (row < renderedHexRow_ || row >= renderedHexRow_ + rowsOnScreen_) {
        topRow_ = std::min(row, ScrollLimit(false));
        RenderHexWindow();
    }
    const auto base = renderedHexRow_ * hexRowBytes;
    const auto end = std::min({*binarySize_, base + rowsOnScreen_ * hexRowBytes, offset + length});
    if (offset >= base && end > offset) {
        Sci(SCI_SETSEL, HexCellPosition(offset - base), HexCellPosition(end - base - 1) + 2);
        UpdateStatus();
    }
}

void Editor::StartBinarySearch(bool backwards, bool countAll) {
    if (binarySearch_.valid() && !countAll)
        return;
    const bool hex = Checked(hexBox_);
    const auto pattern = hex ? ParseHexBytes(query_) : std::optional(query_);
    if (!pattern) {
        searchStatus_ = Tr(L"Enter pairs of hexadecimal digits");
        UpdateStatus();
        return;
    }
    if (pattern->empty() || !binarySize_ || loading_.valid())
        return;
    const bool exact = hex || Checked(caseBox_);
    if (countAll) {
        if (binaryIndexing_.valid())
            stopBinaryIndex_.request_stop();
        else if (binaryIndex_)
            UpdateBinaryMatchStatus();
        else
            BeginBinaryIndex(*pattern, exact);
        return;
    }
    const auto selection = Sci(SCI_GETSELECTIONSTART);
    const auto firstByte = renderedHexRow_ * hexRowBytes + HexCellOffset(selection);
    const bool currentMatch = binaryMatch_ == firstByte && selection < Sci(SCI_GETSELECTIONEND);
    const auto start = currentMatch ?
        std::min(*binarySize_, firstByte + (backwards ? pattern->size() - 1 : 1)) : BinaryCaret();
    try {
        stopBinarySearch_ = std::stop_source{};
        binarySearch_ = std::async(std::launch::async, SearchBinary, FilePath(), *pattern, *binarySize_,
                                   start, backwards, exact, false, stopBinarySearch_.get_token());
        binaryMatchLength_ = pattern->size();
        SetTimer(window, binarySearchTimer, 10, nullptr);
        searchStatus_ = Tr(L"Searching bytes…");
        UpdateStatus();
    } catch (...) {
        Error(Tr(L"Could not start searching the binary file."));
    }
}

void Editor::FinishBinarySearch() {
    if (binarySearch_.wait_for(0ms) != std::future_status::ready)
        return;
    KillTimer(window, binarySearchTimer);
    const bool canceled = stopBinarySearch_.stop_requested();
    BinarySearchResult result;
    try {
        result = binarySearch_.get();
    } catch (...) {
        result.failed = true;
    }
    if (canceled) {
        if (searchStatus_.starts_with(Tr(L"Searching bytes")) || searchStatus_.starts_with(Tr(L"Counting bytes")))
            searchStatus_ = Tr(L"Search canceled");
    } else if (result.failed) {
        searchStatus_ = Tr(L"Could not read the binary file");
    } else if (result.offset) {
        RememberJump();
        GoToByte(*result.offset, binaryMatchLength_);
        binaryMatch_ = result.offset;
        matchWrapped_ = result.wrapped;
        if (binaryIndex_) {
            UpdateBinaryMatchStatus();
        } else {
            const bool hex = Checked(hexBox_);
            auto pattern = hex ? ParseHexBytes(query_) : std::optional(query_);
            if (pattern) {
                searchStatus_ = Tr(L"Counting bytes…");
                BeginBinaryIndex(std::move(*pattern), hex || Checked(caseBox_));
            }
        }
    } else {
        searchStatus_ = Tr(L"No matches");
    }
    UpdateStatus();
}

void Editor::BeginBinaryIndex(std::string pattern, bool exact) {
    if (binaryIndexing_.valid())
        return;
    try {
        stopBinaryIndex_ = std::stop_source{};
        binaryIndexing_ = std::async(std::launch::async, IndexBinaryMatches, FilePath(), std::move(pattern),
                                     *binarySize_, exact, stopBinaryIndex_.get_token());
        SetTimer(window, binaryIndexTimer, 10, nullptr);
        SetWindowTextW(countButton_, Tr(L"Cancel"));
        searchStatus_ = Tr(L"Counting bytes…");
        UpdateStatus();
    } catch (...) {
        searchStatus_ = Tr(L"Could not start searching the binary file.");
        UpdateStatus();
    }
}

void Editor::FinishBinaryIndex() {
    if (binaryIndexing_.wait_for(0ms) != std::future_status::ready)
        return;
    KillTimer(window, binaryIndexTimer);
    SetWindowTextW(countButton_, Tr(L"Count"));
    BinaryMatchIndex index;
    try {
        index = binaryIndexing_.get();
    } catch (...) {
        index.failed = true;
    }
    if (stopBinaryIndex_.stop_requested()) {
        if (searchStatus_ == Tr(L"Counting bytes…"))
            searchStatus_ = Tr(L"Count canceled");
    } else if (index.failed) {
        searchStatus_ = Tr(L"Could not read the binary file");
    } else {
        binaryIndex_ = std::move(index);
        UpdateBinaryMatchStatus();
    }
    UpdateStatus();
}

void Editor::UpdateBinaryMatchStatus() {
    const auto total = binaryIndex_->total;
    const auto hex = Checked(hexBox_);
    const auto pattern = hex ? ParseHexBytes(query_) : std::optional(query_);
    const auto rank = binaryMatch_ && pattern ? RankBinaryMatch(FilePath(), *pattern, *binarySize_,
        hex || Checked(caseBox_), *binaryMatch_, *binaryIndex_) : std::nullopt;
    searchStatus_ = rank && *rank ? TrFormat(L"Match {} / {}", *rank, total) :
        total ? std::to_wstring(total) + (total == 1 ? Tr(L" match") : Tr(L" matches")) : Tr(L"No matches");
    if (rank && *rank && matchWrapped_)
        searchStatus_ += Tr(L" (wrapped)");
    UpdateStatus();
}

void Editor::Fold(Command command) {
    const auto caret = Sci(SCI_GETCURRENTPOS);
    auto line = Sci(SCI_LINEFROMPOSITION, caret);
    if (command == foldAll || command == expandAll) {
        Sci(SCI_FOLDALL, command == foldAll ? SC_FOLDACTION_CONTRACT_EVERY_LEVEL : SC_FOLDACTION_EXPAND);
    } else {
        // Resolve a body line to its closest containing block. Do not force
        // a full-document lex just to toggle a fold under the caret.
        const auto end = Sci(SCI_POSITIONFROMLINE, line + 1);
        const auto styled = Sci(SCI_GETENDSTYLED);
        if (styled < (end < 0 ? Sci(SCI_GETLENGTH) : end))
            Sci(SCI_COLOURISE, styled, end);
        auto header = line;
        if (!(Sci(SCI_GETFOLDLEVEL, line) & SC_FOLDLEVELHEADERFLAG))
            header = Sci(SCI_GETFOLDPARENT, line);
        if (header < 0)
            return;
        Sci(SCI_FOLDLINE, header, command == foldCurrent ? SC_FOLDACTION_CONTRACT : SC_FOLDACTION_EXPAND);
    }
    while (line >= 0 && !Sci(SCI_GETLINEVISIBLE, line))
        line = Sci(SCI_GETFOLDPARENT, line);
    if (line >= 0 && line != Sci(SCI_LINEFROMPOSITION, caret))
        Sci(SCI_GOTOPOS, Sci(SCI_GETLINEENDPOSITION, line));
}

void Editor::Reveal(Position start, Position end) {
    if (folding_ == Language::plain)
        return;
    for (const auto position : {start, end}) {
        const auto line = Sci(SCI_LINEFROMPOSITION, position);
        if (!Sci(SCI_GETLINEVISIBLE, line))
            Sci(SCI_ENSUREVISIBLE, line);
    }
}

void Editor::ShowRange(Position start, Position end, bool reverse) {
    if (!viewport_) {
        Reveal(start, end);
        Sci(SCI_SETSEL, reverse ? end : start, reverse ? start : end);
        Sci(SCI_SCROLLCARET);
        return;
    }
    restoreAnchor_.reset();
    reverseSelection_ = reverse;
    viewportSelection_ = {start, end};
    const auto row = RowAtPosition(start);
    if (row < topRow_ || row >= topRow_ + rowsOnScreen_) {
        const auto padding = std::min(row, static_cast<std::uint64_t>(rowsOnScreen_ / 3));
        topRow_ = std::min(row - padding, ScrollLimit(false));
    }
    if (!settings_.wrap) {
        const auto line = Doc(SCI_LINEFROMPOSITION, start);
        const auto begin = Doc(SCI_POSITIONFROMLINE, line);
        const auto column = viewport_->ColumnAtByte(viewportRead_, begin, start);
        if (column < leftColumn_ || column >= leftColumn_ + columnsOnScreen_)
            leftColumn_ = std::min(column, ScrollLimit(true));
    }
    viewportDirty_ = true;
    UpdateViewport();
}

void Editor::RenderHexWindow() {
    viewportDirty_ = false;
    topRow_ = std::min(topRow_, ScrollLimit(false));
    std::string text;
    if (!ReadHexPage(FilePath(), topRow_ * hexRowBytes, text, rowsOnScreen_ * hexRowBytes)) {
        searchStatus_ = Tr(L"Could not read the binary file");
        UpdateStatus();
        return;
    }
    const auto oldBase = renderedHexRow_ * hexRowBytes;
    const auto caret = BinaryCaret();
    const auto anchor = oldBase + HexCellOffset(Sci(SCI_GETANCHOR));
    const auto selection = Sci(SCI_GETSELECTIONSTART);
    const auto restoreMatch = binaryMatch_ == oldBase + HexCellOffset(selection) &&
                              selection < Sci(SCI_GETSELECTIONEND);
    renderedHexRow_ = topRow_;
    PutReadOnlyPage(text);
    const auto base = renderedHexRow_ * hexRowBytes;
    const auto end = std::min(*binarySize_, base + rowsOnScreen_ * hexRowBytes);
    if (restoreMatch && *binaryMatch_ >= base && *binaryMatch_ < end) {
        const auto matchEnd = std::min(end, *binaryMatch_ + binaryMatchLength_);
        Sci(SCI_SETSEL, HexCellPosition(*binaryMatch_ - base), HexCellPosition(matchEnd - base - 1) + 2);
    } else if (caret >= base && caret < end) {
        const auto localCaret = HexCellPosition(caret - base);
        const auto localAnchor = anchor >= base && anchor < end ? HexCellPosition(anchor - base) : localCaret;
        Sci(SCI_SETSEL, localAnchor, localCaret);
    }
    UpdateScrollbars();
    UpdateStatus();
}

void Editor::PutReadOnlyPage(std::string_view bytes) {
    if (!paintingViewport_)
        SendMessageW(editor_, WM_SETREDRAW, FALSE, 0);
    Sci(SCI_SETMODEVENTMASK, 0);
    Sci(SCI_SETREADONLY, 0);
    Sci(SCI_SETUNDOCOLLECTION, 0);
    Sci(SCI_CLEARALL);
    if (!bytes.empty())
        Sci(SCI_ADDTEXT, bytes.size(), reinterpret_cast<LPARAM>(bytes.data()));
    Sci(SCI_SETSAVEPOINT);
    Sci(SCI_SETREADONLY, 1);
    Sci(SCI_SETMODEVENTMASK, SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT | SC_MOD_CONTAINER);
    Sci(SCI_SETSEL, 0, 0);
    Sci(SCI_SETXOFFSET, 0);
    Sci(SCI_SETFIRSTVISIBLELINE, 0);
    Sci(SCI_SETSCROLLWIDTH, 1);
    if (!paintingViewport_)
        SendMessageW(editor_, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(editor_, nullptr, FALSE);
    highlighted_ = false;
    if (!paintingViewport_) {
        UpdateMenu();
        UpdateStatus();
        QueueHighlight();
    }
}

Position Editor::SourcePosition(Position local) const {
    if (!viewport_ || displayed_.empty())
        return local;
    const auto row = std::upper_bound(displayed_.begin(), displayed_.end(), local,
                                     [](Position p, const auto& line) { return p < line.local; });
    const auto& line = row == displayed_.begin() ? *row : *(row - 1);
    return line.begin + std::clamp<Position>(local - line.local, 0, line.end - line.begin);
}

Position Editor::LocalPosition(Position source) const {
    if (displayed_.empty())
        return 0;
    const auto row = std::upper_bound(displayed_.begin(), displayed_.end(), source,
                                     [](Position p, const auto& line) { return p < line.begin; });
    const auto& line = row == displayed_.begin() ? *row : *(row - 1);
    return line.local + std::clamp<Position>(source - line.begin, 0, line.end - line.begin);
}

std::uint64_t Editor::RowAtPosition(Position source) const {
    const auto line = static_cast<std::size_t>(Doc(SCI_LINEFROMPOSITION, source));
    const auto begin = Doc(SCI_POSITIONFROMLINE, line);
    const auto column = viewport_->ColumnAtByte(viewportRead_, begin, std::min(source, Doc(SCI_GETLINEENDPOSITION, line)));
    return viewportRows_.Row(*viewport_, line, column);
}

void Editor::CaptureViewportSelection() {
    const std::pair<Position, Position> local{Sci(SCI_GETSELECTIONSTART), Sci(SCI_GETSELECTIONEND)};
    if (local.first != local.second)
        reverseSelection_ = Sci(SCI_GETANCHOR) > Sci(SCI_GETCURRENTPOS);
    if (local != projectedSelection_) {
        viewportSelection_ = {SourcePosition(local.first), SourcePosition(local.second)};
        projectedSelection_ = local;
    }
}

void Editor::CopyViewportSelection() {
    CaptureViewportSelection();
    if (viewportSelection_ && viewportSelection_->first != viewportSelection_->second)
        Doc(SCI_COPYRANGE, viewportSelection_->first, viewportSelection_->second);
}

void Editor::ViewportModified(const SCNotification& notification) {
    const auto flags = notification.modificationType;
    if ((flags & (SC_MOD_BEFOREINSERT | SC_MOD_BEFOREDELETE)) && patternWorker_.valid())
        ResetMatchIndex();
    // The two container actions bracket a batch in both replay directions.
    if ((flags & SC_MOD_CONTAINER) && (notification.token & bulkHistoryToken)) {
        bulkEdit_ = true;
        convertingEol_ = (notification.token & eolHistoryToken) != 0;
        if (convertingEol_) {
            const auto mode = flags & SC_PERFORMED_UNDO ? notification.token & 3 : (notification.token >> 2) & 3;
            Doc(SCI_SETEOLMODE, mode);
            Sci(SCI_SETEOLMODE, mode);
        }
        return;
    }
    if (bulkEdit_) {
        if (flags & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT)) {
            if (!rebuildIndex_) {
                rebuildIndex_ = true;
                draftBase_ = {};
                Changed({});
            }
            if (!convertingEol_ && notification.linesAdded && bookmarks_.Find(0, false) >= 0)
                ShiftBookmarks(notification);
        }
        return;
    }
    if (flags & (SC_MOD_BEFOREINSERT | SC_MOD_BEFOREDELETE)) {
        const auto length = Doc(SCI_GETLENGTH);
        const auto count = static_cast<std::size_t>(Doc(SCI_GETLINECOUNT));
        const auto from = std::max<Position>(0, notification.position - 1);
        const auto through = std::min(length, notification.position +
            ((flags & SC_MOD_BEFOREDELETE) ? notification.length : 0) + 1);
        const auto first = static_cast<std::size_t>(Doc(SCI_LINEFROMPOSITION, from));
        const auto last = std::min(count, static_cast<std::size_t>(Doc(SCI_LINEFROMPOSITION, through) + 1));
        editedLines_ = {first, last, Doc(SCI_POSITIONFROMLINE, first),
                        last == count ? length : Doc(SCI_POSITIONFROMLINE, last)};
    } else if (editedLines_ && (flags & (SC_MOD_DELETETEXT | SC_MOD_INSERTTEXT))) {
        restoreAnchor_.reset();
        Changed(notification);
        const auto region = *std::exchange(editedLines_, std::nullopt);
        const auto lineCount = viewport_->Lines();
        const auto delta = (flags & SC_MOD_DELETETEXT) ? -notification.length : notification.length;
        if (!notification.linesAdded) {
            const auto line = static_cast<std::size_t>(Doc(SCI_LINEFROMPOSITION, notification.position));
            // Copy only touched blocks. A range pointer across the gap would move the entire suffix.
            std::string block;
            const auto read = [&](std::size_t from, std::size_t size) -> std::string_view {
                block.resize(size + 1);
                Sci_TextRangeFull range{{static_cast<Position>(from), static_cast<Position>(from + size)}, block.data()};
                if (Doc(SCI_GETTEXTRANGEFULL, 0, reinterpret_cast<LPARAM>(&range)) != static_cast<Position>(size))
                    return {};
                return {block.data(), size};
            };
            if (viewport_->EditLine(read, line, Doc(SCI_POSITIONFROMLINE, line), Doc(SCI_GETLINEENDPOSITION, line),
                                    notification.position, delta < 0 ? -delta : 0, delta > 0 ? delta : 0)) {
                viewportRows_.Update(*viewport_, line, 1, 1);
                return;
            }
        }
        const auto bytes = viewportRead_(region.begin, region.end + delta - region.begin);
        viewport_->ReplaceLines(region.first, region.last, region.begin, region.end, bytes);
        const auto oldCount = region.last - region.first;
        const auto newCount = viewport_->Lines() - (lineCount - oldCount);
        viewportRows_.Update(*viewport_, region.first, oldCount, newCount);
    }
}

ViewPosition Editor::BeginViewportEdit(bool keepScope) {
    CaptureViewportSelection();
    const auto view = View();
    if (viewportReflow_.valid())
        viewportReflow_.get(); // Finish reading the current index before editing it.
    reflowSource_.reset();
    StopFind();
    ResetMatchIndex();
    emptyMatch_.reset();
    lastSearchSelection_.reset();
    searchStatus_.clear();
    formatStatus_.clear();
    InvalidateFormat();
    StopReplace();
    if (!keepScope) {
        searchScope_.reset();
        SendMessageW(selectionBox_, BM_SETCHECK, BST_UNCHECKED, 0);
    }
    Doc(SCI_SETSEL, view.anchor, view.caret);
    return view;
}

void Editor::EndViewportEdit(std::optional<ViewPosition> view) {
    bulkEdit_ = false;
    if (std::exchange(rebuildIndex_, false)) {
        restoreAnchor_.reset();
        const auto columns = viewportRows_.WrapColumns();
        *viewport_ = TextViewportIndex{};
        viewport_->Append(viewportRead_(0, Doc(SCI_GETLENGTH)));
        viewport_->Finish();
        viewportRows_ = ViewportRows(*viewport_, columns);
    }
    if (std::exchange(convertingEol_, false)) {
        QueryChanged();
        UpdateMenu();
    }
    UpdateMargin();
    ResizeViewport();
    if (view) {
        RestoreView(*view);
    } else {
        const auto anchor = Doc(SCI_GETANCHOR);
        const auto caret = Doc(SCI_GETCURRENTPOS);
        ShowRange(std::min(anchor, caret), std::max(anchor, caret), anchor > caret);
    }
    UpdateTitle();
    UpdateHistoryMenu();
    SendMessageW(Owner(), editorDraftChanged, 0, 0);
}

void Editor::EditViewport(UINT message, WPARAM command, std::string_view replacement) {
    if (readOnly_ || loading_.valid() || saving_.Running() || !viewport_)
        return;
    const auto view = BeginViewportEdit();
    if (message == WM_COMMAND) {
        undoGrouping_.Reset();
        EditLines(storage_, static_cast<Command>(command), language_);
    } else if (message == SCI_REPLACESEL) {
        const auto text = std::string(replacement);
        if (view.anchor != view.caret || replacement.size() != 1) {
            undoGrouping_.Reset();
            const UndoTransaction operation(storage_);
            Doc(message, 0, reinterpret_cast<LPARAM>(text.c_str()));
        } else {
            const auto separator = replacement[0] == ' ' || replacement[0] == '\t';
            if (undoGrouping_.StartsNewRun(EditRun::typing, separator, Clock::now())) {
                const UndoTransaction boundary(storage_);
            }
            Doc(message, 0, reinterpret_cast<LPARAM>(text.c_str()));
        }
    } else {
        undoGrouping_.Reset();
        Doc(message, command);
    }
    EndViewportEdit();
}

bool Editor::ViewportInput(UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_CUT || message == WM_PASTE || message == WM_CLEAR) {
        EditViewport(message == WM_CUT ? SCI_CUT : message == WM_PASTE ? SCI_PASTE : SCI_CLEAR);
        return true;
    }
    if (message == WM_IME_COMPOSITION && (lParam & GCS_RESULTSTR)) {
        if (const auto context = ImmGetContext(editor_)) {
            const auto length = ImmGetCompositionStringW(context, GCS_RESULTSTR, nullptr, 0);
            std::wstring result(length > 0 ? length / sizeof(wchar_t) : 0, L'\0');
            if (length > 0)
                ImmGetCompositionStringW(context, GCS_RESULTSTR, result.data(), length);
            ImmReleaseContext(editor_, context);
            if (!result.empty())
                EditViewport(SCI_REPLACESEL, 0, ToUtf8(result));
        }
        return true;
    }
    if (message == WM_CHAR) {
        const auto unit = static_cast<wchar_t>(wParam);
        if (unit == L'\r' || unit == L'\t') {
            const auto eol = Doc(SCI_GETEOLMODE);
            EditViewport(SCI_REPLACESEL, 0, unit == L'\t' ? "\t" :
                         eol == SC_EOL_CRLF ? "\r\n" : eol == SC_EOL_CR ? "\r" : "\n");
        } else if (unit >= 0xd800 && unit <= 0xdbff) {
            pendingHighSurrogate_ = unit;
        } else if (unit >= 32 && unit != 127) {
            wchar_t units[]{std::exchange(pendingHighSurrogate_, L'\0'), unit};
            if (unit < 0xdc00 || unit > 0xdfff)
                EditViewport(SCI_REPLACESEL, 0, ToUtf8({units + 1, 1}));
            else if (units[0])
                EditViewport(SCI_REPLACESEL, 0, ToUtf8({units, 2}));
        }
        return true;
    }
    if (message != WM_KEYDOWN)
        return false;
    const bool ctrl = GetKeyState(VK_CONTROL) < 0;
    const bool shift = GetKeyState(VK_SHIFT) < 0;
    if (ctrl || shift) {
        if ((ctrl && wParam == 'V') || (shift && wParam == VK_INSERT))
            EditViewport(SCI_PASTE);
        else if ((ctrl && wParam == 'X') || (shift && wParam == VK_DELETE))
            EditViewport(SCI_CUT);
        else if (ctrl && (wParam == 'Z' || wParam == 'Y'))
            EditViewport((shift || wParam == 'Y') ? SCI_REDO : SCI_UNDO);
        else if (ctrl && wParam == 'A')
            ShowRange(0, Doc(SCI_GETLENGTH));
        else if (ctrl && (wParam == VK_BACK || wParam == VK_DELETE))
            EditViewport(wParam == VK_BACK ? SCI_DELWORDLEFT : SCI_DELWORDRIGHT);
        else
            return false;
        return true;
    }
    if (wParam == VK_BACK || wParam == VK_DELETE) {
        EditViewport(wParam == VK_BACK ? SCI_DELETEBACK : SCI_CLEAR);
        return true;
    }
    return false;
}

std::uint64_t Editor::ScrollLimit(bool horizontal) const {
    if (binarySize_) {
        const auto rows = *binarySize_ / hexRowBytes + (*binarySize_ % hexRowBytes != 0);
        return !horizontal && rows > static_cast<std::uint64_t>(rowsOnScreen_) ? rows - rowsOnScreen_ : 0;
    }
    if (!viewport_ || (horizontal && settings_.wrap))
        return 0;
    const auto total = horizontal ? viewport_->MaxWidth() + 1 : viewportRows_.Total();
    const auto extent = static_cast<std::uint64_t>(horizontal ? columnsOnScreen_ : rowsOnScreen_);
    return total > extent ? total - extent : 0;
}

void Editor::ResizeViewport() {
    RECT area{};
    GetClientRect(editor_, &area);
    constexpr char ruler[] = "0000000000000000";
    const auto textWidth = std::max<LRESULT>(1, Sci(SCI_TEXTWIDTH, STYLE_DEFAULT, reinterpret_cast<LPARAM>(ruler)));
    const auto margin = Sci(SCI_GETMARGINLEFT) + Sci(SCI_GETMARGINRIGHT) + Sci(SCI_GETMARGINWIDTHN, 0) + Sci(SCI_GETMARGINWIDTHN, 1);
    const int columns = static_cast<int>(std::max<LRESULT>(1, (area.right - margin) * 16 / textWidth - 1));
    const int rows = static_cast<int>(std::max<LRESULT>(1, area.bottom / std::max<LRESULT>(1, Sci(SCI_TEXTHEIGHT, 0))));
    if (columns != columnsOnScreen_ || rows != rowsOnScreen_) {
        columnsOnScreen_ = columns;
        rowsOnScreen_ = rows;
        viewportDirty_ = true;
    }
    if (viewportDirty_ || viewportRows_.WrapColumns() != (settings_.wrap ? columnsOnScreen_ : 0))
        SetTimer(window, viewportTimer, 16, nullptr);
}

void Editor::UpdateViewport() {
    if (!viewport_)
        return;
    const int wanted = settings_.wrap ? columnsOnScreen_ : 0;
    const auto changeLayout = [&](ViewportRows layout) {
        const auto limit = ScrollLimit(false);
        const bool atBottom = limit && topRow_ == limit;
        auto anchor = viewportRows_.Locate(*viewport_, topRow_);
        if (!viewportRows_.WrapColumns())
            anchor.column = leftColumn_;
        if (!layout.WrapColumns())
            leftColumn_ = anchor.column;
        viewportRows_ = std::move(layout);
        if (restoreAnchor_) {
            anchor = *std::exchange(restoreAnchor_, std::nullopt);
            topRow_ = viewportRows_.Row(*viewport_, anchor.line, anchor.column);
        } else
            topRow_ = atBottom ? ScrollLimit(false) : viewportRows_.Row(*viewport_, anchor.line, anchor.column);
        viewportDirty_ = true;
    };
    if (viewportReflow_.valid() && viewportReflow_.wait_for(0ms) == std::future_status::ready) {
        auto layout = viewportReflow_.get();
        if (reflowSource_ == viewport_ && layout.WrapColumns() == wanted)
            changeLayout(std::move(layout));
        reflowSource_.reset();
    }
    if (viewportRows_.WrapColumns() != wanted) {
        if (!wanted) {
            changeLayout(ViewportRows(*viewport_, 0));
        } else if (!viewportReflow_.valid()) {
            reflowSource_ = viewport_;
            viewportReflow_ = std::async(std::launch::async,
                [index = reflowSource_, wanted] { return ViewportRows(*index, wanted); });
            SetTimer(window, viewportTimer, 16, nullptr);
        }
    }
    if (viewportDirty_)
        RenderViewport();
    if (!viewportReflow_.valid())
        KillTimer(window, viewportTimer);
}

void Editor::RenderViewport() {
    viewportDirty_ = false;
    topRow_ = std::min(topRow_, ScrollLimit(false));
    if (!settings_.wrap)
        leftColumn_ = std::min(leftColumn_, ScrollLimit(true));
    else if (viewportRows_.WrapColumns())
        leftColumn_ = 0;
    std::string text;
    text.reserve(static_cast<std::size_t>(rowsOnScreen_) * columnsOnScreen_);
    displayed_.clear();
    auto location = viewportRows_.Locate(*viewport_, topRow_);
    const auto wrap = viewportRows_.WrapColumns();
    const auto count = std::min<std::uint64_t>(rowsOnScreen_, viewportRows_.Total() - topRow_);
    const auto length = Doc(SCI_GETLENGTH);
    for (std::uint64_t i = 0; i < count; ++i) {
        const auto line = location.line;
        const auto lineBegin = Doc(SCI_POSITIONFROMLINE, line);
        const auto lineEnd = Doc(SCI_GETLINEENDPOSITION, line);
        const auto width = viewport_->Width(line);
        const auto left = wrap ? location.column : leftColumn_;
        const auto right = left + (wrap ? wrap : columnsOnScreen_ + 1);
        const auto from = static_cast<Position>(viewport_->ByteAtColumn(viewportRead_, line, lineBegin, lineEnd, left));
        const auto end = static_cast<Position>(viewport_->ByteAtColumn(viewportRead_, line, lineBegin, lineEnd, right));
        auto to = end;
        if (to - from > maxViewportRowBytes)
            to = Doc(SCI_POSITIONBEFORE, from + maxViewportRowBytes);
        if (i)
            text.push_back('\n');
        const char* eol = nullptr;
        if (settings_.showEol && left <= width && to == lineEnd && to < length) {
            const auto next = viewportRead_(to, std::min<Position>(2, length - to));
            eol = next.starts_with("\r\n") ? "↵" : next.starts_with('\r') ? "←" : "↓";
        }
        displayed_.push_back({from, to, static_cast<Position>(text.size()), location.column ? 0 : line + 1, eol});
        text.append(viewportRead_(from, to - from));
        if (wrap && right < width)
            location.column = right;
        else
            location = {line + 1, 0};
    }
    paintingViewport_ = true;
    PutReadOnlyPage(text);
    ProjectBookmarks();
    if (!settings_.chineseFontFace.empty() || logColors_ || syntaxBuffer_) {
        std::vector<char> styles;
        if (syntaxBuffer_) {
            styles.resize(text.size(), STYLE_DEFAULT);
            StyleViewport(styles);
        }
        for (std::size_t i = 0; i < text.size();) {
            const auto lead = static_cast<unsigned char>(text[i]);
            const auto size = Utf8Unit(text, i);
            unsigned cp = size == 1 ? lead : lead & (0x7f >> size);
            for (std::size_t j = 1; j < size; ++j)
                cp = (cp << 6) | (static_cast<unsigned char>(text[i + j]) & 0x3f);
            if (!settings_.chineseFontFace.empty() && IsCjkEditorCharacter(cp)) {
                if (styles.empty())
                    styles.resize(text.size(), STYLE_DEFAULT);
                const auto style = static_cast<unsigned char>(styles[i]);
                const auto chinese = syntaxBuffer_ && style < 126 ? 128 + style : viewportChineseStyle;
                std::fill_n(styles.data() + i, size, static_cast<char>(chinese));
            }
            i += size;
        }
        if (logColors_) {
            styles.resize(text.size(), STYLE_DEFAULT);
            StyleLog(text, styles);
        }
        if (!styles.empty()) {
            Sci(SCI_STARTSTYLING, 0);
            Sci(SCI_SETSTYLINGEX, styles.size(), reinterpret_cast<LPARAM>(styles.data()));
        }
    }
    for (std::size_t i = 0; i < displayed_.size(); ++i) {
        const auto& line = displayed_[i];
        if (line.eol) {
            Sci(SCI_EOLANNOTATIONSETTEXT, i, reinterpret_cast<LPARAM>(line.eol));
            Sci(SCI_EOLANNOTATIONSETSTYLE, i, viewportEolStyle);
        }
        if (settings_.lineNumbers && line.number) {
            const auto number = std::to_string(line.number);
            Sci(SCI_MARGINSETTEXT, i, reinterpret_cast<LPARAM>(number.c_str()));
            Sci(SCI_MARGINSETSTYLE, i, STYLE_LINENUMBER);
        }
    }
    projectedSelection_ = viewportSelection_ ?
        std::pair{LocalPosition(viewportSelection_->first), LocalPosition(viewportSelection_->second)} :
        std::pair<Position, Position>{};
    Sci(SCI_SETSEL, reverseSelection_ ? projectedSelection_.second : projectedSelection_.first,
        reverseSelection_ ? projectedSelection_.first : projectedSelection_.second);
    Sci(SCI_SETFIRSTVISIBLELINE, 0);
    Sci(SCI_SETXOFFSET, 0);
    paintingViewport_ = false;
    QueueLinks(true);
    UpdateStatus();
    QueueHighlight();
    UpdateScrollbars();
    FollowEditor();
}

void Editor::UpdateScrollbars() {
    const auto setBar = [&](HWND bar, bool horizontal, std::uint64_t extent, std::uint64_t value) {
        const auto limit = ScrollLimit(horizontal);
        const auto total = limit + extent;
        const auto range = std::min(total, maxScrollRange);
        const auto page = std::clamp<std::uint64_t>(ScaleScroll(extent, total, range), 1, range);
        SCROLLINFO info{sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL};
        info.nMax = static_cast<int>(range - 1);
        info.nPage = static_cast<UINT>(page);
        info.nPos = static_cast<int>(ScaleScroll(value, limit, range - page));
        SetScrollInfo(bar, SB_CTL, &info, TRUE);
    };
    setBar(verticalBar_, false, rowsOnScreen_, topRow_);
    if (viewport_ && !settings_.wrap)
        setBar(horizontalBar_, true, columnsOnScreen_, leftColumn_);
}

void Editor::MoveViewport(bool horizontal, std::int64_t amount) {
    if (!amount)
        return;
    auto& position = horizontal ? leftColumn_ : topRow_;
    const auto next = static_cast<std::uint64_t>(
        std::clamp<std::int64_t>(static_cast<std::int64_t>(position) + amount, 0, ScrollLimit(horizontal)));
    if (position != next) {
        if (!viewportDirty_)
            SetTimer(window, viewportTimer, 16, nullptr);
        restoreAnchor_.reset();
        position = next;
        SendMessageW(Owner(), editorDraftChanged, 0, 0);
        viewportDirty_ = true;
    }
}

void Editor::ScrollViewport(bool horizontal, int command) {
    const int extent = horizontal ? columnsOnScreen_ : rowsOnScreen_;
    const auto current = horizontal ? leftColumn_ : topRow_;
    const auto limit = ScrollLimit(horizontal);
    switch (command) {
    case SB_LINEUP: MoveViewport(horizontal, -1); break;
    case SB_LINEDOWN: MoveViewport(horizontal, 1); break;
    case SB_PAGEUP: MoveViewport(horizontal, -extent); break;
    case SB_PAGEDOWN: MoveViewport(horizontal, extent); break;
    case SB_TOP: MoveViewport(horizontal, -static_cast<std::int64_t>(current)); break;
    case SB_BOTTOM: MoveViewport(horizontal, static_cast<std::int64_t>(limit - std::min(limit, current))); break;
    case SB_THUMBTRACK:
    case SB_THUMBPOSITION: {
        SCROLLINFO info{sizeof(info), SIF_RANGE | SIF_PAGE | SIF_TRACKPOS};
        if (GetScrollInfo(horizontal ? horizontalBar_ : verticalBar_, SB_CTL, &info)) {
            const auto usable = info.nMax + 1 - static_cast<int>(info.nPage);
            const auto wanted = ScaleScroll(std::clamp(info.nTrackPos, 0, usable), usable, limit);
            MoveViewport(horizontal, static_cast<std::int64_t>(wanted) - static_cast<std::int64_t>(current));
        }
        break;
    }
    }
}

void Editor::LeaveSectionedView() {
    if (storage_) {
        DestroyWindow(storage_);
        storage_ = nullptr;
        viewport_.reset();
        displayed_.clear();
        viewportSelection_.reset();
        topRow_ = renderedHexRow_ = 0;
        Sci(SCI_SETTECHNOLOGY, SC_TECHNOLOGY_DIRECTWRITE);
        Sci(SCI_SETVSCROLLBAR, 1);
        Sci(SCI_SETHSCROLLBAR, 1);
        Sci(SCI_SETMARGINTYPEN, 0, SC_MARGIN_NUMBER);
        Sci(SCI_EOLANNOTATIONSETVISIBLE, EOLANNOTATION_HIDDEN);
        Layout();
    }
}

void Editor::JumpDocument(bool end) {
    if (binarySize_) {
        if (*binarySize_)
            GoToByte(end ? *binarySize_ - 1 : 0);
    } else if (storage_) {
        const auto position = end ? Doc(SCI_GETLENGTH) : 0;
        ShowRange(position, position);
    } else {
        Sci(end ? SCI_DOCUMENTEND : SCI_DOCUMENTSTART);
    }
}

PrintContent Editor::CapturePrintContent(std::wstring title, bool selectionOnly) {
    PrintContent content;
    content.title = std::move(title);
    content.font = settings_.fontFace;
    content.chineseFont = settings_.chineseFontFace;
    const auto dip = [dpi = GetDpiForWindow(editor_)](LRESULT pixels) {
        return static_cast<float>(pixels) * 96 / (dpi ? dpi : 96);
    };
    RECT client{};
    GetClientRect(editor_, &client);
    content.gutter = dip(Sci(SCI_GETMARGINWIDTHN, 0) + Sci(SCI_GETMARGINWIDTHN, 1) + Sci(SCI_GETMARGINWIDTHN, 2) + Sci(SCI_GETMARGINLEFT));
    content.width = std::max(1.0f, dip(client.right));
    content.lineHeight = std::max(1.0f, dip(Sci(SCI_TEXTHEIGHT, 0)));
    content.fontSize = (settings_.fontSize + static_cast<int>(Sci(SCI_GETZOOM))) * (96.0f / 72);
    content.tabWidth = dip(Sci(SCI_TEXTWIDTH, STYLE_DEFAULT, reinterpret_cast<LPARAM>("    ")));
    content.whitespace = settings_.showWhitespace && !binarySize_;

    const auto length = Doc(SCI_GETLENGTH);
    auto selection = viewport_ ? viewportSelection_.value_or(std::pair<Position, Position>{}) :
        std::pair{Doc(SCI_GETSELECTIONSTART), Doc(SCI_GETSELECTIONEND)};
    if (!selectionOnly || selection.first == selection.second)
        selection = {0, length};
    const auto [begin, end] = selection;
    const auto bytes = reinterpret_cast<const char*>(Doc(SCI_GETRANGEPOINTER, begin, end - begin));
    if (end > begin && !bytes)
        throw std::bad_alloc();
    content.utf8.assign(bytes ? bytes : "", static_cast<std::size_t>(end - begin));
    if (syntaxEnabled_ && !storage_ && !binarySize_ && end > begin) {
        Sci(SCI_COLOURISE, begin, end);
        std::vector<char> interleaved(content.utf8.size() * 2 + 2);
        Sci_TextRangeFull range{{begin, end}, interleaved.data()};
        Sci(SCI_GETSTYLEDTEXTFULL, 0, reinterpret_cast<LPARAM>(&range));
        content.byteStyles.resize(content.utf8.size());
        for (std::size_t i = 0; i < content.byteStyles.size(); ++i)
            content.byteStyles[i] = interleaved[i * 2 + 1];
        for (std::size_t style = 0; style < content.styles.size(); ++style) {
            const auto fore = static_cast<COLORREF>(Sci(SCI_STYLEGETFORE, style));
            content.styles[style] = {fore == GetSysColor(COLOR_WINDOW) ? RGB(0, 0, 0) : fore,
                                     Sci(SCI_STYLEGETBOLD, style) != 0};
        }
    }
    const auto add = [&](Position from, Position to, std::size_t line, wchar_t ending) {
        content.rows.push_back({static_cast<std::size_t>(from - begin), static_cast<std::size_t>(to - begin),
                                settings_.lineNumbers && !binarySize_ ? line : 0, ending});
    };
    const auto firstLine = Doc(SCI_LINEFROMPOSITION, begin);
    const auto lastLine = Doc(SCI_LINEFROMPOSITION, end);
    for (auto line = firstLine; line <= lastLine; ++line) {
        const auto lineBegin = Doc(SCI_POSITIONFROMLINE, line);
        if (selectionOnly && lineBegin == end && line > firstLine)
            break;
        const auto lineEnd = Doc(SCI_GETLINEENDPOSITION, line);
        auto from = std::min(end, std::max(begin, lineBegin));
        const auto to = std::max(from, std::min(end, lineEnd));
        const auto beforeBreaks = content.rows.size();
        if (settings_.wrap && !binarySize_ && viewport_) {
            const auto columns = std::max(1, viewportRows_.WrapColumns());
            for (std::uint64_t col = columns; col < viewport_->Width(line); col += columns) {
                const auto boundary = static_cast<Position>(viewport_->ByteAtColumn(
                    viewportRead_, line, lineBegin, lineEnd, col));
                if (boundary >= to)
                    break;
                if (boundary > from) {
                    add(from, boundary, from == lineBegin ? line + 1 : 0, 0);
                    from = boundary;
                }
            }
        } else if (settings_.wrap && !binarySize_ && from < to) {
            const auto y = [&](Position pos) { return Sci(SCI_POINTYFROMPOSITION, 0, pos); };
            const auto lastY = y(to - 1);
            while (from < to && y(from) < lastY) {
                const auto rowY = y(from);
                auto lo = from + 1, hi = to;
                while (lo < hi) {
                    const auto middle = lo + (hi - lo) / 2;
                    if (y(middle) > rowY)
                        hi = middle;
                    else
                        lo = middle + 1;
                }
                if (lo == to)
                    break;
                add(from, lo, from == lineBegin ? line + 1 : 0, 0);
                from = lo;
            }
        }
        wchar_t ending = 0;
        if (settings_.showEol && !binarySize_ && lineEnd < end) {
            const auto first = Doc(SCI_GETCHARAT, lineEnd);
            ending = first == '\r' ? (lineEnd + 1 < end && Doc(SCI_GETCHARAT, lineEnd + 1) == '\n' ? L'↵' : L'←') : L'↓';
        }
        add(from, to, content.rows.size() == beforeBreaks ? line + 1 : 0, ending);
    }
    return content;
}

void Editor::ShowFileInformation() {
    const auto snapshot = FilePath().empty() ? FileSnapshot{} : SnapshotFile(FilePath());
    const auto eol = Sci(SCI_GETEOLMODE);
    const auto name = FilePath().empty() ? UntitledName() : FilePath().wstring();
    std::wstring details = name;
    if (snapshot.status == FileStatus::present)
        details += L"\n" + TrFormat(L"On disk: {} ({} bytes)", DisplayBytes(snapshot.version.size), snapshot.version.size);
    if (!binarySize_)
        details += L"\n" + TrFormat(L"Document: {} bytes, {} lines", Doc(SCI_GETLENGTH), Doc(SCI_GETLINECOUNT)) +
                   L"\n" + EncodingName(document_.TextEncoding()) + L"  ·  " +
                   (eol == SC_EOL_LF ? L"LF" : eol == SC_EOL_CR ? L"CR" : L"CRLF");
    if (snapshot.status == FileStatus::present) {
        const auto time = snapshot.version.lastWrite;
        FILETIME utc{static_cast<DWORD>(time), static_cast<DWORD>(time >> 32)}, local{};
        SYSTEMTIME parts{};
        if (FileTimeToLocalFileTime(&utc, &local) && FileTimeToSystemTime(&local, &parts)) {
            wchar_t date[64]{}, clock[64]{};
            GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &parts, nullptr, date, 64, nullptr);
            GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &parts, nullptr, clock, 64);
            details += L"\n" + TrFormat(L"Modified: {} {}", date, clock);
        }
    }
    MessageBoxW(Owner(), details.c_str(), Tr(L"File Information"), MB_OK | MB_ICONINFORMATION);
}

void Editor::ProjectBookmarks() {
    Sci(SCI_MARKERDELETEALL, 0);
    for (std::size_t i = 0; i < displayed_.size(); ++i) {
        const auto number = displayed_[i].number;
        if (number && bookmarks_.Contains(static_cast<Position>(number - 1)))
            Sci(SCI_MARKERADD, i, 0);
    }
}

void Editor::MarkStep() {
    if (counting_)
        return;
    try {
        if (matchIndexReady_ && matches_) {
            const auto deadline = Clock::now() + 5ms;
            while (auto hit = matches_->At(*marking_)) {
                const auto line = Doc(SCI_LINEFROMPOSITION, hit->begin);
                if (viewport_)
                    pendingMarks_.Append(line);
                else if (!(Sci(SCI_MARKERGET, line) & 1))
                    Sci(SCI_MARKERADD, line, 0);
                ++*marking_;
                if (Clock::now() >= deadline)
                    return;
            }
            if (viewport_) {
                bookmarks_.Merge(std::move(pendingMarks_));
                ProjectBookmarks();
            }
        }
    } catch (...) {
        Error(Tr(L"Could not allocate search results."));
    }
    KillTimer(window, bookmarkTimer);
    marking_.reset();
    pendingMarks_ = {};
}

void Editor::BookmarkCommand(WORD command, Position position) {
    if (binarySize_ || loading_.valid())
        return;
    const auto line = Doc(SCI_LINEFROMPOSITION, position);
    const auto find = [&](Position start, bool previous) -> Position {
        if (start < 0 || start >= Doc(SCI_GETLINECOUNT))
            return -1;
        return viewport_ ? bookmarks_.Find(start, previous) :
            Sci(previous ? SCI_MARKERPREVIOUS : SCI_MARKERNEXT, start, 1);
    };
    try {
        if (command == markMatches) {
            if (query_.empty() || !findVisible_) {
                ShowFind(true);
                return;
            }
            if (!marking_) {
                BeginMatchScan();
                marking_ = 0;
                SetTimer(window, bookmarkTimer, 10, nullptr);
            }
        } else if (command == clearBookmarks) {
            KillTimer(window, bookmarkTimer);
            marking_.reset();
            pendingMarks_ = {};
            bookmarks_ = {};
            Sci(SCI_MARKERDELETEALL, 0);
        } else if (command == toggleBookmark) {
            if (viewport_) {
                bookmarks_.Toggle(line);
                ProjectBookmarks();
            } else if (Sci(SCI_MARKERGET, line) & 1) {
                Sci(SCI_MARKERDELETE, line, 0);
            } else {
                Sci(SCI_MARKERADD, line, 0);
            }
        } else if (command == copyBookmarkedLines) {
            std::string text;
            for (auto n = find(0, false); n >= 0; n = find(n + 1, false)) {
                const auto from = Doc(SCI_POSITIONFROMLINE, n);
                const auto length = Doc(SCI_LINELENGTH, n);
                if (length) {
                    const auto bytes = reinterpret_cast<const char*>(Doc(SCI_GETRANGEPOINTER, from, length));
                    if (!bytes)
                        throw std::bad_alloc();
                    text.append(bytes, length);
                }
            }
            if (!text.empty() && !CopyUnicode(Owner(), ToWide(text)))
                Error(Tr(L"Could not copy the lines."));
        } else {
            const bool previous = command == previousBookmark;
            auto target = find(line + (previous ? -1 : 1), previous);
            if (target < 0)
                target = find(previous ? Doc(SCI_GETLINECOUNT) - 1 : 0, previous);
            if (target >= 0) {
                const auto at = Doc(SCI_POSITIONFROMLINE, target);
                JumpRange(at, at);
                SetFocus(editor_);
            }
        }
    } catch (...) {
        Error(Tr(L"Could not process the lines."));
    }
}

void Editor::CommandReceived(WORD command) {
    if (command == temporaryReadOnly) {
        if (!loading_.valid() && !saving_.Running() && !binarySize_) {
            StopReplace();
            InvalidateFormat();
            if (replaceVisible_)
                ShowFind(true);
            readOnly_ = !readOnly_;
            Doc(SCI_SETREADONLY, readOnly_);
            UpdateMenu();
            UpdateStatus();
        }
        return;
    }
    if (readOnly_ && (command == cut || command == paste || command == undo || command == redo ||
        (command >= duplicateLines && command <= sortLinesDescending) ||
        (command >= firstSaveEncoding && command < firstSaveEncoding + std::size(saveEncodings))))
        return;
    if (invalidFind_ && (command == findNext || command == findPrevious || command == toggleCount ||
                         command == markMatches || command == searchResults)) {
        ShowFind(true, false, replaceVisible_);
        return;
    }
    if (preview_ && GetFocus() == preview_->Pane()) {
        if (command == copy)
            SendMessageW(preview_->Pane(), WM_COPY, 0, 0);
        if (command == selectAll)
            SendMessageW(preview_->Pane(), EM_SETSEL, 0, -1);
        if (command == copy || command == selectAll || command == cut || command == paste ||
            command == undo || command == redo)
            return;
    }
    if (command >= foldCurrent && command <= expandAll) {
        if (!loading_.valid() && !filter_.Visible() && folding_ != Language::plain)
            Fold(static_cast<Command>(command));
        return;
    }
    if (command == filterLines) {
        if (filter_.Visible()) {
            filter_.Close();
        } else if (!binarySize_ && !loading_.valid() && !saving_.Running() &&
                   document_.TextEncoding() != Encoding::mixedUtf8) {
            ShowFind(false);
            filter_.OpenFilter(instance, window, storage_ ? storage_ : editor_);
            Layout();
            UpdateStatus();
        }
        return;
    }
    if (filter_.Visible()) {
        if (command == hideFind)
            filter_.Close();
        if (command == hideFind || command == undo || command == redo || command == paste || command == cut ||
            command == formatDocument || (command >= duplicateLines && command <= markMatches) ||
            (command >= eolCrLf && command <= eolCr))
            return;
        filter_.Close();
    }
    if (command >= toggleBookmark && command <= markMatches) {
        BookmarkCommand(command, SourcePosition(Sci(SCI_GETCURRENTPOS)));
        return;
    }
    if (command >= duplicateLines && command <= sortLinesDescending) {
        if (loading_.valid() || saving_.Running() || binarySize_)
            return;
        StopReplace();
        BreakTyping();
        try {
            if (viewport_)
                EditViewport(WM_COMMAND, command);
            else {
                EditLines(editor_, static_cast<Command>(command), language_);
                Sci(SCI_SCROLLCARET);
            }
            SetFocus(editor_);
        } catch (...) {
            Error(Tr(L"Could not process the lines."));
        }
        return;
    }
    if (command >= firstSaveEncoding && command < firstSaveEncoding + std::size(saveEncodings)) {
        Save(false, saveEncodings[command - firstSaveEncoding]);
        return;
    }
    if (command == languageAuto || (command >= firstLanguage && command < firstLanguage + std::size(editorLanguages))) {
        if (!loading_.valid() && !binarySize_) {
            SetLanguage(command == languageAuto ? std::nullopt :
                std::optional(editorLanguages[command - firstLanguage]));
        }
        return;
    }
    if (command >= firstReopenEncoding && command < firstReopenEncoding + std::size(openEncodings)) {
        const auto& file = document_.FailedPath().empty() ? FilePath() : document_.FailedPath();
        Open(DocumentPath::Inspect(file), OpenOptions{openEncodings[command - firstReopenEncoding]});
        return;
    }
    switch (command) {
    case highlightLog:
        logOverride_ = !logColors_;
        RefreshLanguage(true);
        break;
    case autoReload:
    case followFile:
        if (!loading_.valid() && !saving_.Running() && !binarySize_ && !FilePath().empty() &&
            document_.TextEncoding() != Encoding::mixedUtf8 && !Dirty()) {
            if (command == autoReload ? reloadEnabled_ : following_) {
                StopMonitoring();
            } else {
                reloadEnabled_ = true;
                following_ = command == followFile;
                if (following_)
                    JumpDocument(true);
                ++monitorGeneration_;
                PollFile();
            }
            UpdateStatus();
            UpdateMenu();
        }
        break;
    case compareDisk: CompareDisk(FilePath(), false); break;
    case reloadFile:
        if (!loading_.valid() && !FilePath().empty() && ConfirmDiscard()) {
            const auto view = View();
            auto options = document_.CurrentOptions();
            if (!binarySize_)
                options.encoding = document_.TextEncoding();
            Open(DocumentPath::Inspect(FilePath()), options, true);
            if (loading_.valid())
                pendingView_ = view;
        }
        break;
    case fileInformation:
        if (!loading_.valid()) ShowFileInformation();
        break;
    case openFolder:
        if (!FilePath().empty() && reinterpret_cast<INT_PTR>(
            ShellExecuteW(Owner(), L"open", FilePath().parent_path().c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
            Error(Tr(L"Could not open the folder."));
        break;
    case copyPath:
        if (!FilePath().empty() && !CopyUnicode(Owner(), FilePath().wstring()))
            Error(Tr(L"Could not copy the path."));
        break;
    case saveFile: Save(false); break;
    case saveFileAs: Save(true); break;
    case exportMarkdownPdf:
        if (CanExportPdf()) {
            const auto path = recovered_ ? recoveredSource_ : FilePath();
            auto style = MarkdownPreviewStyle(settings_, path.parent_path(), 0, 96, true);
            if (preview_)
                style.cache = preview_->DiagramCache();
            ExportMarkdownPdf(Owner(), path.empty() ? Path(UntitledName()) : path, Source(), std::move(style));
        }
        break;
    case printDocument:
    case printSelectedText:
        if (!loading_.valid()) {
            const auto title = FilePath().empty() ? UntitledName() : FilePath().filename().wstring();
            try {
                if (ShowSystemPrint(Owner(), CapturePrintContent(title, command == printSelectedText)))
                    break;
            } catch (...) {
                Error(Tr(L"Could not prepare the document for printing."));
                break;
            }
            ClearSearchHighlight();
            const auto target = storage_ ? storage_ : editor_;
            PrintEditorDocument(Owner(), target, title.c_str(), !storage_, command == printSelectedText);
            QueueHighlight();
        }
        break;
    case eolCrLf: ConvertEol(SC_EOL_CRLF); break;
    case eolLf: ConvertEol(SC_EOL_LF); break;
    case eolCr: ConvertEol(SC_EOL_CR); break;
    case formatDocument: BeginFormat(); break;
    case exitApp: Close(); break;
    case undo: if (viewport_) EditViewport(SCI_UNDO); else Sci(SCI_UNDO); break;
    case redo: if (viewport_) EditViewport(SCI_REDO); else Sci(SCI_REDO); break;
    case cut: if (viewport_) EditViewport(SCI_CUT); else Sci(SCI_CUT); break;
    case copy: Sci(SCI_COPY); break;
    case paste: if (viewport_) EditViewport(SCI_PASTE); else Sci(SCI_PASTE); break;
    case selectAll: if (viewport_) ShowRange(0, Doc(SCI_GETLENGTH)); else Sci(SCI_SELECTALL); break;
    case showFind: ShowFind(true, true); break;
    case showSearchHistory: PickSearch(); break;
    case searchResults:
        if (!binarySize_ && !query_.empty() && !loading_.valid()) {
            RecordSearch();
            BeginMatchScan();
            if (matches_)
                UpdateMatchStatus();
            else
                UpdateStatus();
            matchList_.Open(instance, Owner(), storage_ ? storage_ : editor_);
            UpdateStatus();
        }
        break;
    case toggleReplacePane:
    case showReplace:
        if (!loading_.valid() && !binarySize_ && !Doc(SCI_GETREADONLY)) {
            const bool expand = command == showReplace || !replaceVisible_;
            ShowFind(true, !findVisible_, expand);
            if (expand && !query_.empty())
                SetFocus(replacementBox_);
        }
        break;
    case replaceOne: ReplaceMatches(false); break;
    case replaceAll: ReplaceMatches(true); break;
    case hideFind: ShowFind(false); break;
    case findNext: NavigateMatch(true); break;
    case findPrevious: NavigateMatch(false); break;
    case goToLine: GoToLine(); break;
    case previousSection:
        if (viewport_ || binarySize_) MoveViewport(false, -rowsOnScreen_);
        break;
    case nextSection:
        if (viewport_ || binarySize_) MoveViewport(false, rowsOnScreen_);
        break;
    case documentStart: case documentEnd:
        RememberJump();
        JumpDocument(command == documentEnd);
        break;
    case navigateBack: case navigateForward: NavigateHistory(command == navigateBack); break;
    case manageComponents:
        if (preview_)
            preview_->ReloadComponents();
        break;
    case toggleMarkdown:
        if (!loading_.valid() && !binarySize_ && document_.TextEncoding() != Encoding::mixedUtf8) {
            ShowPreview(!previewEnabled_);
            previewManual_ = true;
        }
        break;
    case toggleSyntax:
        if (!loading_.valid() && !binarySize_ && language_ != Language::plain) {
            syntaxOverride_ = !syntaxEnabled_;
            RefreshLanguage();
        }
        break;
    case matchCase:
    case wholeWord:
    case searchEscapes:
    case hexQuery: QueryChanged(); break;
    case inSelection: ToggleSearchScope(); break;
    case toggleCount:
        if (binarySize_) {
            if (!query_.empty() && !binaryIndexing_.valid())
                RecordSearch();
            StartBinarySearch(false, true);
            break;
        }
        if (counting_) {
            ResetMatchIndex();
            searchStatus_ = Tr(L"Count canceled");
            UpdateStatus();
        } else if (!query_.empty() && !loading_.valid()) {
            RecordSearch();
            BeginMatchScan();
            if (matches_)
                UpdateMatchStatus();
        }
        break;
    }
}

bool Editor::NavigateControls(const MSG& message) {
    if (preview_ && message.message == WM_KEYDOWN && message.wParam == VK_F6 && !findVisible_) {
        SetFocus(GetFocus() == editor_ ? preview_->Pane() : editor_);
        return true;
    }
    if (message.hwnd == editor_ && (message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN)) {
        const bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
        const bool alt = GetKeyState(VK_MENU) < 0;
        const auto key = message.wParam;
        WORD command = 0;
        if (alt && !ctrl && !shift && (key == VK_UP || key == VK_DOWN))
            command = key == VK_UP ? moveLinesUp : moveLinesDown;
        else if (ctrl && !alt && !shift && key == 'D')
            command = duplicateLines;
        else if (ctrl && !alt && shift && key == 'K')
            command = deleteLines;
        else if (ctrl && !alt && !shift && key == VK_OEM_2)
            command = toggleComment;
        else if (!ctrl && !alt && key == VK_TAB && (shift || Sci(SCI_GETSELECTIONEMPTY) == 0))
            command = shift ? unindentLines : indentLines;
        if (command) {
            CommandReceived(command);
            return true;
        }
    }
    if (filter_.Translate(message) || matchList_.Translate(message))
        return true;
    if (!findVisible_ || message.message != WM_KEYDOWN)
        return false;
    if (message.wParam == VK_F6) {
        SetFocus(GetFocus() == editor_ ? queryBox_ : editor_);
        return true;
    }
    const auto parent = GetParent(queryBox_);
    if (message.wParam == VK_ESCAPE && parent == findHost_ &&
        (message.hwnd == parent || IsChild(parent, message.hwnd))) {
        ShowFind(false);
        return true;
    }
    if (message.wParam == VK_TAB && message.hwnd != editor_ && GetParent(message.hwnd) == parent &&
        GetKeyState(VK_CONTROL) >= 0) {
        SetFocus(GetNextDlgTabItem(parent, message.hwnd, GetKeyState(VK_SHIFT) < 0));
        return true;
    }
    return false;
}

LRESULT Editor::Dispatch(UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE:
        return CreateControls() ? 0 : -1;
    case WM_SETFOCUS:
        if (filter_.Visible())
            filter_.Focus();
        else
            SetFocus(editor_);
        UpdateStatus();
        return 0;
    case WM_SIZE: Layout(); return 0;
    case editorCheckFile:
        if (!FilePath().empty())
            PollFile();
        return 0;
    case formatProgress:
        if (formatting_.Running())
            formatting_.Poll();
        return 0;
    case saveProgress: FinishSave(false); return 0;
    case findWindowLayout:
        if (findHost_ && IsWindowVisible(findHost_)) {
            RECT area{};
            GetClientRect(findHost_, &area);
            LayoutFind(area, GetDpiForWindow(findHost_));
        }
        return 0;
    case refreshEditedLanguage:
        if (languageQueued_)
            RefreshLanguage();
        return 0;
    case markdownResize:
        if (preview_) {
            RECT area{};
            GetClientRect(window, &area);
            const int split = wParam ? 500 : preview_->SplitAt(static_cast<int>(lParam), area.right);
            if (previewSplit_ != split) {
                previewSplit_ = split;
                Layout();
            }
        }
        return 0;
    case markdownLink:
        if (preview_ && !loading_.valid() && FollowLink(true, wParam == WM_LBUTTONDOWN, lParam))
            return TRUE;
        LinkHint(nullptr, {});
        return FALSE;
    case markdownScroll:
        if (preview_ && reinterpret_cast<HWND>(wParam) == preview_->Pane() && !loading_.valid())
            ScrollFromPreview();
        return 0;
    case WM_SHOWWINDOW:
        if (wParam)
            QueueLinks();
        if (!wParam)
            preview_.reset();
        else if (previewEnabled_ && !preview_)
            ShowPreview(true);
        matchList_.SetTabVisible(wParam != 0);
        filter_.SetTabVisible(wParam != 0);
        if (findHost_) {
            if (!wParam)
                ShowWindow(findHost_, SW_HIDE);
            else if (findVisible_ && GetParent(queryBox_) == findHost_)
                ShowWindow(findHost_, SW_SHOWNOACTIVATE);
        }
        break;
    case WM_VSCROLL:
    case WM_HSCROLL:
        if ((viewport_ || binarySize_) && (reinterpret_cast<HWND>(lParam) == verticalBar_ ||
                          reinterpret_cast<HWND>(lParam) == horizontalBar_)) {
            ScrollViewport(message == WM_HSCROLL, LOWORD(wParam));
            return 0;
        }
        break;
    case WM_SYSCOLORCHANGE:
        if (preview_)
            preview_->Changed(1);
        if (editor_) {
            ConfigureSyntax();
            LogPalette();
            if (viewport_)
                ApplySettings(settings_);
        }
        break;
    case WM_COMMAND:
        if (preview_ && reinterpret_cast<HWND>(lParam) == preview_->Pane() && HIWORD(wParam) == EN_VSCROLL)
            PostMessageW(window, markdownScroll, static_cast<WPARAM>(lParam), 0);
        else if ((LOWORD(wParam) == findInput || LOWORD(wParam) == replacementInput) && HIWORD(wParam) == EN_MAXTEXT)
            RejectSearchInput(reinterpret_cast<HWND>(lParam));
        else if (LOWORD(wParam) == findInput && HIWORD(wParam) == EN_CHANGE) {
            invalidFind_ = false;
            QueryChanged();
        } else if (LOWORD(wParam) == searchPatternMode && HIWORD(wParam) == CBN_SELCHANGE)
            QueryChanged();
        else if (LOWORD(wParam) == replacementInput && HIWORD(wParam) == EN_CHANGE) {
            invalidReplacement_ = false;
            StopReplace();
            UpdateStatus();
        } else if (LOWORD(wParam) && (!lParam || HIWORD(wParam) == BN_CLICKED))
            CommandReceived(LOWORD(wParam));
        return 0;
    case WM_NOTIFY: {
        const auto& header = *reinterpret_cast<NMHDR*>(lParam);
        if (header.hwndFrom == status_ && header.code == NM_CLICK) {
            StatusClick(static_cast<int>(reinterpret_cast<NMMOUSE*>(lParam)->dwItemSpec));
            return TRUE;
        }
        const auto& notification = *reinterpret_cast<const SCNotification*>(lParam);
        if (viewport_ && notification.nmhdr.hwndFrom == storage_) {
            if (notification.nmhdr.code == SCN_MODIFIED)
                ViewportModified(notification);
            else if (notification.nmhdr.code == SCN_SAVEPOINTLEFT || notification.nmhdr.code == SCN_SAVEPOINTREACHED) {
                UpdateTitle();
                UpdateMenu();
            }
            return 0;
        }
        if (notification.nmhdr.hwndFrom != editor_)
            break;
        switch (notification.nmhdr.code) {
        case SCN_MARGINCLICK:
            if (notification.margin == 1)
                BookmarkCommand(toggleBookmark, SourcePosition(notification.position));
            return 0;
        case SCN_ZOOM:
            marginDigits_ = -1;
            UpdateMargin();
            if (viewport_)
                ResizeViewport();
            break;
        case SCN_UPDATEUI:
            if (paintingViewport_)
                break;
            if (!viewport_ && (notification.updated & SC_UPDATE_V_SCROLL))
                FollowEditor();
            if (notification.updated & (SC_UPDATE_V_SCROLL | SC_UPDATE_H_SCROLL))
                QueueLogPaint();
            if (notification.updated & (SC_UPDATE_SELECTION | SC_UPDATE_V_SCROLL | SC_UPDATE_H_SCROLL))
                SendMessageW(Owner(), editorDraftChanged, 0, 0);
            if (syntaxEnabled_ && (notification.updated & (SC_UPDATE_CONTENT | SC_UPDATE_SELECTION)))
                HighlightMatchingBrackets(editor_, language_);
            if (viewport_ && (notification.updated & SC_UPDATE_SELECTION))
                CaptureViewportSelection();
            if (notification.updated & SC_UPDATE_SELECTION) {
                const auto selection = viewport_ ? viewportSelection_.value_or(std::pair<Position, Position>{}) :
                    std::pair{Sci(SCI_GETSELECTIONSTART), Sci(SCI_GETSELECTIONEND)};
                if (IsWindowVisible(window))
                    EnableMenuItem(GetMenu(Owner()), printSelectedText, MF_BYCOMMAND |
                                   (selection.first < selection.second && !loading_.valid() ? MF_ENABLED : MF_GRAYED));
            }
            if (notification.updated & (SC_UPDATE_CONTENT | SC_UPDATE_SELECTION | SC_UPDATE_V_SCROLL |
                                        SC_UPDATE_H_SCROLL))
                UpdateStatus();
            if (notification.updated & (SC_UPDATE_CONTENT | SC_UPDATE_V_SCROLL | SC_UPDATE_H_SCROLL)) {
                QueueLinks();
                QueueHighlight();
            }
            break;
        case SCN_MODIFIED:
            if ((notification.modificationType & SC_MOD_CONTAINER) && (notification.token & eolHistoryToken)) {
                const auto mode = notification.modificationType & SC_PERFORMED_UNDO ?
                    notification.token & 3 : (notification.token >> 2) & 3;
                Sci(SCI_SETEOLMODE, mode);
                QueryChanged();
                UpdateMenu();
                UpdateStatus();
                SendMessageW(Owner(), editorDraftChanged, 0, 0);
            }
            if (notification.modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT)) {
                Changed(notification);
                InvalidateFormat();
                ResetMatchIndex();
                StopFind();
                StopReplace();
                searchScope_.reset();
                emptyMatch_.reset();
                SendMessageW(selectionBox_, BM_SETCHECK, BST_UNCHECKED, 0);
                SendMessageW(Owner(), editorDraftChanged, 0, 0);
                searchStatus_.clear();
                UpdateMargin();
                QueueHighlight();
            }
            break;
        case SCN_SAVEPOINTLEFT:
        case SCN_SAVEPOINTREACHED:
            UpdateMenu();
            UpdateTitle();
            break;
        }
        return 0;
    }
    case WM_TIMER:
        if (wParam == markdownTimer && preview_ && !loading_.valid())
            preview_->Tick(storage_ ? storage_ : editor_, MarkdownTop(), settings_,
                           (recovered_ ? recoveredSource_ : FilePath()).parent_path());
        else if (wParam == linkHintTimer) {
            POINT pt{};
            if (GetKeyState(VK_CONTROL) >= 0 || !GetCursorPos(&pt) || WindowFromPoint(pt) != linkControl_)
                LinkHint(nullptr, {});
        } else if (wParam == headingTimer && headingSearch_)
            HeadingStep();
        else if (wParam == fileTimer)
            PollFile();
        else if (wParam == linkPaintTimer)
            PaintLinks();
        else if (wParam == logStyleTimer)
            PaintVisibleLog();
        else if (wParam == loadTimer && loading_.valid())
            FinishOpen();
        else if (wParam == bookmarkTimer && marking_)
            MarkStep();
        else if (wParam == formatTimer && formatting_.Running())
            FinishFormat();
        else if (wParam == highlightTimer) {
            KillTimer(window, highlightTimer);
            highlightQueued_ = false;
            Highlight();
        } else if (wParam == countTimer && counting_) {
            CountStep();
        } else if (wParam == findTimer && finding_) {
            FindStep();
        } else if (wParam == replaceTimer && replacing_) {
            ReplaceStep();
        } else if (wParam == binarySearchTimer && binarySearch_.valid()) {
            FinishBinarySearch();
        } else if (wParam == binaryIndexTimer && binaryIndexing_.valid()) {
            FinishBinaryIndex();
        } else if (wParam == viewportTimer) {
            if (binarySize_) {
                KillTimer(window, viewportTimer);
                if (viewportDirty_)
                    RenderHexWindow();
            } else if (viewport_)
                UpdateViewport();
            else
                KillTimer(window, viewportTimer);
        }
        return 0;
    case WM_DROPFILES:
        SendMessageW(Owner(), message, wParam, lParam);
        return 0;
    case WM_CLOSE: return Close() ? 0 : 1;
    case WM_DPICHANGED_AFTERPARENT: UpdateDpi(); return 0;
    case WM_DESTROY:
        if (saving_.Running())
            saving_.Wait();
        preview_.reset();
        revision_.reset();
        if (findHost_)
            DestroyWindow(findHost_);
        stopLoading_.request_stop();
        stopFormatting_.request_stop();
        if (formatting_.Running())
            formatting_.Wait();
        StopCount();
        matchList_.Close();
        stopBinaryIndex_.request_stop();
        stopBinarySearch_.request_stop();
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
    auto findDefinition = definition;
    findDefinition.lpfnWndProc = FindWindowProc;
    findDefinition.lpszClassName = findWindowClass;
    return RegisterClassW(&definition) && RegisterClassW(&findDefinition);
}

HWND CreateEditorTab(HWND parent, HINSTANCE instance, const EditorSettings& settings, unsigned untitledNumber) {
    auto editor = std::make_unique<Editor>();
    editor->instance = instance;
    const auto window = CreateWindowW(windowClass, L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                                      0, 0, 0, 0, parent, nullptr, instance, editor.get());
    if (window) {
        editor->owned = true;
        editor->SetUntitledNumber(untitledNumber);
        editor.release()->InitializeDocument(settings);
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

SearchBuffer EditorSearchBuffer(HWND tab) {
    return TabController(tab)->SearchInput();
}

std::wstring EditorSearchSelection(HWND tab) {
    return TabController(tab)->SearchSelection();
}

RevealResult RevealEditorHit(HWND tab, const FileHit& hit) {
    wchar_t name[64]{};
    if (!tab || GetWindowThreadProcessId(tab, nullptr) != GetCurrentThreadId() ||
        !GetClassNameW(tab, name, 64) || lstrcmpW(name, windowClass))
        return RevealResult::stale;
    if (const auto editor = TabController(tab))
        return editor->RevealHit(hit);
    return RevealResult::stale;
}

SessionTab EditorTabSession(HWND tab) {
    const auto editor = TabController(tab);
    return editor ? editor->Session() : SessionTab{};
}

unsigned EditorTabUntitledNumber(HWND tab) {
    if (const auto editor = TabController(tab); editor && editor->Session().path.empty())
        return editor->UntitledNumber();
    return 0;
}

void SetEditorTabUntitledNumber(HWND tab, unsigned number) {
    if (const auto editor = TabController(tab))
        editor->SetUntitledNumber(number);
}

RecoveryDraft CaptureEditorDraft(HWND tab, const SessionStore& store) {
    if (const auto editor = TabController(tab))
        return editor->CaptureDraft(store);
    throw std::runtime_error("Tab closed while checkpointing");
}

void RestoreEditorView(HWND tab, ViewPosition view) {
    if (const auto editor = TabController(tab))
        editor->RestoreView(view);
}

void EditorDraftWarning(HWND tab, bool failed) {
    if (const auto editor = TabController(tab))
        editor->DraftWarning(failed);
}

bool LoadEditorResults(HWND tab, const TextSource& source) {
    const auto editor = TabController(tab);
    return editor && editor->RestoreDraft({}, &source);
}

bool RestoreEditorDraft(HWND tab, RecoveryDraft draft) {
    const auto editor = TabController(tab);
    return editor && editor->RestoreDraft(std::move(draft));
}

void UseEditorSearch(HWND tab, const SearchHistoryEntry& entry) {
    if (const auto editor = TabController(tab))
        editor->UseSearch(entry);
}

void SetEditorTabLanguage(HWND tab, std::optional<Language> language) {
    if (const auto editor = TabController(tab))
        editor->SetLanguage(language);
}

void ApplyEditorTabSettings(HWND tab, const EditorSettings& settings) {
    if (const auto editor = TabController(tab))
        editor->ApplySettings(settings);
}

void EditorTabWorkspaceChanged(HWND tab) {
    if (const auto editor = TabController(tab))
        editor->WorkspaceChanged();
}

void ActivateEditorTab(HWND tab) {
    if (const auto editor = TabController(tab))
        editor->Activate();
}

void UpdateEditorHistoryMenu(HWND tab) {
    if (const auto editor = TabController(tab))
        editor->UpdateHistoryMenu();
}

void RelocalizeEditorTab(HWND tab) {
    if (const auto editor = TabController(tab))
        editor->Relocalize();
}

bool EditorTabIsEmpty(HWND tab) {
    const auto editor = TabController(tab);
    return editor && editor->IsEmpty();
}

bool EditorTabHasUnsavedChanges(HWND tab) {
    const auto editor = TabController(tab);
    return editor && editor->Dirty();
}

bool SaveEditorTab(HWND tab) {
    const auto editor = TabController(tab);
    return editor && editor->SaveChanges();
}

bool FlushEditorSave(HWND tab) {
    const auto editor = TabController(tab);
    return !editor || editor->FlushSave();
}

bool ConfirmEditorTabClose(HWND tab) {
    const auto editor = TabController(tab);
    return !editor || editor->ConfirmClose();
}

bool NavigateEditorTab(HWND tab, const MSG& message) {
    const auto editor = TabController(tab);
    return editor && editor->NavigateControls(message);
}
