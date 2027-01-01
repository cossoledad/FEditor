#include "pdf_layout.h"
#include "localization.h"
#include "resource.h"
#include "portable.h"
#include <fstream>
#include <iomanip>

namespace {
struct PaperSize {
    const wchar_t* name;
    int width, height, id;
};
constexpr PaperSize sizes[]{
    {L"A4", 2100, 2970, DMPAPER_A4}, {L"A3", 2970, 4200, DMPAPER_A3}, {L"A5", 1480, 2100, DMPAPER_A5},
    {L"Letter", 2159, 2794, DMPAPER_LETTER}, {L"Legal", 2159, 3556, DMPAPER_LEGAL}
};
}

bool PdfLayout::Valid() const {
    return width >= 600 && width <= 6000 && height >= 600 && height <= 6000 &&
        left >= 0 && right >= 0 && top >= 0 && bottom >= 0 &&
        left <= 250 && right <= 250 && top <= 250 && bottom <= 250 &&
        width - (left + right) * 10 >= 400 && height - (top + bottom) * 10 >= 400 &&
        (header.empty() || top >= 10) && ((footer.empty() && !number) || bottom >= 10) &&
        number >= 0 && number <= 3;
}

int PdfLayout::Paper() const {
    for (auto size : sizes)
        if (width == size.width && height == size.height)
            return size.id;
    return 0;
}

