#include <iostream>
#include <string_view>

#include "Scintilla.h"
#include "SciLexer.h"
#include "syntax.h"
#include "icon_manager.h"
#include "editor_fonts.h"
#include "editor_settings.h"
#include <dwrite.h>
#include <wrl/client.h>

bool CheckChineseLayout() {
    using Microsoft::WRL::ComPtr;
    ComPtr<IDWriteFactory> factory;
    ComPtr<IDWriteTextFormat> format;
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(factory.GetAddressOf()))) ||
        FAILED(factory->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 16, L"en-US", &format)) ||
        FAILED(factory->CreateTextLayout(L"A将要B", 4, format.Get(), 150, 40, &layout)))
        return false;
    SetChineseEditorFace(EditorSettings{}.chineseFontFace);
    ApplyChineseEditorFace(layout.Get(), L"A将要B");
    wchar_t name[64]{};
    for (UINT32 i = 0; i < 4; ++i) {
        const bool chinese = i == 1 || i == 2;
        if (FAILED(layout->GetFontFamilyName(i, name, 64)) ||
            std::wstring_view(name) != (chinese ? L"Microsoft YaHei" : L"Consolas") ||
            FAILED(layout->GetLocaleName(i, name, 64)) ||
            lstrcmpiW(name, chinese ? L"zh-CN" : L"en-US") != 0)
            return false;
    }
    return true;
}

bool CheckIcons() {
    for (const int size : {12, 16, 20, 24, 32}) {
        for (const auto id : {IconId::pin, IconId::close, IconId::add, IconId::match, IconId::bookmark,
                              IconId::expand, IconId::fold, IconId::search, IconId::file, IconId::folder,
                              IconId::save, IconId::undo, IconId::redo, IconId::download}) {
            const auto image = IconManager::Bitmap(id, size, RGB(0, 128, 255));
            BITMAP info{};
            if (!image || image != IconManager::Bitmap(id, size, RGB(0, 128, 255)) ||
                !GetObjectW(image, sizeof(info), &info) || info.bmWidth != size || info.bmHeight != size)
                return false;
            const auto data = static_cast<const unsigned char*>(info.bmBits);
            bool ink = false, clear = false;
            for (int i = 0; i < size * size * 4; i += 4) {
                if (data[i] != data[i + 3] || data[i + 1] > data[i] || data[i + 2])
                    return false;
                ink |= data[i] > 127;
                clear |= data[i] == 0;
            }
            if (!ink || !clear)
                return false;
        }
    }
    return true;
}

int main() {
    if (!CheckIcons())
        return 1;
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
    const bool fonts = CheckChineseLayout();
    if (!fonts)
        std::cerr << "Unexpected DirectWrite font or locale for Chinese text.\n";
    bool passed =
        check(Language::markdown, "# Title\n\n**bold**", "Title", SCE_MARKDOWN_HEADER1) &&
        check(Language::markdown, "# Title\n\n**bold**", "bold", SCE_MARKDOWN_STRONG1) &&
        check(Language::html, "<p class=\"lead\">Hi</p>", "class", SCE_H_ATTRIBUTE) &&
        check(Language::html, "<script>const x = [1];</script>", "const", SCE_HJ_KEYWORD) &&
        check(Language::sql, "SELECT 42 FROM orders;", "SELECT", SCE_SQL_WORD) &&
        check(Language::java, "public class Demo {}", "public", SCE_C_WORD) &&
        check(Language::visualBasic, "Sub Main()\r\nEnd Sub", "Sub", SCE_B_KEYWORD) &&
        check(Language::powerShell, "Get-ChildItem $path", "Get-ChildItem", SCE_POWERSHELL_CMDLET) &&
        check(Language::typeScript, "interface User {}", "interface", SCE_C_WORD) &&
        check(Language::cSharp, "using System;", "using", SCE_C_WORD) &&
        check(Language::go, "func main() {}", "func", SCE_C_WORD) &&
        check(Language::rust, "fn main() {}", "fn", SCE_RUST_WORD) &&
        check(Language::css, ".page { color: red; }", "page", SCE_CSS_CLASS) &&
        check(Language::ini, "[editor]", "editor", SCE_PROPS_SECTION) &&
        check(Language::yaml, "name: demo", "name", SCE_YAML_IDENTIFIER) &&
        check(Language::toml, "[package]", "package", SCE_TOML_TABLE) &&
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
    return passed && fonts ? 0 : 1;
}
