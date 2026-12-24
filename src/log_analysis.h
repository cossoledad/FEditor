#pragma once

#include "multiline_regex.h"

#include <span>
#include <functional>
#include <vector>

enum class LogStyle : unsigned char {
    critical = 70, error, warning, info, debug, success, timestamp, thread
};

bool LooksLikeLog(std::string_view sample);
void StyleLog(std::string_view text, std::span<char> styles);

// Both filtering and match context keep only disjoint runs of physical lines.
class LogRows {
public:
    void Add(std::size_t first, std::size_t last);
    std::size_t Size() const { return size_; }
    std::size_t Line(std::size_t row) const;
    bool Contains(std::size_t line) const;
private:
    struct Run { std::size_t first, last, offset; };
    std::vector<Run> runs_;
    std::size_t size_ = 0;
};

class LogFilter {
public:
    std::string Compile(std::string_view include, std::string_view exclude, bool regex, bool matchCase);
    bool Accept(std::string_view line);
private:
    MultilineRegex include_, exclude_;
    bool hasInclude_ = false, hasExclude_ = false;
};

// Byte runs in the original document. The output offset is cumulative, so
// export can request an arbitrary slice without materializing the result.
class ResultBytes {
public:
    void Append(std::size_t from, std::size_t end);
    std::size_t Size() const { return spans_.empty() ? 0 : spans_.back().limit; }
    bool Read(std::size_t offset, std::span<char> buffer,
              const std::function<bool(std::size_t, std::span<char>)>& read) const;
private:
    struct Span { std::size_t end, limit; };
    std::vector<Span> spans_;
};
