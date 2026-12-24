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

void SearchMatches::EncodeBlock() {
    // A run of equally spaced, equally long hits (digits, columns, anchors)
    // needs just two numbers, independent of the number of matches in it.
    const auto length = tail_[0].end - tail_[0].begin;
    const auto stride = tail_[1].begin - tail_[0].begin;
    bool regular = true;
    for (std::size_t i = 1; i < blockSize; ++i) {
        if (tail_[i].end - tail_[i].begin != length || tail_[i].begin - tail_[i - 1].begin != stride) {
            regular = false;
            break;
        }
    }
    blocks_.push_back({tail_[0].begin, used_});
    WriteNumber(regular ? 0 : length + 1);
    if (regular) {
        WriteNumber(length);
        WriteNumber(stride);
    } else {
        for (std::size_t i = 1; i < blockSize; ++i) {
            WriteNumber(tail_[i].begin - tail_[i - 1].begin);
            WriteNumber(tail_[i].end - tail_[i].begin);
        }
    }
}

void SearchMatches::Append(std::span<const RegexSpan> matches) {
    const std::lock_guard lock(mutex_);
    for (const auto hit : matches) {
        tail_[size_++ % blockSize] = hit;
        if (size_ % blockSize == 0)
            EncodeBlock();
    }
}

std::uint64_t SearchMatches::Size() const {
    const std::lock_guard lock(mutex_);
    return size_;
}

RegexSpan SearchMatches::Read(std::uint64_t row) const {
    if (row / blockSize == blocks_.size())
        return tail_[row % blockSize];
    auto [begin, offset] = blocks_[row / blockSize];
    auto length = ReadNumber(offset);
    if (!length) {
        length = ReadNumber(offset);
        begin += (row % blockSize) * ReadNumber(offset);
        return {begin, begin + length};
    }
    --length;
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
    if (next != blocks_.begin()) {
        const auto block = static_cast<std::uint64_t>(next - blocks_.begin() - 1);
        auto [begin, offset] = blocks_[block];
        if (ReadNumber(offset) == 0) {
            ReadNumber(offset);
            const auto stride = ReadNumber(offset);
            if (stride && position - begin <= (blockSize - 1) * stride)
                return block * blockSize + 1 + (position - begin - 1) / stride;
        } else {
            for (std::size_t i = 1; i < blockSize; ++i) {
                begin += ReadNumber(offset);
                if (begin >= position)
                    return block * blockSize + i;
                ReadNumber(offset);
            }
        }
    }
    if (next != blocks_.end())
        return (next - blocks_.begin()) * blockSize;
    const auto end = tail_.begin() + size_ % blockSize;
    const auto hit = std::lower_bound(tail_.begin(), end, position,
        [](RegexSpan span, std::size_t value) { return span.begin < value; });
    return blocks_.size() * blockSize + (hit - tail_.begin());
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
    unsigned nearby = 0;
    bool adaptive = !matchCase && text.size() >= 1024 * 1024 && pattern.find("(*") == pattern.npos;
    for (std::size_t cursor = 0; cursor <= text.size() && !stop.stop_requested();) {
        const auto match = regex.Find(text, cursor, text.size(), text.size(), false, stop);
        if (!match)
            break;
        const auto span = match->entire;
        // With a caseless prefix, PCRE2 may search the entire remaining
        // subject for the absent case on *each* call. Once hits prove dense,
        // stop that lookahead without shortening the multiline subject.
        if (adaptive) {
            nearby = span.begin - cursor <= 4096 ? nearby + 1 : 0;
            if (nearby == 4) {
                if (!regex.Compile(pattern, matchCase, true).empty())
                    return PatternScanState::failed;
                adaptive = false;
            }
        }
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
