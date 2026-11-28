#pragma once

#include <windows.h>

void PrintEditorDocument(HWND owner, HWND document, const wchar_t* title, bool printSelection);
bool PreviewEditorDocument(HWND owner, HWND document);
