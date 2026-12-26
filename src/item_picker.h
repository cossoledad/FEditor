#pragma once

#include <windows.h>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// Deletions refer to original indices. An empty index clears the entire history.
struct ItemPicker {
    const wchar_t* title;
    std::vector<std::wstring> labels;
    std::function<bool(std::optional<std::size_t>)> remove;

    std::optional<std::size_t> Show(HWND owner);
};
