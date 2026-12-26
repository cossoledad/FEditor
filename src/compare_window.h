#pragma once

#include <windows.h>
#include "file_compare.h"
#include "editor_settings.h"

bool ShowComparison(HWND owner, CompareRequest request, const EditorSettings& settings, bool modal = false);
int RunComparison(CompareRequest request);
bool CompareMessage(MSG& message);
