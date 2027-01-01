#include "editor_settings.h"

#include <windows.h>
#include <array>
#include <format>

#include "text_io.h"

namespace {
constexpr wchar_t section[] = L"Editor";
struct Setting {
    const wchar_t* key;
    bool EditorSettings::*value;
};
constexpr Setting settingsList[]{
    {L"PauseFileHistory", &EditorSettings::pauseFiles}, {L"PauseSearchHistory", &EditorSettings::pauseSearches},
    {L"EnhancedMarkdownPreview", &EditorSettings::enhancedPreview},
    {L"ManualMarkdownPreview", &EditorSettings::manualPreview}, {L"IndentWithSpaces", &EditorSettings::spaces},
    {L"Wrap", &EditorSettings::wrap}, {L"LineNumbers", &EditorSettings::lineNumbers},
    {L"ShowEol", &EditorSettings::showEol}, {L"ShowWhitespace", &EditorSettings::showWhitespace},
    {L"TabsAtBottom", &EditorSettings::tabsAtBottom}, {L"FloatingSearch", &EditorSettings::floatingSearch}
};
}

EditorSettings ReadEditorSettings(const std::filesystem::path& directory) {
    EditorSettings settings;
    if (directory.empty())
        return settings;
    const auto path = directory / L"settings.ini";
    for (const auto& setting : settingsList)
        settings.*setting.value = GetPrivateProfileIntW(section, setting.key, settings.*setting.value, path.c_str()) != 0;
    const auto encoding = GetPrivateProfileIntW(section, L"NewEncoding", 0, path.c_str());
    if (encoding < static_cast<UINT>(Encoding::mixedUtf8))
        settings.newEncoding = static_cast<Encoding>(encoding);
    const auto eol = GetPrivateProfileIntW(section, L"NewEol", 0, path.c_str());
    if (eol <= 2)
        settings.newEol = static_cast<int>(eol);
    const auto indent = GetPrivateProfileIntW(section, L"IndentWidth", 4, path.c_str());
    if (indent >= 1 && indent <= 8)
        settings.indentWidth = static_cast<int>(indent);
    const auto lang = GetPrivateProfileIntW(section, L"Language", 0, path.c_str());
    if (lang <= static_cast<UINT>(UiLanguage::simplifiedChinese))
        settings.uiLanguage = static_cast<UiLanguage>(lang);
    const auto size = GetPrivateProfileIntW(section, L"FontSize", settings.fontSize, path.c_str());
    if (size >= 6 && size <= 72)
        settings.fontSize = static_cast<int>(size);
    const auto zoom = GetPrivateProfileIntW(section, L"ZoomPercent", settings.zoomPercent, path.c_str());
    if (zoom >= minEditorZoom && zoom <= maxEditorZoom)
        settings.zoomPercent = static_cast<int>(zoom);
    const auto readFace = [&](const wchar_t* key, std::wstring& face) {
        std::array<wchar_t, LF_FACESIZE> name{};
        GetPrivateProfileStringW(section, key, L"", name.data(), static_cast<DWORD>(name.size()), path.c_str());
        if (const auto horizontal = HorizontalFontFace(name.data()); !horizontal.empty())
            face = horizontal;
    };
    readFace(L"FontFace", settings.fontFace);
    readFace(L"ChineseFontFace", settings.chineseFontFace);
    return settings;
}

bool SaveEditorSettings(const std::filesystem::path& directory, const EditorSettings& settings) {
    if (directory.empty())
        return false;
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error)
        return false;
    try {
        std::wstring contents = L"[Editor]\r\n";
        for (const auto& setting : settingsList)
            contents += std::format(L"{}={}\r\n", setting.key, settings.*setting.value ? 1 : 0);
        contents += std::format(L"NewEncoding={}\r\nNewEol={}\r\nIndentWidth={}\r\n",
                                static_cast<int>(settings.newEncoding), settings.newEol, settings.indentWidth);
        contents += std::format(L"Language={}\r\nFontFace={}\r\nFontSize={}\r\nChineseFontFace={}\r\nZoomPercent={}\r\n",
                                static_cast<unsigned>(settings.uiLanguage), HorizontalFontFace(settings.fontFace),
                                settings.fontSize, HorizontalFontFace(settings.chineseFontFace), settings.zoomPercent);
        return SaveText(directory / L"settings.ini", ToUtf8(contents), Encoding::utf16LE, true).status ==
            SaveStatus::saved;
    } catch (...) {
        return false;
    }
}
