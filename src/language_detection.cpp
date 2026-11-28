#include "language_detection.h"

#include <algorithm>
#include <cwctype>

Language DetectLanguage(const std::filesystem::path& path) {
    auto ext = path.extension().wstring();
    std::ranges::transform(ext, ext.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    if (ext == L".c") return Language::c;
    if (ext == L".cpp" || ext == L".cxx" || ext == L".cc" || ext == L".h" || ext == L".hpp" ||
        ext == L".hxx" || ext == L".hh" || ext == L".ixx") return Language::cpp;
    if (ext == L".js" || ext == L".mjs" || ext == L".cjs" || ext == L".jsx") return Language::javascript;
    if (ext == L".py" || ext == L".pyw" || ext == L".pyi") return Language::python;
    if (ext == L".sh" || ext == L".bash" || path.filename() == L".bashrc") return Language::bash;
    if (ext == L".json") return Language::json;
    if (ext == L".xml" || ext == L".xsd" || ext == L".xsl" || ext == L".svg" ||
        ext == L".vcxproj" || ext == L".props") return Language::xml;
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
}

Language GuessLanguage(std::string_view text) {
    text = TrimStart(text);
    if (text.empty())
        return Language::plain;
    if (text.starts_with("#!")) {
        const auto firstLine = text.substr(0, text.find_first_of("\r\n"));
        if (Has(firstLine, "python")) return Language::python;
        if (Has(firstLine, "bash") || firstLine.ends_with("/sh") || firstLine.ends_with(" sh"))
            return Language::bash;
        if (firstLine.ends_with("/node") || firstLine.ends_with(" node")) return Language::javascript;
    }
    if (text.starts_with('<') && (text.starts_with("<?xml ") || text.starts_with("<!DOCTYPE ") ||
        (text.size() > 2 && text[1] != ' ' && Has(text, "</"))))
        return Language::xml;
    if (text.front() == '{') {
        const auto content = TrimStart(text.substr(1));
        if (content.starts_with('}') || (content.starts_with('"') && Has(content, ":")))
            return Language::json;
    }
    if (text.front() == '[') {
        const auto content = TrimStart(text.substr(1));
        if (content.starts_with(']') || content.starts_with('"') || content.starts_with('{') ||
            content.starts_with('[') || content.starts_with("true") || content.starts_with("false") ||
            content.starts_with("null") || content.starts_with('-') ||
            (!content.empty() && content.front() >= '0' && content.front() <= '9'))
            return Language::json;
    }

    bool cHeader = false;
    bool cStyleFunction = false;
    bool cpp = false;
    bool python = false;
    bool javascript = false;
    while (!text.empty()) {
        const auto end = text.find_first_of("\r\n");
        const auto line = TrimStart(text.substr(0, end));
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
    return Language::plain;
}
