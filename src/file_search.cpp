#include "file_search.h"
#include "localization.h"
#include "ILoader.h"
#include "Scintilla.h"
#include <objbase.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>

namespace {
using Path = std::filesystem::path;

std::vector<std::wstring> Masks(std::wstring_view text) {
    std::vector<std::wstring> result;
    while (!text.empty()) {
        const auto next = text.find_first_of(L";,");
        auto mask = text.substr(0, next);
        const auto begin = mask.find_first_not_of(L" \t");
        if (begin != mask.npos) {
            auto value = std::wstring(mask.substr(begin, mask.find_last_not_of(L" \t") - begin + 1));
            std::ranges::replace(value, L'/', L'\\');
            while (value.ends_with(L'\\'))
                value.pop_back();
            if (!value.empty())
                result.push_back(std::move(value));
        }
        if (next == text.npos)
            break;
        text.remove_prefix(next + 1);
    }
    return result;
}

bool Glob(std::wstring_view mask, std::wstring_view name) {
    if (mask == L"*" || mask == L"*.*")
        return true;
    std::size_t i = 0, j = 0, star = mask.npos, retry = 0;
    while (j < name.size()) {
        if (i < mask.size() && mask[i] == L'*') {
            star = ++i;
            retry = j;
        } else if (i < mask.size() && (mask[i] == L'?' || mask[i] == name[j] ||
                   CompareStringOrdinal(mask.data() + i, 1, name.data() + j, 1, TRUE) == CSTR_EQUAL)) {
            ++i;
            ++j;
        } else if (star != mask.npos) {
            i = star;
            j = ++retry;
        } else {
            return false;
        }
    }
    return mask.find_first_not_of(L'*', i) == mask.npos;
}

bool Matches(const std::vector<std::wstring>& masks, const Path& relative) {
    const auto name = relative.filename();
    return std::ranges::any_of(masks, [&](const auto& mask) {
        return Glob(mask, mask.find(L'\\') == mask.npos ? name.native() : relative.native());
    });
}

// Scratch files have no durable name after the last handle closes.
FileHandle Scratch() {
    GUID id{};
    wchar_t name[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, 40))
        throw std::runtime_error("Temporary name");
    const auto path = std::filesystem::temp_directory_path() / (std::wstring(L"feditor-") + name + L".tmp");
    FileHandle file(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
    if (file.get() == INVALID_HANDLE_VALUE)
        throw std::runtime_error("Temporary file");
    return file;
}

void Write(HANDLE file, const void* data, DWORD size) {
    DWORD written;
    if (!WriteFile(file, data, size, &written, nullptr) || written != size)
        throw std::runtime_error("Temporary write");
}

// PCRE2 needs a contiguous subject for arbitrary lookbehind and multiline
// expressions. Keep small inputs in RAM and map larger decoded snapshots.
class Subject final : public Scintilla::ILoader {
    std::string bytes_;
    FileHandle file_, mapping_;
    const char* view_ = nullptr;
    std::size_t length_ = 0;
public:
    ~Subject() {
        if (view_)
            UnmapViewOfFile(view_);
    }
    int SCI_METHOD Release() override { return 0; } // Borrowed by LoadText.
    void* SCI_METHOD ConvertToDocument() override { return nullptr; }
    int SCI_METHOD AddData(const char* data, Sci_Position count) override {
        if (!file_ && length_ + count > 2 * 1024 * 1024) {
            file_ = Scratch();
            Write(file_.get(), bytes_.data(), static_cast<DWORD>(bytes_.size()));
            std::string{}.swap(bytes_);
        }
        if (file_)
            Write(file_.get(), data, static_cast<DWORD>(count));
        else
            bytes_.append(data, count);
        length_ += count;
        return SC_STATUS_OK;
    }

