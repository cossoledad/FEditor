#include "print_document.h"

#include <commdlg.h>
#include <algorithm>
#include <string>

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
}

void PrintEditorDocument(HWND owner, HWND document, const wchar_t* title, bool printSelection) {
    const auto error = [&] { MessageBoxW(owner, Tr(L"Windows could not print the document."),
                                          Tr(L"Print"), MB_OK | MB_ICONERROR); };
    const auto start = SendMessageW(document, SCI_GETSELECTIONSTART, 0, 0);
    const auto end = SendMessageW(document, SCI_GETSELECTIONEND, 0, 0);
    PrintResources resources;
    auto& settings = resources.dialog;
    settings.hwndOwner = owner;
    settings.Flags = PD_RETURNDC | PD_NOPAGENUMS | PD_USEDEVMODECOPIESANDCOLLATE |
                     (printSelection && start < end ? 0 : PD_NOSELECTION);
    if (!PrintDlgW(&settings)) {
        if (CommDlgExtendedError())
            error();
        return;
    }
    const auto dc = settings.hDC;
    const int width = GetDeviceCaps(dc, HORZRES), height = GetDeviceCaps(dc, VERTRES);
    const int xOffset = GetDeviceCaps(dc, PHYSICALOFFSETX), yOffset = GetDeviceCaps(dc, PHYSICALOFFSETY);
    const int marginX = GetDeviceCaps(dc, LOGPIXELSX) / 2, marginY = GetDeviceCaps(dc, LOGPIXELSY) / 2;
    Sci_RangeToFormatFull page{};
    page.hdc = page.hdcTarget = dc;
    page.rcPage = {0, 0, width, height};
    const int paperWidth = std::max(width + xOffset, GetDeviceCaps(dc, PHYSICALWIDTH));
    const int paperHeight = std::max(height + yOffset, GetDeviceCaps(dc, PHYSICALHEIGHT));
    page.rc = {std::max(0, marginX - xOffset), std::max(0, marginY - yOffset),
               std::min(width, paperWidth - marginX - xOffset), std::min(height, paperHeight - marginY - yOffset)};
    if (page.rc.right <= page.rc.left || page.rc.bottom <= page.rc.top) {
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
        const auto next = page.chrg.cpMin < page.chrg.cpMax ?
            SendMessageW(document, SCI_FORMATRANGEFULL, TRUE, reinterpret_cast<LPARAM>(&page)) : page.chrg.cpMax;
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
