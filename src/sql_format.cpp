#include "layout_format.h"

#include <vector>

namespace layout {
namespace {
enum class Kind { word, quoted, lineComment, comment, op, punctuation, other };
struct Token {
    View value;
    Kind kind = Kind::other;
};

bool Word(char c) {
    return (c >= '0' && c <= '9') || (Lower(c) >= 'a' && Lower(c) <= 'z') ||
           c == '_' || c == '$' || static_cast<unsigned char>(c) >= 128;
}

Token Next(View text) {
    const auto c = text.front();
    if (text.starts_with("--") || (c == '#' && !text.starts_with("#>")))
        return {text.substr(0, text.find_first_of("\r\n")), Kind::lineComment};
    if (text.starts_with("/*")) {
        unsigned nesting = 1;
        std::size_t i = 2;
        while (nesting) {
            const auto pos = text.find_first_of("*/", i);
            if (pos == text.npos) throw Invalid{};
            const auto pair = text.substr(pos, 2);
            if (pair == "*/") --nesting;
            else if (pair == "/*") ++nesting;
            i = pos + (pair == "*/" || pair == "/*" ? 2 : 1);
        }
        return {text.substr(0, i), Kind::comment};
    }
    if (c == '\'' || c == '"' || c == '`')
        return {text.substr(0, Quoted(text, 0, true, true)), Kind::quoted};
    if (c == '[') {
        auto i = Until(text, 1, "]");
        while (i < text.size() && text[i] == ']')
            i = Until(text, i + 1, "]");
        return {text.substr(0, i), Kind::quoted};
    }
    if (c == '$') {
        std::size_t i = 1;
        while (i < text.size() && Word(text[i]) && text[i] != '$')
            ++i;
        if (i < text.size() && text[i] == '$') {
            const auto delimiter = text.substr(0, i + 1);
            return {text.substr(0, Until(text, i + 1, delimiter)), Kind::quoted};
        }
    }
    if (Word(c)) {
        std::size_t i = 1;
        while (i < text.size() && Word(text[i]))
            ++i;
        return {text.substr(0, i), Kind::word};
    }
    if (View("(),.;").find(c) != text.npos)
        return {text.substr(0, 1), Kind::punctuation};
    // Preserve unknown dialect operators as a single unit, including
    // null-safe comparisons, casts, JSON operators and parameter markers.
    if (View("=<>!~^|&:#?-+*/%").find(c) != text.npos) {
        std::size_t i = 1;
        while (i < text.size() && View("=<>!~^|&:#?-+*/%").find(text[i]) != text.npos &&
               text.substr(i, 2) != "--" && text.substr(i, 2) != "/*")
            ++i;
        const auto op = text.substr(0, i);
        const bool binary = OneOf(op, {"=",">","<","<=>","!=","<>",">=","<=","==",":=","=>","||","&&"});
        return {op, binary ? Kind::op : Kind::other};
    }
    return {text.substr(0, 1)};
}

bool JoinPrefix(View token) {
    return OneOf(token, {"inner","left","right","full","cross","natural","outer"});
}
}

void Sql(Output& out, View text) {
    // Layout clauses, never rewrite identifiers, keyword case, numbers or
    // literal bodies. Ordinary parentheses (functions, IN, window specs)
    // suppress clause breaks, while subqueries get their own indentation.
    struct Scope {
        unsigned depth = 0;
        bool query = true, predicate = false, between = false, columns = false;
    } scope;
    std::vector<Scope> parents;
    Token previous{};
    bool create = false, table = false, lineAfter = false;
    while (!text.empty()) {
        const auto spaces = text.find_first_not_of(space);
        const auto gap = text.substr(0, spaces);
        if (spaces == text.npos) {
            if (gap.find_first_of("\n\r") != gap.npos)
                out.Line(0);
            break;
        }
        text.remove_prefix(spaces);
        const auto token = Next(text);
        const auto value = token.value;
        const auto prev = previous.value;
        bool newline = lineAfter || prev == ";";
        unsigned indent = scope.depth;
        const bool word = token.kind == Kind::word && prev != "." && prev != ":" && prev != "@";
        if (value == ")") {
            if (parents.empty()) throw Invalid{};
            newline |= scope.query || scope.columns;
            scope = parents.back();
            parents.pop_back();
            indent = scope.depth;
        } else if (prev == "(" && word && OneOf(value, {"select","with","values"})) {
            scope.query = true;
            newline = true;
        } else if (scope.columns && (prev == "(" || prev == ",")) {
            newline = true;
        } else if (scope.query && word) {
            const bool joinPart = JoinPrefix(prev) && (Is(value, "join") || Is(value, "outer"));
            const bool clause = OneOf(value, {"select","from","where","group","order","having","limit","offset",
                "union","except","intersect","returning","values","set","join","using","window","fetch","qualify"}) ||
                (JoinPrefix(value) && (text.size() == value.size() || text[value.size()] != '('));
            if (clause && !joinPart) {
                newline = !out.Empty() && !(Is(value, "from") && Is(prev, "delete"));
                scope.predicate = OneOf(value, {"where","having","qualify"});
                scope.between = false;
            } else if (Is(value, "on") && !Is(prev, "distinct")) {
                newline = true;
                scope.predicate = true;
                ++indent;
            } else if (Is(value, "between")) {
                scope.between = true;
            } else if (Is(value, "and") && scope.between) {
                scope.between = false;
            } else if (scope.predicate && OneOf(value, {"and","or"})) {
                newline = true;
                ++indent;
            }
            if (Is(value, "create")) create = true;
            if (create && Is(value, "table")) table = true;
        }
        const bool hadBreak = gap.find_first_of("\r\n") != gap.npos;
        // Keep line-oriented batch separators, comments and adjacent
        // string literals on their own lines when originally separated.
        newline |= hadBreak && (token.kind == Kind::comment || token.kind == Kind::lineComment ||
            previous.kind == Kind::comment || Is(value, "go") || Is(prev, "go") ||
            (token.kind == Kind::quoted && previous.kind == Kind::quoted));
        if (!out.Empty()) {
            if (newline) {
                out.Line(indent);
            } else if (value != "," && value != ";" && value != ")" && prev != "(" &&
                       (!gap.empty() || prev == "," || previous.kind == Kind::op || token.kind == Kind::op ||
                        (value == "*" && Is(prev, "select")) ||
                        (value == "(" && OneOf(prev, {"in","as","exists","values","where","and","or"})))) {
                out.Put(" ");
            }
        }
        out.Put(value);
        if (value == "(") {
            if (parents.size() >= maxDepth) throw Invalid{};
            parents.push_back(scope);
            scope = {scope.depth + 1, false, false, false, table};
            table = false;
        } else if (value == ";") {
            create = table = false;
            scope.predicate = scope.between = false;
        }
        previous = token;
        lineAfter = token.kind == Kind::lineComment;
        text.remove_prefix(value.size());
    }
    if (!parents.empty()) throw Invalid{};
}
}
