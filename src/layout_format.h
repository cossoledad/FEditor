#pragma once

#include "document_format.h"
#include <algorithm>
#include <initializer_list>

namespace layout {
using View = std::string_view;
struct Invalid {};
struct Canceled {};
inline constexpr View space = " \t\r\n\f";
inline constexpr unsigned maxDepth = 128;

inline View Trim(View s, View chars = space) {
    auto first = s.find_first_not_of(chars);
    return first == s.npos ? View{} : s.substr(first, s.find_last_not_of(chars) - first + 1);
}

inline char Lower(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
}

inline bool Is(View value, View lower) {
    return std::ranges::equal(value, lower, {}, Lower, std::identity{});
}

inline bool OneOf(View value, std::initializer_list<View> choices) {
    return std::ranges::any_of(choices, [value](View s) { return Is(value, s); });
}

inline std::size_t Until(View s, std::size_t start, View delimiter) {
    const auto end = s.find(delimiter, start);
    if (end == s.npos)
        throw Invalid{};
    return end + delimiter.size();
}

// Return the first byte after a quoted token. Each grammar chooses its
// escape convention. The original spelling, including line breaks, is kept.
inline std::size_t Quoted(View s, std::size_t at, bool slash, bool doubled = false) {
    const char quote = s[at];
    for (auto i = at + 1; i < s.size(); ++i) {
        if (slash && s[i] == '\\') {
            ++i;
        } else if (s[i] == quote) {
            if (!doubled || i + 1 >= s.size() || s[i + 1] != quote)
                return i + 1;
            ++i;
        }
    }
    throw Invalid{};
}

// A bounded write buffer for formatted copies, or the final string itself
// for in-place edits. No AST or per-token allocation is required.
class Output {
public:
    Output(View source, View ending, std::stop_token stop, int width, bool toCopy);
    void Check() const { if (stop_.stop_requested()) throw Canceled{}; }
    void Put(View bytes);
    void Pad(std::size_t columns);
    void Line(std::size_t depth);
    bool Empty() const { return !size_; }
    int Width() const { return indent_; }
    FormatResult Finish();
private:
    View source_, eol_;
    std::stop_token stop_;
    int indent_;
    FormatResult result_;
    std::size_t size_ = 0;
    std::size_t limit_;
    bool same_ = true;
};

void Html(Output& out, View text);
void Css(Output& out, View text);
void Sql(Output& out, View text);
void Config(Output& out, View text, Language language);
}
