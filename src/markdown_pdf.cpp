#include "markdown_pdf.h"
#include "pdf_html.h"
#include "markdown_preview.h"
#include "background_writer.h"
#include "localization.h"

#include <commctrl.h>
#include <commdlg.h>
#include <ole2.h>
#include <richedit.h>
#include <winspool.h>
#include <algorithm>
#include <fstream>
#include <thread>

namespace {
using namespace std::chrono_literals;
using Path = std::filesystem::path;

// Never fall back to the default printer, even if a queue was renamed.
HDC OpenPdfDevice(int paper) {
    wchar_t name[] = L"Microsoft Print to PDF";
    HANDLE printer{};
    if (!OpenPrinterW(name, &printer, nullptr))
        return nullptr;
    struct Close { HANDLE handle; ~Close() { ClosePrinter(handle); } } close{printer};
    DWORD bytes = 0;
    GetPrinterW(printer, 2, nullptr, 0, &bytes);
    std::vector<BYTE> buffer(bytes);
    if (!bytes || !GetPrinterW(printer, 2, buffer.data(), bytes, &bytes))
        return nullptr;
    const auto info = reinterpret_cast<PRINTER_INFO_2W*>(buffer.data());
    if (!info->pDriverName || _wcsicmp(info->pDriverName, name) || !info->pDevMode ||
        (info->Attributes & PRINTER_ATTRIBUTE_NETWORK))
        return nullptr;
    auto& mode = *info->pDevMode;
    mode.dmFields &= ~(DM_PAPERLENGTH | DM_PAPERWIDTH);
    mode.dmFields |= DM_PAPERSIZE | DM_ORIENTATION | DM_COLOR | DM_COPIES;
    mode.dmPaperSize = static_cast<short>(paper);
    mode.dmOrientation = DMORIENT_PORTRAIT;
    mode.dmColor = DMCOLOR_COLOR;
    mode.dmCopies = 1;
    return CreateDCW(L"WINSPOOL", name, nullptr, &mode);
}

struct Output {
    Path path;
    ~Output() { if (!path.empty()) DeleteFileW(path.c_str()); }

    bool Reserve(const Path& destination) {
        GUID id{};
        wchar_t name[40]{};
        if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, 40))
            return false;
        auto file = destination.parent_path() / (std::wstring(L".feditor-") + name + L".pdf");
        auto handle = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            return false;
        CloseHandle(handle);
        path = std::move(file);
        return true;
    }

    bool Complete() const {
        std::ifstream input(path, std::ios::binary);
        char head[5], tail[32];
        return input.read(head, sizeof(head)) && std::string_view(head, sizeof(head)) == "%PDF-" &&
               input.seekg(-32, std::ios::end).read(tail, sizeof(tail)) &&
               std::string_view(tail, sizeof(tail)).find("%%EOF") != std::string_view::npos;
    }
};

