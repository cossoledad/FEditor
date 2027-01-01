#include "text_link.h"
#include "text_io.h"

#include <algorithm>
#include <charconv>
#include <cwctype>

namespace {
using View = std::wstring_view;
bool Starts(View text, View prefix) {
    return text.size() >= prefix.size() && std::ranges::equal(text.substr(0, prefix.size()), prefix, {},
        [](wchar_t c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }, std::identity{});
}

bool Drive(View s) {
    return s.size() >= 3 && s[1] == ':' && (s[2] == '/' || s[2] == '\\') &&
           ((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z'));
}

bool Email(View s) {
    const auto at = s.find('@');
    if (at == s.npos || !at || s.find('@', at + 1) != s.npos)
        return false;
    const auto dot = s.find('.', at + 1);
    return dot != s.npos && dot > at + 1 && dot + 1 < s.size() && s.find_first_of(L" /\\:?#()[]") == s.npos;
}

std::wstring Unescape(View text) {
    if (text.find('%') == text.npos)
        return std::wstring(text);
    auto bytes = ToUtf8(text);
    std::size_t n = 0;
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        unsigned value = 0;
        if (bytes[i] == '%' && i + 2 < bytes.size() &&
            std::from_chars(bytes.data()+i+1, bytes.data()+i+3, value, 16).ptr == bytes.data()+i+3) {
            if (value < 32 || value == 127)
                return {};
            bytes[n++] = static_cast<char>(value);
            i += 2;
        } else {
            bytes[n++] = bytes[i];
        }
    }
    return ToWide(std::string_view(bytes).substr(0, n));
}

bool Prefix(View s) {
    return Drive(s) || Starts(s, L"www.") || Starts(s,L"http://") || Starts(s,L"https://") ||
        Starts(s,L"ftp://") || Starts(s,L"mailto:") || Starts(s,L"file:") ||
        s.starts_with(L"./") || s.starts_with(L"../");
}
}

std::optional<TextLink> ResolveLink(View text, const std::filesystem::path& directory) {
    if (text.empty() || text.size() > 8192 || text.find_first_of(L"\"<>") != text.npos ||
        std::ranges::any_of(text, [](wchar_t ch) { return ch < 32 || ch == 127; }))
        return {};
    if (text.front() == '#') {
        auto heading = HeadingKey(Unescape(text.substr(1)));
        if (!heading.empty())
            return TextLink{LinkKind::heading, std::move(heading)};
        return {};
    }
    if (text.find_first_of(L" \\") == text.npos) {
        for (View prefix : {L"https://", L"http://", L"ftp://", L"www."}) {
            if (!Starts(text, prefix))
                continue;
            const auto host = text.substr(prefix.size());
            if (host.empty() || host.find_first_of(L"/?#:") == 0)
                return {};
            return TextLink{LinkKind::external, (prefix.front() == 'w' ? L"https://" : L"") + std::wstring(text)};
        }
        const bool mail = Starts(text, L"mailto:");
        const auto address = mail ? text.substr(7) : text;
        if (Email(mail ? address.substr(0, address.find('?')) : text) && text.find(L"%0") == text.npos)
            return TextLink{LinkKind::external, L"mailto:" + std::wstring(address)};
    }
    if (Starts(text, L"file:")) {
        text.remove_prefix(5);
        if (text.starts_with(L"///"))
            text.remove_prefix(3);
        if (!Drive(text))
            return {};
    }
    auto decoded = Unescape(text.substr(0, text.find_first_of(L"?#")));
    if (decoded.empty() || decoded.front() == '/' || decoded.front() == '\\' ||
        decoded.find(':', Drive(decoded) ? 2 : 0) != decoded.npos)
        return {};
    std::filesystem::path path(decoded);
    if (!path.is_absolute()) {
        if (!Drive(directory.native()))
            return {};
        path = directory / path;
    }
    return TextLink{LinkKind::file, path.lexically_normal().wstring()};
}

namespace {
constexpr View delimiters = L" \t\r\n<>\"'\x60，。；：！？、（）【】《》“”‘’";

View PlainLink(View token) {
    if (token.find_first_of(L":@./") == token.npos)
        return {};
    for (std::size_t i = 0; i < token.size(); ++i) {
        if (i && (iswalnum(token[i-1]) || token[i-1] == '_'))
            continue;
        if (View(L"hHwWfFmM.").find(token[i]) == token.npos && !Drive(token.substr(i)))
            continue;
        if (Prefix(token.substr(i))) {
            token.remove_prefix(i);
            break;
        }
    }
    while (!token.empty() && View(L"([{").find(token.front()) != token.npos)
        token.remove_prefix(1);
    int round = 0, square = 0, curly = 0;
    for (auto c : token) {
        round += (c == '(') - (c == ')');
        square += (c == '[') - (c == ']');
        curly += (c == '{') - (c == '}');
    }
    while (!token.empty()) {
        const auto ch = token.back();
        if (View(L".,;:!?").find(ch) != token.npos || (ch == ')' && round++ < 0) ||
            (ch == ']' && square++ < 0) || (ch == '}' && curly++ < 0))
            token.remove_suffix(1);
        else
            break;
    }
    return Prefix(token) || Email(token) ? token : View{};
}
}

std::vector<LinkRange> LinkRanges(View line) {
    std::vector<LinkRange> ranges;
    if (line.find_first_of(L":@./[") == line.npos)
        return ranges;
    std::size_t cursor = 0;
    auto plain = [&](std::size_t until) {
        const auto segment = line.substr(0, until);
        while (cursor < until) {
            cursor = segment.find_first_not_of(delimiters, cursor);
            if (cursor == line.npos)
                break;
            const auto end = std::min(segment.find_first_of(delimiters, cursor), until);
            const auto token = PlainLink(line.substr(cursor, end - cursor));
            if (!token.empty()) {
                const auto start = static_cast<std::size_t>(token.data() - line.data());
                ranges.push_back({start, start + token.size(), token});
            }
            cursor = end;
        }
    };
    // Parse inline Markdown once, tokenizing only the intervening plain text.
    for (std::size_t p = 0; p < line.size();) {
        const auto mid = line.find(L"](", p);
        if (mid == line.npos)
            break;
        const auto label = line.substr(p, mid - p).rfind('[');
        if (label == line.npos) {
            p = mid + 2;
            continue;
        }
        const auto startLabel = p + label;
        p = mid + 2;
        auto start = line.find_first_not_of(L" \t", p);
        if (start == line.npos)
            break;
        const bool angle = line[start] == '<';
        start += angle;
        unsigned depth = 0;
        auto end = start;
        for (; end < line.size(); ++end) {
            const auto ch = line[end];
            if (angle) {
                if (ch == '>') break;
            } else if (ch == '(') {
                ++depth;
            } else if (ch == ')') {
                if (!depth) break;
                --depth;
            } else if (iswspace(ch)) {
                break;
            }
        }
        const auto close = line.find(')', end);
        if (close == line.npos)
            break;
        plain(startLabel);
        const auto target = line.substr(start, end - start);
        if (!target.empty()) {
            if (startLabel + 1 < mid)
                ranges.push_back({startLabel + 1, mid, target});
            ranges.push_back({start, end, target});
        }
        p = cursor = close + 1;
    }
    plain(line.size());
    return ranges;
}

View LinkAt(View line, std::size_t at) {
    for (const auto& range : LinkRanges(line))
        if (range.first <= at && at < range.end)
            return range.target;
    return {};
}

std::wstring HeadingKey(View value) {
    std::wstring key;
    for (const auto c : value) {
        if (iswspace(c)) {
            if (!key.empty() && key.back() != '-')
                key += '-';
        } else if (iswalnum(c) || c >= 128 || c == '-' || c == '_') {
            key += static_cast<wchar_t>(towlower(c));
        }
    }
    while (!key.empty() && key.back() == '-')
        key.pop_back();
    return key;
}
