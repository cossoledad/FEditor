#pragma once

#include "editor_settings.h"
#include <format>

void SetUiLanguage(UiLanguage language);
const wchar_t* Tr(const wchar_t* english);

template<typename... Args>
std::wstring TrFormat(const wchar_t* format, Args&&... args) {
    return std::vformat(Tr(format), std::make_wformat_args(args...));
}
