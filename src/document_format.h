#pragma once

#include <filesystem>
#include <stop_token>
#include <string>
#include <string_view>

#include "language_detection.h"

inline constexpr int jsonIndentWidth = 4;

struct FormatResult {
    std::string text;
    std::wstring error;
};

FormatResult FormatXml(std::string_view text, std::string_view eol, std::stop_token stop, int indent = jsonIndentWidth);
bool CanFormat(Language language);
FormatResult FormatDocument(Language language, const std::filesystem::path& path,
                            std::string text, std::string_view eol, std::stop_token stop, int indent = jsonIndentWidth);
