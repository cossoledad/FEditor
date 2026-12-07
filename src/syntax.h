#pragma once

#include <windows.h>

#include "language_detection.h"

const wchar_t* LanguageName(Language language);
void ApplySyntax(HWND editor, Language language);
void HighlightMatchingBrackets(HWND editor, Language language);
