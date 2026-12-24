#pragma once

#include "editor_tab.h"
#include <string_view>

// Operates on the full document, including when the visible control holds only a viewport.
std::string_view LineComment(Language language);
void EditLines(HWND document, Command command, Language language);