struct Printer {
    const PdfLayout& layout;
    HDC dc = OpenPdfDevice(layout.Paper());
    int pageNumber = 0;
    bool ole = SUCCEEDED(OleInitialize(nullptr));
    HMODULE module = LoadLibraryExW(L"Msftedit.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HWND pane{};
    bool printing = false, inPage = false, hasContent = false, usedEngine = false, fallback = false;
    RECT paper{}, body{};
    LONG top = 0;

    ~Printer() {
        if (printing) AbortDoc(dc);
        if (pane) DestroyWindow(pane);
        if (dc) DeleteDC(dc);
        if (module) FreeLibrary(module);
        if (ole) OleUninitialize();
        if (usedEngine) diagrams::ReleaseIdle();
    }

    bool Start(const Path& file, MarkdownStyle& style) {
        if (!module || !ole)
            return false;
        pane = CreateWindowW(MSFTEDIT_CLASS, L"", WS_POPUP | ES_MULTILINE | ES_READONLY,
                             0, 0, 800, 1000, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!pane || !ConfigureMarkdownPane(pane, true))
            return false;
        const int x = GetDeviceCaps(dc, LOGPIXELSX), y = GetDeviceCaps(dc, LOGPIXELSY);
        paper.right = MulDiv(GetDeviceCaps(dc, PHYSICALWIDTH), 1440, x);
        paper.bottom = MulDiv(GetDeviceCaps(dc, PHYSICALHEIGHT), 1440, y);
        auto mm = [](int value) { return MulDiv(value, 14400, 254); };
        body = {mm(layout.left), mm(layout.top), paper.right - mm(layout.right), paper.bottom - mm(layout.bottom)};
        OffsetRect(&body, -MulDiv(GetDeviceCaps(dc, PHYSICALOFFSETX), 1440, x),
                   -MulDiv(GetDeviceCaps(dc, PHYSICALOFFSETY), 1440, y));
        if (body.right <= body.left || body.bottom <= body.top)
            return false;
        top = body.top;
        style.widthTwips = body.right - body.left;
        style.pageHeightTwips = body.bottom - body.top;
        DOCINFOW doc{sizeof(doc), L"FEditor Markdown", file.c_str()};
        printing = StartDocW(dc, &doc) > 0;
        return printing;
    }

    bool Margins() {
        if (layout.header.empty() && layout.footer.empty() && !layout.number)
            return true;
        const auto number = std::to_wstring(++pageNumber);
        const int x = GetDeviceCaps(dc, LOGPIXELSX), y = GetDeviceCaps(dc, LOGPIXELSY);
        const int left = MulDiv(body.left, x, 1440), right = MulDiv(body.right, x, 1440);
        const auto font = CreateFontW(-MulDiv(9, y, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei");
        if (!font) return false;
        const auto saved = SaveDC(dc);
        SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(87,96,106));
        auto draw = [&](std::wstring text, bool header, int a, int b, UINT align) {
            if (text.empty()) return true;
            for (std::size_t i = 0; (i = text.find(L"{page}", i)) != text.npos; i += number.size())
                text.replace(i, 6, number);
            const auto height = MulDiv(header ? layout.top : layout.bottom, y * 10, 254);
            const auto start = header ? MulDiv(body.top, y, 1440) - height : MulDiv(body.bottom, y, 1440);
            RECT area{a, start, b, start + height};
            return DrawTextW(dc, text.c_str(), -1, &area, align | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS) != 0;
        };
        const auto space = (right - left) / 6;
        const int end = layout.number == 2 ? left + 2 * space : layout.number == 3 ? right - space : right;
        const bool ok = draw(layout.header, true, left, right, DT_LEFT) &&
            draw(layout.footer, false, layout.number == 1 ? left + space : left, end, layout.number == 1 ? DT_RIGHT : DT_LEFT) &&
            (!layout.number || draw(number, false, left, right, layout.number == 1 ? DT_LEFT :
                layout.number == 2 ? DT_CENTER : DT_RIGHT));
        RestoreDC(dc, saved);
        DeleteObject(font);
        return ok;
    }

    bool FinishPage() {
        if (inPage && (!Margins() || EndPage(dc) <= 0))
            return false;
        top = body.top;
        inPage = false;
        return true;
    }

    bool Draw(std::string_view rtf, std::stop_token stop) {
        if (!LoadMarkdownRtf(pane, rtf))
            return false;
        GETTEXTLENGTHEX query{GTL_PRECISE | GTL_NUMCHARS, 1200};
        const auto count = SendMessageW(pane, EM_GETTEXTLENGTHEX, reinterpret_cast<WPARAM>(&query), 0);
        if (count < 0)
            return false;
        struct Release {
            HWND pane;
            ~Release() { SendMessageW(pane, EM_FORMATRANGE, FALSE, 0); }
        } release{pane};
        LONG start = 0;
        while (start < count) {
            if (stop.stop_requested() || (!inPage && StartPage(dc) <= 0))
                return false;
            hasContent = inPage = true;
            FORMATRANGE range{dc, dc, body, paper, {start, -1}};
            range.rc.top = top;
            const auto next = SendMessageW(pane, EM_FORMATRANGE, TRUE, reinterpret_cast<LPARAM>(&range));
            if (next <= start && top == body.top)
                return false;
            if (next > start) {
                start = static_cast<LONG>(next);
                top = range.rc.bottom;
            }
            if ((start < count || body.bottom - top < 500) && !FinishPage())
                return false;
        }
        return true;
    }

    PdfResult Write(std::string_view text, MarkdownStyle& style, std::stop_token stop) {
        auto page = RenderMarkdown(text, style, stop);
        if (std::ranges::any_of(page.diagrams, [](const auto& d) { return d.status == diagrams::Status::pending; })) {
            usedEngine = true;
            auto result = diagrams::Submit(std::move(page.diagrams), stop);
            page = {};
            while (result.wait_for(40ms) != std::future_status::ready)
                if (stop.stop_requested())
                    return PdfResult::cancelled;
            style.cache = std::make_shared<diagrams::Batch>(result.get());
            page = RenderMarkdown(text, style, stop);
        }
        if (stop.stop_requested())
            return PdfResult::cancelled;
        if (page.rtf.empty())
            return PdfResult::tooLarge;
        fallback |= page.fallback;
        style.firstPage = false;
        return Draw(page.rtf, stop) ? PdfResult::written : PdfResult::failed;
    }
};

}

// Read in bounded blocks and parse at paragraph boundaries. Keep a partial
// line (including a trailing CR) until the next read, and extend the window
// only if one indivisible block spans the whole buffer.
PdfResult StreamMarkdownSections(const TextSource& source, std::stop_token stop,
                                 const std::function<PdfResult(std::string_view)>& consume) {
    constexpr std::size_t block = 128 * 1024, limit = block * 4;
    std::string buffer;
    std::size_t read = 0, pos = 0, begin = 0, end = 0;
    MarkdownFence fence;
    unsigned media = 0;
    while (read < source.size || begin < buffer.size()) {
        if (stop.stop_requested())
            return PdfResult::cancelled;
        auto next = buffer.find_first_of("\r\n", pos);
        const bool partial = next == buffer.npos || (buffer[next] == '\r' && next + 1 == buffer.size());
        if (partial && read < source.size && end == begin) {
            buffer.erase(0, begin);
            pos -= begin;
            begin = end = 0;
            const auto old = buffer.size();
            const auto size = std::min({block, source.size - read, limit - old});
            if (!size)
                return PdfResult::tooLarge;
            buffer.resize(old + size);
            if (!source.read(read, {buffer.data() + old, size}))
                return PdfResult::failed;
            read += size;
            continue;
        }
        if (!partial) {
            next += buffer[next] == '\r' && next + 1 < buffer.size() && buffer[next + 1] == '\n' ? 2 : 1;
            const auto line = std::string_view(buffer).substr(pos, next - pos);
            const bool inside = fence.Active();
            fence.Scan(line);
            const bool diagram = !inside && fence.Active() && diagrams::Language(fence.Language()) != diagrams::Kind::none;
            if (diagram || (!inside && line.find("![") != line.npos))
                ++media;
            pos = next;
            if (fence.Active() || (!inside && line.find_first_not_of(" \t\r\n") != line.npos))
                continue;
            end = pos;
            // Two full-size bitmaps fit the preview's one-megapixel budget.
            if (media < 2 && end - begin < block / 2)
                continue;
        } else if (read == source.size) {
            end = buffer.size();
        }
        const auto section = std::string_view(buffer).substr(begin, end - begin);
        if (section.find_first_not_of(" \t\r\n") != section.npos) {
            const auto result = consume(section);
            if (result != PdfResult::written)
                return result;
        }
        begin = pos = end;
        fence = {};
        media = 0;
    }
    return PdfResult::written;
}

namespace {
PdfResult NativePdf(const Path& path, const TextSource& source, MarkdownStyle& style, std::stop_token stop,
                    const PdfLayout& layout) {
    Printer printer{layout};
    if (!printer.dc)
        return PdfResult::unavailable;
    if (!printer.Start(path, style))
        return PdfResult::failed;
    auto result = StreamMarkdownSections(source, stop, [&](std::string_view text) {
        return printer.Write(text, style, stop);
    });
    if (stop.stop_requested())
        return PdfResult::cancelled;
    if (result != PdfResult::written)
        return result;
    if (!printer.hasContent || !printer.FinishPage() || EndDoc(printer.dc) <= 0)
        return PdfResult::failed;
    printer.printing = false;
    return printer.fallback ? PdfResult::withFallback : PdfResult::written;
}

// Probe with bounded reads. A marker can straddle two reads.
std::optional<bool> NeedsPagination(const TextSource& source, std::stop_token stop) {
    std::string block(128 * 1024, '\0');
    for (std::size_t pos = 0; pos < source.size;) {
        const auto size = std::min(block.size(), source.size - pos);
        if (stop.stop_requested() || !source.read(pos, {block.data(), size}))
            return std::nullopt;
        const std::string_view part(block.data(), size);
        if (part.find("```") != part.npos || part.find("~~~") != part.npos || part.find("![") != part.npos ||
            (part.find('|') != part.npos && part.find("--") != part.npos))
            return true;
        if (pos + size == source.size) break;
        pos += size - 4;
    }
    return false;
}
}

PdfResult WriteMarkdownPdf(const Path& destination, const TextSource& source, MarkdownStyle style,
                           std::stop_token stop, const PdfLayout& layout) {
    if (stop.stop_requested())
        return PdfResult::cancelled;
    if (!source.size || _wcsicmp(destination.extension().c_str(), L".pdf"))
        return PdfResult::failed;
    const auto expected = SnapshotFile(destination);
    if (expected.status == FileStatus::unavailable)
        return PdfResult::failed;
    Output output;
    if (!layout.Valid() || !output.Reserve(destination))
        return PdfResult::failed;
    const auto paged = layout.Paper() ? NeedsPagination(source, stop) : std::optional{true};
    if (stop.stop_requested()) return PdfResult::cancelled;
    if (!paged) return PdfResult::failed;
    auto result = *paged ? WritePagedPdf(output.path, source, style, layout, stop) :
                           NativePdf(output.path, source, style, stop, layout);
    // Large documents can exceed the browser layout budget. Keep the
    // streaming exporter available on standard paper and disclose any fallback.
    if (layout.Paper() && *paged && (result == PdfResult::runtime || result == PdfResult::tooLarge)) {
        result = NativePdf(output.path, source, style, stop, layout);
        if (result == PdfResult::written)
            result = PdfResult::basic;
    }
    if (result != PdfResult::written && result != PdfResult::basic && result != PdfResult::withFallback)
        return result;
    // The spooler may release the file after EndDoc returns.
    for (int attempt = 0; attempt < 200; ++attempt) {
        if (stop.stop_requested())
            return PdfResult::cancelled;
        if (output.Complete()) {
            if (!expected.Matches(SnapshotFile(destination)))
                return PdfResult::failed;
            DWORD flags = MOVEFILE_WRITE_THROUGH;
            if (expected.status == FileStatus::present)
                flags |= MOVEFILE_REPLACE_EXISTING;
            if (MoveFileExW(output.path.c_str(), destination.c_str(), flags)) {
                output.path.clear();
                return result;
            }
            if (GetLastError() != ERROR_SHARING_VIOLATION)
                return PdfResult::failed;
        }
        std::this_thread::sleep_for(50ms);
    }
    return PdfResult::failed;
}

namespace {
struct ExportJob {
    Path destination;
    const TextSource& source;
    MarkdownStyle style;
    PdfLayout layout;
    std::stop_source cancel;
    BackgroundWriter<PdfResult> writer;
    PdfResult result = PdfResult::failed;
    static constexpr UINT progress = WM_APP + 121;

