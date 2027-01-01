#pragma once

#include <filesystem>
#include <span>
#include <guiddef.h>
#include <string>
#include <string_view>

std::string PdfImage(const std::filesystem::path& directory, std::string_view url, unsigned& pixels, std::size_t& bytes);

class MarkdownImages {
public:
    int maxHeight = 1600;
    bool Append(std::string& rtf, const std::filesystem::path& directory, std::string_view url,
                int widthTwips, int dpi, int minLineTwips);
    bool AppendPng(std::string& rtf, std::span<const unsigned char> png, int widthTwips, int dpi, int minLineTwips);
private:
    bool Decode(std::string& rtf, const GUID* container, std::span<const unsigned char> encoded,
                int widthTwips, int dpi, int minLineTwips);
    unsigned attempts_ = 0;
    unsigned remainingPixels_ = 1024 * 1024;
};
