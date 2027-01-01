#pragma once

#include <windows.h>

#include "editor_settings.h"
#include "document_file.h"
#include "session_store.h"

enum Command : WORD {
    newFile = 1001, openFile, saveFile, saveFileAs, exitApp, undo, redo,
    cut, copy, paste, selectAll, showFind, findNext, findPrevious, goToLine,
    toggleSyntax, toggleCount, hideFind, matchCase, findInput,
    previousSection, nextSection, documentStart, documentEnd, formatDocument,
    closeTab, nextTab, previousTab, moveTabLeft, moveTabRight, tabsTop, tabsBottom,
    toggleWrap, toggleLineNumbers, toggleEol, toggleWhitespace, openHex,
    showReplace, replaceOne, replaceAll, replacementInput, closeTabButton,
    wholeWord, searchPatternMode, inSelection, hexQuery, restoreSession, searchEscapes,
    printDocument, aboutApp, checkForUpdates, chooseEditorFont, toggleExplorerMenu,
    uiSystem, uiEnglish, uiChinese, showSearchHistory, toggleReplacePane,
    openHistory, openFolder, copyPath, fileInformation,
    toggleFloatingSearch, searchResults,
    reloadFile, saveAll, reopenClosed, closeOthers, closeRight, closeSaved, pinTab,
    duplicateLines, deleteLines, moveLinesUp, moveLinesDown, indentLines, unindentLines,
    toggleComment, trimLines, removeBlankLines, uniqueLines, sortLines, sortLinesDescending,
    toggleBookmark, nextBookmark, previousBookmark, clearBookmarks, copyBookmarkedLines,
    markMatches, autoReload, followFile, highlightLog, filterLines, compareFiles, toggleMarkdown,
    firstOpenEncoding = 1100, firstReopenEncoding = 1120, firstSaveEncoding = 1140,
    eolCrLf = 1160, eolLf, eolCr, languageAuto = 1170, firstLanguage,
    firstRecentFile = 1200, firstEditorZoom = 1300, editorZoomIn = 1320, editorZoomOut, resetEditorZoom, printSelectedText,
    compareDisk, quickTabs, navigateBack, navigateForward, temporaryReadOnly, manageSearch,
    pauseRecent, pauseSearch, preferSpaces, manualPreview, findFiles, nextFileHit, previousFileHit,
    defaultCrLf, defaultCr, defaultLf, foldCurrent, expandCurrent, foldAll, expandAll, manageComponents, enhancedPreview, exportMarkdownPdf,
    firstDefaultIndent = 1360, firstDefaultEncoding = 1380
};

static_assert(toggleMarkdown < firstOpenEncoding);

inline constexpr Encoding openEncodings[]{
    Encoding::utf8, Encoding::utf16LE, Encoding::utf16BE, Encoding::gb18030, Encoding::big5,
    Encoding::shiftJis, Encoding::korean, Encoding::windows1252, Encoding::windows1251, Encoding::mixedUtf8
};
inline constexpr Encoding saveEncodings[]{
    Encoding::utf8, Encoding::utf8Bom, Encoding::utf16LE, Encoding::utf16BE, Encoding::gb18030,
    Encoding::big5, Encoding::shiftJis, Encoding::korean, Encoding::windows1252, Encoding::windows1251
};
inline constexpr Language editorLanguages[]{Language::plain, Language::c, Language::cpp,
    Language::javascript, Language::python, Language::bash, Language::json, Language::xml,
    Language::html, Language::sql, Language::java, Language::visualBasic, Language::powerShell, Language::markdown,
    Language::typeScript, Language::cSharp, Language::go, Language::rust, Language::css, Language::yaml, Language::toml, Language::ini};
static_assert(firstLanguage + std::size(editorLanguages) <= firstRecentFile);
static_assert(std::size(editorLanguages) == static_cast<std::size_t>(Language::count));

inline constexpr UINT editorTabChanged = WM_APP + 1;
inline constexpr UINT editorTabClosed = WM_APP + 2;
inline constexpr UINT editorFileInUse = WM_APP + 4;
inline constexpr UINT editorFileOpened = WM_APP + 5;
inline constexpr UINT editorDraftChanged = WM_APP + 6;
inline constexpr UINT editorRecordSearch = WM_APP + 7;
inline constexpr UINT editorChooseSearch = WM_APP + 8;
inline constexpr UINT editorZoomWheel = WM_APP + 9;
inline constexpr UINT editorWillClose = WM_APP + 10;
inline constexpr UINT editorNewResults = WM_APP + 11;
inline constexpr UINT editorOpenLocalLink = WM_APP + 13;
inline constexpr UINT editorCheckFile = WM_APP + 12;

struct SearchBuffer;
struct FileHit;
enum class RevealResult { waiting, stale, shown };
SearchBuffer EditorSearchBuffer(HWND tab);
std::wstring EditorSearchSelection(HWND tab);
RevealResult RevealEditorHit(HWND tab, const FileHit& hit);
bool RegisterEditorTab(HINSTANCE instance);
HWND CreateEditorTab(HWND parent, HINSTANCE instance, const EditorSettings& settings, unsigned untitledNumber);
void OpenInEditorTab(HWND tab, const DocumentPath& file, OpenOptions options = {});
bool EditorTabMatchesFile(HWND tab, const DocumentPath& file);
SessionTab EditorTabSession(HWND tab);
unsigned EditorTabUntitledNumber(HWND tab);
void SetEditorTabUntitledNumber(HWND tab, unsigned number);
RecoveryDraft CaptureEditorDraft(HWND tab, const SessionStore& store);
void RestoreEditorView(HWND tab, ViewPosition view);
void EditorDraftWarning(HWND tab, bool failed);
bool RestoreEditorDraft(HWND tab, RecoveryDraft draft);
bool LoadEditorResults(HWND tab, const TextSource& source);
void UseEditorSearch(HWND tab, const SearchHistoryEntry& entry);
void SetEditorTabLanguage(HWND tab, std::optional<Language> language);
void ApplyEditorTabSettings(HWND tab, const EditorSettings& settings);
void EditorTabWorkspaceChanged(HWND tab);
void ActivateEditorTab(HWND tab);
void UpdateEditorHistoryMenu(HWND tab);
void RelocalizeEditorTab(HWND tab);
bool EditorTabIsEmpty(HWND tab);
bool EditorTabHasUnsavedChanges(HWND tab);
bool FlushEditorSave(HWND tab);
bool SaveEditorTab(HWND tab);
bool ConfirmEditorTabClose(HWND tab);
bool NavigateEditorTab(HWND tab, const MSG& message);
