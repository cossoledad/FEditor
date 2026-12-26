#include "search_matches.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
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

// Full blocks use a stride, one/two bitmaps or the original varint deltas.
// The first number identifies the representation. A bitmap has exactly
// blockSize set bits and is used only when positions are strictly ordered.
namespace {
constexpr std::size_t strideTag = 0, bitmapTag = 1, pairedTag = 2, deltaTag = 3;
}

void SearchMatches::WriteBitmap(std::size_t words, bool ends) {
    std::array<std::uint64_t, blockSize / 4> bits{};
    for (const auto& hit : tail_) {
        const auto bit = (ends ? hit.end : hit.begin) - tail_[0].begin;
        bits[bit / 64] |= std::uint64_t{1} << (bit % 64);
    }
    auto input = reinterpret_cast<const std::uint8_t*>(bits.data());
    for (auto bytes = words * sizeof(bits[0]); bytes;) {
        if (!(used_ % chunkSize))
            data_.emplace_back();
        const auto n = std::min(bytes, chunkSize - used_ % chunkSize);
        std::memcpy(data_.back().data() + used_ % chunkSize, input, n);
        used_ += n;
        input += n;
        bytes -= n;
    }
}

std::uint64_t SearchMatches::Word(std::size_t offset) const {
    std::uint64_t word;
    const auto n = std::min(sizeof(word), chunkSize - offset % chunkSize);
    std::memcpy(&word, data_[offset / chunkSize].data() + offset % chunkSize, n);
    if (n < sizeof(word))
        std::memcpy(reinterpret_cast<char*>(&word) + n, data_[offset / chunkSize + 1].data(), sizeof(word) - n);
    return word;
}

std::size_t SearchMatches::Select(std::size_t offset, unsigned rank) const {
    for (std::size_t bit = 0;; bit += 64, offset += 8) {
        auto word = Word(offset);
        const auto count = static_cast<unsigned>(std::popcount(word));
        if (rank < count) {
            for (; rank; --rank)
                word &= word - 1;
            return bit + std::countr_zero(word);
        }
        rank -= count;
    }
}

void SearchMatches::EncodeBlock() {
    const auto length = tail_[0].end - tail_[0].begin;
    const auto stride = tail_[1].begin - tail_[0].begin;
    bool sameLength = true, regular = true, ordered = true;
    for (std::size_t i = 1; i < blockSize; ++i) {
        const auto& a = tail_[i - 1];
        const auto& b = tail_[i];
        sameLength &= b.end - b.begin == length;
        regular &= b.begin - a.begin == stride;
        ordered &= b.begin > a.begin && b.end > a.end;
    }
    blocks_.push_back({tail_[0].begin, used_});
    const auto last = sameLength ? tail_.back().begin : tail_.back().end;
    const auto words = (last - tail_[0].begin) / 64 + 1;
    if (regular && sameLength) {
        WriteNumber(strideTag);
        WriteNumber(length);
        WriteNumber(stride);
    } else if (ordered && words < blockSize / (sameLength ? 4 : 8)) {
        WriteNumber(sameLength ? bitmapTag : pairedTag);
        WriteNumber(sameLength ? length : words);
        WriteBitmap(words, false);
        if (!sameLength)
            WriteBitmap(words, true);
    } else {
        WriteNumber(length + deltaTag);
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
    if (length == bitmapTag || length == pairedTag) {
        const auto parameter = ReadNumber(offset);
        const auto rank = static_cast<unsigned>(row % blockSize);
        const auto start = begin + Select(offset, rank);
        const auto end = length == bitmapTag ? start + parameter : begin + Select(offset + 8 * parameter, rank);
        return {start, end};
    }
    length -= deltaTag;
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
        const auto tag = ReadNumber(offset);
        if (tag == bitmapTag || tag == pairedTag) {
            ReadNumber(offset);
            const auto distance = position - begin;
            std::size_t rank = 0;
            for (std::size_t bit = 0; bit < distance && rank < blockSize; bit += 64, offset += 8) {
                auto word = Word(offset);
                if (distance - bit < 64)
                    word &= (std::uint64_t{1} << (distance - bit)) - 1;
                rank += std::popcount(word);
            }
            if (rank < blockSize)
                return block * blockSize + rank;
        } else if (tag == strideTag) {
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

PatternScanner::PatternScanner(std::string_view pattern, bool matchCase)
    : pattern_(pattern), error_(normal_.Compile(pattern, matchCase)),
      adaptive_(!matchCase && pattern.find("(*") == pattern.npos) {}

PatternScanState PatternScanner::Scan(std::string_view text, const MatchSink& publish,
                                      std::stop_token stop, std::size_t base) {
    if (!error_.empty())
        return PatternScanState::failed;
    auto regex = &normal_;
    using Clock = std::chrono::steady_clock;
    constexpr auto publishInterval = std::chrono::milliseconds(20);
    auto nextPublish = Clock::now() + publishInterval;
    std::array<RegexSpan, 256> batch;
    std::size_t count = 0;
    unsigned nearby = 0;
    bool adaptive = adaptive_ && text.size() >= 1024 * 1024;
    for (std::size_t cursor = 0; cursor <= text.size() && !stop.stop_requested();) {
        const auto match = regex->Find(text, cursor, text.size(), text.size(), false, stop);
        if (!match)
            break;
        const auto span = match->entire;
        // With a caseless prefix, PCRE2 may search the entire remaining
        // subject for the absent case on *each* call. Once hits prove dense,
        // stop that lookahead without shortening the multiline subject.
        if (adaptive) {
            nearby = span.begin - cursor <= 4096 ? nearby + 1 : 0;
            if (nearby == 4) {
                if (!dense_) {
                    dense_ = std::make_unique<MultilineRegex>();
                    error_ = dense_->Compile(pattern_, false, true);
                    if (!error_.empty())
                        return PatternScanState::failed;
                }
                regex = dense_.get();
                adaptive = false;
            }
        }
        batch[count++] = {base + span.begin, base + span.end};
        if (count == batch.size() || Clock::now() >= nextPublish) {
            publish(std::span(batch).first(count));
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
        publish(std::span(batch).first(count));
    return PatternScanState::complete;
}

PatternScanState ScanPattern(std::string_view text, std::string_view pattern, bool matchCase,
                             SearchMatches& results, std::stop_token stop, std::size_t base) {
    return PatternScanner(pattern, matchCase).Scan(text, [&](auto batch) { results.Append(batch); }, stop, base);
}
