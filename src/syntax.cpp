#include "icon_manager.h"
#include "syntax.h"
#include "localization.h"
#include "snippet_lexer.h"

#include <initializer_list>
#include <memory>
#include <string_view>

#include "ILexer.h"
#include "Scintilla.h"
#include "SciLexer.h"
#include "LexerModule.h"

extern const Lexilla::LexerModule lmCPP, lmPython, lmBash, lmJSON, lmXML, lmHTML, lmSQL, lmVB, lmPowerShell, lmMarkdown, lmCss, lmProps, lmRust, lmYAML, lmTOML;

namespace {
constexpr COLORREF keyword = RGB(25, 58, 194);
constexpr COLORREF directive = RGB(120, 25, 154);
constexpr COLORREF comment = RGB(0, 113, 53);
constexpr COLORREF string = RGB(170, 38, 26);
constexpr COLORREF number = RGB(0, 107, 123);
constexpr COLORREF type = RGB(0, 105, 115);
constexpr COLORREF punctuation = RGB(112, 53, 133);

constexpr auto javascriptWords = "async await break case catch class const continue debugger default delete do else "
    "export extends false finally for function if import in instanceof let new null of return static super "
    "switch this throw true try typeof undefined var void while with yield";

int OperatorStyle(Language language) {
    switch (language) {
    case Language::rust: return SCE_RUST_OPERATOR;
    case Language::css: return SCE_CSS_OPERATOR;
    case Language::yaml: return SCE_YAML_OPERATOR;
    case Language::toml: return SCE_TOML_OPERATOR;
    case Language::typeScript: case Language::cSharp: case Language::go:
    case Language::c: case Language::cpp: case Language::java: case Language::javascript: return SCE_C_OPERATOR;
    case Language::python: return SCE_P_OPERATOR;
    case Language::bash: return SCE_SH_OPERATOR;
    case Language::json: return SCE_JSON_OPERATOR;
    case Language::sql: return SCE_SQL_OPERATOR;
    case Language::visualBasic: return SCE_B_OPERATOR;
    case Language::powerShell: return SCE_POWERSHELL_OPERATOR;
    default: return -1;
    }
}

bool HighContrast() {
    HIGHCONTRASTW settings{sizeof(settings)};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(settings), &settings, 0) &&
           (settings.dwFlags & HCF_HIGHCONTRASTON);
}

void Paint(HWND editor, COLORREF color, std::initializer_list<int> styles, bool bold = false) {
    for (const int style : styles) {
        SendMessageW(editor, SCI_STYLESETFORE, style, color);
        if (bold)
            SendMessageW(editor, SCI_STYLESETBOLD, style, 1);
    }
}

void Keywords(HWND editor, const char* words, int list = 0) {
    SendMessageW(editor, SCI_SETKEYWORDS, list, reinterpret_cast<LPARAM>(words));
}
}

const wchar_t* LanguageName(Language language) {
    switch (language) {
    case Language::c: return L"C";
    case Language::cpp: return L"C++";
    case Language::javascript: return L"JavaScript";
    case Language::python: return L"Python";
    case Language::bash: return Tr(L"Shell");
    case Language::json: return L"JSON";
    case Language::xml: return L"XML";
    case Language::html: return L"HTML";
    case Language::sql: return L"SQL";
    case Language::java: return L"Java";
    case Language::visualBasic: return L"Visual Basic";
    case Language::powerShell: return L"PowerShell";
    case Language::typeScript: return L"TypeScript";
    case Language::cSharp: return L"C#";
    case Language::go: return L"Go";
    case Language::rust: return L"Rust";
    case Language::css: return L"CSS";
    case Language::yaml: return L"YAML";
    case Language::toml: return L"TOML";
    case Language::ini: return L"INI";
    case Language::markdown: return L"Markdown";
    case Language::count:
    case Language::plain: return Tr(L"Plain text");
    }
    return Tr(L"Plain text");
}

