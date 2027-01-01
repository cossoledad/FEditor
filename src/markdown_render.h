#pragma once

#include "diagram_engine.h"
#include <cstdint>
#include <filesystem>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

struct MarkdownStyle {
    std::wstring bodyFont, codeFont;
    int halfPoints = 22;
    bool highContrast = false;
    int widthTwips = 6400, dpi = 96;
    std::filesystem::path directory;
    bool firstPage = true, pictures = true;
    std::wstring chineseFont = L"Microsoft YaHei";
    bool enhanced = false, clippedEnd = false;
    std::size_t prefix = 0;
    int pageHeightTwips = 0;
    std::shared_ptr<const diagrams::Batch> cache;
};

struct MarkdownAnchor {
    std::uint32_t byte, character;
};

// Relative UTF-8 source offsets and Rich Edit UTF-16 character positions.
struct MarkdownLink {
    std::uint32_t first, end;
    std::string target;
};

struct MarkdownPage {
    diagrams::Batch diagrams;
    std::vector<MarkdownLink> links;
    std::string_view Link(std::uint32_t character) const;
    std::string rtf;
    std::vector<MarkdownAnchor> anchors;
    bool widthDependent = false, fallback = false;
    std::uint32_t Character(std::uint32_t byte) const;
    std::uint32_t Byte(std::uint32_t character) const;
};

MarkdownPage RenderMarkdown(std::string_view source, const MarkdownStyle& style, std::stop_token stop = {});
