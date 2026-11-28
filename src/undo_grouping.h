#pragma once

#include <chrono>
#include <optional>

enum class EditRun { typing, backspace, forwardDelete };

class UndoGrouping {
public:
    using Clock = std::chrono::steady_clock;

    bool StartsNewRun(EditRun kind, bool separator, Clock::time_point now) {
        const bool split = !previous_ || *previous_ != kind ||
                           now - last_ >= std::chrono::milliseconds(750) ||
                           (kind == EditRun::typing && atSeparator_ && !separator);
        previous_ = kind;
        last_ = now;
        atSeparator_ = separator;
        return split;
    }

    bool Reset() {
        const bool hadRun = previous_.has_value();
        previous_.reset();
        return hadRun;
    }

private:
    std::optional<EditRun> previous_;
    Clock::time_point last_;
    bool atSeparator_ = false;
};
