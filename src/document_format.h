#pragma once

#include <filesystem>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>

#include "language_detection.h"

inline constexpr int jsonIndentWidth = 4;

class ScratchText;
struct FormatResult {
    std::string text;
    std::wstring error;
    std::shared_ptr<ScratchText> snapshot;
    bool unchanged = false;
};

FormatResult FormatXml(std::string_view text, std::string_view eol, std::stop_token stop, int indent = jsonIndentWidth);
bool HasLayoutFormatter(Language language);
FormatResult FormatLayout(Language language, std::string_view text, std::string_view eol,
                          std::stop_token stop, int indent, bool toCopy = false);
bool CanFormat(Language language);
FormatResult FormatDocument(Language language, const std::filesystem::path& path,
                            std::string text, std::string_view eol, std::stop_token stop, int indent = jsonIndentWidth);
