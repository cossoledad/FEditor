#include "binary_view.h"

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <limits>
#include <vector>

namespace {
constexpr auto columnsPerRow = hexRowBytes;
constexpr std::uint64_t matchBlock = 64 * 1024;
constexpr std::size_t renderedRow = 87;
constexpr std::size_t hexStart = 18;
constexpr std::size_t asciiStart = 69;

int HexDigit(unsigned int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
}

bool ReadHexPage(const std::filesystem::path& path, std::uint64_t offset, std::string& output, std::size_t limit) {
    std::ifstream input(path, std::ios::binary);
    if (!input.seekg(static_cast<std::streamoff>(offset)))
        return false;
    std::vector<char> bytes(limit);
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (input.bad() || (input.fail() && !input.eof()))
        return false;
    output.clear();
    const auto count = static_cast<std::size_t>(input.gcount());
    for (std::size_t row = 0; row < count; row += columnsPerRow) {
        if (row)
            output += '\n';
        output += std::format("{:016X}  ", offset + row);
        const auto columns = std::min(columnsPerRow, count - row);
        for (std::size_t i = 0; i < columnsPerRow; ++i) {
            if (i == 8)
                output += ' ';
            if (i < columns)
                output += std::format("{:02X} ", static_cast<unsigned char>(bytes[row + i]));
            else
                output += "   ";
        }
        output += " |";
        for (std::size_t i = 0; i < columns; ++i) {
            const auto byte = static_cast<unsigned char>(bytes[row + i]);
            output += byte >= 0x20 && byte < 0x7F ? static_cast<char>(byte) : '.';
        }
        output.append(columnsPerRow - columns, ' ');
        output += '|';
    }
    return true;
}

std::optional<std::string> ParseHexBytes(std::string_view input) {
    std::string bytes;
    int high = -1;
    for (const auto c : input) {
        if (c == ' ' || c == '\t')
            continue;
        const auto digit = HexDigit(static_cast<unsigned char>(c));
        if (digit < 0)
            return std::nullopt;
        if (high < 0) {
            high = digit;
        } else {
            bytes.push_back(static_cast<char>((high << 4) | digit));
            high = -1;
        }
    }
    return high >= 0 || bytes.empty() ? std::nullopt : std::optional(std::move(bytes));
}

std::optional<std::uint64_t> ParseByteOffset(std::wstring_view input) {
    const unsigned base = input.starts_with(L"0x") || input.starts_with(L"0X") ? 16 : 10;
    if (base == 16)
        input.remove_prefix(2);
    if (input.empty())
        return std::nullopt;
    std::uint64_t value = 0;
    for (const auto c : input) {
        const int digit = HexDigit(c);
        if (digit < 0 || static_cast<unsigned>(digit) >= base ||
            value > (std::numeric_limits<std::uint64_t>::max() - digit) / base)
            return std::nullopt;
        value = value * base + digit;
    }
    return value;
}

std::size_t HexCellPosition(std::uint64_t offset) {
    const auto column = offset % columnsPerRow;
    return static_cast<std::size_t>(offset / columnsPerRow * renderedRow + hexStart + column * 3 + (column >= 8));
}

std::uint64_t HexCellOffset(std::size_t position) {
    const auto column = position % renderedRow;
    const auto byte = column < hexStart ? 0 : column >= asciiStart ? column - asciiStart :
        (column - hexStart - (column >= hexStart + 25)) / 3;
    return position / renderedRow * columnsPerRow + std::min(byte, columnsPerRow - 1);
}

namespace {
BinarySearchResult ScanBinary(const std::filesystem::path& path, std::string pattern,
                                std::uint64_t size, std::uint64_t start, bool backwards,
                                bool exact, bool countAll, std::stop_token stop, BinaryMatchIndex* totals,
                                std::uint64_t countStart = 0, std::optional<std::uint64_t> countEnd = {}) {
    BinarySearchResult result;
    if (pattern.empty() || size < pattern.size())
        return result;
    const auto fold = [exact](char c) -> char {
        return !exact && c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
    };
    std::ranges::transform(pattern, pattern.begin(), fold);
    if (backwards)
        std::ranges::reverse(pattern);
    std::vector<std::size_t> prefix(pattern.size());
    for (std::size_t i = 1, matched = 0; i < pattern.size(); ++i) {
        while (matched && pattern[i] != pattern[matched])
            matched = prefix[matched - 1];
        if (pattern[i] == pattern[matched])
            ++matched;
        prefix[i] = matched;
    }
    std::ifstream input(path, std::ios::binary);
    std::array<char, matchBlock> buffer;
    const auto scan = [&](std::uint64_t from, std::uint64_t to) {
        std::size_t matched = 0;
        while (to > from && !stop.stop_requested()) {
            const auto length = static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), to - from));
            const auto offset = backwards ? to - length : from;
            if (!input.seekg(static_cast<std::streamoff>(offset)) ||
                !input.read(buffer.data(), static_cast<std::streamsize>(length))) {
                result.failed = true;
                return;
            }
            for (std::size_t i = 0; i < length; ++i) {
                const auto index = backwards ? length - i - 1 : i;
                const auto c = fold(buffer[index]);
                while (matched && c != pattern[matched])
                    matched = prefix[matched - 1];
                if (c == pattern[matched])
                    ++matched;
                if (matched == pattern.size()) {
                    const auto hit = backwards ? offset + index : offset + index + 1 - pattern.size();
                    if (!countAll) {
                        result.offset = hit;
                        result.count = 1;
                        return;
                    }
                    if (totals)
                        while (totals->prefix.size() <= hit / matchBlock)
                            totals->prefix.push_back(result.count);
                    ++result.count;
                    matched = prefix[matched - 1];
                }
            }
            if (backwards)
                to = offset;
            else
                from += length;
        }
    };
    start = std::min(start, size);
    if (countAll) {
        scan(countStart, countEnd ? std::min(size, *countEnd + pattern.size() - 1) : size);
        if (totals && !result.failed && !stop.stop_requested()) {
            totals->prefix.resize(size / matchBlock + 1, result.count);
            totals->total = result.count;
        }
    } else {
        if (backwards)
            scan(0, start);
        else
            scan(start, size);
        if (!result.offset && !result.failed && !stop.stop_requested()) {
            result.wrapped = true;
            scan(0, size);
        }
    }
    return stop.stop_requested() ? BinarySearchResult{} : result;
}
}

BinarySearchResult SearchBinary(const std::filesystem::path& path, std::string pattern,
                                std::uint64_t size, std::uint64_t start, bool backwards,
                                bool exact, bool countAll, std::stop_token stop) {
    return ScanBinary(path, std::move(pattern), size, start, backwards, exact, countAll, stop, nullptr);
}

BinaryMatchIndex IndexBinaryMatches(const std::filesystem::path& path, std::string pattern,
                                   std::uint64_t size, bool exact, std::stop_token stop) {
    BinaryMatchIndex index;
    const auto result = ScanBinary(path, std::move(pattern), size, 0, false, exact, true, stop, &index);
    index.failed = result.failed || stop.stop_requested();
    return index;
}

std::optional<std::uint64_t> RankBinaryMatch(const std::filesystem::path& path, std::string pattern,
    std::uint64_t size, bool exact, std::uint64_t offset, const BinaryMatchIndex& index) {
    const auto block = offset / matchBlock;
    if (block >= index.prefix.size())
        return {};
    const auto result = ScanBinary(path, std::move(pattern), size, 0, false, exact, true, {}, nullptr,
                                   block * matchBlock, offset + 1);
    return result.failed ? std::nullopt : std::optional(index.prefix[block] + result.count);
}
