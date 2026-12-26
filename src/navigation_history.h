#pragma once

#include "session_store.h"
#include <algorithm>
#include <optional>
#include <vector>

// Each tab owns a short trail. Only explicit jumps allocate an entry.
// Typing coalesces into one last-edit byte offset, independent of undo history.
class NavigationHistory {
public:
    void Remember(ViewPosition view) {
        if (back_.empty() || back_.back() != view)
            Push(back_, view);
        forward_.clear();
        lastEdit_.reset();
    }

    bool CanGoBack() const { return !back_.empty() || lastEdit_.has_value(); }
    bool CanGoForward() const { return !forward_.empty(); }

    std::optional<ViewPosition> Move(bool back, ViewPosition current) {
        auto& from = back ? back_ : forward_;
        auto& to = back ? forward_ : back_;
        if (from.empty())
            return {};
        const auto target = from.back();
        from.pop_back();
        Push(to, current);
        lastEdit_.reset();
        return target;
    }

    std::optional<std::uint64_t> ReturnToEdit(ViewPosition current) {
        const auto edit = lastEdit_;
        lastEdit_.reset();
        if (!edit || *edit == current.caret)
            return {};
        Push(forward_, current);
        return edit;
    }

    void Modified(std::uint64_t pos, std::uint64_t length, bool insert, std::int64_t line, std::int64_t lines) {
        const auto adjust = [&](std::uint64_t& offset) {
            if (offset > pos) {
                if (insert)
                    offset += length;
                else
                    offset -= std::min(offset - pos, length);
            }
        };
        forward_.clear();
        for (auto& view : back_) {
            adjust(view.caret);
            adjust(view.anchor);
            if (lines && view.top > static_cast<std::uint64_t>(line))
                view.top = std::max(line, static_cast<std::int64_t>(view.top) + lines);
        }
        lastEdit_ = insert ? pos + length : pos;
    }

private:
    std::vector<ViewPosition> back_, forward_;
    std::optional<std::uint64_t> lastEdit_;

    static void Push(std::vector<ViewPosition>& stack, ViewPosition view) {
        if (stack.size() == 64)
            stack.erase(stack.begin());
        stack.push_back(view);
    }
};
