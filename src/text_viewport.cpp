#include "text_viewport.h"
#include "utf8_unit.h"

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
    const auto length = Utf8Unit(text, i);
    if (length == 1)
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
    if (column_ > maxWidth_) {
        maxWidth_ = column_;
        maxWidthCount_ = 0;
    }
    if (column_ == maxWidth_)
        ++maxWidthCount_;
    column_ = 0;
    blockHasTab_ = false;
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
            checkpoints_.push_back({widths_.size(), byte_, column_, blockHasTab_});
            blockHasTab_ = false;
            checkpointByte_ = byte_;
        }
        lastWasCr_ = false;
        blockHasTab_ |= byte == '\t';
        const auto [length, cells] = Glyph(utf8, i, column_);
        i += length;
        byte_ += length;
        column_ += cells;
    }
}

void TextViewportIndex::Finish() { EndLine(); }

// Rebuild the blocks touching the edit, including a few bytes of UTF-8 context.
// Subsequent blocks only shift. The first tab absorbs any change in alignment.
bool TextViewportIndex::EditLine(const Read& read, std::size_t line, std::size_t begin, std::size_t end,
                                 std::size_t position, std::size_t removed, std::size_t added) {
    if (position < begin || position + added > end || end - begin < 2 * checkpointStride ||
        end - begin >= wideLine || Width(line) >= wideLine || added > checkpointStride)
        return false;
    const auto byByte = [](std::size_t byte, const Checkpoint& point) { return byte < point.byte; };
    const auto left = std::upper_bound(checkpoints_.begin(), checkpoints_.end(),
                                       position - std::min(position - begin, std::size_t{4}), byByte);
    const auto right = std::upper_bound(left, checkpoints_.end(), position + removed + 4, byByte);
    const auto delta = static_cast<std::ptrdiff_t>(added) - static_cast<std::ptrdiff_t>(removed);
    const auto oldWidth = Width(line);
    const auto start = left != checkpoints_.begin() && (left - 1)->line == line ?
        *(left - 1) : Checkpoint{line, begin, 0, false};
    const bool hasNext = right != checkpoints_.end() && right->line == line;
    const auto stop = hasNext ? right->byte + delta : end;
    if (stop < start.byte || stop > end)
        return false;
    const auto bytes = read(start.byte, stop - start.byte);
    if (bytes.size() != stop - start.byte || bytes.find_first_of("\r\n") != std::string_view::npos)
        return false;
    auto column = start.column;
    auto last = start.byte;
    bool tab = false;
    std::vector<Checkpoint> rebuilt;
    for (std::size_t i = 0; i < bytes.size();) {
        if (start.byte + i - last >= checkpointStride) {
            last = start.byte + i;
            rebuilt.push_back({line, last, column, tab});
            tab = false;
        }
        tab |= bytes[i] == '\t';
        const auto [size, advance] = Glyph(bytes, i, column);
        column += advance;
        i += size;
    }
    if (hasNext)
        rebuilt.push_back({line, stop, column, tab});
    auto offset = static_cast<std::int64_t>(column) - static_cast<std::int64_t>(hasNext ? right->column : oldWidth);
    const auto initialShift = offset;
    const auto resume = right + (hasNext ? 1 : 0);
    auto at = resume;
    auto previous = stop;
    for (; at != checkpoints_.end() && at->line == line && offset % 4; ++at) {
        if (at->tabBefore) {
            const auto block = read(previous, at->byte + delta - previous);
            if (block.size() != at->byte + delta - previous)
                return false;
            for (std::size_t i = 0; i < block.size();) {
                const auto [size, advance] = Glyph(block, i, column);
                column += advance;
                i += size;
            }
            offset = static_cast<std::int64_t>(column) - static_cast<std::int64_t>(at->column);
            break;
        }
        column = at->column + offset;
        previous = at->byte + delta;
    }
    auto width = oldWidth + offset;
    if (previous < end && offset % 4 && (at == checkpoints_.end() || at->line != line)) {
        const auto tail = read(previous, end - previous);
        if (tail.size() != end - previous)
            return false;
        width = column;
        for (std::size_t i = 0; i < tail.size();) {
            const auto [size, advance] = Glyph(tail, i, width);
            width += advance;
            i += size;
        }
    }
    if (width >= wideLine)
        return false;
    for (auto it = resume; it != checkpoints_.end(); ++it) {
        it->byte += delta;
        if (it->line == line)
            it->column += it < at ? initialShift : offset;
    }
    checkpoints_.insert(checkpoints_.erase(left, resume), rebuilt.begin(), rebuilt.end());
    widths_[line] = static_cast<std::uint32_t>(width);
    if (oldWidth == maxWidth_)
        --maxWidthCount_;
    if (width > maxWidth_) {
        maxWidth_ = width;
        maxWidthCount_ = 0;
    }
    if (width == maxWidth_)
        ++maxWidthCount_;
    if (!maxWidthCount_) {
        maxWidth_ = *std::max_element(widths_.begin(), widths_.end());
        maxWidthCount_ = std::count(widths_.begin(), widths_.end(), maxWidth_);
    }
    return true;
}