namespace {
const Lexilla::LexerModule* Module(Language language) {
    const Lexilla::LexerModule* module = nullptr;
    switch (language) {
    case Language::css: module = &lmCss; break;
    case Language::ini: module = &lmProps; break;
    case Language::toml: module = &lmTOML; break;
    case Language::yaml: module = &lmYAML; break;
    case Language::rust: module = &lmRust; break;
    case Language::typeScript: case Language::go: case Language::cSharp:
    case Language::c:
    case Language::cpp:
    case Language::java:
    case Language::javascript: module = &lmCPP; break;
    case Language::python: module = &lmPython; break;
    case Language::bash: module = &lmBash; break;
    case Language::json: module = &lmJSON; break;
    case Language::xml: module = &lmXML; break;
    case Language::html: module = &lmHTML; break;
    case Language::sql: module = &lmSQL; break;
    case Language::visualBasic: module = &lmVB; break;
    case Language::powerShell: module = &lmPowerShell; break;
    case Language::markdown: module = &lmMarkdown; break;
    case Language::count:
    case Language::plain: break;
    }
    return module;
}

struct SnippetTarget {
    Scintilla::ILexer5& lexer;
    SnippetStyles& result;
};

void Paint(SnippetTarget editor, COLORREF color, std::initializer_list<int> styles, bool = false) {
    for (const int style : styles)
        editor.result.palette[style] = color;
}

void Keywords(SnippetTarget editor, const char* words, int list = 0) {
    editor.lexer.WordListSet(list, words);
}

void Property(SnippetTarget editor, const char* key) {
    editor.lexer.PropertySet(key, "1");
}

void Property(HWND editor, const char* key) {
    SendMessageW(editor, SCI_SETPROPERTY, reinterpret_cast<WPARAM>(key), reinterpret_cast<LPARAM>("1"));
}

void ConfigureTokens(auto editor, Language language, const Lexilla::LexerModule* module) {
    if (const int style = OperatorStyle(language); style >= 0)
        Paint(editor, punctuation, {style});
    if (module == &lmCPP) {
        Paint(editor, keyword, {SCE_C_WORD}, true);
        Paint(editor, directive, {SCE_C_PREPROCESSOR}, true);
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
            Keywords(editor, "std any array atomic basic_string basic_string_view bitset deque expected exception "
                             "filesystem forward_list function future initializer_list int8_t int16_t int32_t int64_t "
                             "istream jthread list map monostate multimap multiset mutex optional ostream pair "
                             "priority_queue queue regex set shared_mutex shared_ptr size_t span stack stop_token "
                             "string string_view thread tuple uint8_t uint16_t uint32_t uint64_t unique_ptr "
                             "unordered_map unordered_set variant vector weak_ptr wstring wstring_view", 1);
            Paint(editor, type, {SCE_C_WORD2}, true);
            break;
        case Language::typeScript:
            Keywords(editor, "abstract as async await break case catch class const continue declare default delete do else "
                "enum export extends false finally for from function get if implements import in infer instanceof interface "
                "keyof let namespace new null of override private protected public readonly return satisfies set static "
                "super switch this throw true try type typeof undefined var void while yield");
            Keywords(editor, "Array Map Promise Record Set Partial Readonly any bigint boolean never number object string symbol unknown", 1);
            Property(editor, "lexer.cpp.backquoted.strings");
            Paint(editor, string, {SCE_C_VERBATIM, SCE_C_REGEX});
            Paint(editor, type, {SCE_C_WORD2});
            break;
        case Language::cSharp:
            Keywords(editor, "abstract as async await base break case catch checked class const continue default delegate "
                "do else enum event explicit extern false finally fixed for foreach get if implicit in init interface "
                "internal is lock namespace new null operator out override params partial private protected public readonly "
                "record ref required return sealed set sizeof static struct switch this throw true try typeof unchecked "
                "unsafe using var virtual void volatile when where while yield");
            Keywords(editor, "bool byte char decimal double float int long object short string uint ulong ushort Console DateTime Dictionary List Task", 1);
            Paint(editor, type, {SCE_C_WORD2});
            Paint(editor, string, {SCE_C_VERBATIM});
            break;
        case Language::go:
            Keywords(editor, "break case chan const continue default defer else fallthrough for func go goto if import "
                "interface map package range return select struct switch type var true false nil");
            Keywords(editor, "any bool byte complex64 complex128 error float32 float64 int int8 int16 int32 int64 rune string uint uint8 uint16 uint32 uint64 uintptr", 1);
            Property(editor, "lexer.cpp.backquoted.strings");
            Paint(editor, string, {SCE_C_VERBATIM});
            Paint(editor, type, {SCE_C_WORD2});
            break;
        case Language::java:
            Keywords(editor, "abstract assert boolean break byte case catch char class const continue default do double else "
                             "enum extends false final finally float for goto if implements import instanceof int interface long "
                             "native new null package permits private protected public record return sealed short static "
                             "strictfp super switch synchronized this throw throws transient true try var void volatile while yield");
            Keywords(editor, "Boolean Byte Character Class Exception Integer Iterable List Long Map Object Optional Set "
                             "Stream String StringBuilder System Thread Throwable Void", 1);
            Paint(editor, type, {SCE_C_WORD2}, true);
            break;
        default:
            Keywords(editor, javascriptWords);
            Property(editor, "lexer.cpp.backquoted.strings");
            Paint(editor, string, {SCE_C_VERBATIM, SCE_C_REGEX});
            break;
        }
    } else if (module == &lmRust) {
        Keywords(editor, "as async await break const continue crate dyn else enum extern false fn for if impl in let loop "
            "match mod move mut pub ref return self Self static struct super trait true type unsafe use where while");
        Keywords(editor, "bool char f32 f64 i8 i16 i32 i64 i128 isize str u8 u16 u32 u64 u128 usize String Vec Option Result", 1);
        Paint(editor, keyword, {SCE_RUST_WORD}, true);
        Paint(editor, type, {SCE_RUST_WORD2});
        Paint(editor, directive, {SCE_RUST_MACRO, SCE_RUST_LIFETIME});
        Paint(editor, comment, {SCE_RUST_COMMENTBLOCK, SCE_RUST_COMMENTLINE, SCE_RUST_COMMENTBLOCKDOC, SCE_RUST_COMMENTLINEDOC});
        Paint(editor, number, {SCE_RUST_NUMBER});
        Paint(editor, string, {SCE_RUST_STRING, SCE_RUST_STRINGR, SCE_RUST_CHARACTER, SCE_RUST_BYTESTRING, SCE_RUST_BYTESTRINGR});
    } else if (module == &lmYAML) {
        Keywords(editor, "true false yes no null on off");
        Paint(editor, keyword, {SCE_YAML_IDENTIFIER}, true);
        Paint(editor, directive, {SCE_YAML_KEYWORD, SCE_YAML_REFERENCE, SCE_YAML_DOCUMENT});
        Paint(editor, comment, {SCE_YAML_COMMENT});
        Paint(editor, number, {SCE_YAML_NUMBER});
        Paint(editor, string, {SCE_YAML_TEXT});
    } else if (module == &lmProps) {
        Paint(editor, directive, {SCE_PROPS_SECTION}, true);
        Paint(editor, keyword, {SCE_PROPS_KEY});
        Paint(editor, comment, {SCE_PROPS_COMMENT});
        Paint(editor, punctuation, {SCE_PROPS_ASSIGNMENT});
    } else if (module == &lmTOML) {
        Keywords(editor, "true false inf nan");
        Paint(editor, directive, {SCE_TOML_TABLE, SCE_TOML_KEYWORD}, true);
        Paint(editor, keyword, {SCE_TOML_KEY});
        Paint(editor, comment, {SCE_TOML_COMMENT});
        Paint(editor, number, {SCE_TOML_NUMBER, SCE_TOML_DATETIME});
        Paint(editor, string, {SCE_TOML_STRING_SQ, SCE_TOML_STRING_DQ, SCE_TOML_TRIPLE_STRING_SQ, SCE_TOML_TRIPLE_STRING_DQ});
    } else if (module == &lmCss) {
        Paint(editor, keyword, {SCE_CSS_TAG, SCE_CSS_CLASS, SCE_CSS_ID, SCE_CSS_PSEUDOCLASS}, true);
        Paint(editor, type, {SCE_CSS_IDENTIFIER, SCE_CSS_UNKNOWN_IDENTIFIER, SCE_CSS_VARIABLE});
        Paint(editor, comment, {SCE_CSS_COMMENT});
        Paint(editor, directive, {SCE_CSS_IMPORTANT, SCE_CSS_DIRECTIVE});
        Paint(editor, string, {SCE_CSS_DOUBLESTRING, SCE_CSS_SINGLESTRING, SCE_CSS_VALUE});
    } else if (module == &lmPython) {
        Keywords(editor, "False None True and as assert async await break case class continue def del elif else "
                         "except finally for from global if import in is lambda match nonlocal not or pass "
                         "raise return try while with yield");
        Paint(editor, keyword, {SCE_P_WORD, SCE_P_CLASSNAME, SCE_P_DEFNAME}, true);
        Paint(editor, directive, {SCE_P_DECORATOR});
        Paint(editor, comment, {SCE_P_COMMENTLINE, SCE_P_COMMENTBLOCK});
        Paint(editor, string, {SCE_P_STRING, SCE_P_CHARACTER, SCE_P_TRIPLE, SCE_P_TRIPLEDOUBLE,
                               SCE_P_FSTRING, SCE_P_FCHARACTER, SCE_P_FTRIPLE, SCE_P_FTRIPLEDOUBLE});
        Paint(editor, number, {SCE_P_NUMBER});
    } else if (module == &lmBash) {
        Keywords(editor, "if then else elif fi case esac for select while until do done in function "
                         "break continue declare export local readonly return set shift source unset");
        Paint(editor, keyword, {SCE_SH_WORD}, true);
        Paint(editor, directive, {SCE_SH_SCALAR, SCE_SH_PARAM});
        Paint(editor, comment, {SCE_SH_COMMENTLINE});
        Paint(editor, string, {SCE_SH_STRING, SCE_SH_CHARACTER, SCE_SH_HERE_DELIM, SCE_SH_HERE_Q});
        Paint(editor, number, {SCE_SH_NUMBER});
    } else if (module == &lmJSON) {
        Keywords(editor, "true false null");
        Paint(editor, keyword, {SCE_JSON_PROPERTYNAME, SCE_JSON_KEYWORD}, true);
        Paint(editor, string, {SCE_JSON_STRING, SCE_JSON_ESCAPESEQUENCE});
        Paint(editor, number, {SCE_JSON_NUMBER});
    } else if (module == &lmSQL) {
        Keywords(editor, "add all alter and as asc begin between by case check column commit constraint create cross "
                         "default delete desc distinct drop else end except exists fetch foreign from full grant group "
                         "having in index inner insert intersect into is join left like limit not null offset on or "
                         "order outer over primary references return returning revoke right rollback row select set "
                         "table then transaction truncate union unique update using values view when where with");
        Keywords(editor, "avg bigint binary bit boolean char coalesce count date datetime decimal double float int "
                         "integer json max min numeric real smallint sum text time timestamp varchar", 1);
        Paint(editor, keyword, {SCE_SQL_WORD}, true);
        Paint(editor, type, {SCE_SQL_WORD2});
        Paint(editor, comment, {SCE_SQL_COMMENT, SCE_SQL_COMMENTLINE, SCE_SQL_COMMENTDOC, SCE_SQL_COMMENTLINEDOC});
        Paint(editor, string, {SCE_SQL_STRING, SCE_SQL_CHARACTER});
        Paint(editor, number, {SCE_SQL_NUMBER});
    } else if (module == &lmVB) {
        Keywords(editor, "addhandler and andalso as boolean byref byte byval call case catch class const date dim do "
                         "double each else elseif end enum event exit false finally for friend function get handles if "
                         "implements imports inherits integer interface is loop me module namespace new next not nothing "
                         "object of on option optional or orelse overrides private property protected public raiseevent "
                         "redim return select set shared single static step string structure sub then throw to true try "
                         "until using variant wend while with withevents xor");
        Paint(editor, keyword, {SCE_B_KEYWORD}, true);
        Paint(editor, directive, {SCE_B_PREPROCESSOR});
        Paint(editor, comment, {SCE_B_COMMENT, SCE_B_COMMENTBLOCK, SCE_B_DOCLINE, SCE_B_DOCBLOCK});
        Paint(editor, string, {SCE_B_STRING, SCE_B_DATE});
        Paint(editor, number, {SCE_B_NUMBER, SCE_B_HEXNUMBER, SCE_B_BINNUMBER});
    } else if (module == &lmMarkdown) {
        Property(editor, "lexer.markdown.header.eolfill");
        Paint(editor, keyword, {SCE_MARKDOWN_HEADER1, SCE_MARKDOWN_HEADER2, SCE_MARKDOWN_HEADER3,
                               SCE_MARKDOWN_HEADER4, SCE_MARKDOWN_HEADER5, SCE_MARKDOWN_HEADER6}, true);
        Paint(editor, GetSysColor(COLOR_WINDOWTEXT), {SCE_MARKDOWN_STRONG1, SCE_MARKDOWN_STRONG2}, true);
        Paint(editor, directive, {SCE_MARKDOWN_EM1, SCE_MARKDOWN_EM2, SCE_MARKDOWN_LINK});
        Paint(editor, type, {SCE_MARKDOWN_CODE, SCE_MARKDOWN_CODE2, SCE_MARKDOWN_CODEBK});
        Paint(editor, comment, {SCE_MARKDOWN_BLOCKQUOTE, SCE_MARKDOWN_STRIKEOUT});
        Paint(editor, punctuation, {SCE_MARKDOWN_ULIST_ITEM, SCE_MARKDOWN_OLIST_ITEM, SCE_MARKDOWN_HRULE}, true);
    } else if (module == &lmPowerShell) {
        Keywords(editor, "begin break catch class continue data do dynamicparam else elseif end enum exit filter finally "
                         "for foreach function if in param process return switch throw trap try until using while workflow");
        Keywords(editor, "add-content clear-host copy-item foreach-object get-childitem get-command get-content get-date "
                         "get-help get-item get-location get-member get-process get-service invoke-command invoke-restmethod "
                         "invoke-webrequest new-item out-file remove-item select-object set-content set-location sort-object "
                         "test-path where-object write-debug write-error write-host write-output write-verbose write-warning", 1);
        Paint(editor, keyword, {SCE_POWERSHELL_KEYWORD}, true);
        Paint(editor, type, {SCE_POWERSHELL_CMDLET, SCE_POWERSHELL_VARIABLE});
        Paint(editor, comment, {SCE_POWERSHELL_COMMENT, SCE_POWERSHELL_COMMENTSTREAM, SCE_POWERSHELL_COMMENTDOCKEYWORD});
        Paint(editor, string, {SCE_POWERSHELL_STRING, SCE_POWERSHELL_CHARACTER, SCE_POWERSHELL_HERE_STRING,
                               SCE_POWERSHELL_HERE_CHARACTER});
        Paint(editor, number, {SCE_POWERSHELL_NUMBER});
    } else if (module == &lmXML || module == &lmHTML) {
        if (module == &lmHTML) {
            Keywords(editor, "a article aside audio body br button canvas code div em footer form h1 h2 h3 head header "
                             "html img input label li link main meta nav ol option p pre script section select span strong "
                             "style table tbody td textarea th thead title tr ul video alt charset class disabled for href "
                             "id lang name placeholder rel role src style title type value");
            Keywords(editor, javascriptWords, 1);
            Paint(editor, keyword, {SCE_HJ_KEYWORD, SCE_HJA_KEYWORD}, true);
            Paint(editor, comment, {SCE_HJ_COMMENT, SCE_HJ_COMMENTLINE, SCE_HJ_COMMENTDOC,
                                    SCE_HJA_COMMENT, SCE_HJA_COMMENTLINE, SCE_HJA_COMMENTDOC});
            Paint(editor, string, {SCE_HJ_DOUBLESTRING, SCE_HJ_SINGLESTRING, SCE_HJ_REGEX, SCE_HJ_TEMPLATELITERAL,
                                   SCE_HJA_DOUBLESTRING, SCE_HJA_SINGLESTRING, SCE_HJA_REGEX, SCE_HJA_TEMPLATELITERAL});
            Paint(editor, number, {SCE_HJ_NUMBER, SCE_HJA_NUMBER});
            Paint(editor, punctuation, {SCE_HJ_SYMBOLS, SCE_HJA_SYMBOLS});
        }
        Paint(editor, keyword, {SCE_H_TAG, SCE_H_TAGUNKNOWN, SCE_H_TAGEND, SCE_H_XMLSTART, SCE_H_XMLEND, SCE_H_SGML_COMMAND});
        Paint(editor, type, {SCE_H_ATTRIBUTE, SCE_H_ATTRIBUTEUNKNOWN});
        Paint(editor, comment, {SCE_H_COMMENT});
        Paint(editor, string, {SCE_H_DOUBLESTRING, SCE_H_SINGLESTRING, SCE_H_CDATA, SCE_H_ENTITY});
        Paint(editor, number, {SCE_H_NUMBER});
    }
}
}

