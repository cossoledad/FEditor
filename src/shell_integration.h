#pragma once

#include <windows.h>
#include <filesystem>

bool ExplorerMenuInstalled(HKEY user = HKEY_CURRENT_USER);
LSTATUS SetExplorerMenu(bool enabled, const std::filesystem::path& executable,
                        const wchar_t* caption, HKEY user = HKEY_CURRENT_USER);
