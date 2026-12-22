#include "session_store.h"

#include <objbase.h>

#include <algorithm>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace {
using Path = std::filesystem::path;
constexpr std::size_t maxRecords = 4096;
constexpr std::size_t maxStoreBytes = 68 * 1024 * 1024;

void PutNumber(std::string& output, std::size_t value) {
    for (int byte = 0; byte < 4; ++byte) {
        output += static_cast<char>(value & 0xff);
        value >>= 8;
    }
}

void PutWide(std::string& out, std::uint64_t value) {
    PutNumber(out, value & MAXDWORD);
    PutNumber(out, value >> 32);
}

void PutView(std::string& out, const ViewPosition& view) {
    for (auto value : {view.anchor, view.caret, view.top, view.left, view.subline})
        PutWide(out, value);
}

void PutText(std::string& output, std::string_view text) {
    if (text.size() > maxStoreBytes || output.size() + text.size() + 4 > maxStoreBytes)
        throw std::length_error("Session file is too large");
    PutNumber(output, text.size());
    output += text;
}

void PutPath(std::string& output, const Path& path) { PutText(output, ToUtf8(path.native())); }

class Reader {
public:
    explicit Reader(std::string_view contents, std::string_view signature) : bytes_(contents) {
        if (!bytes_.starts_with(signature))
            throw std::runtime_error("Unknown session format");
        bytes_.remove_prefix(signature.size());
    }
    std::size_t Number(std::size_t maximum) {
        if (bytes_.size() < 4)
            throw std::runtime_error("Incomplete session value");
        std::size_t value = 0;
        for (int byte = 0; byte < 4; ++byte)
            value |= std::size_t{static_cast<unsigned char>(bytes_[byte])} << (8 * byte);
        bytes_.remove_prefix(4);
        if (value > maximum)
            throw std::runtime_error("Invalid session value");
        return value;
    }
    std::uint64_t Wide() {
        const auto low = Number(MAXDWORD);
        return low | (Number(MAXDWORD) << 32);
    }
    ViewPosition View() { return {Wide(), Wide(), Wide(), Wide(), Wide()}; }
    std::string_view Text() {
        const auto length = Number(maxStoreBytes);
        if (length > bytes_.size())
            throw std::runtime_error("Incomplete session text");
        const auto text = bytes_.substr(0, length);
        bytes_.remove_prefix(length);
        return text;
    }
    Path FilePath() { return Path(ToWide(Text())); }
    std::optional<Language> LanguageOverride() {
        const auto value = Number(static_cast<std::size_t>(Language::count));
        return value ? std::optional(static_cast<Language>(value - 1)) : std::nullopt;
    }

private:
    std::string_view bytes_;
};

std::string ReadContents(const Path& file) {
    std::error_code error;
    const auto size = std::filesystem::file_size(file, error);
    if (error || size > maxStoreBytes)
        return {};
    std::ifstream input(file, std::ios::binary);
    std::string contents(static_cast<std::size_t>(size), '\0');
    return input.read(contents.data(), static_cast<std::streamsize>(size)) ? std::move(contents) : std::string{};
}

bool WriteContents(const Path& file, std::string_view contents) {
    return !file.empty() && SaveText(file, contents, Encoding::mixedUtf8, false).status == SaveStatus::saved;
}

void PutLanguage(std::string& output, std::optional<Language> language) {
    PutNumber(output, language ? static_cast<std::size_t>(*language) + 1 : 0);
}

Path LockPath(Path journal) { return journal.replace_extension(L".lock"); }

FileHandle Lock(const Path& journal, DWORD mode) {
    return FileHandle(CreateFileW(LockPath(journal).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                  mode, FILE_ATTRIBUTE_NORMAL, nullptr));
}

Path Blob(const Path& journal, std::uint64_t id) {
    return journal.native() + L"." + std::to_wstring(id) + L".data";
}

void RemoveBlobs(const Path& journal, const std::vector<RecoveryDraft>& old,
                 const std::vector<RecoveryDraft>& keep = {}) {
    for (const auto& draft : old) {
        const auto id = draft.base.id;
        if (id && !std::ranges::any_of(keep, [id](const auto& entry) { return entry.base.id == id; })) {
            std::error_code ignored;
            std::filesystem::remove(Blob(journal, id), ignored);
        }
    }
}

