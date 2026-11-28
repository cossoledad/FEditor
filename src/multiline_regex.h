#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

struct RegexSpan {
    std::size_t begin;
    std::size_t end;
};

struct RegexMatch {
    RegexSpan entire{};
    std::array<std::optional<RegexSpan>, 9> groups;
};

class MultilineRegex {
public:
    MultilineRegex();
    ~MultilineRegex();
    std::string Compile(std::string_view pattern, bool matchCase);
    std::optional<RegexMatch> Find(std::string_view text, std::size_t lower, std::size_t lastStart,
                                   std::size_t upper, bool backwards);

private:
    struct Engine;
    std::unique_ptr<Engine> engine_;
};
