#include "document_file.h"

#include <utility>

DocumentPath DocumentPath::Inspect(const std::filesystem::path& path) {
    if (path.empty())
        return {};
    std::error_code error;
    auto absolute = std::filesystem::absolute(path, error);
    if (error)
        absolute = path;
    return {absolute.lexically_normal(), SnapshotFile(absolute)};
}

bool DocumentPath::SameFile(const DocumentPath& other) const {
    if (path.empty() || other.path.empty())
        return false;
    if (path == other.path)
        return true;
    const auto& identity = snapshot.version.identity;
    const auto& otherIdentity = other.snapshot.version.identity;
    if (identity && otherIdentity && *identity == *otherIdentity)
        return true;
    if (CompareStringOrdinal(path.c_str(), -1, other.path.c_str(), -1, TRUE) != CSTR_EQUAL)
        return false;
    if (identity && otherIdentity)
        return SnapshotFile(path).version.identity == otherIdentity;
    return true;
}

bool DocumentFile::Matches(const DocumentPath& candidate) const {
    return current_.SameFile(candidate) || pending_.SameFile(candidate);
}

void DocumentFile::BeginOpen(DocumentPath file, OpenOptions options) {
    pending_ = std::move(file);
    pendingOptions_ = options;
}

void DocumentFile::OpenFailed() {
    failed_ = std::move(pending_.path);
    pending_ = {};
}

void DocumentFile::Opened(const LoadResult& result) {
    current_ = std::exchange(pending_, {});
    current_.snapshot = result.source;
    failed_.clear();
    options_ = pendingOptions_;
    encoding_ = result.encoding;
    hasBom_ = result.hasBom;
}

SaveResult DocumentFile::Save(const DocumentPath& destination, std::string_view text,
                              const FileSnapshot* confirmed) {
    const auto& expected = confirmed ? *confirmed :
        current_.SameFile(destination) ? current_.snapshot : destination.snapshot;
    auto result = SaveText(destination.path, text, encoding_, hasBom_, &expected);
    if (result.status == SaveStatus::saved) {
        current_ = {destination.path, result.snapshot};
        failed_.clear();
    }
    return result;
}
