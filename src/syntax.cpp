#include "syntax.h"

#include <algorithm>
#include <cstddef>
#include <cwctype>
#include <initializer_list>

#include "ILexer.h"
#include "Scintilla.h"
#include "SciLexer.h"
#include "LexerModule.h"

extern const Lexilla::LexerModule lmCPP, lmPython, lmBash, lmJSON, lmXML;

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
constexpr COLORREF keyword = RGB(86, 48, 150);
constexpr COLORREF comment = RGB(85, 110, 92);
constexpr COLORREF string = RGB(151, 58, 38);
constexpr COLORREF number = RGB(22, 101, 137);

void Paint(HWND editor, COLORREF color, std::initializer_list<int> styles) {
    for (const int style : styles)
        SendMessageW(editor, SCI_STYLESETFORE, style, color);
}

void Keywords(HWND editor, const char* words) {
    SendMessageW(editor, SCI_SETKEYWORDS, 0, reinterpret_cast<LPARAM>(words));
}
}

bool HasSyntax(const std::filesystem::path& path) { return DetectLanguage(path) != Language::plain; }

const wchar_t* LanguageName(Language language) {
    switch (language) {
    case Language::c: return L"C";
    case Language::cpp: return L"C++";
    case Language::javascript: return L"JavaScript";
    case Language::python: return L"Python";
    case Language::bash: return L"Shell";
    case Language::json: return L"JSON";
    case Language::xml: return L"XML";
    case Language::plain: return L"Plain text";
    }
    return L"Plain text";
}

void ApplySyntax(HWND editor, const std::filesystem::path& path, bool enabled) {
    const auto language = enabled ? DetectLanguage(path) : Language::plain;
    const Lexilla::LexerModule* module = nullptr;
    switch (language) {
    case Language::c:
    case Language::cpp:
    case Language::javascript: module = &lmCPP; break;
    case Language::python: module = &lmPython; break;
    case Language::bash: module = &lmBash; break;
    case Language::json: module = &lmJSON; break;
    case Language::xml: module = &lmXML; break;
    case Language::plain: break;
    }
    SendMessageW(editor, SCI_SETILEXER, 0, module ? reinterpret_cast<LPARAM>(module->Create()) : 0);
    SendMessageW(editor, SCI_CLEARDOCUMENTSTYLE, 0, 0);
    SendMessageW(editor, SCI_STYLESETFORE, STYLE_DEFAULT, GetSysColor(COLOR_WINDOWTEXT));
    SendMessageW(editor, SCI_STYLESETBACK, STYLE_DEFAULT, GetSysColor(COLOR_WINDOW));
    SendMessageW(editor, SCI_STYLECLEARALL, 0, 0);
    SendMessageW(editor, SCI_STYLESETFORE, STYLE_LINENUMBER, GetSysColor(COLOR_BTNTEXT));
    SendMessageW(editor, SCI_STYLESETBACK, STYLE_LINENUMBER, GetSysColor(COLOR_BTNFACE));
    HIGHCONTRASTW settings{sizeof(settings)};
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(settings), &settings, 0) &&
        (settings.dwFlags & HCF_HIGHCONTRASTON))
        return;
    if (module == &lmCPP) {
        Paint(editor, keyword, {SCE_C_WORD, SCE_C_PREPROCESSOR});
        Paint(editor, comment, {SCE_C_COMMENT, SCE_C_COMMENTLINE, SCE_C_COMMENTDOC,
                                SCE_C_COMMENTLINEDOC});
        Paint(editor, string, {SCE_C_STRING, SCE_C_CHARACTER, SCE_C_STRINGRAW, SCE_C_ESCAPESEQUENCE});
        Paint(editor, number, {SCE_C_NUMBER});
        switch (language) {
        case Language::c:
            Keywords(editor, "auto break case char const continue default do double else enum extern float for "
                             "goto if inline int long register restrict return short signed sizeof static struct "
                             "switch typedef union unsigned void volatile while _Atomic _Bool _Generic");
            break;
        case Language::cpp:
            Keywords(editor, "alignas alignof auto bool break case catch char char8_t class concept const "
                             "consteval constexpr constinit continue co_await co_return co_yield decltype default "
                             "delete do double else enum explicit export extern false float for friend if import "
                             "inline int long module namespace new noexcept nullptr operator private protected "
                             "public requires return short signed sizeof static static_assert struct switch "
                             "template this thread_local throw true try typedef typename union unsigned using "
                             "virtual void volatile wchar_t while");
            break;
        default:
            Keywords(editor, "async await break case catch class const continue debugger default delete do else "
                             "export extends false finally for function if import in instanceof let new null "
                             "of return static super switch this throw true try typeof undefined var void while with yield");
            SendMessageW(editor, SCI_SETPROPERTY, reinterpret_cast<WPARAM>("lexer.cpp.backquoted.strings"),
                         reinterpret_cast<LPARAM>("1"));
            Paint(editor, string, {SCE_C_VERBATIM, SCE_C_REGEX});
            break;
        }
    } else if (module == &lmPython) {
        Keywords(editor, "False None True and as assert async await break case class continue def del elif else "
                         "except finally for from global if import in is lambda match nonlocal not or pass "
                         "raise return try while with yield");
        Paint(editor, keyword, {SCE_P_WORD, SCE_P_CLASSNAME, SCE_P_DEFNAME, SCE_P_DECORATOR});
        Paint(editor, comment, {SCE_P_COMMENTLINE, SCE_P_COMMENTBLOCK});
        Paint(editor, string, {SCE_P_STRING, SCE_P_CHARACTER, SCE_P_TRIPLE, SCE_P_TRIPLEDOUBLE,
                               SCE_P_FSTRING, SCE_P_FCHARACTER, SCE_P_FTRIPLE, SCE_P_FTRIPLEDOUBLE});
        Paint(editor, number, {SCE_P_NUMBER});
    } else if (module == &lmBash) {
        Keywords(editor, "if then else elif fi case esac for select while until do done in function "
                         "break continue declare export local readonly return set shift source unset");
        Paint(editor, keyword, {SCE_SH_WORD, SCE_SH_SCALAR, SCE_SH_PARAM});
        Paint(editor, comment, {SCE_SH_COMMENTLINE});
        Paint(editor, string, {SCE_SH_STRING, SCE_SH_CHARACTER, SCE_SH_HERE_DELIM, SCE_SH_HERE_Q});
        Paint(editor, number, {SCE_SH_NUMBER});
    } else if (module == &lmJSON) {
        Keywords(editor, "true false null");
        Paint(editor, keyword, {SCE_JSON_PROPERTYNAME, SCE_JSON_KEYWORD});
        Paint(editor, string, {SCE_JSON_STRING, SCE_JSON_ESCAPESEQUENCE});
        Paint(editor, number, {SCE_JSON_NUMBER});
    } else if (module == &lmXML) {
        Paint(editor, keyword, {SCE_H_TAG, SCE_H_TAGUNKNOWN, SCE_H_ATTRIBUTE, SCE_H_ATTRIBUTEUNKNOWN,
                                SCE_H_TAGEND, SCE_H_XMLSTART, SCE_H_XMLEND});
        Paint(editor, comment, {SCE_H_COMMENT});
        Paint(editor, string, {SCE_H_DOUBLESTRING, SCE_H_SINGLESTRING, SCE_H_CDATA, SCE_H_ENTITY});
        Paint(editor, number, {SCE_H_NUMBER});
    }
}