void TextViewportIndex::ReplaceLines(std::size_t first, std::size_t last, std::size_t begin, std::size_t end,
                                     std::string_view utf8) {
    TextViewportIndex inserted;
    inserted.Append(utf8);
    if (last == Lines())
        inserted.Finish();
    const auto removed = last - first;
    const auto added = inserted.Lines();
    const auto lineDelta = static_cast<std::ptrdiff_t>(added) - static_cast<std::ptrdiff_t>(removed);
    const auto byteDelta = static_cast<std::ptrdiff_t>(utf8.size()) - static_cast<std::ptrdiff_t>(end - begin);
    if (inserted.maxWidth_ <= maxWidth_) {
        for (auto line = first; line < last; ++line)
            if (Width(line) == maxWidth_)
                --maxWidthCount_;
        if (inserted.maxWidth_ == maxWidth_)
            maxWidthCount_ += inserted.maxWidthCount_;
    } else {
        maxWidth_ = inserted.maxWidth_;
        maxWidthCount_ = inserted.maxWidthCount_;
    }
    if (removed == added) {
        std::copy(inserted.widths_.begin(), inserted.widths_.end(), widths_.begin() + first);
    } else {
        widths_.erase(widths_.begin() + first, widths_.begin() + last);
        widths_.insert(widths_.begin() + first, inserted.widths_.begin(), inserted.widths_.end());
    }
    const auto splice = [&](auto& entries, auto& incoming, auto lineOf, auto offset) {
        const auto byLine = [&](const auto& entry, std::size_t line) { return lineOf(entry) < line; };
        const auto from = std::lower_bound(entries.begin(), entries.end(), first, byLine);
        const auto to = std::lower_bound(from, entries.end(), last, byLine);
        if (lineDelta || byteDelta) {
            for (auto at = to; at != entries.end(); ++at)
                offset(*at, lineDelta, byteDelta);
        }
        for (auto& entry : incoming)
            offset(entry, first, begin);
        entries.insert(entries.erase(from, to), incoming.begin(), incoming.end());
    };
    splice(checkpoints_, inserted.checkpoints_, [](const Checkpoint& entry) { return entry.line; },
           [](Checkpoint& entry, auto lines, auto bytes) { entry.line += lines; entry.byte += bytes; });
    splice(wideLines_, inserted.wideLines_, [](const auto& entry) { return entry.first; },
           [](auto& entry, auto lines, auto) { entry.first += lines; });
    if (!maxWidthCount_) {
        maxWidth_ = 0;
        for (std::size_t line = 0; line < Lines(); ++line) {
            const auto width = Width(line);
            if (width > maxWidth_) {
                maxWidth_ = width;
                maxWidthCount_ = 0;
            }
            if (width == maxWidth_)
                ++maxWidthCount_;
        }
    }
}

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
    return ByteAtColumn([&](auto from, auto count) { return text.substr(from, count); }, line, begin, end, column);
}

std::size_t TextViewportIndex::ByteAtColumn(const Read& read, std::size_t line, std::size_t begin,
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
        const auto requested = std::min(end - begin, checkpointStride + 4);
        const auto chunk = read(begin, requested);
        if (chunk.size() != requested)
            break;
        const auto stop = chunk.size() == end - begin ? chunk.size() : chunk.size() - 4;
        std::size_t i = 0;
        while (i < stop && cells < column) {
            const auto [size, advance] = Glyph(chunk, i, cells);
            i += size;
            cells += advance;
        }
        begin += i;
    }
    return begin;
}

std::uint64_t TextViewportIndex::ColumnAtByte(std::string_view text, std::size_t begin, std::size_t byte) const {
    return ColumnAtByte([&](auto from, auto count) { return text.substr(from, count); }, begin, byte);
}

std::uint64_t TextViewportIndex::ColumnAtByte(const Read& read, std::size_t begin, std::size_t byte) const {
    auto at = std::upper_bound(checkpoints_.begin(), checkpoints_.end(), byte,
                               [](auto key, const Checkpoint& p) { return key < p.byte; });
    std::uint64_t column = 0;
    if (at != checkpoints_.begin() && (--at)->byte >= begin) {
        begin = at->byte;
        column = at->column;
    }
    const auto chunk = read(begin, byte - begin);
    for (std::size_t i = 0; i < chunk.size();) {
        const auto [size, advance] = Glyph(chunk, i, column);
        i += size;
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

void ViewportRows::Update(const TextViewportIndex& index, std::size_t first, std::size_t oldCount,
                          std::size_t newCount) {
    if (wrapColumns_ && oldCount && first + newCount == index.Lines() && first / lineBlock < blocks_.size()) {
        // An append changes only the final block and any newly created blocks.
        const auto block = first / lineBlock;
        total_ = blocks_[block];
        blocks_.resize(block);
        for (auto line = block * lineBlock; line < index.Lines(); ++line) {
            if (line % lineBlock == 0)
                blocks_.push_back(total_);
            total_ += RowsFor(index.Width(line));
        }
        return;
    }
    if (!wrapColumns_ || oldCount != newCount || !oldCount) {
        *this = ViewportRows(index, wrapColumns_);
        return;
    }
    const auto firstBlock = first / lineBlock;
    const auto lastBlock = (first + newCount - 1) / lineBlock + 1;
    const auto previous = lastBlock < blocks_.size() ? blocks_[lastBlock] : total_;
    auto rows = blocks_[firstBlock];
    for (auto line = firstBlock * lineBlock; line < std::min(lastBlock * lineBlock, index.Lines()); ++line) {
        if (line % lineBlock == 0)
            blocks_[line / lineBlock] = rows;
        rows += RowsFor(index.Width(line));
    }
    const auto delta = static_cast<std::int64_t>(rows) - static_cast<std::int64_t>(previous);
    for (auto block = lastBlock; block < blocks_.size(); ++block)
        blocks_[block] += delta;
    total_ += delta;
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