SnippetStyles HighlightSnippet(Language language, std::string_view text) {
    SnippetStyles styles{};
    styles.palette.fill(CLR_INVALID);
    if (const auto module = Module(language); module && !text.empty()) {
        const auto release = [](Scintilla::ILexer5* lexer) { lexer->Release(); };
        std::unique_ptr<Scintilla::ILexer5, decltype(release)> lexer(module->Create(), release);
        if (lexer) {
            ConfigureTokens(SnippetTarget{*lexer, styles}, language, module);
            styles.bytes = LexSnippet(*lexer, text);
        }
    }
    return styles;
}

bool SupportsFolding(Language language) {
    const auto lexer = Module(language);
    return lexer == &lmCPP || lexer == &lmJSON || lexer == &lmXML || lexer == &lmHTML ||
           lexer == &lmPython || lexer == &lmRust || lexer == &lmCss;
}

void ConfigureFolding(HWND editor, Language language) {
    if (!SupportsFolding(language)) {
        SendMessageW(editor, SCI_SETAUTOMATICFOLD, SC_AUTOMATICFOLD_NONE, 0);
        return;
    }
    // Lexilla computes levels from token styles as it lexes changed lines.
    // A display-only viewport must never become a separate folding document.
    Property(editor, "fold");
    if (Module(language) == &lmCPP)
        Property(editor, "fold.at.else");
    if (language == Language::xml || language == Language::html) {
        Property(editor, "fold.html");
        if (language == Language::xml)
            Property(editor, "fold.xml.at.tag.open");
    }
    SendMessageW(editor, SCI_SETAUTOMATICFOLD,
                 SC_AUTOMATICFOLD_SHOW | SC_AUTOMATICFOLD_CLICK | SC_AUTOMATICFOLD_CHANGE, 0);
    SendMessageW(editor, SCI_FOLDDISPLAYTEXTSETSTYLE, SC_FOLDDISPLAYTEXT_STANDARD, 0);
    SendMessageW(editor, SCI_SETDEFAULTFOLDDISPLAYTEXT, 0, reinterpret_cast<LPARAM>(" …"));
    const auto color = HighContrast() ? GetSysColor(COLOR_WINDOWTEXT) : RGB(82, 100, 121);
    SendMessageW(editor, SCI_STYLESETFORE, STYLE_FOLDDISPLAYTEXT, color);
    for (int id = SC_MARKNUM_FOLDEREND; id <= SC_MARKNUM_FOLDEROPEN; ++id) {
        if (id == SC_MARKNUM_FOLDER || id == SC_MARKNUM_FOLDEREND ||
            id == SC_MARKNUM_FOLDEROPEN || id == SC_MARKNUM_FOLDEROPENMID) {
            const bool open = id == SC_MARKNUM_FOLDEROPEN || id == SC_MARKNUM_FOLDEROPENMID;
            IconManager::Marker(editor, id, open ? IconId::fold : IconId::expand,
                                MulDiv(14, GetDpiForWindow(editor), 96), color);
        } else {
            SendMessageW(editor, SCI_MARKERDEFINE, id, SC_MARK_EMPTY);
        }
    }
}

