#pragma once

#include <windows.h>
#include <filesystem>

enum class Language { plain, c, cpp, javascript, python, bash, json, xml };

Language DetectLanguage(const std::filesystem::path& path);
const wchar_t* LanguageName(Language language);
bool HasSyntax(const std::filesystem::path& path);
void ApplySyntax(HWND editor, const std::filesystem::path& path, bool enabled);
