#include "search_pattern.h"

#include <regex>

namespace {
constexpr std::wstring_view regexSpecial = LR"(\.^$|()[]{}*+?)";
constexpr std::wstring_view wildcardSpecial = LR"(\*?[])";

void AppendLiteral(std::wstring& regex, wchar_t ch) {
    if (regexSpecial.find(ch) != regexSpecial.npos)
        regex += L'\\';
    regex += ch;
}

bool AppendClass(std::wstring& regex, std::wstring_view& remaining) {
    regex += L'[';
    if (!remaining.empty() && (remaining.front() == L'!' || remaining.front() == L'^')) {
        regex += L'^';
        remaining.remove_prefix(1);
    }
    bool hasMember = false;
    while (!remaining.empty()) {
        auto ch = remaining.front();
        remaining.remove_prefix(1);
        if (ch == L']') {
            regex += ch;
            return hasMember;
        }
        if (ch == L'\\' && !remaining.empty() &&
            (wildcardSpecial.find(remaining.front()) != wildcardSpecial.npos || remaining.front() == L'-')) {
            regex += L'\\';
            ch = remaining.front();
            remaining.remove_prefix(1);
        } else if (ch == L'[' || ch == L'\\' || ch == L'^') {
            regex += L'\\';
        }
        regex += ch;
        hasMember = true;
    }
    return false;
}

std::optional<std::wstring> WildcardExpression(std::wstring_view input, bool utf8Regex) {
    if (input.find_first_not_of(L'*') == input.npos)
        return input.empty() ? L"" : L".+";
    std::wstring regex;
    while (!input.empty()) {
        const auto ch = input.front();
        input.remove_prefix(1);
        switch (ch) {
        case L'*':
            while (input.starts_with(L'*'))
                input.remove_prefix(1);
            regex += L".*";
            break;
        case L'?':
            // Scintilla's Windows regex iterator yields UTF-16 code units.
            regex += utf8Regex ? LR"([^\r\n])" :
                LR"((?:[\uD800-\uDBFF][\uDC00-\uDFFF]|[^\uD800-\uDFFF\r\n]))";
            break;
        case L'[':
            if (utf8Regex)
                regex += LR"((?=[^\r\n]))";
            if (!AppendClass(regex, input))
                return std::nullopt;
            break;
        case L'\\':
            if (!input.empty() && wildcardSpecial.find(input.front()) != wildcardSpecial.npos) {
                AppendLiteral(regex, input.front());
                input.remove_prefix(1);
                break;
            }
            [[fallthrough]];
        default:
            AppendLiteral(regex, ch);
            break;
        }
    }
    return regex;
}
}

std::optional<std::wstring> PrepareSearchPattern(SearchMode mode, std::wstring_view input, bool utf8Regex) {
    auto pattern = mode == SearchMode::wildcards ? WildcardExpression(input, utf8Regex) : std::optional(std::wstring(input));
    if (pattern && mode == SearchMode::wildcards && !pattern->empty() && !utf8Regex) {
        try {
            const std::wregex validated(*pattern);
        } catch (const std::regex_error&) {
            return std::nullopt;
        }
    }
    return pattern;
}

std::wstring QuoteSearchSelection(SearchMode mode, std::wstring_view input) {
    const auto special = mode == SearchMode::wildcards ? wildcardSpecial :
                         mode == SearchMode::regex ? regexSpecial : std::wstring_view{};
    std::wstring quoted;
    for (const auto ch : input) {
        if (mode == SearchMode::regex && (ch == L'\r' || ch == L'\n')) {
            quoted += ch == L'\r' ? L"\\r" : L"\\n";
            continue;
        }
        if (special.find(ch) != special.npos)
            quoted += L'\\';
        quoted += ch;
    }
    return quoted;
}

std::wstring NormalizeSearchFieldBreaks(std::wstring_view input, std::wstring_view eol) {
    std::wstring output;
    while (!input.empty()) {
        const auto ch = input.front();
        input.remove_prefix(1);
        if (ch == L'\r' || ch == L'\n') {
            if (ch == L'\r' && input.starts_with(L'\n'))
                input.remove_prefix(1);
            output += eol;
        } else {
            output += ch;
        }
    }
    return output;
}

std::wstring EscapeSearchFieldBreaks(std::wstring_view input, std::wstring_view eol) {
    std::wstring output;
    for (const auto ch : NormalizeSearchFieldBreaks(input, eol)) {
        if (ch == L'\r')
            output += LR"(\r)";
        else if (ch == L'\n')
            output += LR"(\n)";
        else
            output += ch;
    }
    return output;
}

std::wstring EscapeSearchText(std::wstring_view input) {
    std::wstring output;
    for (const auto ch : input) {
        switch (ch) {
        case L'\\': output += L"\\\\"; break;
        case L'\r': output += L"\\r"; break;
        case L'\n': output += L"\\n"; break;
        case L'\t': output += L"\\t"; break;
        default: output += ch;
        }
    }
    return output;
}

std::wstring DecodeSearchEscapes(std::wstring_view input) {
    std::wstring output;
    for (std::size_t i = 0; i < input.size(); ++i) {
        const auto ch = input[i];
        if (ch == L'\\' && i + 1 < input.size()) {
            switch (input[i + 1]) {
            case L'\\': output += L'\\'; ++i; continue;
            case L'r': output += L'\r'; ++i; continue;
            case L'n': output += L'\n'; ++i; continue;
            case L't': output += L'\t'; ++i; continue;
            }
        }
        output += ch;
    }
    return output;
}

std::string ExpandRegexReplacement(std::string_view input,
                                   const std::function<void(unsigned, std::string&)>& appendCapture) {
    std::string output;
    while (!input.empty()) {
        const auto ch = input.front();
        input.remove_prefix(1);
        if ((ch == '\\' || ch == '$') && !input.empty()) {
            const auto next = input.front();
            if (next >= '0' && next <= '9') {
                appendCapture(static_cast<unsigned>(next - '0'), output);
                input.remove_prefix(1);
                continue;
            }
            if (ch == '$' && next == '&') {
                appendCapture(0, output);
                input.remove_prefix(1);
                continue;
            }
            if ((ch == '$' && next == '$') || (ch == '\\' && (next == '\\' || next == '$' ||
                                                            next == 'n' || next == 'r' || next == 't'))) {
                output += next == 'n' ? '\n' : next == 'r' ? '\r' : next == 't' ? '\t' : next;
                input.remove_prefix(1);
                continue;
            }
        }
        output += ch;
    }
    return output;
}
