#pragma once

#include <windows.h>

#include "editor_settings.h"
#include "document_file.h"

enum Command : WORD {
    newFile = 1001, openFile, saveFile, saveFileAs, exitApp, undo, redo,
    cut, copy, paste, selectAll, showFind, findNext, findPrevious, goToLine,
    toggleSyntax, toggleCount, hideFind, matchCase, findInput,
    previousSection, nextSection, documentStart, documentEnd, formatDocument,
    closeTab, nextTab, previousTab, moveTabLeft, moveTabRight, tabsTop, tabsBottom,
    toggleWrap, toggleLineNumbers, toggleEol, toggleWhitespace, openHex,
    showReplace, replaceOne, replaceAll, replacementInput, closeTabButton,
    firstOpenEncoding = 1100, firstReopenEncoding = 1120
};

inline constexpr Encoding openEncodings[]{
    Encoding::utf8, Encoding::utf16LE, Encoding::utf16BE, Encoding::gb18030, Encoding::big5,
    Encoding::shiftJis, Encoding::korean, Encoding::windows1252, Encoding::windows1251
};

inline constexpr UINT editorTabChanged = WM_APP + 1;
inline constexpr UINT editorTabClosed = WM_APP + 2;
inline constexpr UINT editorFileInUse = WM_APP + 4;

bool RegisterEditorTab(HINSTANCE instance);
HWND CreateEditorTab(HWND parent, HINSTANCE instance, const EditorSettings& settings);
void OpenInEditorTab(HWND tab, const DocumentPath& file, OpenOptions options = {});
bool EditorTabMatchesFile(HWND tab, const DocumentPath& file);
void ApplyEditorTabSettings(HWND tab, const EditorSettings& settings);
void ActivateEditorTab(HWND tab);
bool EditorTabIsEmpty(HWND tab);
bool ConfirmEditorTabClose(HWND tab);
bool NavigateEditorTab(HWND tab, const MSG& message);
