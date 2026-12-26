#include "language_detection.h"

#include <algorithm>
#include <cwctype>

Language DetectLanguage(const std::filesystem::path& path) {
    auto ext = path.extension().wstring();
    std::ranges::transform(ext, ext.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    if (ext == L".md" || ext == L".markdown" || ext == L".mdown" || ext == L".mkd" || ext == L".mkdn")
        return Language::markdown;
    if (ext == L".ts" || ext == L".tsx" || ext == L".mts" || ext == L".cts") return Language::typeScript;
    if (ext == L".cs" || ext == L".csx") return Language::cSharp;
    if (ext == L".go") return Language::go;
    if (ext == L".rs") return Language::rust;
    if (ext == L".css") return Language::css;
    if (ext == L".yaml" || ext == L".yml") return Language::yaml;
    if (ext == L".toml") return Language::toml;
    if (ext == L".ini" || ext == L".properties" || path.filename() == L".editorconfig") return Language::ini;
    if (ext == L".c") return Language::c;
    if (ext == L".cpp" || ext == L".cxx" || ext == L".cc" || ext == L".h" || ext == L".hpp" ||
        ext == L".hxx" || ext == L".hh" || ext == L".ixx") return Language::cpp;
    if (ext == L".js" || ext == L".mjs" || ext == L".cjs" || ext == L".jsx") return Language::javascript;
    if (ext == L".py" || ext == L".pyw" || ext == L".pyi") return Language::python;
    if (ext == L".sh" || ext == L".bash" || path.filename() == L".bashrc") return Language::bash;
    if (ext == L".json") return Language::json;
    if (ext == L".html" || ext == L".htm" || ext == L".xhtml") return Language::html;
    if (ext == L".sql") return Language::sql;
    if (ext == L".java") return Language::java;
    if (ext == L".vb" || ext == L".bas" || ext == L".cls" || ext == L".frm" || ext == L".vba") return Language::visualBasic;
    if (ext == L".ps1" || ext == L".psm1" || ext == L".psd1") return Language::powerShell;
    if (ext == L".xml" || ext == L".xsd" || ext == L".xsl" || ext == L".svg" ||
        ext == L".csproj" || ext == L".vcxproj" || ext == L".props") return Language::xml;
    return Language::plain;
}

namespace {
std::string_view TrimStart(std::string_view text) {
    const auto start = text.find_first_not_of(" \t\r\n");
    return start == text.npos ? std::string_view{} : text.substr(start);
}

bool Has(std::string_view text, std::string_view pattern) {
    return text.find(pattern) != text.npos;
}

char AsciiLower(char ch) {
    return ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch;
}

bool StartsWithIgnoreCase(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() &&
        std::ranges::equal(text.substr(0, prefix.size()), prefix, {}, AsciiLower, std::identity{});
}

bool ContainsIgnoreCase(std::string_view text, std::string_view expected) {
    return !std::ranges::search(text, expected, {}, AsciiLower, std::identity{}).empty();
}

bool StartsTag(std::string_view text, std::string_view name) {
    return StartsWithIgnoreCase(text, name) && text.size() > name.size() &&
           std::string_view(" />\t\r\n").find(text[name.size()]) != text.npos;
}

Language Markup(std::string_view text) {
    while (text.starts_with("<!--")) {
        const auto close = text.find("-->", 4);
        if (close == text.npos)
            return Language::xml;
        text = TrimStart(text.substr(close + 3));
    }
    if (StartsWithIgnoreCase(text, "<!doctype html") || StartsTag(text, "<html"))
        return Language::html;
    if (StartsTag(text, "<?xml") || text.starts_with("<!DOCTYPE ") || text.starts_with("<![CDATA["))
        return Language::xml;
    if (text.size() < 3 || text.front() != '<')
        return Language::plain;
    const auto first = static_cast<unsigned char>(AsciiLower(text[1]));
    if ((first < 'a' || first > 'z') && first != '_' && first != ':' && first < 128)
        return Language::plain;
    const auto end = text.find('>');
    if (end == text.npos)
        return Language::plain;
    for (const auto tag : {"<div", "<body", "<head", "<section", "<article", "<p", "<span",
                           "<script", "<style", "<form", "<h1", "<ul", "<img", "<a", "<table",
                           "<main", "<footer", "<header", "<nav", "<aside", "<ol", "<pre", "<button"})
        if (StartsTag(text, tag))
            return Language::html;
    const auto nameEnd = text.find_first_of(" \t\r\n>");
    const auto name = text.substr(1, nameEnd - 1);
    const bool opening = nameEnd == end && name.find_first_of("/@") == name.npos &&
                         TrimStart(text.substr(end + 1)).empty();
    if (opening || text[end - 1] == '/' || Has(text, "</") || Has(text.substr(0, end), "=\"") ||
        Has(text.substr(0, end), "='") || TrimStart(text.substr(end + 1)).starts_with('<'))
        return Language::xml;
    return Language::plain;
}

bool TableSeparator(std::string_view line) {
    return Has(line, "|") && Has(line, "---") && line.find_first_not_of("-:| \t") == line.npos;
}

bool MarkdownLink(std::string_view line) {
    const auto start = line.find('[');
    if (start == line.npos)
        return false;
    const auto mid = line.find("](", start + 1);
    return mid != line.npos && line.find(')', mid + 2) != line.npos;
}
}

Language GuessLanguage(std::string_view text, bool* preview) {
    if (preview)
        *preview = false;
    text = TrimStart(text);
    if (text.starts_with("\xef\xbb\xbf"))
        text = TrimStart(text.substr(3));
    if (text.empty())
        return Language::plain;
    if (text.starts_with("#!")) {
        const auto firstLine = text.substr(0, text.find_first_of("\r\n"));
        if (Has(firstLine, "python")) return Language::python;
        if (Has(firstLine, "bash") || firstLine.ends_with("/sh") || firstLine.ends_with(" sh"))
            return Language::bash;
        if (firstLine.ends_with("/node") || firstLine.ends_with(" node")) return Language::javascript;
        if (firstLine.ends_with("/pwsh") || firstLine.ends_with(" pwsh")) return Language::powerShell;
    }
    if (text.starts_with('<')) {
        const auto markup = Markup(text);
        if (markup != Language::plain)
            return markup;
    }
    if (text.front() == '{') {
        const auto content = TrimStart(text.substr(1));
        if (content.starts_with('}') || (content.starts_with('"') && Has(content, ":")))
            return Language::json;
    }
    if (text.starts_with("[[") && Has(text, "]]") && Has(text, "=") && text.size() > 2 &&
        ((text[2] >= 'a' && text[2] <= 'z') || (text[2] >= 'A' && text[2] <= 'Z')))
        return Language::toml;
    if (text.front() == '[' && !MarkdownLink(text.substr(0, text.find_first_of("\r\n")))) {
        const auto content = TrimStart(text.substr(1));
        if (content.starts_with(']') || content.starts_with('"') || content.starts_with('{') ||
            content.starts_with('[') || content.starts_with("true") || content.starts_with("false") ||
            content.starts_with("null"))
            return Language::json;
        // A timestamp or a thread ID at the start of a log is not an array.
        auto number = content;
        if (number.starts_with('-'))
            number.remove_prefix(1);
        if (!number.empty() && number.front() >= '0' && number.front() <= '9') {
            const auto next = number.find_first_not_of("0123456789");
            if (next == number.npos || number[next] == '.' || number[next] == 'e' || number[next] == 'E')
                return Language::json;
            const auto tail = TrimStart(number.substr(next));
            if (tail.starts_with(',') || (tail.starts_with(']') && TrimStart(tail.substr(1)).empty()))
                return Language::json;
        }
    }

    bool section = false;
    unsigned assignments = 0;
    bool tomlValue = false;
    unsigned yamlKeys = 0;
    bool cHeader = false;
    bool cStyleFunction = false;
    bool markdown = false;
    bool heading = false, body = false;
    unsigned bullets = 0;
    bool cpp = false;
    bool sawSelect = false;
    bool python = false;
    bool javascript = false;
    while (!text.empty()) {
        const auto end = text.find_first_of("\r\n");
        const auto line = TrimStart(text.substr(0, end));
        // Fenced snippets must not determine the language of their container.
        if (line.starts_with("```") || line.starts_with("~~~") || TableSeparator(line)) {
            if (preview)
                *preview = true;
            return Language::markdown;
        }
        if (heading && !line.empty() && !line.starts_with('#'))
            body = true;
        if (line.starts_with('#')) {
            const auto hashes = line.find_first_not_of('#');
            if (hashes <= 6 && (line[hashes] == ' ' || line[hashes] == '\t') &&
                !TrimStart(line.substr(hashes)).empty())
                heading = true;
        }
        if (line.starts_with("- ") || line.starts_with("* ") || line.starts_with("+ "))
            ++bullets;
        if (MarkdownLink(line) || line.starts_with("> ") || line.starts_with("- [ ] ") ||
            line.starts_with("- [x] ") || (line.starts_with("**") && line.find("**", 2) != line.npos))
            markdown = true;
        if (line.starts_with("using System;") || line.starts_with("using System.") ||
            line.starts_with("Console.WriteLine(") || line.starts_with("public static void Main("))
            return Language::cSharp;
        if (line.starts_with("fn main(") || line.starts_with("pub fn ") || line.starts_with("use std::") ||
            (line.starts_with("impl ") && Has(line, " for ")))
            return Language::rust;
        if (line == "package main" ||
            (line.starts_with("func ") && Has(line, "(") && Has(line, "{")))
            return Language::go;
        if (line.starts_with("export interface ") || line.starts_with("export type ") ||
            (line.starts_with("interface ") && Has(line, "{") && Has(text, ":")) ||
            ((line.starts_with("const ") || line.starts_with("let ")) && line.find(':') < line.find('=') && Has(line, "=")))
            return Language::typeScript;
        if (line.starts_with("@media ") || line.starts_with("@font-face ") || line.starts_with("@keyframes "))
            return Language::css;
        const auto brace = line.find('{');
        if (brace && brace != line.npos && !heading && !markdown) {
            const auto selector = line.substr(0, brace);
            const auto declaration = TrimStart(text.substr(brace + 1));
            const auto split = declaration.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_ ");
            if (selector.find_first_of("=();") == selector.npos && split && split != declaration.npos &&
                declaration[split] == ':' && (Has(declaration, ";") || Has(declaration, "}")))
                return Language::css;
        }
        if (line.starts_with("[") && line.ends_with("]") && !Has(line, "]("))
            section = true;
        const auto assign = line.find('=');
        if (assign && assign != line.npos && !line.ends_with(';') && !line.substr(assign + 1).starts_with('=')) {
            const auto key = line.substr(0, line.substr(0, assign).find_last_not_of(" \t") + 1);
            const auto value = TrimStart(line.substr(assign + 1));
            if (key.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") == key.npos) {
                tomlValue |= value.starts_with('"') || value.starts_with('[') || value.starts_with('\'');
                ++assignments;
                if (section)
                    return tomlValue ? Language::toml : Language::ini;
            }
        }
        const auto colon = line.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-");
        if (colon && colon != line.npos && line[colon] == ':' &&
            (colon + 1 == line.size() || line[colon + 1] == ' ') && !line.ends_with(';'))
            ++yamlKeys;
        if (line.starts_with("import java.") || line.starts_with("import javax.") ||
            (line.starts_with("package ") && line.ends_with(';')) ||
            line.starts_with("public static void main(") || line.starts_with("public class ") ||
            line.starts_with("public final class "))
            return Language::java;
        if (StartsWithIgnoreCase(line, "option explicit") || StartsWithIgnoreCase(line, "option strict ") ||
            StartsWithIgnoreCase(line, "end sub") || StartsWithIgnoreCase(line, "end function"))
            return Language::visualBasic;
        if (StartsWithIgnoreCase(line, "#requires ") || StartsWithIgnoreCase(line, "[cmdletbinding(") ||
            StartsWithIgnoreCase(line, "param(") || StartsWithIgnoreCase(line, "write-host ") ||
            StartsWithIgnoreCase(line, "get-childitem ") || StartsWithIgnoreCase(line, "get-content "))
            return Language::powerShell;
        sawSelect |= StartsWithIgnoreCase(line, "select ") || (line.size() == 6 && StartsWithIgnoreCase(line, "select"));
        if ((StartsWithIgnoreCase(line, "with ") && ContainsIgnoreCase(line, " as (") && ContainsIgnoreCase(text, "select ")) ||
            (StartsWithIgnoreCase(line, "select ") && line.size() > 7 && line[7] >= '0' && line[7] <= '9') ||
            (sawSelect && StartsWithIgnoreCase(line, "from ")) || StartsWithIgnoreCase(line, "delete from ") ||
            (StartsWithIgnoreCase(line, "update ") && ContainsIgnoreCase(line, " set ")) ||
            StartsWithIgnoreCase(line, "create table ") || StartsWithIgnoreCase(line, "insert into ") ||
            (StartsWithIgnoreCase(line, "select ") && (line.ends_with(';') || ContainsIgnoreCase(line, " from "))))
            return Language::sql;
        if (line.starts_with("#include")) {
            const auto header = TrimStart(line.substr(8));
            const auto endHeader = header.find('>');
            if (header.starts_with('"') && header.find('"', 1) != header.npos)
                cHeader = true;
            if (header.starts_with('<') && endHeader != header.npos) {
                cHeader = true;
                cpp |= !header.substr(0, endHeader).ends_with(".h");
            }
        }
        if ((line.starts_with("int ") || line.starts_with("void ") || line.starts_with("bool ") ||
             line.starts_with("double ") || line.starts_with("auto ")) &&
            Has(line, "(") && Has(line, ")") && Has(line, "{"))
            cStyleFunction = true;
        cpp |= line.starts_with("namespace ") || line.starts_with("template<") ||
               line.starts_with("template <") || line.starts_with("using namespace ") ||
               line.starts_with("std::") || (Has(line, "std::") && Has(line, ";"));
        const auto last = line.find_last_not_of(" \t");
        python |= line.starts_with("print(") || line.starts_with("if __name__ ==") ||
                  (line.starts_with("from ") && Has(line, " import "));
        python |= (line.starts_with("def ") || line.starts_with("async def ") || line.starts_with("class ")) &&
                  last != line.npos && line[last] == ':' && !Has(line, "{");
        javascript |= ((line.starts_with("function ") || line.starts_with("async function ")) && Has(line, "(")) ||
                      ((line.starts_with("const ") || line.starts_with("let ") || line.starts_with("var ")) &&
                       (Has(line, "=>") || Has(line, "require("))) ||
                      line.starts_with("console.log(") || line.starts_with("export default ");
        if (end == text.npos)
            break;
        text = text.substr(end + 1);
    }
    if (cpp) return Language::cpp;
    if (cHeader) return Language::c;
    if (cStyleFunction) return Language::cpp;
    if (python) return Language::python;
    if (javascript) return Language::javascript;
    if (!heading && !markdown) {
        if (yamlKeys >= 2) return Language::yaml;
        if (assignments >= 2) return tomlValue ? Language::toml : Language::ini;
    }
    if (heading || markdown || bullets >= 2) {
        if (preview)
            *preview = markdown || body;
        return Language::markdown;
    }
    return Language::plain;
}
