#include "localization.h"

#include <windows.h>
#include <atomic>
#include <string_view>
#include <unordered_map>

namespace {
using Catalog = std::unordered_map<std::wstring_view, const wchar_t*>;
std::atomic<const Catalog*> activeCatalog = nullptr;
const Catalog simplifiedChinese{
#include "localization_zh.inc"
};
}

void SetUiLanguage(UiLanguage language) {
    if (language == UiLanguage::system)
        language = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE ?
            UiLanguage::simplifiedChinese : UiLanguage::english;
    activeCatalog.store(language == UiLanguage::simplifiedChinese ? &simplifiedChinese : nullptr);
}

const wchar_t* Tr(const wchar_t* english) {
    if (const auto catalog = activeCatalog.load()) {
        if (const auto translation = catalog->find(english); translation != catalog->end())
            return translation->second;
    }
    return english;
}
