#include "editor_fonts.h"

#include <dwrite.h>
#include <string>

namespace {
// Scintilla creates and measures layouts on the UI thread for the selected editor.
std::wstring chineseFace;
}

void SetChineseEditorFace(std::wstring_view face) { chineseFace = face; }

bool IsCjkEditorCharacter(unsigned cp) noexcept {
    return (cp >= 0x2e80 && cp <= 0x303f) || (cp >= 0x3100 && cp <= 0x31bf) ||
           (cp >= 0x31c0 && cp <= 0x31ef) || (cp >= 0x3400 && cp <= 0x4dbf) ||
           (cp >= 0x4e00 && cp <= 0x9fff) || (cp >= 0xf900 && cp <= 0xfaff) ||
           (cp >= 0xfe10 && cp <= 0xfe6f) || (cp >= 0xff01 && cp <= 0xff60) ||
           (cp >= 0x20000 && cp <= 0x323af);
}

void ApplyChineseEditorFace(IDWriteTextLayout* layout, std::wstring_view text) noexcept {
    if (chineseFace.empty() || text.empty())
        return;
    UINT32 start = 0, length = 0;
    const auto apply = [&] {
        if (length) {
            layout->SetFontFamilyName(chineseFace.c_str(), {start, length});
            layout->SetLocaleName(L"zh-CN", {start, length});
        }
        length = 0;
    };
    for (UINT32 i = 0; i < text.size();) {
        const auto offset = i;
        unsigned cp = text[i++];
        if (cp >= 0xd800 && cp <= 0xdbff && i < text.size() && text[i] >= 0xdc00 && text[i] <= 0xdfff)
            cp = 0x10000 + ((cp - 0xd800) << 10) + (text[i++] - 0xdc00);
        if (IsCjkEditorCharacter(cp)) {
            if (!length)
                start = offset;
            length += i - offset;
        } else {
            apply();
        }
    }
    apply();
}
