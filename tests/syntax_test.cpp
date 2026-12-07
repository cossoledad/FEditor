#include <iostream>
#include <string_view>

#include "Scintilla.h"
#include "SciLexer.h"
#include "syntax.h"

int main() {
    const auto instance = GetModuleHandleW(nullptr);
    if (!Scintilla_RegisterClasses(instance))
        return 1;
    const auto editor = CreateWindowW(L"Scintilla", L"", WS_POPUP, 0, 0, 300, 200, nullptr, nullptr, instance, nullptr);
    if (!editor) {
        Scintilla_ReleaseResources();
        return 1;
    }
    const auto check = [&](Language language, const char* source, std::string_view token, int expected) {
        SendMessageW(editor, SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(source));
        ApplySyntax(editor, language);
        SendMessageW(editor, SCI_COLOURISE, 0, -1);
        const auto pos = std::string_view(source).find(token);
        const auto actual = pos == std::string_view::npos ? -1 : SendMessageW(editor, SCI_GETSTYLEAT, pos, 0);
        if (actual == expected)
            return true;
        std::cerr << "Wrong style for " << token << ": expected " << expected << ", got " << actual << '\n';
        return false;
    };
    bool passed =
        check(Language::html, "<p class=\"lead\">Hi</p>", "class", SCE_H_ATTRIBUTE) &&
        check(Language::html, "<script>const x = [1];</script>", "const", SCE_HJ_KEYWORD) &&
        check(Language::sql, "SELECT 42 FROM orders;", "SELECT", SCE_SQL_WORD) &&
        check(Language::java, "public class Demo {}", "public", SCE_C_WORD) &&
        check(Language::visualBasic, "Sub Main()\r\nEnd Sub", "Sub", SCE_B_KEYWORD) &&
        check(Language::powerShell, "Get-ChildItem $path", "Get-ChildItem", SCE_POWERSHELL_CMDLET) &&
        check(Language::cpp, "std::vector<int> x;", "vector", SCE_C_WORD2) &&
        check(Language::cpp, "// std::vector<int> x;", "vector", SCE_C_COMMENTLINE);
    HIGHCONTRASTW contrast{sizeof(contrast)};
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        !(contrast.dwFlags & HCF_HIGHCONTRASTON)) {
        SendMessageW(editor, SCI_SETTEXT, 0, reinterpret_cast<LPARAM>("fn(items[0]); // ()"));
        SendMessageW(editor, SCI_COLOURISE, 0, -1);
        SendMessageW(editor, SCI_SETSAVEPOINT, 0, 0);
        SendMessageW(editor, SCI_GOTOPOS, 2, 0);
        HighlightMatchingBrackets(editor, Language::cpp);
        const auto parens = SendMessageW(editor, SCI_STYLEGETBACK, STYLE_BRACELIGHT, 0);
        SendMessageW(editor, SCI_GOTOPOS, 8, 0);
        HighlightMatchingBrackets(editor, Language::cpp);
        const auto square = SendMessageW(editor, SCI_STYLEGETBACK, STYLE_BRACELIGHT, 0);
        SendMessageW(editor, SCI_GOTOPOS, 17, 0);
        HighlightMatchingBrackets(editor, Language::cpp);
        if (parens == square || SendMessageW(editor, SCI_STYLEGETBACK, STYLE_BRACELIGHT, 0) != square ||
            SendMessageW(editor, SCI_GETMODIFY, 0, 0)) {
            std::cerr << "Bracket highlighting did not distinguish delimiters or affected a comment or the document text.\n";
            passed = false;
        }
    }
    DestroyWindow(editor);
    Scintilla_ReleaseResources();
    return passed ? 0 : 1;
}
