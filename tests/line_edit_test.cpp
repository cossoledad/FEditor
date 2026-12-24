#include "bookmarks.h"
#include "line_edit.h"
#include "Scintilla.h"
#include <iostream>

int main() {
    const auto instance = GetModuleHandleW(nullptr);
    if (!Scintilla_RegisterClasses(instance))
        return 1;
    const auto editor = CreateWindowW(L"Scintilla", L"", WS_POPUP, 0, 0, 200, 200, nullptr, nullptr, instance, nullptr);
    if (!editor)
        return 1;
    const auto doc = [editor](UINT message, WPARAM w = 0, LPARAM l = 0) {
        return SendMessageW(editor, message, w, l);
    };
    doc(SCI_SETCODEPAGE, SC_CP_UTF8);
    doc(SCI_SETEOLMODE, SC_EOL_LF);
    doc(SCI_SETINDENT, 2);
    doc(SCI_SETUSETABS, 0);
    int failures = 0;
    const auto check = [&](Command command, std::string input, int anchor, int caret,
                           std::string_view expected, Language language = Language::cpp) {
        doc(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(input.c_str()));
        doc(SCI_EMPTYUNDOBUFFER);
        doc(SCI_SETSEL, anchor, caret);
        EditLines(editor, command, language);
        const auto verify = [&](std::string_view value) {
            const auto size = static_cast<std::size_t>(doc(SCI_GETLENGTH));
            const auto data = reinterpret_cast<const char*>(doc(SCI_GETCHARACTERPOINTER));
            if (std::string_view(data, size) != value) {
                std::cerr << command << " on [" << input << "] expected [" << value << "], got ["
                          << std::string_view(data, size) << "]\n";
                ++failures;
            }
        };
        verify(expected);
        if (input != expected) {
            doc(SCI_UNDO);
            verify(input);
            doc(SCI_REDO);
            verify(expected);
        } else if (doc(SCI_CANUNDO)) {
            ++failures;
        }
    };
    check(duplicateLines, "甲\r\n乙", 0, 5, "甲\r\n甲\r\n乙");
    check(duplicateLines, "a\nb", 3, 3, "a\nb\nb");
    check(deleteLines, "a\r\nb\r\nc", 6, 3, "a\r\nc");
    check(deleteLines, "a\r\nb", 4, 4, "a");
    check(deleteLines, "", 0, 0, "");
    check(moveLinesDown, "a\r\nb\nc", 0, 3, "b\r\na\nc");
    check(moveLinesUp, "a\nb\nc", 5, 2, "b\nc\na");
    check(moveLinesUp, "first", 2, 2, "first");
    check(trimLines, "a \t\nb \r\n", 0, 0, "a\nb\r\n");
    check(removeBlankLines, " \na\n\t\nb\n", 0, 0, "a\nb\n");
    check(removeBlankLines, " \n\t\n", 0, 0, "");
    check(removeBlankLines, "a\n \nb", 2, 4, "a\nb");
    check(uniqueLines, "甲\n乙\n甲", 0, 0, "甲\n乙");
    check(sortLines, "b\r\na\nc\r", 0, 0, "a\r\nb\nc\r");
    check(sortLinesDescending, "a\nb\nc", 0, 4, "b\na\nc");
    check(toggleComment, "  a\nb\n", 0, 6, "  // a\n// b\n");
    check(toggleComment, "# a\n  # b", 0, 9, "a\n  b", Language::python);
    check(toggleComment, "a", 0, 0, "a", Language::plain);
    check(indentLines, "a\nb\nc", 0, 4, "  a\n  b\nc");
    check(unindentLines, "   a\n\tb", 0, 7, " a\nb");
    const std::string large(300'000, 'x');
    check(deleteLines, large + "\nend", 200'000, 200'000, "end");
    DestroyWindow(editor);
    Scintilla_ReleaseResources();

    Bookmarks marks, hits;
    marks.Toggle(0);
    marks.Toggle(100'000'000);
    marks.Shift(1, 3);
    if (marks.Find(1, false) != 100'000'003 || marks.Find(1, true) != 0)
        ++failures;
    hits.Append(1);
    hits.Append(1);
    hits.Append(2);
    marks.Merge(std::move(hits));
    marks.Shift(1, -2);
    marks.Toggle(0);
    if (marks.Contains(0) || marks.Find(0, false) != 100'000'001 || marks.Find(9, true) != -1)
        ++failures;
    return failures ? 1 : 0;
}
