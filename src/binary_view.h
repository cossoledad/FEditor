#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

inline constexpr std::uint64_t binaryPageSize = 4096;

bool ReadHexPage(const std::filesystem::path& path, std::uint64_t offset, std::string& output);
std::optional<std::string> ParseHexBytes(std::string_view input);
std::optional<std::uint64_t> ParseByteOffset(std::wstring_view input);
std::size_t HexCellPosition(std::uint64_t offsetInPage);
std::uint64_t HexCellOffset(std::size_t position);

struct BinarySearchResult {
    std::optional<std::uint64_t> offset;
    std::uint64_t count = 0;
    bool wrapped = false;
    bool failed = false;
};

BinarySearchResult SearchBinary(const std::filesystem::path& path, std::string pattern,
                                std::uint64_t size, std::uint64_t start, bool backwards,
                                bool exact, bool countAll, std::stop_token stop);
