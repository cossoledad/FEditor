#include "file_compare.h"
#include "localization.h"
#include "ILoader.h"
#include "Scintilla.h"

#include <algorithm>
#include <limits>
#include <unordered_map>

std::optional<CompareRequest> ParseCompareCommand(std::span<const std::wstring_view> args) {
    if (args.empty())
        return {};
    const bool direct = args.front() == L"--diff" || args.front() == L"--compare";
    const bool svn = args.front() == L"-u" || args.front() == L"-L" || args.front() == L"--label" ||
                     args.front() == L"-U" || args.front() == L"--unified";
    if (!direct && !svn)
        return {};

    CompareRequest request;
    if (direct)
        args = args.subspan(1);
    int labels = 0;
    while (!args.empty()) {
        const auto option = args.front();
        if (option == L"--") {
            args = args.subspan(1);
            break;
        }
        if (direct && option == L"--quiet") {
            request.quiet = true;
        } else if (direct && (option == L"--left-title" || option == L"--right-title")) {
            if (args.size() < 2)
                return request;
            (option == L"--left-title" ? request.leftTitle : request.rightTitle) = args[1];
            args = args.subspan(1);
        } else if (svn && (option == L"-L" || option == L"--label")) {
            if (args.size() < 2 || labels == 2)
                return request;
            (labels++ == 0 ? request.leftTitle : request.rightTitle) = args[1];
            args = args.subspan(1);
        } else if (svn && option == L"-U" && args.size() >= 2) {
            args = args.subspan(1);
        } else if (!(svn && (option == L"-u" || option == L"--unified"))) {
            break;
        }
        args = args.subspan(1);
    }
    if (args.size() != 2 || args[0].empty() || args[1].empty() || (svn && labels != 2))
        return request;
    request.left = args[0];
    request.right = args[1];
    request.valid = true;
    return request;
}

std::string_view CompareText::Line(std::size_t index) const {
    return std::string_view(bytes).substr(offsets[index], offsets[index + 1] - offsets[index]);
}

int Comparison::ExitCode() const {
    if (!error.empty())
        return 2;
    return changes.empty() && left.encoding == right.encoding ? 0 : 1;
}

CompareRow Comparison::Row(std::size_t row) const {
    if (row >= rows)
        return {{}, {}, false};
    auto it = std::upper_bound(changes.begin(), changes.end(), row,
        [](std::size_t value, const Difference& d) { return value < d.row; });
    if (it == changes.begin())
        return {row, row, false};
    const auto& d = *--it;
    const auto offset = row - d.row;
    if (offset < d.Height())
        return {offset < d.removed ? std::optional(d.left + offset) : std::nullopt,
                offset < d.added ? std::optional(d.right + offset) : std::nullopt, true};
    return {d.left + d.removed + offset - d.Height(), d.right + d.added + offset - d.Height(), false};
}

namespace {
// Reuse the editor's streaming decoder without creating Scintilla documents.
class TextSink final : public Scintilla::ILoader {
    std::string& bytes_;
public:
    explicit TextSink(std::string& bytes) : bytes_(bytes) {}
    int SCI_METHOD Release() override { delete this; return 0; }
    int SCI_METHOD AddData(const char* data, Sci_Position size) override {
        bytes_.append(data, size);
        return SC_STATUS_OK;
    }
    void* SCI_METHOD ConvertToDocument() override { return nullptr; }
};

void Read(const std::filesystem::path& path, CompareText& text, std::stop_token stop, OpenOptions options = {}) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (!ec)
        text.bytes.reserve(std::min<std::uintmax_t>(size, 64 * 1024 * 1024));
    auto loaded = LoadText(path, Loader(new TextSink(text.bytes)), options, stop);
    if (stop.stop_requested())
        return;
    if (loaded.binarySize)
        throw path.wstring() + L"\n" + Tr(L"Only text files can be compared.");
    if (!loaded.loader)
        throw path.wstring() + L"\n" + loaded.error;
    text.encoding = loaded.encoding;
    text.offsets.reserve(loaded.lineCount + 1);
}

void Index(CompareText& file, std::stop_token stop) {
    const auto& s = file.bytes;
    file.offsets.clear();
    file.longest = 0;
    file.offsets.push_back(0);
    for (std::size_t i = 0; i < s.size();) {
        if (stop.stop_requested())
            return;
        const auto start = i;
        std::size_t tabPadding = 0;
        while (i < s.size() && s[i] != '\n' && s[i] != '\r') {
            if (s[i] == '\t')
                tabPadding += 7;
            ++i;
        }
        file.longest = std::max(file.longest, i - start + tabPadding);
        if (i < s.size() && s[i] == '\r')
            ++i;
        if (i < s.size() && s[i] == '\n')
            ++i;
        file.offsets.push_back(i);
    }
}

struct Point { std::size_t x, y; };

class Alignment {
    Comparison& result_;
    std::stop_token stop_;
    std::size_t budget_ = 4'000'000;

    bool Equal(Point p) const { return result_.left.Line(p.x) == result_.right.Line(p.y); }

