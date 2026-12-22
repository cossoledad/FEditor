#pragma once

#include <filesystem>
#include <string>

enum class UiLanguage { system, english, simplifiedChinese };

inline constexpr int minEditorZoom = 50, maxEditorZoom = 200;

struct EditorSettings {
    bool wrap = true;
    bool lineNumbers = true;
    bool showEol = true;
    bool showWhitespace = true;
    bool floatingSearch = true;
    bool tabsAtBottom = false;
    UiLanguage uiLanguage = UiLanguage::system;
    std::wstring fontFace = L"Consolas";
    std::wstring chineseFontFace = L"Microsoft YaHei";
    int fontSize = 11;
    int zoomPercent = 100;
};

EditorSettings ReadEditorSettings(const std::filesystem::path& directory);
bool SaveEditorSettings(const std::filesystem::path& directory, const EditorSettings& settings);
