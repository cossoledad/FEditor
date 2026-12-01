#include "print_document.h"

#include <commdlg.h>
#include <algorithm>

#include "Scintilla.h"
#include "localization.h"

namespace {
struct PrintResources {
    PRINTDLGW dialog{sizeof(dialog)};
    ~PrintResources() {
        if (dialog.hDC) DeleteDC(dialog.hDC);
        if (dialog.hDevMode) GlobalFree(dialog.hDevMode);
        if (dialog.hDevNames) GlobalFree(dialog.hDevNames);
    }
};

struct PrintStyles {
    HWND editor;
    LRESULT colour = SendMessageW(editor, SCI_GETPRINTCOLOURMODE, 0, 0);
    LRESULT wrap = SendMessageW(editor, SCI_GETPRINTWRAPMODE, 0, 0);
    LRESULT ends = SendMessageW(editor, SCI_GETVIEWEOL, 0, 0);
    LRESULT spaces = SendMessageW(editor, SCI_GETVIEWWS, 0, 0);
    explicit PrintStyles(HWND editorWindow) : editor(editorWindow) {
        SendMessageW(editor, SCI_SETPRINTCOLOURMODE, SC_PRINT_COLOURONWHITE, 0);
        SendMessageW(editor, SCI_SETPRINTWRAPMODE, SC_WRAP_CHAR, 0);
        SendMessageW(editor, SCI_SETVIEWEOL, 0, 0);
        SendMessageW(editor, SCI_SETVIEWWS, SCWS_INVISIBLE, 0);
    }
    ~PrintStyles() {
        SendMessageW(editor, SCI_FORMATRANGEFULL, 0, 0);
        SendMessageW(editor, SCI_SETPRINTCOLOURMODE, colour, 0);
        SendMessageW(editor, SCI_SETPRINTWRAPMODE, wrap, 0);
        SendMessageW(editor, SCI_SETVIEWEOL, ends, 0);
        SendMessageW(editor, SCI_SETVIEWWS, spaces, 0);
    }
};

struct PageLayout {
    Sci_RangeToFormatFull range{};
    SIZE paper{};
    POINT offset{};
    int dpiX;
    int dpiY;

    PageLayout(HDC dc, bool printer) : dpiX(GetDeviceCaps(dc, LOGPIXELSX)), dpiY(GetDeviceCaps(dc, LOGPIXELSY)) {
        const int width = printer ? GetDeviceCaps(dc, HORZRES) : MulDiv(85, dpiX, 10);
        const int height = printer ? GetDeviceCaps(dc, VERTRES) : 11 * dpiY;
        offset = {printer ? GetDeviceCaps(dc, PHYSICALOFFSETX) : 0,
                  printer ? GetDeviceCaps(dc, PHYSICALOFFSETY) : 0};
        paper = {std::max<LONG>(width + offset.x, printer ? GetDeviceCaps(dc, PHYSICALWIDTH) : width),
                 std::max<LONG>(height + offset.y, printer ? GetDeviceCaps(dc, PHYSICALHEIGHT) : height)};
        const int marginX = dpiX / 2, marginY = dpiY / 2;
        range.hdc = range.hdcTarget = dc;
        range.rcPage = {0, 0, width, height};
        range.rc = {std::max<LONG>(0, marginX - offset.x), std::max<LONG>(0, marginY - offset.y),
                    std::min<LONG>(width, paper.cx - marginX - offset.x),
                    std::min<LONG>(height, paper.cy - marginY - offset.y)};
    }
    bool Valid() const { return dpiX > 0 && dpiY > 0 && range.rc.right > range.rc.left && range.rc.bottom > range.rc.top; }
};

Sci_Position RenderPage(HWND document, Sci_RangeToFormatFull& range) {
    return range.chrg.cpMin < range.chrg.cpMax ?
        SendMessageW(document, SCI_FORMATRANGEFULL, TRUE, reinterpret_cast<LPARAM>(&range)) : range.chrg.cpMax;
}

}

void PrintEditorDocument(HWND owner, HWND document, const wchar_t* title, bool printSelection, bool selectByDefault) {
    const auto error = [&] { MessageBoxW(owner, Tr(L"Printing failed."),
                                          Tr(L"Print"), MB_OK | MB_ICONERROR); };
    const auto start = SendMessageW(document, SCI_GETSELECTIONSTART, 0, 0);
    const auto end = SendMessageW(document, SCI_GETSELECTIONEND, 0, 0);
    PrintResources resources;
    auto& settings = resources.dialog;
    settings.hwndOwner = owner;
    settings.Flags = PD_RETURNDC | PD_NOPAGENUMS | PD_USEDEVMODECOPIESANDCOLLATE |
                     (printSelection && start < end ? (selectByDefault ? PD_SELECTION : 0) : PD_NOSELECTION);
    if (!PrintDlgW(&settings)) {
        if (CommDlgExtendedError())
            error();
        return;
    }
    const auto dc = settings.hDC;
    PageLayout layout(dc, true);
    auto& page = layout.range;
    if (!layout.Valid()) {
        error();
        return;
    }
    const bool selection = (settings.Flags & PD_SELECTION) != 0;
    page.chrg = {selection ? start : 0, selection ? end : SendMessageW(document, SCI_GETLENGTH, 0, 0)};
    const DOCINFOW info{sizeof(info), title, (settings.Flags & PD_PRINTTOFILE) ? L"FILE:" : nullptr};
    if (StartDocW(dc, &info) <= 0) {
        error();
        return;
    }
    PrintStyles styles(document);
    do {
        if (StartPage(dc) <= 0) {
            AbortDoc(dc);
            error();
            return;
        }
        const auto next = RenderPage(document, page);
        if ((next <= page.chrg.cpMin && page.chrg.cpMin < page.chrg.cpMax) || EndPage(dc) <= 0) {
            AbortDoc(dc);
            error();
            return;
        }
        page.chrg.cpMin = next;
    } while (page.chrg.cpMin < page.chrg.cpMax);
    if (EndDoc(dc) <= 0)
        error();
}
