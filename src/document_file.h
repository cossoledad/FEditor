#pragma once

#include "text_io.h"

struct DocumentPath {
    std::filesystem::path path;
    FileSnapshot snapshot;

    static DocumentPath Inspect(const std::filesystem::path& path);
    bool SameFile(const DocumentPath& other) const;
};

class DocumentFile {
public:
    const DocumentPath& Current() const { return current_; }
    const std::filesystem::path& PendingPath() const { return pending_.path; }
    const std::filesystem::path& FailedPath() const { return failed_; }
    Encoding TextEncoding() const { return encoding_; }
    bool HasBom() const { return hasBom_; }
    OpenOptions CurrentOptions() const { return options_; }
    OpenOptions PendingOptions() const { return pendingOptions_; }
    void SetDraftEncoding(Encoding encoding, bool hasBom);

    bool Matches(const DocumentPath& candidate) const;
    void BeginOpen(DocumentPath file, OpenOptions options);
    void OpenFailed();
    void Opened(const LoadResult& result);
    SaveResult SaveFrom(const DocumentPath& destination, const TextSource& source,
                        const FileSnapshot* confirmed = nullptr, std::optional<Encoding> conversion = {});
    SaveResult Save(const DocumentPath& destination, std::string_view text,
                    const FileSnapshot* confirmed = nullptr, std::optional<Encoding> conversion = {});

private:
    DocumentPath current_;
    DocumentPath pending_;
    std::filesystem::path failed_;
    OpenOptions options_, pendingOptions_;
    Encoding encoding_ = Encoding::utf8;
    bool hasBom_ = false;
};
