#include "editor_settings.h"

#include <windows.h>

namespace {
constexpr wchar_t settingsKey[] = L"Software\\FEditor";
struct Setting {
    const wchar_t* name;
    bool EditorSettings::*value;
};
constexpr Setting settingsList[]{
    {L"Wrap", &EditorSettings::wrap}, {L"LineNumbers", &EditorSettings::lineNumbers},
    {L"ShowEol", &EditorSettings::showEol}, {L"ShowWhitespace", &EditorSettings::showWhitespace},
    {L"TabsAtBottom", &EditorSettings::tabsAtBottom}, {L"HideSingleTab", &EditorSettings::hideSingleTab}
};
}

EditorSettings ReadEditorSettings() {
    EditorSettings settings;
    for (const auto& setting : settingsList) {
        DWORD value = 0, size = sizeof(value);
        if (RegGetValueW(HKEY_CURRENT_USER, settingsKey, setting.name, RRF_RT_REG_DWORD,
                         nullptr, &value, &size) == ERROR_SUCCESS)
            settings.*setting.value = value != 0;
    }
    return settings;
}

void SaveEditorSettings(const EditorSettings& settings) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, settingsKey, 0, nullptr, 0, KEY_SET_VALUE,
                        nullptr, &key, nullptr) != ERROR_SUCCESS)
        return;
    for (const auto& setting : settingsList) {
        const DWORD value = settings.*setting.value;
        RegSetValueExW(key, setting.name, 0, REG_DWORD,
                       reinterpret_cast<const BYTE*>(&value), sizeof(value));
    }
    RegCloseKey(key);
}
