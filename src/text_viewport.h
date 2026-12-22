#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string_view>
#include <utility>
#include <vector>

class TextViewportIndex {
public:
    using Read = std::function<std::string_view(std::size_t, std::size_t)>;
    void Append(std::string_view utf8);
    void Finish();
    bool EditLine(const Read& read, std::size_t line, std::size_t begin, std::size_t end,
                  std::size_t position, std::size_t removed, std::size_t added);
    void ReplaceLines(std::size_t first, std::size_t last, std::size_t begin, std::size_t end,
                      std::string_view utf8);
    std::size_t Lines() const { return widths_.size(); }
    std::uint64_t Width(std::size_t line) const;
    std::uint64_t MaxWidth() const { return maxWidth_; }
    std::size_t ByteAtColumn(std::string_view text, std::size_t line, std::size_t begin,
                             std::size_t end, std::uint64_t column) const;
    std::uint64_t ColumnAtByte(std::string_view text, std::size_t begin, std::size_t byte) const;
    std::size_t ByteAtColumn(const Read& read, std::size_t line, std::size_t begin,
                             std::size_t end, std::uint64_t column) const;
    std::uint64_t ColumnAtByte(const Read& read, std::size_t begin, std::size_t byte) const;

private:
    struct Checkpoint {
        std::size_t line, byte;
        std::uint64_t column;
        bool tabBefore;
    };
    std::vector<std::uint32_t> widths_;
    std::vector<std::pair<std::size_t, std::uint64_t>> wideLines_;
    std::vector<Checkpoint> checkpoints_;
    std::size_t byte_ = 0, checkpointByte_ = 0;
    std::uint64_t column_ = 0, maxWidth_ = 0;
    std::size_t maxWidthCount_ = 0;
    bool lastWasCr_ = false, blockHasTab_ = false;
    void EndLine();
};

class ViewportRows {
public:
    struct Location { std::size_t line; std::uint64_t column; };
    ViewportRows() = default;
    ViewportRows(const TextViewportIndex& index, int wrapColumns);
    std::uint64_t Total() const { return total_; }
    int WrapColumns() const { return wrapColumns_; }
    Location Locate(const TextViewportIndex& index, std::uint64_t row) const;
    std::uint64_t Row(const TextViewportIndex& index, std::size_t line, std::uint64_t column) const;
    void Update(const TextViewportIndex& index, std::size_t first, std::size_t oldCount, std::size_t newCount);

private:
    int wrapColumns_ = 0;
    std::uint64_t total_ = 0;
    std::vector<std::uint64_t> blocks_;
    std::uint64_t RowsFor(std::uint64_t width) const;
};
