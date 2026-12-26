#pragma once

#include "text_io.h"
#include <algorithm>
#include <vector>

struct CompareRequest {
    std::filesystem::path left, right;
    std::wstring leftTitle, rightTitle;
    bool quiet = false;
    bool valid = false;
    // Present even for an empty editor buffer. CLI comparisons still read two paths.
    std::optional<std::string> rightBytes;
    Encoding rightEncoding = Encoding::utf8;
    OpenOptions leftOptions;
};

// Arguments exclude the executable. An empty optional means normal editor startup.
std::optional<CompareRequest> ParseCompareCommand(std::span<const std::wstring_view> args);

struct CompareText {
    std::string bytes;
    Encoding encoding = Encoding::utf8;
    std::vector<std::size_t> offsets;
    std::size_t longest = 0;

    std::size_t Size() const { return offsets.empty() ? 0 : offsets.size() - 1; }
    std::string_view Line(std::size_t index) const;
};

struct Difference {
    std::size_t row, left, right, removed, added;
    std::size_t Height() const { return (std::max)(removed, added); }
};

struct CompareRow {
    std::optional<std::size_t> left, right;
    bool changed;
};

struct Comparison {
    CompareText left, right;
    std::vector<Difference> changes;
    std::size_t rows = 0;
    std::wstring error;
    int ExitCode() const;
    CompareRow Row(std::size_t row) const;
};

Comparison CompareLines(CompareText left, CompareText right, std::stop_token stop = {});
Comparison CompareFiles(CompareRequest request, std::stop_token stop = {});
