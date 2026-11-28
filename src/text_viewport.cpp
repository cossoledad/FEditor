#include "text_viewport.h"

#include <algorithm>
#include <limits>

namespace {
constexpr std::size_t checkpointStride = 2048;
constexpr std::size_t lineBlock = 256;
constexpr auto wideLine = std::numeric_limits<std::uint32_t>::max();

// The view uses the monospace cell width, including double-width CJK characters and tabs.
std::pair<std::size_t, unsigned> Glyph(std::string_view text, std::size_t i, std::uint64_t column) {
    const auto first = static_cast<unsigned char>(text[i]);
    if (first < 0x80)
        return {1, first == '\t' ? 4 - static_cast<unsigned>(column % 4) : 1};
    const std::size_t length = first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
    if (length > text.size() - i)
        return {1, 1};
    unsigned ch = first & (0x7f >> length);
    for (std::size_t j = 1; j < length; ++j)
        ch = (ch << 6) | (static_cast<unsigned char>(text[i + j]) & 0x3f);
    if ((ch >= 0x0300 && ch <= 0x036f) || (ch >= 0x1ab0 && ch <= 0x1aff) ||
        (ch >= 0x1dc0 && ch <= 0x1dff) || (ch >= 0x20d0 && ch <= 0x20ff) ||
        (ch >= 0xfe00 && ch <= 0xfe2f) || (ch >= 0xe0100 && ch <= 0xe01ef) ||
        ch == 0x200c || ch == 0x200d)
        return {length, 0};
    const bool wide = (ch >= 0x1100 && ch <= 0x115f) || (ch >= 0x2e80 && ch <= 0xa4cf) ||
        (ch >= 0xac00 && ch <= 0xd7a3) || (ch >= 0xf900 && ch <= 0xfaff) ||
        (ch >= 0xfe10 && ch <= 0xfe6f) || (ch >= 0xff01 && ch <= 0xff60) ||
        (ch >= 0xffe0 && ch <= 0xffe6) || (ch >= 0x1f300 && ch <= 0x1faff) ||
        (ch >= 0x20000 && ch <= 0x3fffd);
    return {length, wide ? 2u : 1u};
}
}

void TextViewportIndex::EndLine() {
    if (column_ >= wideLine)
        wideLines_.emplace_back(widths_.size(), column_);
    widths_.push_back(static_cast<std::uint32_t>(std::min<std::uint64_t>(column_, wideLine)));
    maxWidth_ = std::max(maxWidth_, column_);
    column_ = 0;
    checkpointByte_ = byte_;
}

void TextViewportIndex::Append(std::string_view utf8) {
    for (std::size_t i = 0; i < utf8.size();) {
        const char byte = utf8[i];
        if (byte == '\r' || byte == '\n') {
            ++byte_;
            ++i;
            if (byte == '\r' || !lastWasCr_)
                EndLine();
            else
                checkpointByte_ = byte_;
            lastWasCr_ = byte == '\r';
            continue;
        }
        if (byte_ - checkpointByte_ >= checkpointStride) {
            checkpoints_.push_back({widths_.size(), byte_, column_});
            checkpointByte_ = byte_;
        }
        lastWasCr_ = false;
        const auto [length, cells] = Glyph(utf8, i, column_);
        i += length;
        byte_ += length;
        column_ += cells;
    }
}

void TextViewportIndex::Finish() { EndLine(); }

std::uint64_t TextViewportIndex::Width(std::size_t line) const {
    const auto width = widths_[line];
    if (width != wideLine)
        return width;
    const auto entry = std::lower_bound(wideLines_.begin(), wideLines_.end(), line,
                                      [](const auto& item, auto key) { return item.first < key; });
    return entry->second;
}

std::size_t TextViewportIndex::ByteAtColumn(std::string_view text, std::size_t line, std::size_t begin,
                                            std::size_t end, std::uint64_t column) const {
    if (!column)
        return begin;
    if (column >= Width(line))
        return end;
    auto at = std::lower_bound(checkpoints_.begin(), checkpoints_.end(), std::pair{line, column},
                               [](const Checkpoint& p, const auto& key) { return std::pair{p.line, p.column} < key; });
    std::uint64_t cells = 0;
    if (at != checkpoints_.begin() && (--at)->line == line) {
        begin = at->byte;
        cells = at->column;
    }
    while (begin < end && cells < column) {
        const auto [size, advance] = Glyph(text, begin, cells);
        begin += size;
        cells += advance;
    }
    return begin;
}

std::uint64_t TextViewportIndex::ColumnAtByte(std::string_view text, std::size_t begin, std::size_t byte) const {
    auto at = std::upper_bound(checkpoints_.begin(), checkpoints_.end(), byte,
                               [](auto key, const Checkpoint& p) { return key < p.byte; });
    std::uint64_t column = 0;
    if (at != checkpoints_.begin() && (--at)->byte >= begin) {
        begin = at->byte;
        column = at->column;
    }
    while (begin < byte) {
        const auto [size, advance] = Glyph(text, begin, column);
        begin += size;
        column += advance;
    }
    return column;
}

std::uint64_t ViewportRows::RowsFor(std::uint64_t width) const {
    return width && wrapColumns_ ? (width - 1) / wrapColumns_ + 1 : 1;
}

ViewportRows::ViewportRows(const TextViewportIndex& index, int wrapColumns) : wrapColumns_(wrapColumns) {
    if (!wrapColumns_) {
        total_ = index.Lines();
        return;
    }
    for (std::size_t line = 0; line < index.Lines(); ++line) {
        if (line % lineBlock == 0)
            blocks_.push_back(total_);
        total_ += RowsFor(index.Width(line));
    }
}

ViewportRows::Location ViewportRows::Locate(const TextViewportIndex& index, std::uint64_t row) const {
    row = std::min(row, total_ - 1);
    if (!wrapColumns_)
        return {static_cast<std::size_t>(row), 0};
    const auto block = std::upper_bound(blocks_.begin(), blocks_.end(), row) - blocks_.begin() - 1;
    std::size_t line = block * lineBlock;
    row -= blocks_[block];
    for (auto count = RowsFor(index.Width(line)); row >= count; count = RowsFor(index.Width(++line)))
        row -= count;
    return {line, row * wrapColumns_};
}

std::uint64_t ViewportRows::Row(const TextViewportIndex& index, std::size_t line, std::uint64_t column) const {
    if (!wrapColumns_)
        return line;
    const auto block = line / lineBlock;
    auto row = blocks_[block];
    for (auto at = block * lineBlock; at < line; ++at)
        row += RowsFor(index.Width(at));
    return row + std::min<std::uint64_t>(RowsFor(index.Width(line)) - 1, column / wrapColumns_);
}
