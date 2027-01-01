#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

enum class LinkKind { external, file, heading };
struct TextLink {
    LinkKind kind;
    std::wstring destination;
};

// Parsing and hit-testing never access the file system or network.
std::optional<TextLink> ResolveLink(std::wstring_view text, const std::filesystem::path& directory);
// Offsets and destinations refer to the supplied UTF-16 line.
struct LinkRange {
    std::size_t first, end;
    std::wstring_view target;
};
std::vector<LinkRange> LinkRanges(std::wstring_view line);
std::wstring_view LinkAt(std::wstring_view line, std::size_t at);
std::wstring HeadingKey(std::wstring_view value);
