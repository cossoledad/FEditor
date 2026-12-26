#include "layout_format.h"

#include <vector>

namespace layout {
namespace {
bool Block(View name) {
    return OneOf(name, {"html","head","body","title","base","meta","link","script","style","noscript",
        "main","header","footer","article","aside","section","address","nav","div","p","pre","blockquote",
        "h1","h2","h3","h4","h5","h6","hr","ul","ol","li","dl","dt","dd","menu","form","fieldset",
        "legend","table","caption","thead","tbody","tfoot","tr","th","td","colgroup","col","figure",
        "figcaption","details","summary","dialog","option","optgroup","template"});
}

bool VoidElement(View name) {
    return OneOf(name, {"area","base","br","col","embed","hr","img","input","link","meta","param","source","track","wbr"});
}

bool OptionalEnd(View name) {
    return OneOf(name, {"html","head","body","p","li","dt","dd","tr","th","td","thead","tbody","tfoot","option","optgroup"});
}

bool SameName(View a, View b) {
    return std::ranges::equal(a, b, {}, Lower, Lower);
}

std::size_t TagEnd(View s, std::size_t i) {
    while (i < s.size()) {
        if (s[i] == '"' || s[i] == '\'')
            i = Quoted(s, i, false);
        else if (s[i++] == '>')
            return i;
    }
    throw Invalid{};
}

std::size_t RawEnd(View s, std::size_t i, View name) {
    while ((i = s.find("</", i)) != s.npos) {
        i += 2;
        if (SameName(s.substr(i, name.size()), name) && i + name.size() < s.size() &&
            View(" \r\n\t>").find(s[i + name.size()]) != s.npos)
            return TagEnd(s, i + name.size());
    }
    throw Invalid{};
}
}

void Html(Output& out, View text) {
    // Break only between structural elements. Preserve text nodes and
    // whitespace adjacent to inline elements, including adjacent links.
    std::vector<View> parents;
    std::size_t copied = 0;
    bool previousBlock = false, opening = false;
    for (auto pos = text.find('<'); pos != text.npos;) {
        out.Check();
        const auto tail = text.substr(pos);
        const bool comment = tail.starts_with("<!--");
        const bool declaration = tail.starts_with("<!") || tail.starts_with("<?");
        const bool closing = tail.starts_with("</");
        const auto start = closing ? 2u : 1u;
        if (tail.size() <= start || (!declaration && (Lower(tail[start]) < 'a' || Lower(tail[start]) > 'z'))) {
            pos = text.find('<', pos + 1);
            continue;
        }
        const auto sep = tail.find_first_of(" \t\r\n\f/>", start);
        if (sep == tail.npos)
            throw Invalid{};
        const auto name = tail.substr(start, sep - start);
        auto end = comment ? Until(tail, 4, "-->") : TagEnd(tail, start);
        const auto block = declaration || Block(name);
        bool push = !declaration && !closing && !VoidElement(name) && !tail.substr(0, end).ends_with("/>");
        if (push && OneOf(name, {"pre","script","style","textarea","title","xmp","svg","math"})) {
            end = RawEnd(tail, end, name);
            push = false;
        }
        if (closing) {
            while (!parents.empty() && !SameName(name, parents.back()) && OptionalEnd(parents.back()))
                parents.pop_back();
            if (parents.empty() || !SameName(name, parents.back()))
                throw Invalid{};
            parents.pop_back();
        } else if (!declaration && !parents.empty() && OptionalEnd(parents.back()) &&
                   (SameName(name, parents.back()) || (Is(parents.back(), "head") && Is(name, "body")) ||
                    (Is(parents.back(), "p") && block))) {
            parents.pop_back();
        }
        const auto gap = text.substr(copied, pos - copied);
        if (block && previousBlock && Trim(gap).empty() && !(closing && opening))
            out.Line(parents.size());
        else if (copied || !Trim(gap).empty())
            out.Put(gap);
        out.Put(tail.substr(0, end));
        if (push) {
            if (parents.size() >= maxDepth)
                throw Invalid{};
            parents.push_back(name);
        }
        previousBlock = block;
        opening = push;
        copied = pos + end;
        pos = text.find('<', copied);
    }
    if (std::ranges::any_of(parents, [](View name) { return !OptionalEnd(name); }))
        throw Invalid{};
    out.Put(text.substr(copied));
}

void Css(Output& out, View text) {
    unsigned depth = 0;
    std::vector<char> stack;
    auto colon = text.npos;
    std::size_t start = 0;
    const auto statement = [&](std::size_t end, bool semicolon) {
        const auto value = Trim(text.substr(start, end - start));
        if (value.empty() && !semicolon)
            return;
        out.Line(depth);
        if (depth && colon < end && !value.starts_with('@')) {
            const auto key = Trim(text.substr(start, colon - start));
            out.Put(key);
            out.Put(":");
            const auto raw = text.substr(colon + 1, end - colon - 1);
            // Custom properties contain arbitrary token streams. Their
            // leading/trailing spaces can be significant after substitution.
            if (key.starts_with("--")) {
                out.Put(raw);
                if (!semicolon)
                    out.Put(";");
            } else if (!Trim(raw).empty()) {
                out.Put(" ");
                out.Put(Trim(raw));
            }
        } else {
            out.Put(value);
        }
        if (semicolon)
            out.Put(";");
    };
    for (std::size_t i = 0; i < text.size();) {
        if (!(i & 65535))
            out.Check();
        const auto c = text[i];
        if (c == '\\') {
            if (++i == text.size()) throw Invalid{};
        } else if (c == '\'' || c == '"') {
            i = Quoted(text, i, true);
            continue;
        } else if (text.substr(i, 2) == "/*") {
            const auto end = Until(text, i + 2, "*/");
            if (stack.empty() && Trim(text.substr(start, i - start)).empty()) {
                out.Line(depth);
                out.Put(text.substr(i, end - i));
                start = end;
            }
            i = end;
            continue;
        } else if (c == '(' || c == '[' || (c == '{' && !stack.empty())) {
            if (stack.size() >= maxDepth) throw Invalid{};
            stack.push_back(c == '(' ? ')' : c == '[' ? ']' : '}');
        } else if (c == ')' || c == ']' || (c == '}' && !stack.empty())) {
            if (stack.empty() || c != stack.back()) throw Invalid{};
            stack.pop_back();
        } else if (stack.empty()) {
            if (c == ':' && colon == text.npos)
                colon = i;
            if (c == '{') {
                const auto selector = Trim(text.substr(start, i - start));
                if (colon < i && selector.starts_with("--")) {
                    stack.push_back('}');
                    ++i;
                    continue;
                }
                if (selector.empty() || depth == maxDepth) throw Invalid{};
                out.Line(depth++);
                // Selector commas inside :is(), strings or attributes are
                // literal. Only separate top-level selector groups.
                std::size_t part = 0;
                unsigned nested = 0;
                for (std::size_t n = 0; n < selector.size(); ++n) {
                    const auto ch = selector[n];
                    if (ch == '\\') ++n;
                    else if (ch == '\'' || ch == '"') n = Quoted(selector, n, true) - 1;
                    else if (selector.substr(n, 2) == "/*") n = Until(selector, n + 2, "*/") - 1;
                    else if (ch == '(' || ch == '[') ++nested;
                    else if (ch == ')' || ch == ']') --nested;
                    else if (ch == ',' && !nested) {
                        out.Put(Trim(selector.substr(part, n - part)));
                        out.Put(", ");
                        part = n + 1;
                    }
                }
                out.Put(Trim(selector.substr(part)));
                out.Put(" {");
            } else if (c == ';') {
                statement(i, true);
            } else if (c == '}') {
                if (!depth) throw Invalid{};
                statement(i, false);
                out.Line(--depth);
                out.Put("}");
            } else {
                ++i;
                continue;
            }
            start = i + 1;
            colon = text.npos;
        }
        ++i;
    }
    if (depth || !stack.empty())
        throw Invalid{};
    statement(text.size(), false);
    if (text.ends_with('\n') || text.ends_with('\r'))
        out.Line(0);
}
}