std::vector<RecoveryDraft> ParseDrafts(const Path& journal, const std::string& bytes, std::size_t& active) {
    const bool version3 = bytes.starts_with("FED3");
    const bool version2 = version3 || bytes.starts_with("FED2");
    Reader input(bytes, version3 ? "FED3" : version2 ? "FED2" : "FED1");
    const auto count = input.Number(maxRecords);
    active = version2 ? input.Number(count ? count - 1 : 0) : 0;
    std::vector<RecoveryDraft> drafts;
    drafts.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        RecoveryDraft draft;
        draft.source = input.FilePath();
        draft.encoding = static_cast<Encoding>(input.Number(static_cast<std::size_t>(Encoding::mixedUtf8)));
        draft.hasBom = input.Number(1) != 0;
        draft.eol = static_cast<int>(input.Number(2));
        draft.language = input.LanguageOverride();
        draft.text = input.Text();
        if (version2) {
            draft.untitledNumber = static_cast<unsigned>(input.Number(MAXDWORD));
            draft.clean = input.Number(1) != 0;
            const auto encoding = input.Number(static_cast<std::size_t>(Encoding::mixedUtf8) + 1);
            if (encoding)
                draft.options.encoding = static_cast<Encoding>(encoding - 1);
            draft.options.binary = input.Number(1) != 0;
        }
        if (version3) {
            draft.view = input.View();
            draft.base = {input.Wide(), input.Wide(), input.Wide(), input.Wide()};
            const auto& base = draft.base;
            if (base.prefix > base.size || base.suffix > base.size - base.prefix ||
                base.size > static_cast<std::size_t>(INT64_MAX) - draft.text.size() || (!base.id && base.size))
                throw std::runtime_error("Invalid draft range");
            if (base.id)
                draft.backing = Blob(journal, base.id);
        }
        drafts.push_back(std::move(draft));
    }
    return drafts;
}
}

SessionStore::SessionStore(Path directory) : directory_(std::move(directory)) {
    if (directory_.empty())
        return;
    std::error_code error;
    std::filesystem::create_directories(directory_, error);
    if (error) {
        directory_.clear();
        return;
    }
    GUID id{};
    wchar_t name[40]{};
    if (SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, name, static_cast<int>(std::size(name)))) {
        auto journal = directory_ / (std::wstring(L"draft-") + name + L".bin");
        auto lock = Lock(journal, CREATE_NEW);
        if (lock.get() != INVALID_HANDLE_VALUE) {
            journal_ = std::move(journal);
            lock_ = std::move(lock);
        }
    }
}

WorkspaceSession SessionStore::ReadSession() const {
    if (directory_.empty())
        return {};
    try {
        const auto bytes = ReadContents(directory_ / L"last.bin");
        const bool version2 = bytes.starts_with("FES2");
        Reader input(bytes, version2 ? "FES2" : "FES1");
        const auto count = input.Number(maxRecords);
        WorkspaceSession session;
        session.active = input.Number(count ? count - 1 : 0);
        session.tabs.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            SessionTab tab;
            tab.path = input.FilePath();
            const auto encoding = input.Number(static_cast<std::size_t>(Encoding::mixedUtf8) + 1);
            if (encoding)
                tab.options.encoding = static_cast<Encoding>(encoding - 1);
            tab.options.binary = input.Number(1) != 0;
            tab.language = input.LanguageOverride();
            if (version2)
                tab.view = input.View();
            session.tabs.push_back(std::move(tab));
        }
        return session;
    } catch (...) {
        return {};
    }
}

bool SessionStore::WriteSession(const WorkspaceSession& session) const {
    if (directory_.empty() || session.tabs.size() > maxRecords)
        return false;
    try {
        std::string bytes = "FES2";
        PutNumber(bytes, session.tabs.size());
        PutNumber(bytes, session.active < session.tabs.size() ? session.active : 0);
        for (const auto& tab : session.tabs) {
            PutPath(bytes, tab.path);
            PutNumber(bytes, tab.options.encoding ? static_cast<std::size_t>(*tab.options.encoding) + 1 : 0);
            PutNumber(bytes, tab.options.binary);
            PutLanguage(bytes, tab.language);
            PutView(bytes, tab.view);
        }
        return WriteContents(directory_ / L"last.bin", bytes);
    } catch (...) {
        return false;
    }
}

