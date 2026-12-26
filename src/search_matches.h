#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string_view>
#include <vector>

#include "multiline_regex.h"

class SearchMatches {
public:
    void Append(std::span<const RegexSpan> matches);
    std::uint64_t Size() const;
    std::optional<RegexSpan> At(std::uint64_t row) const;
    std::uint64_t LowerBound(std::size_t position) const;

private:
    static constexpr std::size_t blockSize = 256;
    std::array<RegexSpan, blockSize> tail_{};
    void EncodeBlock();
    struct Block { std::size_t begin, data; };
    RegexSpan Read(std::uint64_t row) const;
    void WriteBitmap(std::size_t words, bool ends);
    std::size_t Select(std::size_t offset, unsigned rank) const;
    std::uint64_t Word(std::size_t offset) const;

    mutable std::mutex mutex_;
    std::vector<Block> blocks_;
    static constexpr std::size_t chunkSize = 16 * 1024;
    void WriteNumber(std::size_t value);
    std::size_t ReadNumber(std::size_t& offset) const;
    std::deque<std::array<std::uint8_t, chunkSize>> data_;
    std::size_t used_ = 0;
    std::uint64_t size_ = 0;
};

enum class PatternScanState { scanning, complete, failed };

using MatchSink = std::function<void(std::span<const RegexSpan>)>;
// Reuse both compiled forms across files in the same worker.
class PatternScanner {
public:
    PatternScanner(std::string_view pattern, bool matchCase);
    const std::string& Error() const { return error_; }
    PatternScanState Scan(std::string_view text, const MatchSink& publish,
                          std::stop_token stop = {}, std::size_t base = 0);
private:
    MultilineRegex normal_;
    std::unique_ptr<MultilineRegex> dense_;
    std::string pattern_, error_;
    bool adaptive_;
};

PatternScanState ScanPattern(std::string_view text, std::string_view pattern, bool matchCase,
                             SearchMatches& results, std::stop_token stop = {}, std::size_t base = 0);
