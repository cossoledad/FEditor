#pragma once

#include "language_detection.h"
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
};

inline constexpr std::size_t recentFileLimit = 12;
inline constexpr std::size_t maxDraftBytes = 64 * 1024 * 1024;

std::filesystem::path DefaultSessionDirectory();

class SessionStore {
public:
    struct Recovery {
        std::filesystem::path file;
        FileHandle claim;
        std::vector<RecoveryDraft> drafts;
    };

    explicit SessionStore(std::filesystem::path directory);
    ~SessionStore() = default;
    WorkspaceSession ReadSession() const;
    bool WriteSession(const WorkspaceSession& session) const;
    std::vector<std::filesystem::path> ReadRecent() const;
    bool WriteRecent(const std::vector<std::filesystem::path>& paths) const;
    bool WriteDrafts(const std::vector<RecoveryDraft>& drafts);
    std::vector<Recovery> ReadRecoveries() const;
    void RemoveRecovery(Recovery& recovery) const;
    void Finish();

private:
    std::filesystem::path directory_;
    std::filesystem::path journal_;
    FileHandle lock_;
};
