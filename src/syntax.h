#pragma once

#include <windows.h>
#include <filesystem>

bool HasSyntax(const std::filesystem::path& path);
void ApplySyntax(HWND editor, const std::filesystem::path& path, bool enabled);