    static LRESULT CALLBACK Poll(HWND dialog, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data) {
        auto& job = *reinterpret_cast<ExportJob*>(data);
        if (msg == progress) {
            if (job.writer.Running() && job.writer.Poll()) {
                job.result = job.writer.Wait();
                SendMessageW(dialog, TDM_ENABLE_BUTTON, IDCANCEL, TRUE);
                SendMessageW(dialog, TDM_CLICK_BUTTON, IDCANCEL, 0);
            }
            return 0;
        }
        return DefSubclassProc(dialog, msg, w, l);
    }

    static HRESULT CALLBACK Callback(HWND dialog, UINT event, WPARAM, LPARAM, LONG_PTR data) {
        auto& job = *reinterpret_cast<ExportJob*>(data);
        if (event == TDN_CREATED) {
            SendMessageW(dialog, TDM_SET_PROGRESS_BAR_MARQUEE, TRUE, 30);
            try {
                if (SetWindowSubclass(dialog, Poll, 1, data)) {
                    job.writer.Start(dialog, progress, [&job] {
                        TextSource stream{job.source.size, [&job](std::size_t pos, std::span<char> bytes) {
                            return job.writer.Read(job.source, pos, bytes);
                        }};
                        return WriteMarkdownPdf(job.destination, stream, std::move(job.style), job.cancel.get_token(), job.layout);
                    });
                }
            } catch (...) {}
            if (!job.writer.Running())
                PostMessageW(dialog, TDM_CLICK_BUTTON, IDCANCEL, 0);
        } else if (event == TDN_BUTTON_CLICKED && job.writer.Running()) {
            job.cancel.request_stop();
            SendMessageW(dialog, TDM_ENABLE_BUTTON, IDCANCEL, FALSE);
            return S_FALSE;
        } else if (event == TDN_DESTROYED) {
            job.cancel.request_stop();
            RemoveWindowSubclass(dialog, Poll, 1);
        }
        return S_OK;
    }
};
}

void ExportMarkdownPdf(HWND owner, Path suggestion, const TextSource& source, MarkdownStyle style) try {
    PdfLayout layout;
    if (!ConfigurePdf(owner, layout))
        return;
    auto name = suggestion;
    name.replace_extension(L".pdf");
    std::wstring file(32768, L'\0');
    if (name.native().size() < file.size())
        std::ranges::copy(name.native(), file.begin());
    OPENFILENAMEW save{sizeof(save)};
    save.hwndOwner = owner;
    save.lpstrFilter = L"PDF (*.pdf)\0*.pdf\0";
    save.lpstrFile = file.data();
    save.nMaxFile = static_cast<DWORD>(file.size());
    save.lpstrDefExt = L"pdf";
    save.lpstrTitle = Tr(L"Export Markdown as PDF");
    save.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | OFN_DONTADDTORECENT | OFN_OVERWRITEPROMPT;
    if (!GetSaveFileNameW(&save)) {
        if (CommDlgExtendedError())
            MessageBoxW(owner, Tr(L"Could not open the file dialog."), L"FEditor", MB_OK | MB_ICONERROR);
        return;
    }
    ExportJob job{Path(file.c_str()), source, std::move(style), std::move(layout)};
    std::error_code error;
    if (_wcsicmp(job.destination.extension().c_str(), L".pdf") == 0 &&
        !(suggestion.is_absolute() && std::filesystem::equivalent(suggestion, job.destination, error))) {
        TASKDIALOGCONFIG dialog{sizeof(dialog)};
        dialog.hwndParent = owner;
        dialog.dwFlags = TDF_SHOW_MARQUEE_PROGRESS_BAR | TDF_POSITION_RELATIVE_TO_WINDOW | TDF_ALLOW_DIALOG_CANCELLATION;
        dialog.dwCommonButtons = TDCBF_CANCEL_BUTTON;
        dialog.pszWindowTitle = L"FEditor";
        dialog.pszMainInstruction = Tr(L"Exporting PDF…");
        dialog.pszContent = job.destination.c_str();
        dialog.pfCallback = ExportJob::Callback;
        dialog.lpCallbackData = reinterpret_cast<LONG_PTR>(&job);
        TaskDialogIndirect(&dialog, nullptr, nullptr, nullptr);
    }
    const wchar_t* message;
    switch (job.result) {
    case PdfResult::written:
    case PdfResult::cancelled: return;
    case PdfResult::basic:
        MessageBoxW(owner, Tr(L"PDF saved with basic layout. Diagrams may be rasterized."), L"FEditor", MB_OK | MB_ICONINFORMATION);
        return;
    case PdfResult::withFallback:
        MessageBoxW(owner, Tr(L"PDF saved. Some images or diagrams are shown as text."), L"FEditor", MB_OK | MB_ICONINFORMATION);
        return;
    case PdfResult::runtime: message = Tr(L"Install WebView2 in Help → Components for custom paper."); break;
    case PdfResult::unavailable: message = Tr(L"Enable Microsoft Print to PDF in Windows."); break;
    case PdfResult::tooLarge: message = Tr(L"Markdown block too large or complex to export."); break;
    default: message = Tr(L"Could not export PDF."); break;
    }
    MessageBoxW(owner, message, L"FEditor", MB_OK | MB_ICONERROR);
} catch (...) {
    MessageBoxW(owner, Tr(L"Could not export PDF."), L"FEditor", MB_OK | MB_ICONERROR);
}