    void Change(Point a, Point b) {
        if (a.x == b.x && a.y == b.y)
            return;
        auto& changes = result_.changes;
        std::size_t row = a.x;
        if (!changes.empty()) {
            const auto& last = changes.back();
            row = last.row + last.Height() + (a.x - last.left - last.removed);
        }
        changes.push_back({row, a.x, a.y, b.x - a.x, b.y - a.y});
    }

    // Myers' furthest-reaching paths. Keep only reachable diagonals, and
    // bound the trace even for two entirely unrelated files.
    bool Myers(Point a, Point b) {
        using Distance = std::ptrdiff_t;
        const Distance n = b.x - a.x, m = b.y - a.y;
        constexpr Distance limit = 1024;
        if (std::abs(n - m) > limit)
            return false;
        std::vector<std::vector<Distance>> trace{{0}};
        const auto insert = [&](Distance d, Distance i) {
            return i == 0 || (i < d && trace[d - 1][i - 1] < trace[d - 1][i]);
        };
        for (Distance d = 1; d <= limit && budget_ >= static_cast<std::size_t>(d + 1); ++d) {
            if (stop_.stop_requested())
                return true;
            budget_ -= d + 1;
            auto& current = trace.emplace_back(d + 1);
            for (Distance i = 0; i <= d; ++i) {
                Distance x = insert(d, i) ? trace[d - 1][i] : trace[d - 1][i - 1] + 1;
                Distance y = x - (2 * i - d);
                while (x < n && y < m && Equal({a.x + x, a.y + y})) {
                    ++x;
                    ++y;
                }
                current[i] = x;
                if (x != n || y != m)
                    continue;
                struct Edit { Point before, after; };
                std::vector<Edit> edits;
                for (; d > 0; --d) {
                    const bool down = insert(d, i);
                    i -= !down;
                    const auto prev = trace[d - 1][i];
                    const Point p{a.x + prev, a.y + (prev - (2 * i - d + 1))};
                    edits.push_back({p, {p.x + !down, p.y + down}});
                }
                auto from = a;
                auto to = a;
                for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
                    if (it->before.x != to.x || it->before.y != to.y) {
                        Change(from, to);
                        from = it->before;
                    }
                    to = it->after;
                }
                Change(from, to);
                return true;
            }
        }
        return false;
    }

    // Sample near the middle of a complex region, then verify an exact
    // anchor on the other side. Fall back to a single hunk if none exists.
    std::optional<Point> Anchor(Point a, Point b) const {
        const auto mid = a.x + (b.x - a.x) / 2;
        std::unordered_map<std::string_view, std::size_t> sample;
        for (auto x = std::max(a.x, mid > 1024 ? mid - 1024 : 0); x < std::min(mid + 1024, b.x); ++x)
            sample.try_emplace(result_.left.Line(x), x);
        std::optional<Point> best;
        const auto center = a.y + (b.y - a.y) / 2;
        auto distance = std::numeric_limits<std::size_t>::max();
        for (auto y = a.y; y < b.y && !stop_.stop_requested(); ++y) {
            const auto found = sample.find(result_.right.Line(y));
            const auto gap = y > center ? y - center : center - y;
            if (found != sample.end() && gap < distance) {
                best = Point{found->second, y};
                distance = gap;
                if (!gap)
                    break;
            }
        }
        return best;
    }

public:
    Alignment(Comparison& result, std::stop_token stop) : result_(result), stop_(stop) {}
    void Align(Point a, Point b, int depth = 0) {
        while (a.x < b.x && a.y < b.y && !stop_.stop_requested() && Equal(a)) {
            ++a.x;
            ++a.y;
        }
        while (a.x < b.x && a.y < b.y && !stop_.stop_requested() && Equal({b.x - 1, b.y - 1})) {
            --b.x;
            --b.y;
        }
        if (stop_.stop_requested())
            return;
        if (a.x == b.x || a.y == b.y) {
            Change(a, b);
        } else if (!Myers(a, b)) {
            if (depth < 12) {
                if (const auto anchor = Anchor(a, b)) {
                    Align(a, *anchor, depth + 1);
                    Align({anchor->x + 1, anchor->y + 1}, b, depth + 1);
                    return;
                }
            }
            Change(a, b);
        }
    }
};
}

Comparison CompareLines(CompareText left, CompareText right, std::stop_token stop) {
    Comparison result;
    result.left = std::move(left);
    result.right = std::move(right);
    Index(result.left, stop);
    Index(result.right, stop);
    Alignment(result, stop).Align({}, {result.left.Size(), result.right.Size()});
    result.rows = result.left.Size();
    for (const auto& change : result.changes)
        result.rows += change.Height() - change.removed;
    return result;
}

Comparison CompareFiles(CompareRequest request, std::stop_token stop) {
    Comparison result;
    try {
        CompareText left, right;
        Read(request.left, left, stop, request.leftOptions);
        if (request.rightBytes) {
            right.bytes = std::move(*request.rightBytes);
            right.encoding = request.rightEncoding;
        } else if (!stop.stop_requested()) {
            Read(request.right, right, stop);
        }
        if (!stop.stop_requested())
            return CompareLines(std::move(left), std::move(right), stop);
    } catch (const std::wstring& error) {
        result.error = error;
    } catch (...) {
        result.error = Tr(L"Comparison failed.");
    }
    return result;
}
