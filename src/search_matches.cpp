#include "search_matches.h"

#include <algorithm>
#include <array>
#include <chrono>

void SearchMatches::WriteNumber(std::size_t value) {
    for (;;) {
        if (used_ % chunkSize == 0)
            data_.emplace_back();
        auto& byte = data_.back()[used_++ % chunkSize];
        byte = static_cast<std::uint8_t>(value & 127);
        if (value < 128)
            return;
        byte |= 128;
        value >>= 7;
    }
}

std::size_t SearchMatches::ReadNumber(std::size_t& offset) const {
    std::size_t value = 0;
    unsigned shift = 0;
    for (;;) {
        const auto byte = data_[offset / chunkSize][offset % chunkSize];
        ++offset;
        value |= static_cast<std::size_t>(byte & 127) << shift;
        if (byte < 128)
            return value;
        shift += 7;
    }
}

void SearchMatches::Append(std::span<const RegexSpan> matches) {
    const std::lock_guard lock(mutex_);
    for (const auto& [begin, end] : matches) {
        if (size_ % blockSize == 0)
            blocks_.push_back({begin, used_});
        else
            WriteNumber(begin - previous_);
        WriteNumber(end - begin);
        previous_ = begin;
        ++size_;
    }
}

std::uint64_t SearchMatches::Size() const {
    const std::lock_guard lock(mutex_);
    return size_;
}

RegexSpan SearchMatches::Read(std::uint64_t row) const {
    auto [begin, offset] = blocks_[row / blockSize];
    auto length = ReadNumber(offset);
    for (auto i = row % blockSize; i; --i) {
        begin += ReadNumber(offset);
        length = ReadNumber(offset);
    }
    return {begin, begin + length};
}

std::optional<RegexSpan> SearchMatches::At(std::uint64_t row) const {
    const std::lock_guard lock(mutex_);
    return row < size_ ? std::optional(Read(row)) : std::nullopt;
}

std::uint64_t SearchMatches::LowerBound(std::size_t position) const {
    const std::lock_guard lock(mutex_);
    const auto next = std::lower_bound(blocks_.begin(), blocks_.end(), position,
        [](const Block& block, std::size_t value) { return block.begin < value; });
    if (next == blocks_.begin())
        return 0;
    const auto block = static_cast<std::uint64_t>(next - blocks_.begin() - 1);
    auto [begin, offset] = blocks_[block];
    ReadNumber(offset);
    const auto end = std::min(size_, (block + 1) * blockSize);
    for (auto row = block * blockSize + 1; row < end; ++row) {
        begin += ReadNumber(offset);
        if (begin >= position)
            return row;
        ReadNumber(offset);
    }
    return end;
}

PatternScanState ScanPattern(std::string_view text, std::string_view pattern, bool matchCase,
                             SearchMatches& results, std::stop_token stop, std::size_t base) {
    MultilineRegex regex;
    if (!regex.Compile(pattern, matchCase).empty())
        return PatternScanState::failed;
    using Clock = std::chrono::steady_clock;
    constexpr auto publishInterval = std::chrono::milliseconds(20);
    auto nextPublish = Clock::now() + publishInterval;
    std::array<RegexSpan, 256> batch;
    std::size_t count = 0;
    for (std::size_t cursor = 0; cursor <= text.size() && !stop.stop_requested();) {
        const auto match = regex.Find(text, cursor, text.size(), text.size(), false, stop);
        if (!match)
            break;
        const auto span = match->entire;
        batch[count++] = {base + span.begin, base + span.end};
        if (count == batch.size() || Clock::now() >= nextPublish) {
            results.Append(std::span(batch).first(count));
            count = 0;
            nextPublish = Clock::now() + publishInterval;
        }
        cursor = span.end;
        if (span.begin == span.end) {
            ++cursor;
            while (cursor < text.size() && (static_cast<unsigned char>(text[cursor]) & 0xc0) == 0x80)
                ++cursor;
        }
    }
    if (count && !stop.stop_requested())
        results.Append(std::span(batch).first(count));
    return PatternScanState::complete;
}