std::vector<Path> SessionStore::ReadRecent() const {
    if (directory_.empty())
        return {};
    try {
        const auto bytes = ReadContents(directory_ / L"recent.bin");
        Reader input(bytes, "FER1");
        const auto count = input.Number(recentFileLimit);
        std::vector<Path> paths;
        for (std::size_t i = 0; i < count; ++i)
            paths.push_back(input.FilePath());
        return paths;
    } catch (...) {
        return {};
    }
}

bool SessionStore::WriteRecent(const std::vector<Path>& paths) const {
    if (directory_.empty() || paths.size() > recentFileLimit)
        return false;
    try {
        std::string bytes = "FER1";
        PutNumber(bytes, paths.size());
        for (const auto& path : paths)
            PutPath(bytes, path);
        return WriteContents(directory_ / L"recent.bin", bytes);
    } catch (...) {
        return false;
    }
}

std::vector<SearchHistoryEntry> SessionStore::ReadSearchHistory() const {
    if (directory_.empty())
        return {};
    try {
        const auto bytes = ReadContents(directory_ / L"search.bin");
        Reader input(bytes, "FEF1");
        const auto count = input.Number(searchHistoryLimit);
        std::vector<SearchHistoryEntry> history;
        for (std::size_t i = 0; i < count; ++i) {
            auto text = ToWide(input.Text());
            auto mode = static_cast<SearchMode>(input.Number(static_cast<unsigned>(SearchMode::regex)));
            const auto flags = input.Number(15);
            if (!text.empty() && text.size() <= 1024)
                history.push_back({std::move(text), mode, (flags & 1) != 0, (flags & 2) != 0,
                                   (flags & 4) != 0, (flags & 8) != 0});
        }
        return history;
    } catch (...) {
        return {};
    }
}

bool SessionStore::WriteSearchHistory(const std::vector<SearchHistoryEntry>& entries) const {
    if (directory_.empty() || entries.size() > searchHistoryLimit)
        return false;
    try {
        std::string bytes = "FEF1";
        PutNumber(bytes, entries.size());
        for (const auto& entry : entries) {
            PutText(bytes, ToUtf8(entry.text));
            PutNumber(bytes, static_cast<unsigned>(entry.mode));
            PutNumber(bytes, (entry.matchCase ? 1 : 0) | (entry.wholeWord ? 2 : 0) | (entry.escapes ? 4 : 0) |
                             (entry.hexBytes ? 8 : 0));
        }
        return WriteContents(directory_ / L"search.bin", bytes);
    } catch (...) {
        return false;
    }
}

LoadResult LoadDraft(const RecoveryDraft& draft, Loader loader) {
    std::ifstream file;
    const auto& base = draft.base;
    if (base.id) {
        file.open(draft.backing, std::ios::binary | std::ios::ate);
        if (!file || file.tellg() != static_cast<std::streamoff>(base.size))
            return {};
    }
    const auto read = [&](std::size_t offset, std::span<char> data) {
        while (!data.empty()) {
            std::size_t size = data.size();
            if (offset >= base.prefix && offset - base.prefix < draft.text.size()) {
                size = draft.text.copy(data.data(), size, offset - base.prefix);
            } else {
                auto from = offset;
                if (offset < base.prefix)
                    size = std::min(size, base.prefix - offset);
                else
                    from = base.size - (draft.Size() - offset);
                if (!file.seekg(from) || !file.read(data.data(), size))
                    return false;
            }
            data = data.subspan(size);
            offset += size;
        }
        return true;
    };
    return LoadSnapshot({draft.Size(), read}, std::move(loader));
}

void DraftBase::Edit(std::size_t position, std::size_t inserted, std::size_t newSize) {
    prefix = std::min(prefix, position);
    suffix = std::min(suffix, newSize - position - inserted);
}

bool SessionStore::HasBase(std::uint64_t id) const {
    return id && std::ranges::any_of(committed_, [id](const auto& draft) { return draft.base.id == id; });
}

