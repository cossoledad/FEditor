#pragma once

#include "language_detection.h"
#include "search_pattern.h"
#include "text_io.h"

#include <vector>

struct ViewPosition {
    std::uint64_t anchor = 0, caret = 0;
    std::uint64_t top = 0, left = 0, subline = 0;
    bool operator==(const ViewPosition&) const = default;
};

struct SessionTab {
    std::filesystem::path path;
    OpenOptions options;
    std::optional<Language> language;
    ViewPosition view;
};

struct WorkspaceSession {
    std::size_t active = 0;
    std::vector<SessionTab> tabs;
};

// Unchanged prefix and suffix refer to one immutable UTF-8 snapshot.
// The replacement between them is small enough to live in the manifest.
struct DraftBase {
    std::uint64_t id = 0;
    std::size_t size = 0, prefix = 0, suffix = 0;
    void Edit(std::size_t position, std::size_t inserted, std::size_t newSize);
};

struct RecoveryDraft {
    std::filesystem::path source;
    Encoding encoding = Encoding::utf8;
    bool hasBom = false;
    int eol = 0;
    std::optional<Language> language;
    std::string text;
    unsigned untitledNumber = 0;
    bool clean = false;
    OpenOptions options{};
    ViewPosition view;
    DraftBase base;
    std::filesystem::path backing;
    std::uint64_t documentId = 0;
    TextSource snapshot;
    std::size_t Size() const { return base.prefix + text.size() + base.suffix; }
};

inline constexpr std::size_t recentFileLimit = 12;
inline constexpr std::size_t inlineDraftLimit = 16 * 1024;
LoadResult LoadDraft(const RecoveryDraft& draft, Loader loader);

struct SearchHistoryEntry {
    std::wstring text;
    SearchMode mode = SearchMode::literal;
    bool matchCase = false;
    bool wholeWord = false;
    bool escapes = false;
    bool hexBytes = false;
    bool operator==(const SearchHistoryEntry&) const = default;
};

inline constexpr std::size_t searchHistoryLimit = 24;

class SessionStore {
public:
    struct Recovery {
        std::filesystem::path file;
        FileHandle claim;
        std::vector<RecoveryDraft> drafts;
        std::size_t active = 0;
    };

    explicit SessionStore(std::filesystem::path directory);
    ~SessionStore() = default;
    WorkspaceSession ReadSession() const;
    bool WriteSession(const WorkspaceSession& session) const;
    std::vector<std::filesystem::path> ReadRecent() const;
    bool WriteRecent(const std::vector<std::filesystem::path>& paths) const;
    std::vector<SearchHistoryEntry> ReadSearchHistory() const;
    bool WriteSearchHistory(const std::vector<SearchHistoryEntry>& entries) const;
    bool WriteDrafts(std::vector<RecoveryDraft> drafts, std::size_t active = 0);
    bool HasBase(std::uint64_t id) const;
    std::vector<Recovery> ReadRecoveries() const;
    bool RemoveRecovery(Recovery& recovery) const;
    void Finish();

private:
    std::filesystem::path directory_;
    std::filesystem::path journal_;
    FileHandle lock_;
    std::vector<RecoveryDraft> committed_;
};