    std::string_view Text() {
        if (!file_)
            return bytes_;
        mapping_.reset(CreateFileMappingW(file_.get(), nullptr, PAGE_READONLY, 0, 0, nullptr));
        if (!mapping_ || !(view_ = static_cast<const char*>(MapViewOfFile(mapping_.get(), FILE_MAP_READ, 0, 0, 0))))
            throw std::runtime_error("Temporary mapping");
        return {view_, length_};
    }
};

struct Row {
    std::uint64_t line, first, count;
    std::uint32_t file;
    char sample[100];
};
static_assert(sizeof(Row) == 128);

void Sample(Row& row, std::string_view text, std::size_t lineStart, std::size_t begin) {
    auto pos = std::max(lineStart, begin - std::min(begin, std::size_t{32}));
    const auto continuation = [&](std::size_t at) {
        return at < text.size() && (static_cast<unsigned char>(text[at]) & 0xc0) == 0x80;
    };
    while (continuation(pos))
        ++pos;
    auto end = std::min(text.size(), pos + sizeof(row.sample) - 1);
    while (continuation(end))
        --end;
    const auto part = text.substr(pos, end - pos);
    const auto size = std::min(part.size(), part.find_first_of("\r\n"));
    std::memcpy(row.sample, part.data(), size);
    row.sample[size] = 0;
}

// A sealed 64 KiB page is immutable. Keep only one partial page in memory
// once the preview budget is spent. UI reads never share a file cursor with
// the writer, and no file write holds the publication lock.
class Pages {
    using Page = std::array<Row, 512>;
    static constexpr auto pageSize = sizeof(Page);
    static constexpr std::size_t hot = 16;
    std::vector<std::unique_ptr<Page>> memory_;
    FileHandle file_, mapping_;
    mutable const Row* cache_ = nullptr;
    mutable std::size_t cached_ = SIZE_MAX;
    std::size_t mapped_ = 0;
public:
    ~Pages() { if (cache_) UnmapViewOfFile(cache_); }
    void Append(std::size_t index, const Row& row) {
        if (index % 512 == 0)
            memory_.push_back(std::make_unique<Page>());
        (*memory_.back())[index % 512] = row;
    }
    void Seal() {
        if (!file_)
            file_ = Scratch();
        Write(file_.get(), memory_.back()->data(), pageSize);
    }
    static bool Full(std::size_t size) { return size > hot * 512 && !(size % 512); }
    void DropTail() { memory_.pop_back(); }
    Row Get(std::size_t row, std::size_t size) {
        const auto block = row / 512;
        if (block < hot)
            return (*memory_[block])[row % 512];
        if (block == size / 512)
            return (*memory_.back())[row % 512];
        const auto offset = (block - hot) * pageSize;
        if (cached_ != block) {
            if (cache_)
                UnmapViewOfFile(cache_);
            cache_ = nullptr;
            cached_ = SIZE_MAX;
            if (offset >= mapped_) {
                mapping_.reset(CreateFileMappingW(file_.get(), nullptr, PAGE_READONLY, 0, 0, nullptr));
                if (!mapping_)
                    throw std::runtime_error("Result mapping");
                mapped_ = (size / 512 - hot) * pageSize;
            }
            cache_ = static_cast<const Row*>(MapViewOfFile(mapping_.get(), FILE_MAP_READ,
                        static_cast<DWORD>(offset >> 32), static_cast<DWORD>(offset), pageSize));
            if (!cache_)
                throw std::runtime_error("Result page");
            cached_ = block;
        }
        return cache_[row % 512];
    }
};
}

struct FileSearch::Results {
    mutable std::mutex mutex;
    struct IndexedTarget { SearchTarget target; std::size_t origin; };
    std::vector<IndexedTarget> targets;
    Pages pages;
    SearchMatches matches;
    std::size_t rows = 0, published = 0;
    std::atomic_size_t files{}, skipped{};
    std::wstring error;

    void Add(const Row& row) {
        std::unique_lock lock(mutex);
        pages.Append(rows, row);
        if (Pages::Full(rows + 1)) {
            lock.unlock();
            pages.Seal();
            lock.lock();
            pages.DropTail();
        }
        ++rows;
        published = row.first + row.count;
    }
};

FileSearch::FileSearch() : results_(std::make_unique<Results>()) {}
FileSearch::~FileSearch() = default;

SearchProgress FileSearch::Progress() const {
    const auto& r = *results_;
    std::lock_guard lock(r.mutex);
    return {r.files.load(), r.skipped.load(), r.targets.size(), r.rows, r.published};
}

std::wstring FileSearch::Error() const {
    const auto& r = *results_;
    std::lock_guard lock(r.mutex);
    return r.error;
}

std::optional<FileHit> FileSearch::At(std::size_t row, std::size_t index) const {
    auto& r = *results_;
    SearchTarget target;
    Row item{};
    std::size_t origin = 0;
    {
        std::lock_guard lock(r.mutex);
        if (row >= r.rows)
            return {};
        item = r.pages.Get(row, r.rows);
        target = r.targets[item.file].target;
        origin = r.targets[item.file].origin;
    }
    if (index >= item.count)
        return {};
    const auto hit = r.matches.At(item.first + index);
    if (!hit)
        return {};
    return FileHit{std::move(target), {hit->begin - origin, hit->end - origin}, item.line, item.count, ToWide(item.sample)};
}

