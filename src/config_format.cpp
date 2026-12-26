#include "layout_format.h"

#include <vector>

namespace layout {
namespace {
constexpr View horizontal = " \t";

View Left(View s) {
    const auto pos = s.find_first_not_of(horizontal);
    return pos == s.npos ? View{} : s.substr(pos);
}

View Right(View s) {
    return s.substr(0, s.find_last_not_of(horizontal) + 1);
}

struct Lines {
    View rest;
    View Take() {
        const auto end = rest.find_first_of("\r\n");
        const auto line = rest.substr(0, end);
        rest.remove_prefix(line.size());
        return line;
    }
    View Ending() {
        const auto eol = rest.substr(0, rest.starts_with("\r\n") ? 2 : 1);
        rest.remove_prefix(eol.size());
        return eol;
    }
};

void Ini(Output& out, View text) {
    // The first separator belongs to the assignment. Everything after it
    // may be a URL, command, quoted value or dialect-specific comment.
    bool continuation = false;
    auto keyColumn = View::npos;
    Lines lines{text};
    while (!lines.rest.empty()) {
        const auto line = lines.Take();
        const auto body = Left(line);
        const auto sep = body.find_first_of("=:");
        const bool comment = body.starts_with('#') || body.starts_with(';');
        const auto column = line.size() - body.size();
        if (body.starts_with('[') && !continuation)
            keyColumn = View::npos;
        if (continuation || column > keyColumn || comment || body.starts_with('[') || !sep || sep == body.npos ||
            body.substr(0, sep).find_first_of("\"'\\") != body.npos) {
            out.Put(line);
        } else {
            keyColumn = column;
            out.Put(Right(line.substr(0, column + sep)));
            out.Put(body[sep] == '=' ? " =" : ":");
            const auto value = Left(body.substr(sep + 1));
            if (!value.empty()) {
                out.Put(" ");
                out.Put(value);
            }
        }
        continuation = !comment && Right(line).ends_with('\\');
        out.Put(lines.Ending());
    }
}

// YAML indentation denotes structure. Only rebase an unambiguous block
// outline. A compact "- key:" creates an extra level two columns in.
struct Outline {
    struct Level { std::size_t column, target; };
    std::vector<Level> levels;
    std::size_t Column(std::size_t column, int width) {
        while (!levels.empty() && levels.back().column > column)
            levels.pop_back();
        if (levels.empty() || levels.back().column != column) {
            if (levels.size() == maxDepth) throw Invalid{};
            levels.push_back({column, levels.empty() ? column : levels.back().target + width});
        }
        return levels.back().target;
    }
    void ListItem(std::size_t column, std::size_t target) {
        if (levels.size() == maxDepth) throw Invalid{};
        levels.push_back({column, target});
    }
};

bool Indicator(View s, char c) {
    return s.starts_with(c) && (s.size() == 1 || horizontal.find(s[1]) != s.npos);
}

// YAML plain scalars may contain commas, #, apostrophes and colons.
// Rewrite only actual separators, not a URL, timestamp or "a:b" scalar.
struct Flow {
    bool yaml;
    std::vector<char> closing;
    char quoted = 0;
    bool triple = false;

    std::size_t StringEnd(View line, std::size_t i) {
        while (i < line.size()) {
            if (quoted == '"' && line[i] == '\\') {
                i += 2;
            } else if (line[i] != quoted) {
                ++i;
            } else if (triple) {
                const auto end = line.find_first_not_of(quoted, i);
                const auto count = (end == line.npos ? line.size() : end) - i;
                i += count;
                if (count < 3) continue;
                if (count > 5) throw Invalid{};
                quoted = 0;
                return i;
            } else if (yaml && quoted == '\'' && i + 1 < line.size() && line[i+1] == '\'') {
                i += 2;
            } else {
                quoted = 0;
                return i + 1;
            }
        }
        if (!yaml && !triple)
            throw Invalid{};
        return line.size();
    }

