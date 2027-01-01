#pragma once

#include <windows.h>
#include <array>
#include <string>
#include <string_view>

#include "language_detection.h"

const wchar_t* LanguageName(Language language);
void ApplySyntax(HWND editor, Language language, bool keepLexer = false);
bool SupportsFolding(Language language);
void ConfigureFolding(HWND editor, Language language);
void HighlightMatchingBrackets(HWND editor, Language language);

struct SnippetStyles {
    std::string bytes;
    std::array<COLORREF, 256> palette;
};

Language MarkdownCodeLanguage(std::string_view language);
SnippetStyles HighlightSnippet(Language language, std::string_view text);
