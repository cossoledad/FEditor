#include "print_document.h"

#include <commdlg.h>
#include <algorithm>
#include <string>
#include <vector>

#include "Scintilla.h"
#include "localization.h"
#include "resource.h"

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

struct Preview {
    HWND document;
    PageLayout layout;
    std::vector<Sci_Position> starts{0};
    Sci_Position length = SendMessageW(document, SCI_GETLENGTH, 0, 0);
    std::size_t index = 0;
    HENHMETAFILE image = nullptr;
    bool more = false;
    ~Preview() { if (image) DeleteEnhMetaFile(image); }

    void Render(HWND dialog) {
        if (image) DeleteEnhMetaFile(image);
        image = nullptr;
        more = false;
        auto range = layout.range;
        auto frame = RECT{0, 0, MulDiv(range.rcPage.right, 2540, layout.dpiX),
                                MulDiv(range.rcPage.bottom, 2540, layout.dpiY)};
        if (const auto recording = CreateEnhMetaFileW(static_cast<HDC>(range.hdcTarget), nullptr, &frame, nullptr)) {
            range.hdc = recording;
            range.chrg = {starts[index], length};
            const auto next = RenderPage(document, range);
            image = CloseEnhMetaFile(recording);
            if (next <= starts[index] && starts[index] < length && image) {
                DeleteEnhMetaFile(image);
                image = nullptr;
            }
            more = image && next < length;
            if (more && starts.size() == index + 1)
                starts.push_back(next);
        }
        const auto label = !image ? std::wstring(Tr(L"Page unavailable.")) :
            TrFormat(L"Page {}", index + 1);
        SetDlgItemTextW(dialog, IDC_PREVIEW_STATUS, label.c_str());
        EnableWindow(GetDlgItem(dialog, IDC_PREVIEW_PREVIOUS), index != 0);
        EnableWindow(GetDlgItem(dialog, IDC_PREVIEW_NEXT), more);
        InvalidateRect(GetDlgItem(dialog, IDC_PREVIEW_PAGE), nullptr, FALSE);
    }

    void Paint(const DRAWITEMSTRUCT& item) const {
        const auto& bounds = item.rcItem;
        FillRect(item.hDC, &bounds, GetSysColorBrush(COLOR_APPWORKSPACE));
        if (!image)
            return;
        const auto physicalWidth = MulDiv(layout.paper.cx, 2540, layout.dpiX);
        const auto physicalHeight = MulDiv(layout.paper.cy, 2540, layout.dpiY);
        int width = static_cast<int>(bounds.right - bounds.left) - 12;
        int height = std::min(static_cast<int>(bounds.bottom - bounds.top) - 12,
                              MulDiv(width, physicalHeight, physicalWidth));
        if (width <= 0 || height <= 0)
            return;
        width = MulDiv(height, physicalWidth, physicalHeight);
        const auto left = (bounds.left + bounds.right - width) / 2;
        const auto top = (bounds.top + bounds.bottom - height) / 2;
        RECT paper{left, top, left + width, top + height};
        FillRect(item.hDC, &paper, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        RECT printable{left + MulDiv(layout.offset.x, width, layout.paper.cx),
                       top + MulDiv(layout.offset.y, height, layout.paper.cy),
                       left + MulDiv(layout.offset.x + layout.range.rcPage.right, width, layout.paper.cx),
                       top + MulDiv(layout.offset.y + layout.range.rcPage.bottom, height, layout.paper.cy)};
        PlayEnhMetaFile(item.hDC, image, &printable);
        FrameRect(item.hDC, &paper, GetSysColorBrush(COLOR_WINDOWFRAME));
    }
};

INT_PTR CALLBACK PreviewProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    auto preview = reinterpret_cast<Preview*>(GetWindowLongPtrW(dialog, DWLP_USER));
    switch (message) {
    case WM_INITDIALOG:
        preview = reinterpret_cast<Preview*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        SetWindowTextW(dialog, Tr(L"Print Preview"));
        SetDlgItemTextW(dialog, IDC_PREVIEW_PREVIOUS, Tr(L"Previous Page"));
        SetDlgItemTextW(dialog, IDC_PREVIEW_NEXT, Tr(L"Next Page"));
        SetDlgItemTextW(dialog, IDC_PREVIEW_PRINT, Tr(L"Print…"));
        SetDlgItemTextW(dialog, IDCANCEL, Tr(L"Close"));
        preview->Render(dialog);
        return TRUE;
    case WM_DRAWITEM:
        if (wParam == IDC_PREVIEW_PAGE && preview) {
            preview->Paint(*reinterpret_cast<const DRAWITEMSTRUCT*>(lParam));
            return TRUE;
        }
        break;
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDC_PREVIEW_PREVIOUS:
            if (preview->index > 0) --preview->index;
            preview->Render(dialog);
            return TRUE;
        case IDC_PREVIEW_NEXT:
            if (preview->more) ++preview->index;
            preview->Render(dialog);
            return TRUE;
        case IDC_PREVIEW_PRINT:
        case IDCANCEL:
            EndDialog(dialog, LOWORD(wParam));
            return TRUE;
        }
    }
    return FALSE;
}
}

bool PreviewEditorDocument(HWND owner, HWND document) {
    PrintResources printer;
    printer.dialog.Flags = PD_RETURNDEFAULT | PD_RETURNDC;
    PrintDlgW(&printer.dialog);
    const auto screen = printer.dialog.hDC ? nullptr : GetDC(owner);
    PageLayout layout(printer.dialog.hDC ? printer.dialog.hDC : screen, printer.dialog.hDC != nullptr);
    INT_PTR action = -1;
    if (layout.Valid()) {
        PrintStyles styles(document);
        Preview preview{document, layout};
        action = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_PRINT_PREVIEW), owner,
                                 PreviewProc, reinterpret_cast<LPARAM>(&preview));
    }
    if (screen) ReleaseDC(owner, screen);
    if (action == -1)
        MessageBoxW(owner, Tr(L"Preview unavailable."), Tr(L"Print Preview"), MB_OK | MB_ICONERROR);
    return action == IDC_PREVIEW_PRINT;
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
