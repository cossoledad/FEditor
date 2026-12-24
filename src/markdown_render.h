#pragma once

#include <cstdint>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

struct MarkdownStyle {
    std::wstring bodyFont, codeFont;
    int halfPoints = 22;
    bool highContrast = false;
};

struct MarkdownAnchor {
    std::uint32_t byte, character;
};

// Relative UTF-8 source offsets and Rich Edit UTF-16 character positions.
struct MarkdownPage {
    std::string rtf;
    std::vector<MarkdownAnchor> anchors;
    std::uint32_t Character(std::uint32_t byte) const;
    std::uint32_t Byte(std::uint32_t character) const;
};

MarkdownPage RenderMarkdown(std::string_view source, const MarkdownStyle& style, std::stop_token stop = {});