void ApplySyntax(HWND editor, Language language, bool keepLexer) {
    const auto module = Module(language);
    if (!keepLexer) {
        SendMessageW(editor, SCI_SETILEXER, 0, module ? reinterpret_cast<LPARAM>(module->Create()) : 0);
        SendMessageW(editor, SCI_CLEARDOCUMENTSTYLE, 0, 0);
    }
    SendMessageW(editor, SCI_STYLESETFORE, STYLE_DEFAULT, GetSysColor(COLOR_WINDOWTEXT));
    SendMessageW(editor, SCI_STYLESETBACK, STYLE_DEFAULT, GetSysColor(COLOR_WINDOW));
    SendMessageW(editor, SCI_STYLECLEARALL, 0, 0);
    SendMessageW(editor, SCI_STYLESETFORE, STYLE_LINENUMBER, GetSysColor(COLOR_BTNTEXT));
    SendMessageW(editor, SCI_STYLESETBACK, STYLE_LINENUMBER, GetSysColor(COLOR_BTNFACE));
    const bool highContrast = HighContrast();
    const auto markColor = highContrast ? GetSysColor(COLOR_WINDOWTEXT) : RGB(104, 113, 125);
    for (const auto& [bytes, glyph] : {std::pair{"\r\n", u8"↵"}, {"\r", u8"←"}, {"\n", u8"↓"}}) {
        SendMessageW(editor, SCI_SETREPRESENTATION, reinterpret_cast<WPARAM>(bytes),
                     reinterpret_cast<LPARAM>(glyph));
        SendMessageW(editor, SCI_SETREPRESENTATIONAPPEARANCE, reinterpret_cast<WPARAM>(bytes),
                     SC_REPRESENTATION_PLAIN | SC_REPRESENTATION_COLOUR);
        SendMessageW(editor, SCI_SETREPRESENTATIONCOLOUR, reinterpret_cast<WPARAM>(bytes),
                     markColor | 0xFF000000);
    }
    SendMessageW(editor, SCI_BRACEHIGHLIGHT, static_cast<WPARAM>(-1), -1);
    Paint(editor, highContrast ? GetSysColor(COLOR_HIGHLIGHTTEXT) : RGB(138, 26, 38), {STYLE_BRACEBAD}, true);
    Paint(editor, highContrast ? GetSysColor(COLOR_HIGHLIGHTTEXT) : RGB(36, 39, 58), {STYLE_BRACELIGHT}, true);
    SendMessageW(editor, SCI_STYLESETBACK, STYLE_BRACEBAD,
                 highContrast ? GetSysColor(COLOR_HIGHLIGHT) : RGB(255, 224, 227));
    ConfigureTokens(editor, language, module);
    // Clearing styles marks every byte styled as zero. A lexer without a
    // keyword list (XML, JSON) won't reset that boundary by itself.
    if (module && !keepLexer)
        SendMessageW(editor, SCI_STARTSTYLING, 0, 0);
    if (highContrast) {
        for (int style = 0; style <= STYLE_MAX; ++style)
            if (style < STYLE_DEFAULT || style > STYLE_LASTPREDEFINED)
                SendMessageW(editor, SCI_STYLESETFORE, style, GetSysColor(COLOR_WINDOWTEXT));
    }
}

