#pragma once

#include <array>
#include <cstdint>
#include <deque>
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
    static constexpr std::size_t blockSize = 128;
    std::array<RegexSpan, blockSize> tail_{};
    void EncodeBlock();
    struct Block { std::size_t begin, data; };
    RegexSpan Read(std::uint64_t row) const;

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

PatternScanState ScanPattern(std::string_view text, std::string_view pattern, bool matchCase,
                             SearchMatches& results, std::stop_token stop = {}, std::size_t base = 0);
