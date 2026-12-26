#include "layout_format.h"
#include "localization.h"
#include "scratch_text.h"

namespace layout {
Output::Output(View source, View ending, std::stop_token stop, int width, bool toCopy)
    : source_(source), eol_(ending), stop_(stop), indent_(width >= 1 && width <= 8 ? width : 4),
      limit_(toCopy ? std::min<std::size_t>(INT_MAX, 16 * source.size() + 65536) : 32 * 1024 * 1024) {
    if (toCopy)
        result_.snapshot = std::make_shared<ScratchText>();
    result_.text.reserve(std::min(source.size(), toCopy ? std::size_t{65536} : limit_));
}

void Output::Put(View bytes) {
    if (bytes.empty())
        return;
    Check();
    if (bytes.size() > limit_ - size_)
        throw std::wstring(Tr(L"The formatted document is too large."));
    same_ = same_ && source_.substr(size_, bytes.size()) == bytes;
    size_ += bytes.size();
    if (result_.snapshot && result_.text.size() + bytes.size() >= 65536) {
        result_.snapshot->Append(result_.text);
        result_.text.clear();
        if (bytes.size() >= 65536) {
            result_.snapshot->Append(bytes);
            return;
        }
    }
    result_.text += bytes;
}

void Output::Pad(std::size_t columns) {
    static constexpr View spaces = "                                                                ";
    while (columns) {
        const auto n = std::min(columns, spaces.size());
        Put(spaces.substr(0, n));
        columns -= n;
    }
}

void Output::Line(std::size_t depth) {
    if (depth > maxDepth)
        throw Invalid{};
    if (size_)
        Put(eol_);
    Pad(depth * indent_);
}

FormatResult Output::Finish() {
    Check();
    result_.unchanged = same_ && size_ == source_.size();
    if (result_.snapshot) {
        result_.snapshot->Append(result_.text);
        result_.text.clear();
        result_.snapshot->Text();
    }
    return std::move(result_);
}
}

bool HasLayoutFormatter(Language language) {
    return language == Language::html || language == Language::css || language == Language::sql ||
           language == Language::yaml || language == Language::toml || language == Language::ini;
}

FormatResult FormatLayout(Language language, std::string_view text, std::string_view eol,
                          std::stop_token stop, int indent, bool toCopy) {
    try {
        layout::Output out(text, eol, stop, indent, toCopy);
        out.Check();
        if (text.find_first_not_of(layout::space) == text.npos) {
            out.Put(text);
        } else {
            switch (language) {
            case Language::html: layout::Html(out, text); break;
            case Language::css: layout::Css(out, text); break;
            case Language::sql: layout::Sql(out, text); break;
            case Language::yaml: case Language::ini: case Language::toml: layout::Config(out, text, language); break;
            default: return {{}, Tr(L"No formatter for this file type.")};
            }
        }
        return out.Finish();
    } catch (const layout::Canceled&) {
        return {};
    } catch (const layout::Invalid&) {
        return {{}, Tr(L"Formatting stopped. Check quotes, comments and delimiters.")};
    } catch (const std::wstring& error) {
        return {{}, error};
    } catch (...) {
        return {{}, Tr(L"Could not finish formatting the document.")};
    }
}
