#pragma once

#include "language_detection.h"
#include "search_pattern.h"
#include "text_io.h"

#include <vector>

struct SessionTab {
    std::filesystem::path path;
    OpenOptions options;
    std::optional<Language> language;
};

struct WorkspaceSession {
    std::size_t active = 0;
    std::vector<SessionTab> tabs;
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
};

inline constexpr std::size_t recentFileLimit = 12;
inline constexpr std::size_t maxDraftBytes = 64 * 1024 * 1024;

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
    bool WriteDrafts(const std::vector<RecoveryDraft>& drafts, std::size_t active = 0);
    std::vector<Recovery> ReadRecoveries() const;
    void RemoveRecovery(Recovery& recovery) const;
    void Finish();

private:
    std::filesystem::path directory_;
    std::filesystem::path journal_;
    FileHandle lock_;
};
