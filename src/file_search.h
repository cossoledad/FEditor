#pragma once

#include "search_pattern.h"
#include "search_matches.h"
#include "text_io.h"

#include <atomic>
#include <functional>
#include <memory>
#include <vector>

struct SearchTarget {
    std::filesystem::path path;
    std::wstring label;
    HWND tab = nullptr;
    std::uint64_t document = 0, revision = 0;
    FileSnapshot version;
    Encoding encoding = Encoding::utf8;
};

struct SearchBuffer {
    SearchTarget target;
    TextSource text;
};

struct FileQuery {
    std::filesystem::path folder; // Empty searches the open buffers.
    std::wstring files, excluded, text;
    SearchMode mode = SearchMode::literal;
    bool recursive = true, matchCase = false, wholeWord = false;
};

struct FileHit {
    SearchTarget target;
    RegexSpan range;
    std::size_t line, count;
    std::wstring excerpt;
};

struct SearchProgress {
    std::size_t files, skipped, matching, rows, hits;
};

enum class SearchOutcome { failed, complete, canceled };

// One producer, one UI reader. Each row groups all matches starting on the
// same physical line. The source can be released after scanning each file.
class FileSearch {
public:
    FileSearch();
    ~FileSearch();
    SearchOutcome Run(const FileQuery& query, const std::vector<SearchBuffer>& tabs, std::stop_token stop);
    SearchProgress Progress() const;
    std::optional<FileHit> At(std::size_t row, std::size_t index = 0) const;
    std::wstring Error() const;

private:
    struct Results;
    std::unique_ptr<Results> results_;
};