SearchOutcome FileSearch::Run(const FileQuery& query, const std::vector<SearchBuffer>& tabs, std::stop_token stop) {
    auto& r = *results_;
    const auto fail = [&](std::wstring message) {
        std::lock_guard lock(r.mutex);
        r.error = std::move(message);
        return SearchOutcome::failed;
    };
    if (query.text.empty())
        return fail(Tr(L"Enter search text."));
    const auto expression = query.mode == SearchMode::literal ?
        std::optional(QuoteSearchSelection(SearchMode::regex, query.text)) :
        PrepareSearchPattern(query.mode, query.text, true);
    if (!expression)
        return fail(Tr(L"Invalid wildcard pattern"));
    auto pattern = ToUtf8(*expression);
    if (query.wholeWord && query.mode == SearchMode::literal)
        pattern = "(?<!\\w)(?:" + pattern + ")(?!\\w)";
    PatternScanner scanner(pattern, query.matchCase);
    if (!scanner.Error().empty())
        return fail(Tr(L"Invalid regular expression: ") + ToWide(scanner.Error()));

    const auto includes = Masks(query.files), excludes = Masks(query.excluded);
    const auto wanted = [&](const Path& relative) { return includes.empty() || Matches(includes, relative); };
    std::size_t origin = 0;
    auto scan = [&](SearchTarget target, std::string_view text) {
        ++r.files;
        std::size_t cursor = 0, start = 0, line = 1;
        std::optional<std::uint32_t> file;
        Row row{};
        const auto take = [&](std::span<const RegexSpan> batch) {
            if (!file) {
                std::lock_guard lock(r.mutex);
                file = static_cast<std::uint32_t>(r.targets.size());
                r.targets.push_back({std::move(target), origin});
            }
            auto ordinal = r.matches.Size();
            r.matches.Append(batch);
            for (const auto hit : batch) {
                const auto begin = hit.begin - origin;
                while (cursor < begin) {
                    if (!(cursor & 65535) && stop.stop_requested())
                        return;
                    const auto c = text[cursor++];
                    if (c == '\r' && cursor < text.size() && text[cursor] == '\n')
                        continue;
                    if (c == '\r' || c == '\n') {
                        ++line;
                        start = cursor;
                    }
                }
                if (row.line != line) {
                    if (row.count)
                        r.Add(row);
                    row = {line, ordinal, 0, *file, {}};
                    Sample(row, text, start, begin);
                }
                ++row.count;
                ++ordinal;
            }
        };
        if (scanner.Scan(text, take, stop, origin) == PatternScanState::failed)
            throw std::runtime_error("Search failed");
        if (row.count)
            r.Add(row);
        origin += text.size() + 1;
    };
    auto buffer = [&](const SearchBuffer& tab) {
        if (!tab.text.read) {
            ++r.skipped;
            return;
        }
        Subject text;
        std::vector<char> block(std::min<std::size_t>(tab.text.size, 256 * 1024));
        for (std::size_t pos = 0; pos < tab.text.size && !stop.stop_requested();) {
            const auto bytes = std::span(block).first(std::min(block.size(), tab.text.size - pos));
            if (!tab.text.read(pos, bytes)) {
                ++r.skipped;
                return;
            }
            text.AddData(bytes.data(), bytes.size());
            pos += bytes.size();
        }
        if (!stop.stop_requested())
            scan(tab.target, text.Text());
    };
    auto disk = [&](const Path& path) {
        const auto open = std::ranges::find_if(tabs, [&](const auto& tab) {
            return !tab.target.path.empty() &&
                CompareStringOrdinal(path.c_str(), -1, tab.target.path.c_str(), -1, TRUE) == CSTR_EQUAL;
        });
        if (open != tabs.end()) {
            buffer(*open);
            return;
        }
        Subject text;
        auto result = LoadText(path, Loader(&text), {}, stop);
        if (stop.stop_requested())
            return;
        if (result.binarySize || !result.loader) {
            ++r.skipped;
            return;
        }
        SearchTarget target;
        target.path = path;
        target.label = path.filename().wstring();
        target.version = result.source;
        target.encoding = result.encoding;
        scan(std::move(target), text.Text());
    };
    try {
        if (query.folder.empty()) {
            for (const auto& tab : tabs) {
                if (stop.stop_requested())
                    break;
                if (wanted(tab.target.path.empty() ? Path(tab.target.label) : tab.target.path))
                    buffer(tab);
            }
        } else {
            std::error_code error;
            const auto root = std::filesystem::absolute(query.folder, error).lexically_normal();
            if (error || !std::filesystem::is_directory(root, error))
                return fail(Tr(L"Cannot open folder."));
            std::vector<Path> todo{root};
            while (!todo.empty() && !stop.stop_requested()) {
                auto dir = std::move(todo.back());
                todo.pop_back();
                std::filesystem::directory_iterator it(dir, error), end;
                if (error) {
                    if (dir == root)
                        return fail(Tr(L"Cannot open folder."));
                    ++r.skipped;
                    continue;
                }
                for (; it != end && !stop.stop_requested(); it.increment(error)) {
                    const auto& path = it->path();
                    const auto flags = GetFileAttributesW(path.c_str());
                    if (flags == INVALID_FILE_ATTRIBUTES ||
                        (flags & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_DEVICE))) {
                        ++r.skipped;
                        continue;
                    }
                    const auto relative = path.lexically_relative(root);
                    if (flags & FILE_ATTRIBUTE_DIRECTORY) {
                        if (query.recursive && !Matches(excludes, relative))
                            todo.push_back(path);
                    } else if (wanted(relative)) {
                        disk(path);
                    }
                }
                if (error)
                    ++r.skipped;
            }
        }
    } catch (...) {
        return fail(Tr(L"Search failed. Check the pattern and available space."));
    }
    return stop.stop_requested() ? SearchOutcome::canceled : SearchOutcome::complete;
}