bool SessionStore::WriteDrafts(std::vector<RecoveryDraft> drafts, std::size_t active) {
    if (journal_.empty() || drafts.size() > maxRecords)
        return false;
    if (drafts.empty()) {
        std::error_code error;
        std::filesystem::remove(journal_, error);
        if (!error) {
            RemoveBlobs(journal_, committed_);
            committed_.clear();
        }
        return !error;
    }
    bool complete = true;
    try {
        for (std::size_t i = 0; i < drafts.size();) {
            auto& draft = drafts[i];
            if (draft.base.id && !HasBase(draft.base.id)) {
                const auto path = Blob(journal_, draft.base.id);
                if (!draft.snapshot.read || draft.snapshot.size != draft.base.size ||
                    SaveStream(path, draft.snapshot, Encoding::mixedUtf8, false).status != SaveStatus::saved) {
                    // A concurrent edit or IO failure must not lose this tab's last
                    // good revision or prevent other tabs from being checkpointed.
                    complete = false;
                    const auto old = std::ranges::find(committed_, draft.documentId, &RecoveryDraft::documentId);
                    if (old == committed_.end()) {
                        drafts.erase(drafts.begin() + i);
                        if (active > i)
                            --active;
                        continue;
                    }
                    draft = *old;
                }
            }
            draft.snapshot = {};
            ++i;
        }
        std::string bytes = "FED3";
        PutNumber(bytes, drafts.size());
        PutNumber(bytes, active < drafts.size() ? active : 0);
        for (const auto& draft : drafts) {
            PutPath(bytes, draft.source);
            PutNumber(bytes, static_cast<std::size_t>(draft.encoding));
            PutNumber(bytes, draft.hasBom);
            PutNumber(bytes, draft.eol);
            PutLanguage(bytes, draft.language);
            PutText(bytes, draft.text);
            PutNumber(bytes, draft.untitledNumber);
            PutNumber(bytes, draft.clean);
            PutNumber(bytes, draft.options.encoding ? static_cast<std::size_t>(*draft.options.encoding) + 1 : 0);
            PutNumber(bytes, draft.options.binary);
            PutView(bytes, draft.view);
            PutWide(bytes, draft.base.id);
            PutWide(bytes, draft.base.size);
            PutWide(bytes, draft.base.prefix);
            PutWide(bytes, draft.base.suffix);
        }
        if (bytes.size() <= maxStoreBytes && WriteContents(journal_, bytes)) {
            RemoveBlobs(journal_, committed_, drafts);
            committed_ = std::move(drafts);
            return complete;
        }
    } catch (...) {}
    RemoveBlobs(journal_, drafts, committed_);
    return false;
}

std::vector<SessionStore::Recovery> SessionStore::ReadRecoveries() const {
    std::vector<Recovery> recoveries;
    if (directory_.empty())
        return recoveries;
    std::error_code error;
    std::size_t remaining = maxStoreBytes;
    for (auto it = std::filesystem::directory_iterator(directory_, error);
         !error && it != std::filesystem::directory_iterator(); it.increment(error)) {
        const auto& file = it->path();
        if (file == journal_ || file.extension() != L".bin" || !file.filename().native().starts_with(L"draft-{"))
            continue;
        auto claim = Lock(file, OPEN_ALWAYS);
        if (claim.get() == INVALID_HANDLE_VALUE)
            continue;
        try {
            std::size_t active = 0;
            auto drafts = ParseDrafts(file, ReadContents(file), active);
            std::size_t total = 0;
            for (const auto& draft : drafts)
                total += draft.text.size();
            if (!drafts.empty() && total <= remaining) {
                remaining -= total;
                recoveries.push_back({file, std::move(claim), std::move(drafts), active});
            }
        } catch (...) {
            // A damaged journal can be inspected separately. Preserve it.
        }
    }
    return recoveries;
}

bool SessionStore::RemoveRecovery(Recovery& recovery) const {
    std::error_code error;
    const bool removed = std::filesystem::remove(recovery.file, error);
    recovery.claim.reset();
    if (removed) {
        RemoveBlobs(recovery.file, recovery.drafts);
        std::filesystem::remove(LockPath(recovery.file), error);
    }
    return removed;
}

void SessionStore::Finish() {
    if (journal_.empty())
        return;
    std::error_code error;
    std::filesystem::remove(journal_, error);
    lock_.reset();
    if (!error) {
        RemoveBlobs(journal_, committed_);
        committed_.clear();
        std::filesystem::remove(LockPath(journal_), error);
    }
}
