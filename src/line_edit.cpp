#include "line_edit.h"

#include "Scintilla.h"
#include <algorithm>
#include <string>
#include <unordered_set>
#include <vector>

std::string_view LineComment(Language language) {
    switch (language) {
    case Language::typeScript: case Language::cSharp: case Language::go: case Language::rust:
    case Language::c: case Language::cpp: case Language::javascript: case Language::java: return "//";
    case Language::ini: return ";";
    case Language::yaml: case Language::toml:
    case Language::bash: case Language::python: case Language::powerShell: return "#";
    case Language::sql: return "--";
    case Language::visualBasic: return "'";
    default: return {};
    }
}

namespace {
using Position = Sci_Position;

template<typename Visit>
void ForEachLine(std::string_view text, Visit visit) {
    while (true) {
        const auto end = text.find_first_of("\r\n");
        if (end == text.npos) {
            visit(text, std::string_view{});
            return;
        }
        const auto length = text.substr(end).starts_with("\r\n") ? 2 : 1;
        visit(text.substr(0, end), text.substr(end, length));
        text.remove_prefix(end + length);
    }
}

std::string Transform(std::string_view input, Command command, std::string_view comment,
                      std::string_view indent, std::size_t width) {
    const bool sort = command == sortLines || command == sortLinesDescending;
    std::vector<std::string_view> ordered;
    bool uncomment = true;
    if (sort || command == toggleComment) {
        ForEachLine(input, [&](auto line, auto) {
            if (sort)
                ordered.push_back(line);
            else if (const auto first = line.find_first_not_of(" \t"); first != line.npos)
                uncomment &= line.substr(first).starts_with(comment);
        });
        if (sort) {
            std::ranges::sort(ordered);
            if (command == sortLinesDescending)
                std::ranges::reverse(ordered);
        }
    }
    std::unordered_set<std::string_view> seen;
    std::string output;
    output.reserve(input.size());
    std::size_t index = 0;
    std::string_view separator;
    ForEachLine(input, [&](std::string_view line, std::string_view eol) {
        const auto first = line.find_first_not_of(" \t");
        if ((command == removeBlankLines && first == line.npos) ||
            (command == uniqueLines && !seen.insert(line).second))
            return;
        output += separator;
        separator = eol;
        if (sort) {
            line = ordered[index++];
        } else if (command == trimLines) {
            line = line.substr(0, line.find_last_not_of(" \t") + 1);
        } else if (command == indentLines) {
            output += indent;
        } else if (command == unindentLines) {
            if (line.starts_with('\t'))
                line.remove_prefix(1);
            else
                line.remove_prefix(std::min<std::size_t>(width, std::min(line.size(), line.find_first_not_of(' '))));
        } else if (command == toggleComment && first != line.npos) {
            output += line.substr(0, first);
            line.remove_prefix(first);
            if (uncomment) {
                line.remove_prefix(comment.size());
                if (line.starts_with(' '))
                    line.remove_prefix(1);
            } else {
                output += comment;
                output += ' ';
            }
        }
        output += line;
    });
    return output;
}
}

void EditLines(HWND document, Command command, Language language) {
    const auto doc = [document](UINT message, WPARAM w = 0, LPARAM l = 0) {
        return SendMessageW(document, message, w, l);
    };
    if (doc(SCI_GETREADONLY))
        return;
    const auto length = doc(SCI_GETLENGTH);
    const auto count = doc(SCI_GETLINECOUNT);
    const auto begin = [&](Position line) { return line >= count ? length : doc(SCI_POSITIONFROMLINE, line); };
    const auto end = [&](Position line) { return doc(SCI_GETLINEENDPOSITION, line); };
    const auto range = [&](Position from, Position to) -> std::string_view {
        if (from == to)
            return {};
        const auto size = static_cast<std::size_t>(to - from);
        const auto p = reinterpret_cast<const char*>(doc(SCI_GETRANGEPOINTER, from, size));
        if (!p)
            throw std::bad_alloc();
        return {p, size};
    };
    const auto anchor = doc(SCI_GETANCHOR), caret = doc(SCI_GETCURRENTPOS);
    const auto low = std::min(anchor, caret), high = std::max(anchor, caret);
    const bool selection = low != high;
    const bool whole = !selection && command >= trimLines && command <= sortLinesDescending;
    const auto first = whole ? 0 : doc(SCI_LINEFROMPOSITION, low);
    auto last = whole ? count - 1 : doc(SCI_LINEFROMPOSITION, high);
    // A selection ending at column zero excludes that line. Keep the final
    // terminator outside sorting and filtering so it never becomes a sortable row.
    if (last > first && begin(last) == (whole ? length : high))
        --last;
    auto from = begin(first), to = end(last);
    auto newLow = low, newHigh = high;
    std::string output;
    if (command == deleteLines) {
        if (last + 1 < count)
            to = begin(last + 1);
        else if (first)
            from = end(first - 1);
        newLow = newHigh = from;
    } else if (command == duplicateLines) {
        const auto mode = doc(SCI_GETEOLMODE);
        output = last + 1 < count ? range(to, begin(last + 1)) :
                 mode == SC_EOL_CRLF ? "\r\n" : mode == SC_EOL_CR ? "\r" : "\n";
        output += range(from, to);
        from = to;
        newLow += output.size();
        newHigh += output.size();
    } else if (command == moveLinesUp || command == moveLinesDown) {
        const bool up = command == moveLinesUp;
        if ((up && first == 0) || (!up && last + 1 >= count))
            return;
        const auto split = up ? first : last + 1;
        const auto leftEnd = end(split - 1), rightStart = begin(split);
        from = up ? begin(first - 1) : from;
        to = up ? to : end(last + 1);
        output.reserve(to - from);
        output += range(rightStart, to);
        output += range(leftEnd, rightStart);
        output += range(from, leftEnd);
        const auto delta = up ? from - rightStart : to - leftEnd;
        newLow += delta;
        newHigh += delta;
        if (selection && high == begin(last + 1) && last + 1 < count)
            newHigh = up ? from + to - leftEnd : begin(last + 2);
    } else {
        const auto comment = LineComment(language);
        if (command == toggleComment && comment.empty())
            return;
        const auto input = range(from, to);
        const auto width = std::max<Position>(1, doc(SCI_GETINDENT));
        output = Transform(input, command, comment, doc(SCI_GETUSETABS) ? "\t" : std::string(width, ' '), width);
        if (command == removeBlankLines && output.empty())
            to = begin(last + 1);
        else if (input == output)
            return;
        if (selection) {
            newLow = from;
            newHigh = from + output.size();
        } else if (!whole) {
            newLow = newHigh = std::clamp<Position>(low + static_cast<Position>(output.size()) - (to - from),
                                                    from, from + output.size());
        }
    }
    if (from == to && output.empty())
        return;
    doc(SCI_BEGINUNDOACTION);
    doc(SCI_SETTARGETRANGE, from, to);
    doc(SCI_REPLACETARGET, output.size(), reinterpret_cast<LPARAM>(output.data()));
    doc(SCI_SETSEL, anchor > caret ? newHigh : newLow, anchor > caret ? newLow : newHigh);
    doc(SCI_ENDUNDOACTION);
}
