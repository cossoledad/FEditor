#include "log_analysis.h"

#include <algorithm>
#include <array>
#include <stdexcept>

namespace {
bool Digit(char c) { return c >= '0' && c <= '9'; }
bool Word(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
char Upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; }
bool Same(std::string_view a, std::string_view upper) {
    return a.size() == upper.size() &&
        std::equal(a.begin(), a.end(), upper.begin(), [](char c, char expected) { return Upper(c) == expected; });
}

std::optional<LogStyle> Level(std::string_view token) {
    if (Same(token, "ERROR") || Same(token, "ERR") ||
        (token.size() >= 9 && Same(token.substr(token.size() - 9), "EXCEPTION")))
        return LogStyle::error;
    if (Same(token, "WARN") || Same(token, "WARNING")) return LogStyle::warning;
    if (Same(token, "INFO")) return LogStyle::info;
    if (Same(token, "DEBUG") || Same(token, "TRACE")) return LogStyle::debug;
    if (Same(token, "FATAL") || Same(token, "CRITICAL")) return LogStyle::critical;
    if (Same(token, "SUCCESS") || Same(token, "PASS")) return LogStyle::success;
    return {};
}

bool Matches(std::string_view text, std::string_view pattern) {
    if (text.size() < pattern.size())
        return false;
    for (std::size_t i = 0; i < pattern.size(); ++i)
        if (pattern[i] == '#' ? !Digit(text[i]) : text[i] != pattern[i])
            return false;
    return true;
}

std::string Escape(std::string_view pattern) {
    std::string result;
    for (char c : pattern) {
        if (std::string_view(R"(\.^$|()[]{}*+?)").find(c) != std::string_view::npos)
            result += '\\';
        result += c;
    }
    return result;
}
}

void StyleLog(std::string_view text, std::span<char> styles) {
    if (styles.size() < text.size())
        return;
    for (std::size_t pos = 0; pos < text.size();) {
        const auto start = pos;
        std::optional<LogStyle> style;
        if (Word(text[pos])) {
            while (pos < text.size() && Word(text[pos]))
                ++pos;
            const auto word = text.substr(start, pos - start);
            if ((start == 0 || !Digit(text[start - 1])) && (pos == text.size() || !Digit(text[pos])))
                style = Level(word);
            if (Same(word, "TID") || Same(word, "THREAD") || Same(word, "THREADID")) {
                auto end = pos;
                while (end < text.size() && std::string_view(" \t:=#[-").find(text[end]) != std::string_view::npos)
                    ++end;
                if (end < text.size() && Digit(text[end])) {
                    const bool hex = text.substr(end, 2) == "0x";
                    if (hex) end += 2;
                    while (end < text.size() && (Digit(text[end]) ||
                           (hex && Upper(text[end]) >= 'A' && Upper(text[end]) <= 'F')))
                        ++end;
                    pos = end;
                    style = LogStyle::thread;
                }
            }
        } else if (Digit(text[pos])) {
            const auto tail = text.substr(pos);
            if (Matches(tail, "####-##-##") || Matches(tail, "####/##/##")) {
                pos += 10;
                style = LogStyle::timestamp;
            } else if (Matches(tail, "##:##:##")) {
                pos += 8;
                if (pos + 1 < text.size() && (text[pos] == '.' || text[pos] == ',') && Digit(text[pos + 1]))
                    while (++pos < text.size() && Digit(text[pos])) {}
                style = LogStyle::timestamp;
            } else {
                while (pos < text.size() && Digit(text[pos]))
                    ++pos;
            }
        } else {
            ++pos;
        }
        if (style)
            std::fill(styles.begin() + start, styles.begin() + pos, static_cast<char>(*style));
    }
}

bool LooksLikeLog(std::string_view sample) {
    std::array<char, 4096> styles{};
    sample = sample.substr(0, styles.size());
    StyleLog(sample, styles);
    int levels = 0;
    bool stamp = false;
    char previous = 0;
    for (char style : styles) {
        stamp |= style == static_cast<char>(LogStyle::timestamp);
        levels += previous != style && style >= static_cast<char>(LogStyle::critical) &&
                  style <= static_cast<char>(LogStyle::success);
        previous = style;
    }
    return levels >= 2 || (stamp && levels);
}

void LogRows::Add(std::size_t first, std::size_t last) {
    if (first > last)
        return;
    if (!runs_.empty() && first <= runs_.back().last + 1) {
        auto& run = runs_.back();
        size_ += std::max(run.last, last) - run.last;
        run.last = std::max(run.last, last);
    } else {
        runs_.push_back({first, last, size_});
        size_ += last - first + 1;
    }
}

std::size_t LogRows::Line(std::size_t row) const {
    const auto at = std::upper_bound(runs_.begin(), runs_.end(), row,
        [](auto value, const Run& run) { return value < run.offset; });
    if (at == runs_.begin() || row >= size_)
        throw std::out_of_range("log row");
    const auto& run = *std::prev(at);
    return run.first + row - run.offset;
}

bool LogRows::Contains(std::size_t line) const {
    const auto at = std::lower_bound(runs_.begin(), runs_.end(), line,
        [](const Run& run, auto value) { return run.last < value; });
    return at != runs_.end() && at->first <= line;
}

std::string LogFilter::Compile(std::string_view include, std::string_view exclude, bool regex, bool matchCase) {
    hasInclude_ = !include.empty();
    hasExclude_ = !exclude.empty();
    if (hasInclude_) {
        auto error = include_.Compile(regex ? std::string(include) : Escape(include), matchCase);
        if (!error.empty())
            return error;
    }
    return hasExclude_ ? exclude_.Compile(regex ? std::string(exclude) : Escape(exclude), matchCase) : std::string{};
}

bool LogFilter::Accept(std::string_view line) {
    return (!hasInclude_ || include_.Find(line, 0, line.size(), line.size(), false)) &&
           (!hasExclude_ || !exclude_.Find(line, 0, line.size(), line.size(), false));
}

void ResultBytes::Append(std::size_t from, std::size_t end) {
    if (!spans_.empty())
        from = std::max(from, spans_.back().end);
    if (end <= from)
        return;
    const auto limit = Size() + (end - from);
    if (!spans_.empty() && spans_.back().end == from)
        spans_.back() = {end, limit};
    else
        spans_.push_back({end, limit});
}

bool ResultBytes::Read(std::size_t offset, std::span<char> buffer,
                       const std::function<bool(std::size_t, std::span<char>)>& read) const {
    if (offset > Size() || buffer.size() > Size() - offset)
        return false;
    auto at = std::upper_bound(spans_.begin(), spans_.end(), offset,
        [](auto key, const Span& span) { return key < span.limit; });
    while (!buffer.empty()) {
        const auto length = std::min(buffer.size(), at->limit - offset);
        if (!read(at->end - (at->limit - offset), buffer.first(length)))
            return false;
        buffer = buffer.subspan(length);
        offset += length;
        ++at;
    }
    return true;
}
