#pragma once

#include <filesystem>
#include <string>
#include <string_view>

class MarkdownImages {
public:
    bool Append(std::string& rtf, const std::filesystem::path& directory, std::string_view url,
                int widthTwips, int dpi, int minLineTwips);
private:
    unsigned attempts_ = 0;
    unsigned remainingPixels_ = 1024 * 1024;
};