void HighlightMatchingBrackets(HWND editor, Language language) {
    const auto caret = SendMessageW(editor, SCI_GETCURRENTPOS, 0, 0);
    const auto operatorStyle = OperatorStyle(language);
    if (operatorStyle < 0 && language != Language::html)
        return;
    constexpr std::string_view brackets = "()[]{}";
    for (const auto position : {caret - 1, caret}) {
        if (position < 0)
            continue;
        const auto bracket = brackets.find(static_cast<char>(SendMessageW(editor, SCI_GETCHARAT, position, 0)));
        if (bracket == brackets.npos)
            continue;
        const auto styled = SendMessageW(editor, SCI_GETENDSTYLED, 0, 0);
        if (position >= styled)
            SendMessageW(editor, SCI_COLOURISE, styled, position + 1);
        const auto style = SendMessageW(editor, SCI_GETSTYLEAT, position, 0);
        if (style != operatorStyle && !(language == Language::html && (style == SCE_HJ_SYMBOLS || style == SCE_HJA_SYMBOLS)))
            continue;
        const auto match = SendMessageW(editor, SCI_BRACEMATCH, position, 0);
        if (match < 0) {
            SendMessageW(editor, SCI_BRACEBADLIGHT, position, 0);
        } else {
            constexpr COLORREF colors[]{RGB(223, 235, 255), RGB(215, 242, 231), RGB(239, 223, 251)};
            const bool highContrast = HighContrast();
            const auto background = highContrast ? GetSysColor(COLOR_HIGHLIGHT) : colors[bracket / 2];
            if (SendMessageW(editor, SCI_STYLEGETBACK, STYLE_BRACELIGHT, 0) != background)
                SendMessageW(editor, SCI_STYLESETBACK, STYLE_BRACELIGHT, background);
            SendMessageW(editor, SCI_BRACEHIGHLIGHT, position, match);
        }
        return;
    }
    SendMessageW(editor, SCI_BRACEHIGHLIGHT, static_cast<WPARAM>(-1), -1);
}
