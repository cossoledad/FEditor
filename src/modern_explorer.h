#pragma once

#include <windows.h>
#include <filesystem>

struct ModernExplorerResult {
    HRESULT status = S_OK;
    bool supported = false;
};

ModernExplorerResult SetModernExplorerMenu(bool enabled, const std::filesystem::path& directory);
