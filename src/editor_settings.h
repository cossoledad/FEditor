#pragma once

#include "text_io.h"
#include <filesystem>
#include <string>
#include <string_view>

enum class UiLanguage { system, english, simplifiedChinese };

inline constexpr int minEditorZoom = 50, maxEditorZoom = 200;

// GDI exposes vertical East Asian fonts as @Family. Editor text is horizontal.
constexpr std::wstring_view HorizontalFontFace(std::wstring_view face) {
    while (face.starts_with(L'@'))
        face.remove_prefix(1);
    return face;
}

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
    bool pauseFiles = false, pauseSearches = false;
    bool manualPreview = false, spaces = false, enhancedPreview = true;
    Encoding newEncoding = Encoding::utf8;
    int newEol = 0; // Scintilla CRLF, CR, LF
    int indentWidth = 4;
};

EditorSettings ReadEditorSettings(const std::filesystem::path& directory);
bool SaveEditorSettings(const std::filesystem::path& directory, const EditorSettings& settings);
