#include "font_dialog.h"

#include <array>
#include <commdlg.h>
#include <utility>

#include "editor_settings.h"
#include "localization.h"
#include "resource.h"

namespace {
constexpr int minSize = 6;
constexpr int maxSize = 72;

struct FontDialog {
    EditorSettings settings;
    std::array<HFONT, 2> previews{};

    ~FontDialog() {
        for (const auto font : previews)
            if (font)
                DeleteObject(font);
    }

    LOGFONTW Font(HWND dialog, bool chinese) const {
        LOGFONTW font{};
        font.lfHeight = -MulDiv(settings.fontSize, GetDpiForWindow(dialog), 72);
        font.lfCharSet = DEFAULT_CHARSET;
        const auto& face = chinese && !settings.chineseFontFace.empty() ? settings.chineseFontFace : settings.fontFace;
        lstrcpynW(font.lfFaceName, face.c_str(), LF_FACESIZE);
        return font;
    }

    void Refresh(HWND dialog) {
        SetDlgItemTextW(dialog, IDC_FONT_LATIN_FACE, settings.fontFace.c_str());
        SetDlgItemTextW(dialog, IDC_FONT_CHINESE_FACE,
                        settings.chineseFontFace.empty() ? Tr(L"Automatic") : settings.chineseFontFace.c_str());
        constexpr int controls[]{IDC_FONT_LATIN_PREVIEW, IDC_FONT_CHINESE_PREVIEW};
        for (std::size_t i = 0; i < previews.size(); ++i) {
            const auto font = Font(dialog, i != 0);
            if (const auto replacement = CreateFontIndirectW(&font)) {
                SendDlgItemMessageW(dialog, controls[i], WM_SETFONT, reinterpret_cast<WPARAM>(replacement), TRUE);
                if (const auto previous = std::exchange(previews[i], replacement))
                    DeleteObject(previous);
            }
        }
    }

    void Choose(HWND dialog, bool chinese) {
        auto font = Font(dialog, chinese);
        if (chinese && settings.chineseFontFace.empty())
            lstrcpynW(font.lfFaceName, L"Microsoft YaHei", LF_FACESIZE);
        CHOOSEFONTW picker{sizeof(picker)};
        picker.hwndOwner = dialog;
        picker.lpLogFont = &font;
        picker.Flags = CF_SCREENFONTS | CF_INITTOLOGFONTSTRUCT | CF_NOSIZESEL | CF_NOVERTFONTS |
                       (chinese ? 0 : CF_FIXEDPITCHONLY);
        if (ChooseFontW(&picker)) {
            const auto face = HorizontalFontFace(font.lfFaceName);
            if (face.empty())
                return;
            (chinese ? settings.chineseFontFace : settings.fontFace) = face;
            Refresh(dialog);
        }
    }
};

INT_PTR CALLBACK FontDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* data = reinterpret_cast<FontDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (message == WM_INITDIALOG) {
        data = reinterpret_cast<FontDialog*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(data));
        SetWindowTextW(dialog, Tr(L"Editor Font"));
        for (const auto& [id, label] : {std::pair{IDC_FONT_LATIN_LABEL, L"Latin font"},
                {IDC_FONT_CHINESE_LABEL, L"Chinese font"}, {IDC_FONT_SIZE_LABEL, L"Size (pt)"},
                {IDC_FONT_PREVIEW_LABEL, L"Preview"}, {IDC_FONT_LATIN_CHOOSE, L"Choose"},
                {IDC_FONT_CHINESE_CHOOSE, L"Choose"}, {IDC_FONT_RESET, L"Reset"},
                {IDOK, L"OK"}, {IDCANCEL, L"Cancel"}})
            SetDlgItemTextW(dialog, id, Tr(label));
        SetDlgItemTextW(dialog, IDC_FONT_CHINESE_PREVIEW, L"将要");
        SendDlgItemMessageW(dialog, IDC_FONT_SIZE, EM_SETLIMITTEXT, 2, 0);
        SetDlgItemInt(dialog, IDC_FONT_SIZE, data->settings.fontSize, FALSE);
        data->Refresh(dialog);
        return TRUE;
    }
    if (!data)
        return FALSE;
    if (message == WM_DPICHANGED) {
        data->Refresh(dialog);
        return FALSE;
    }
    if (message != WM_COMMAND)
        return FALSE;
    switch (LOWORD(wParam)) {
    case IDC_FONT_LATIN_CHOOSE: data->Choose(dialog, false); return TRUE;
    case IDC_FONT_CHINESE_CHOOSE: data->Choose(dialog, true); return TRUE;
    case IDC_FONT_SIZE:
        if (HIWORD(wParam) == EN_CHANGE) {
            BOOL parsed = FALSE;
            const auto size = GetDlgItemInt(dialog, IDC_FONT_SIZE, &parsed, FALSE);
            const bool valid = parsed && size >= minSize && size <= maxSize;
            EnableWindow(GetDlgItem(dialog, IDOK), valid);
            if (valid) {
                data->settings.fontSize = static_cast<int>(size);
                data->Refresh(dialog);
            }
        }
        return TRUE;
    case IDC_FONT_RESET: {
        const EditorSettings defaults;
        data->settings.fontFace = defaults.fontFace;
        data->settings.chineseFontFace = defaults.chineseFontFace;
        SetDlgItemInt(dialog, IDC_FONT_SIZE, defaults.fontSize, FALSE);
        data->Refresh(dialog);
        return TRUE;
    }
    case IDOK:
        if (IsWindowEnabled(GetDlgItem(dialog, IDOK)))
            EndDialog(dialog, IDOK);
        return TRUE;
    case IDCANCEL: EndDialog(dialog, IDCANCEL); return TRUE;
    default: return FALSE;
    }
}
}

bool EditEditorFonts(HWND owner, HINSTANCE instance, EditorSettings& settings) {
    FontDialog dialog{settings};
    if (DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_EDITOR_FONT), owner, FontDialogProc,
                        reinterpret_cast<LPARAM>(&dialog)) != IDOK)
        return false;
    settings.fontFace = std::move(dialog.settings.fontFace);
    settings.chineseFontFace = std::move(dialog.settings.chineseFontFace);
    settings.fontSize = dialog.settings.fontSize;
    return true;
}