namespace {
std::wstring Value(HWND dialog, int id) {
    wchar_t text[121]{};
    GetDlgItemTextW(dialog, id, text, 121);
    return text;
}

void Dimensions(HWND dialog, int w, int h) {
    auto write = [&](int id, int size) {
        const auto text = std::format(L"{:g}", size / 10.0);
        SetDlgItemTextW(dialog, id, text.c_str());
    };
    write(IDC_PDF_WIDTH, w);
    write(IDC_PDF_HEIGHT, h);
}

int Dimension(HWND dialog, int control) {
    auto text = Value(dialog, control);
    if (text.empty() || text.find_first_not_of(L"0123456789.,") != text.npos)
        return 0;
    auto point = text.find_first_of(L".,");
    if (point == text.npos)
        return _wtoi(text.c_str()) * 10;
    if (!point || point + 2 != text.size())
        return 0;
    return _wtoi(text.c_str()) * 10 + (text.back() - L'0');
}

void Fill(HWND dialog, const PdfLayout& data) {
    Dimensions(dialog, data.width, data.height);
    SetDlgItemInt(dialog, IDC_PDF_LEFT, data.left, FALSE);
    SetDlgItemInt(dialog, IDC_PDF_RIGHT, data.right, FALSE);
    SetDlgItemInt(dialog, IDC_PDF_TOP, data.top, FALSE);
    SetDlgItemInt(dialog, IDC_PDF_BOTTOM, data.bottom, FALSE);
    SetDlgItemTextW(dialog, IDC_PDF_HEADER, data.header.c_str());
    SetDlgItemTextW(dialog, IDC_PDF_FOOTER, data.footer.c_str());
    SendDlgItemMessageW(dialog, IDC_PDF_NUMBER, CB_SETCURSEL, data.number, 0);
}

INT_PTR CALLBACK LayoutProc(HWND dialog, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, l);
        SetWindowTextW(dialog, Tr(L"Export Markdown as PDF"));
        for (const auto& [id, text] : {std::pair{IDC_PDF_SIZE_LABEL, L"Paper"},
             {IDC_PDF_WIDTH_LABEL, L"Width (mm)"}, {IDC_PDF_HEIGHT_LABEL, L"Height (mm)"},
             {IDC_PDF_SWAP, L"Swap W/H"}, {IDC_PDF_MARGINS, L"Margins (mm)"},
             {IDC_PDF_LEFT_LABEL, L"Left"}, {IDC_PDF_RIGHT_LABEL, L"Right"},
             {IDC_PDF_TOP_LABEL, L"Top"}, {IDC_PDF_BOTTOM_LABEL, L"Bottom"},
             {IDC_PDF_HEADER_LABEL, L"Header"}, {IDC_PDF_FOOTER_LABEL, L"Footer"},
             {IDC_PDF_NUMBER_LABEL, L"Page number"}, {IDC_PDF_RESET, L"Reset"},
             {IDC_PDF_HINT, L"Use {page} in the header or footer for the current page."},
             {IDOK, L"Continue"}, {IDCANCEL, L"Cancel"}})
            SetDlgItemTextW(dialog, id, Tr(text));
        auto add = [&](int id, const wchar_t* label) {
            SendDlgItemMessageW(dialog, id, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
        };
        for (const auto size : sizes)
            add(IDC_PDF_PAPER, size.name);
        add(IDC_PDF_PAPER, Tr(L"Custom"));
        for (auto label : {L"Off", L"Left", L"Center", L"Right"})
            add(IDC_PDF_NUMBER, Tr(label));
        for (int id = IDC_PDF_WIDTH; id <= IDC_PDF_FOOTER; ++id)
            SendDlgItemMessageW(dialog, id, EM_SETLIMITTEXT, id >= IDC_PDF_HEADER ? 120 : 5, 0);
        Fill(dialog, *reinterpret_cast<PdfLayout*>(l));
        return TRUE;
    }
    if (msg != WM_COMMAND)
        return FALSE;
    const auto id = LOWORD(w);
    if (id == IDCANCEL) {
        EndDialog(dialog, IDCANCEL);
    } else if (id == IDC_PDF_RESET) {
        Fill(dialog, {});
    } else if (id == IDC_PDF_SWAP) {
        Dimensions(dialog, Dimension(dialog, IDC_PDF_HEIGHT), Dimension(dialog, IDC_PDF_WIDTH));
    } else if (id == IDC_PDF_PAPER && HIWORD(w) == CBN_SELCHANGE) {
        const auto i = static_cast<size_t>(SendDlgItemMessageW(dialog, id, CB_GETCURSEL, 0, 0));
        if (i < std::size(sizes))
            Dimensions(dialog, sizes[i].width, sizes[i].height);
        else {
            SetFocus(GetDlgItem(dialog, IDC_PDF_WIDTH));
            SendDlgItemMessageW(dialog, IDC_PDF_WIDTH, EM_SETSEL, 0, -1);
        }
    } else if ((id == IDC_PDF_WIDTH || id == IDC_PDF_HEIGHT) && HIWORD(w) == EN_CHANGE) {
        const auto width = Dimension(dialog, IDC_PDF_WIDTH), height = Dimension(dialog, IDC_PDF_HEIGHT);
        std::size_t i = 0;
        while (i < std::size(sizes) && (width != sizes[i].width || height != sizes[i].height)) ++i;
        SendDlgItemMessageW(dialog, IDC_PDF_PAPER, CB_SETCURSEL, i, 0);
    } else if (id == IDOK) {
        auto margin = [&](int field) {
            BOOL valid{};
            int value = GetDlgItemInt(dialog, field, &valid, FALSE);
            return valid ? value : -1;
        };
        PdfLayout data{Dimension(dialog, IDC_PDF_WIDTH), Dimension(dialog, IDC_PDF_HEIGHT),
            margin(IDC_PDF_LEFT), margin(IDC_PDF_RIGHT), margin(IDC_PDF_TOP), margin(IDC_PDF_BOTTOM),
            Value(dialog, IDC_PDF_HEADER), Value(dialog, IDC_PDF_FOOTER),
            static_cast<int>(SendDlgItemMessageW(dialog, IDC_PDF_NUMBER, CB_GETCURSEL, 0, 0))};
        if (!data.Valid()) {
            MessageBoxW(dialog, Tr(L"Use 60–600 mm paper, at least 40 mm of content and 10 mm for each active header or footer."),
                        L"FEditor", MB_OK | MB_ICONWARNING);
            return TRUE;
        }
        *reinterpret_cast<PdfLayout*>(GetWindowLongPtrW(dialog, DWLP_USER)) = std::move(data);
        EndDialog(dialog, IDOK);
    } else return FALSE;
    return TRUE;
}
}

bool ConfigurePdf(HWND owner, PdfLayout& layout) {
    const auto directory = PortableDataDirectory();
    const auto path = directory / L"pdf.ini";
    std::error_code error;
    if (!directory.empty() && std::filesystem::file_size(path, error) < 2048) {
        std::ifstream input(path, std::ios::binary);
        PdfLayout last;
        std::string header, footer;
        if (input >> last.width >> last.height >> last.left >> last.right >> last.top >> last.bottom >>
            last.number >> std::quoted(header) >> std::quoted(footer)) {
            last.header = ToWide(header);
            last.footer = ToWide(footer);
            if (last.Valid()) layout = std::move(last);
        }
    }
    if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_PDF), owner, LayoutProc,
                        reinterpret_cast<LPARAM>(&layout)) != IDOK)
        return false;
    if (!directory.empty()) {
        std::filesystem::create_directories(directory, error);
        std::ofstream output(path, std::ios::binary);
        output << layout.width << ' ' << layout.height << ' ' << layout.left << ' ' << layout.right << ' '
               << layout.top << ' ' << layout.bottom << ' ' << layout.number << '\n'
               << std::quoted(ToUtf8(layout.header)) << '\n' << std::quoted(ToUtf8(layout.footer)) << '\n';
    }
    return true;
}