    bool Write(Output& out, View s) {
        std::size_t start = 0, i = 0;
        bool block = false, valueStart = true, quotedKey = false;
        if (quoted) {
            i = StringEnd(s, 0);
            valueStart = false;
        }
        while (i < s.size()) {
            const auto c = s[i];
            if (c == '#' && (!yaml || i == 0 || horizontal.find(s[i-1]) != s.npos))
                break;
            if (horizontal.find(c) != s.npos) {
                ++i;
                continue;
            }
            if ((c == '"' || c == '\'') && (!yaml || valueStart)) {
                quoted = c;
                triple = !yaml && i + 2 < s.size() && s[i+1] == c && s[i+2] == c;
                i = StringEnd(s, i + (triple ? 3 : 1));
                quotedKey = true;
                valueStart = false;
                continue;
            }
            if ((c == '[' || c == '{') && (!yaml || valueStart)) {
                if (closing.size() == maxDepth) throw Invalid{};
                closing.push_back(c == '[' ? ']' : '}');
                valueStart = true;
            } else if ((c == ']' || c == '}') && (!yaml || !closing.empty())) {
                if (closing.empty() || c != closing.back()) throw Invalid{};
                closing.pop_back();
                valueStart = false;
            } else if ((c == ',' && !closing.empty()) || (!yaml && c == '=') ||
                       (yaml && c == ':' && (Indicator(s.substr(i), ':') || (quotedKey && !closing.empty())))) {
                out.Put(Right(s.substr(start, i - start)));
                out.Put(c == '=' ? " =" : c == ':' ? ":" : ",");
                const auto rest = Left(s.substr(i + 1));
                if (!rest.empty() && (c != ',' || (rest.front() != ']' && rest.front() != '}')))
                    out.Put(" ");
                start = i = s.size() - rest.size();
                valueStart = true;
                quotedKey = false;
                continue;
            } else if (yaml && valueStart && closing.empty() && (c == '|' || c == '>')) {
                block = true;
                break;
            } else if (yaml && valueStart && (c == '&' || c == '!')) {
                const auto end = s.find_first_of(horizontal, i);
                if (end == s.npos) break;
                i = end;
                continue;
            } else {
                valueStart = false;
            }
            quotedKey = false;
            ++i;
        }
        out.Put(s.substr(start));
        return block;
    }
};
}

void Config(Output& out, View text, Language language) {
    if (language == Language::ini)
        return Ini(out, text);
    const bool yaml = language == Language::yaml;
    // Scalar indentation and folded whitespace must survive literally.
    const bool reindent = yaml && text.find_first_of("|>\t") == text.npos;
    Flow flow{yaml, {}};
    Outline outline;
    Lines lines{text};
    std::size_t blockColumn = View::npos;
    while (!lines.rest.empty()) {
        out.Check();
        const auto line = lines.Take();
        const auto ending = lines.Ending();
        auto body = Left(line);
        const auto column = line.size() - body.size();
        if (body.empty() || column > blockColumn) {
            out.Put(line);
            out.Put(ending);
            continue;
        }
        blockColumn = View::npos;
        if (flow.quoted) {
            flow.Write(out, line);
        } else if (yaml && (body.starts_with('#') || body.starts_with('%') ||
                   Indicator(body, '?') || body == "---" || body == "...")) {
            out.Put(line);
        } else if (!yaml && flow.closing.empty() && body.starts_with('[')) {
            // A TOML table (including [[array.of.tables]]) is not an array value.
            out.Put(body);
        } else {
            auto base = column;
            auto target = column;
            if (reindent && flow.closing.empty())
                target = outline.Column(column, out.Width());
            else if (!yaml) {
                const auto close = body.starts_with(']') || body.starts_with('}');
                target = (flow.closing.size() - (close && !flow.closing.empty())) * out.Width();
            }
            out.Pad(target);
            while (yaml && flow.closing.empty() && Indicator(body, '-')) {
                const auto rest = Left(body.substr(1));
                if (rest.empty() || rest.starts_with('#'))
                    break;
                if (!rest.starts_with('|') && !rest.starts_with('>'))
                    base += body.size() - rest.size();
                if (reindent) {
                    target += 2;
                    outline.ListItem(base, target);
                    out.Put("- ");
                } else {
                    out.Put(body.substr(0, body.size() - rest.size()));
                }
                body = rest;
            }
            if (flow.Write(out, body))
                blockColumn = base;
        }
        out.Put(ending);
    }
    if (flow.quoted || !flow.closing.empty())
        throw Invalid{};
}
}
