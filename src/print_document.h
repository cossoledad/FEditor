#pragma once

#include <windows.h>

#include <array>
#include <string>
#include <vector>

struct PrintRow {
    std::size_t begin = 0, end = 0;
    std::size_t lineNumber = 0;
    wchar_t ending = 0;
};

struct PrintTextStyle {
    COLORREF foreground = RGB(0, 0, 0);
    bool bold = false;
};

struct PrintContent {
    std::wstring title, font, chineseFont;
    std::string utf8;
    std::vector<PrintRow> rows;
    std::string byteStyles;
    std::array<PrintTextStyle, 256> styles{};
    float width = 0, lineHeight = 0, fontSize = 0, gutter = 0, tabWidth = 0;
    bool whitespace = false;
};

bool ShowSystemPrint(HWND owner, PrintContent content);
void PrintEditorDocument(HWND owner, HWND document, const wchar_t* title, bool printSelection, bool selectByDefault = false);
bool PreviewEditorDocument(HWND owner, HWND document);
