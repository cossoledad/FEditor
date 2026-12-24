#pragma once

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <vector>

// Large documents only project visible rows into Scintilla. Keep the source
// line numbers sorted, with no allocation for unmarked lines.
class Bookmarks {
public:
    using Line = std::ptrdiff_t;
    bool Contains(Line line) const { return std::ranges::binary_search(lines_, line); }
    void Toggle(Line line) {
        auto it = std::ranges::lower_bound(lines_, line);
        if (it != lines_.end() && *it == line)
            lines_.erase(it);
        else
            lines_.insert(it, line);
    }
    void Append(Line line) {
        if (lines_.empty() || lines_.back() < line)
            lines_.push_back(line);
    }
    void Truncate(Line count) {
        lines_.erase(std::ranges::lower_bound(lines_, count), lines_.end());
    }
    void Merge(Bookmarks&& other) {
        if (lines_.empty()) {
            lines_.swap(other.lines_);
            return;
        }
        std::vector<Line> merged;
        merged.reserve(lines_.size() + other.lines_.size());
        std::ranges::set_union(lines_, other.lines_, std::back_inserter(merged));
        lines_.swap(merged);
    }
    Line Find(Line line, bool backwards) const {
        if (backwards) {
            auto it = std::ranges::upper_bound(lines_, line);
            return it == lines_.begin() ? -1 : *std::prev(it);
        }
        auto it = std::ranges::lower_bound(lines_, line);
        return it == lines_.end() ? -1 : *it;
    }
    void Shift(Line first, Line delta) {
        auto it = std::ranges::lower_bound(lines_, first);
        if (delta < 0)
            it = lines_.erase(it, std::ranges::lower_bound(it, lines_.end(), first - delta));
        for (; it != lines_.end(); ++it)
            *it += delta;
    }
private:
    std::vector<Line> lines_;
};
