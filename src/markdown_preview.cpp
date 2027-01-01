#include "markdown_preview.h"
#include "localization.h"
#include "text_link.h"
#include "editor_tab.h"
#include "Scintilla.h"

#include <commctrl.h>
#include <richedit.h>
#include <ole2.h>
#include <richole.h>
#include <cguid.h>
#include <wrl/client.h>
#include <windowsx.h>
#include <algorithm>
#include <cstring>

namespace {
// Rich Edit asks the host for storage when importing static pictures. Keep
// it in memory and reject any external data transfer into the preview.
class PictureStorage final : public IRichEditOleCallback {
    ULONG refs_ = 1;
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** result) override {
        if (!result)
            return E_POINTER;
        *result = nullptr;
        if (id != IID_IUnknown && id != IID_IRichEditOleCallback)
            return E_NOINTERFACE;
        *result = static_cast<IRichEditOleCallback*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto refs = --refs_;
        if (!refs)
            delete this;
        return refs;
    }
    HRESULT STDMETHODCALLTYPE GetNewStorage(IStorage** storage) override {
        Microsoft::WRL::ComPtr<ILockBytes> bytes;
        const auto hr = CreateILockBytesOnHGlobal(nullptr, TRUE, &bytes);
        if (FAILED(hr))
            return hr;
        return StgCreateDocfileOnILockBytes(bytes.Get(), STGM_CREATE | STGM_READWRITE | STGM_SHARE_EXCLUSIVE,
                                           0, storage);
    }
    HRESULT STDMETHODCALLTYPE GetInPlaceContext(IOleInPlaceFrame**, IOleInPlaceUIWindow**,
                                                OLEINPLACEFRAMEINFO*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ShowContainerUI(BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryInsertObject(CLSID* id, IStorage*, LONG) override {
        return id && *id == CLSID_StaticDib ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE DeleteObject(IOleObject*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE QueryAcceptData(IDataObject*, CLIPFORMAT*, DWORD, BOOL, HGLOBAL) override { return E_FAIL; }
    HRESULT STDMETHODCALLTYPE ContextSensitiveHelp(BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetClipboardData(CHARRANGE*, DWORD, IDataObject**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDragDropEffect(BOOL, DWORD, DWORD*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetContextMenu(WORD, IOleObject*, CHARRANGE*, HMENU*) override { return E_NOTIMPL; }
};

LRESULT CALLBACK DividerProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT:
    case WM_PRINTCLIENT: {
        PAINTSTRUCT paint{};
        const auto dc = msg == WM_PAINT ? BeginPaint(hwnd, &paint) : reinterpret_cast<HDC>(w);
        RECT area{};
        GetClientRect(hwnd, &area);
        FillRect(dc, &area, GetSysColorBrush(COLOR_WINDOW));
        area.left = area.right / 2;
        area.right = area.left + 1;
        FillRect(dc, &area, GetSysColorBrush(COLOR_3DSHADOW));
        if (msg == WM_PAINT)
            EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_SETCURSOR: SetCursor(LoadCursorW(nullptr, IDC_SIZEWE)); return TRUE;
    case WM_LBUTTONDOWN:
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, GET_X_LPARAM(l));
        SetCapture(hwnd);
        return 0;
    case WM_LBUTTONUP: if (GetCapture() == hwnd) ReleaseCapture(); return 0;
    case WM_CAPTURECHANGED:
        // Flush the last frame even if capture ended outside the splitter.
        RedrawWindow(GetParent(hwnd), nullptr, nullptr, RDW_ALLCHILDREN | RDW_UPDATENOW);
        return 0;
    case WM_MOUSEMOVE:
        if (GetCapture() == hwnd) {
            POINT point{GET_X_LPARAM(l) - static_cast<LONG>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)), 0};
            MapWindowPoints(hwnd, GetParent(hwnd), &point, 1);
            SendMessageW(GetParent(hwnd), markdownResize, 0, point.x);
        }
        return 0;
    case WM_LBUTTONDBLCLK: SendMessageW(GetParent(hwnd), markdownResize, 1, 0); return 0;
    }
    return DefSubclassProc(hwnd, msg, w, l);
}

LRESULT CALLBACK PreviewProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (msg == WM_CONTEXTMENU) {
        POINT point{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        if (point.x == -1 && point.y == -1) {
            point = {12, 12};
            ClientToScreen(hwnd, &point);
        }
        CHARRANGE selection{};
        SendMessageW(hwnd, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&selection));
        auto menu = CreatePopupMenu();
        AppendMenuW(menu, selection.cpMin == selection.cpMax ? MF_GRAYED : MF_STRING, copy, Tr(L"&Copy\tCtrl+C"));
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, exportMarkdownPdf, Tr(L"Export Markdown as PDF…"));
        const auto command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, hwnd, nullptr);
        DestroyMenu(menu);
        if (command == copy)
            SendMessageW(hwnd, WM_COPY, 0, 0);
        else if (command == exportMarkdownPdf)
            PostMessageW(GetParent(hwnd), WM_COMMAND, command, 0);
        return 0;
    }
    if ((msg == WM_LBUTTONDOWN || msg == WM_MOUSEMOVE) && (w & MK_CONTROL) &&
        SendMessageW(GetParent(hwnd), markdownLink, msg, l))
        return 0;
    if (msg == WM_MOUSEWHEEL && (GET_KEYSTATE_WPARAM(w) & MK_CONTROL))
        return SendMessageW(GetParent(GetParent(hwnd)), editorZoomWheel, 0, GET_WHEEL_DELTA_WPARAM(w));
    // The scroll range is an estimate until the last paragraph has been laid out.
    if (msg == WM_VSCROLL && LOWORD(w) == SB_BOTTOM)
        SendMessageW(hwnd, EM_EXLINEFROMCHAR, 0, GetWindowTextLengthW(hwnd));
    const auto result = DefSubclassProc(hwnd, msg, w, l);
    if (msg == WM_MOUSEWHEEL || msg == WM_VSCROLL || msg == WM_KEYDOWN ||
        msg == EM_LINESCROLL || msg == EM_SETSCROLLPOS || msg == WM_LBUTTONUP)
        PostMessageW(GetParent(hwnd), markdownScroll, reinterpret_cast<WPARAM>(hwnd), 0);
    return result;
}

DWORD CALLBACK ReadStream(DWORD_PTR context, LPBYTE target, LONG requested, LONG* copied) {
    auto& bytes = *reinterpret_cast<std::string_view*>(context);
    *copied = static_cast<LONG>(std::min<std::size_t>(requested, bytes.size()));
    std::memcpy(target, bytes.data(), *copied);
    bytes.remove_prefix(*copied);
    return 0;
}
}

MarkdownStyle MarkdownPreviewStyle(const EditorSettings& settings, const std::filesystem::path& directory,
                                   int width, int dpi, bool pictures) {
    HIGHCONTRASTW contrast{sizeof(contrast)};
    const bool high = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
                      (contrast.dwFlags & HCF_HIGHCONTRASTON);
    MarkdownStyle style{L"Times New Roman", settings.fontFace,
        MulDiv(settings.fontSize * 27, settings.zoomPercent, 1100), high,
        width, dpi, directory, true, pictures, settings.chineseFontFace};
    style.enhanced = settings.enhancedPreview && pictures;
    return style;
}

bool ConfigureMarkdownPane(HWND pane, bool ole) {
    bool pictures = false;
    if (ole) {
        auto callback = new PictureStorage;
        pictures = SendMessageW(pane, EM_SETOLECALLBACK, 0, reinterpret_cast<LPARAM>(callback)) != 0;
        callback->Release();
    }
    SendMessageW(pane, EM_SETEDITSTYLE, SES_HIDEGRIDLINES, SES_HIDEGRIDLINES);
    SendMessageW(pane, EM_SETUNDOLIMIT, 0, 0);
    SendMessageW(pane, EM_EXLIMITTEXT, 0, 4 * 1024 * 1024);
    SendMessageW(pane, EM_AUTOURLDETECT, 0, 0);
    return pictures;
}

bool LoadMarkdownRtf(HWND pane, std::string_view stream) {
    if (stream.empty())
        return false;
    EDITSTREAM input{reinterpret_cast<DWORD_PTR>(&stream), 0, ReadStream};
    SendMessageW(pane, EM_STREAMIN, SF_RTF, reinterpret_cast<LPARAM>(&input));
    return !input.dwError && stream.empty();
}

MarkdownPreview::MarkdownPreview(HWND owner) : owner_(owner) {
    module_ = LoadLibraryExW(L"Msftedit.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module_)
        return;
    const auto instance = GetModuleHandleW(nullptr);
    divider_ = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOTIFY | WS_CLIPSIBLINGS,
                             0, 0, 0, 0, owner, nullptr, instance, nullptr);
    if (!divider_ || !SetWindowSubclass(divider_, DividerProc, 1, 0))
        return;
    ole_ = SUCCEEDED(OleInitialize(nullptr));
    pane_ = CreateWindowW(MSFTEDIT_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | WS_CLIPSIBLINGS |
                           ES_MULTILINE | ES_READONLY | ES_NOHIDESEL | ES_AUTOVSCROLL,
                           0, 0, 0, 0, owner, nullptr, instance, nullptr);
    if (!pane_)
        return;
    if (!SetWindowSubclass(pane_, PreviewProc, 1, 0)) {
        DestroyWindow(pane_);
        pane_ = nullptr;
        return;
    }
    pictures_ = ConfigureMarkdownPane(pane_, ole_);
    Rich(EM_SETEVENTMASK, 0, ENM_SCROLL);
    Changed(1);
}

MarkdownPreview::~MarkdownPreview() {
    KillTimer(owner_, markdownTimer);
    stop_.request_stop();
    if (cache_ || rendering_.valid())
        diagrams::ReleaseIdle();
    if (pane_)
        DestroyWindow(pane_);
    if (divider_)
        DestroyWindow(divider_);
    if (module_)
        FreeLibrary(module_);
    if (ole_)
        OleUninitialize();
}

LRESULT MarkdownPreview::Rich(UINT message, WPARAM w, LPARAM l) const {
    return SendMessageW(pane_, message, w, l);
}

int MarkdownPreview::SplitAt(int x, int width) const {
    const auto available = std::max(1, width - MulDiv(5, GetDpiForWindow(owner_), 96));
    return std::clamp(MulDiv(x, 1000, available), 150, 850);
}

int MarkdownPreview::Place(HWND editor, int width, int top, int height, int split, int verticalBar, int horizontalBar) {
    const auto dpi = GetDpiForWindow(owner_);
    const auto bar = MulDiv(5, dpi, 96);
    const auto available = std::max(0, width - bar);
    const auto left = MulDiv(available, split, 1000);
    const int sourceWidth = std::max(0, left - verticalBar);
    const int sourceHeight = std::max(0, height - horizontalBar);

    // Move the three siblings in one transaction. Copying old client bits
    // while the divider crosses a pane can leave a strip of stale glyphs.
    RECT oldBar{};
    GetWindowRect(divider_, &oldBar);
    MapWindowPoints(nullptr, owner_, reinterpret_cast<POINT*>(&oldBar), 2);
    const UINT flags = SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOCOPYBITS;
    HDWP batch = BeginDeferWindowPos(3);
    const auto place = [&](HWND child, int x, int cx, int cy) {
        if (batch)
            batch = DeferWindowPos(batch, child, nullptr, x, top, cx, cy, flags);
    };
    place(editor, 0, sourceWidth, sourceHeight);
    place(divider_, left, bar, height);
    place(pane_, left + bar, available - left, height);
    if (!batch || !EndDeferWindowPos(batch)) {
        SetWindowPos(editor, nullptr, 0, top, sourceWidth, sourceHeight, flags);
        SetWindowPos(divider_, nullptr, left, top, bar, height, flags);
        SetWindowPos(pane_, nullptr, left + bar, top, available - left, height, flags);
    }
    RECT pane{};
    GetClientRect(pane_, &pane);
    const int widthPx = pane.right;
    const int margin = std::max(widthPx / 22, (widthPx - MulDiv(760, dpi, 96)) / 2);
    const auto widthTwips = MulDiv(std::max(1, widthPx - 2 * margin - 6), 1440, dpi);
    if (widthTwips_ != widthTwips && (page_.widthDependent || parsing_.valid()))
        Changed();
    widthTwips_ = widthTwips;
    Rich(EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(margin, margin));
    if (oldBar.left != left && !IsRectEmpty(&oldBar)) {
        const RECT current{left, top, left + bar, top + height};
        RECT swept{};
        UnionRect(&swept, &oldBar, &current);
        RedrawWindow(owner_, &swept, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
        // Paint the handle immediately. Coalesce costly text repaints through
        // WM_PAINT instead of blocking every mouse move on DirectWrite.
        UpdateWindow(divider_);
    } else {
        InvalidateRect(divider_, nullptr, FALSE);
    }
    return left;
}

void MarkdownPreview::ReloadComponents() {
    if (cache_ || rendering_.valid())
        diagrams::ReleaseIdle();
    cache_.reset();
    Changed(1);
}

void MarkdownPreview::Changed(UINT delay) {
    stop_.request_stop();
    // A promise-backed future can be dropped without blocking the UI.
    rendering_ = {};
    pending_ = true;
    SetTimer(owner_, markdownTimer, delay, nullptr);
}

void MarkdownPreview::Start(HWND source, MarkdownLocation top, const EditorSettings& settings,
                           const std::filesystem::path& directory) {
    const auto doc = [source](UINT message, WPARAM w = 0, LPARAM l = 0) {
        return static_cast<std::size_t>(SendMessageW(source, message, w, l));
    };
    length_ = doc(SCI_GETLENGTH);
    top.byte = std::min(top.byte, length_);
    const auto count = doc(SCI_GETLINECOUNT);
    begin_ = 0;
    end_ = length_;
    // Limit both bytes and paragraphs: a few thousand tiny list items cost
    // Rich Edit more layout work than a single paragraph of the same size.
    if (length_ > 192 * 1024 || count > 3000) {
        const auto current = doc(SCI_LINEFROMPOSITION, std::min(length_, top.byte));
        const auto line = current > 400 ? current - 400 : 0;
        begin_ = doc(SCI_POSITIONFROMLINE, line);
        if (top.byte > begin_ + 32768)
            begin_ = doc(SCI_POSITIONAFTER, top.byte - 32769);
        if (current + 800 < count)
            end_ = doc(SCI_POSITIONFROMLINE, current + 800);
        if (end_ > top.byte + 65536)
            end_ = doc(SCI_POSITIONBEFORE, top.byte + 65537);
    }
    // Use separate margins: the two sides may have very different line lengths.
    refreshBefore_ = begin_ ? begin_ + (top.byte - begin_) / 3 : 0;
    refreshAfter_ = end_ == length_ ? length_ : end_ - (end_ - top.byte) / 3;
    std::string text;
    if (!fences_.PrefixAt(source, begin_, text)) {
        SetTimer(owner_, markdownTimer, 10, nullptr);
        return;
    }
    const auto prefix = text.size();
    text.resize(prefix + end_ - begin_ + 1);
    Sci_TextRangeFull range{{static_cast<Sci_Position>(begin_), static_cast<Sci_Position>(end_)}, text.data() + prefix};
    if (doc(SCI_GETTEXTRANGEFULL, 0, reinterpret_cast<LPARAM>(&range)) != end_ - begin_)
        throw std::runtime_error("Markdown source unavailable");
    text.pop_back();
    auto style = MarkdownPreviewStyle(settings, directory, widthTwips_, GetDpiForWindow(owner_), pictures_);
    style.firstPage = begin_ == 0;
    style.clippedEnd = end_ < length_;
    style.prefix = prefix;
    style.cache = cache_;
    stop_ = std::stop_source{};
    parsing_ = std::async(std::launch::async,
        [text = std::move(text), prefix, style = std::move(style), token = stop_.get_token()] {
            auto page = RenderMarkdown(text, style, token);
            if (prefix) {
                for (auto& anchor : page.anchors)
                    anchor.byte -= static_cast<std::uint32_t>(std::min<std::size_t>(anchor.byte, prefix));
            }
            return page;
        });
    pending_ = false;
    SetTimer(owner_, markdownTimer, 16, nullptr);
}

void MarkdownPreview::Tick(HWND source, MarkdownLocation top, const EditorSettings& settings,
                           const std::filesystem::path& directory) {
    using namespace std::chrono_literals;
    try {
        if (rendering_.valid()) {
            if (rendering_.wait_for(0ms) != std::future_status::ready)
                return;
            cache_ = std::make_shared<diagrams::Batch>(rendering_.get());
            pending_ = true;
        }
        if (parsing_.valid()) {
            if (parsing_.wait_for(0ms) != std::future_status::ready)
                return;
            auto page = parsing_.get();
            if (!pending_ && !NeedsWindow(top.byte)) {
                // Show the text immediately. A second pass replaces only complete
                // diagram fences once the background renderer supplies their PNGs.
                if (std::ranges::any_of(page.diagrams, [](const auto& item) {
                        return item.status == diagrams::Status::pending;
                    })) {
                    rendering_ = diagrams::Submit(std::move(page.diagrams), stop_.get_token());
                    SetTimer(owner_, markdownTimer, 50, nullptr);
                } else {
                    KillTimer(owner_, markdownTimer);
                    if (cache_ && page.diagrams.empty())
                        diagrams::ReleaseIdle();
                    cache_ = page.diagrams.empty() ? nullptr :
                        std::make_shared<diagrams::Batch>(std::move(page.diagrams));
                }
                Display(std::move(page), top);
                return;
            }
            pending_ = true;
        }
        if (pending_)
            Start(source, top, settings, directory);
    } catch (...) {
        KillTimer(owner_, markdownTimer);
        pending_ = false;
        Display({}, top);
    }
}

void MarkdownPreview::Display(MarkdownPage page, MarkdownLocation top) {
    applying_ = true;
    Rich(WM_SETREDRAW, FALSE);
    if (!LoadMarkdownRtf(pane_, page.rtf)) {
        Rich(WM_SETTEXT, 0, reinterpret_cast<LPARAM>(Tr(L"Markdown preview unavailable.")));
        page.anchors.clear();
        page.links.clear();
    }
    page_.links = std::move(page.links);
    page_.widthDependent = page.widthDependent;
    page_.anchors = std::move(page.anchors);
    Rich(EM_SETMODIFY, FALSE);
    applying_ = false;
    Follow(top);
    Rich(WM_SETREDRAW, TRUE);
    InvalidateRect(pane_, nullptr, TRUE);
}

std::wstring MarkdownPreview::LinkAt(POINT pt) const {
    if (pending_ || applying_ || parsing_.valid() || page_.anchors.empty())
        return {};
    POINTL point{pt.x, pt.y}, start{}, end{};
    const auto pos = Rich(EM_CHARFROMPOS, 0, reinterpret_cast<LPARAM>(&point));
    if (pos < 0)
        return {};
    Rich(EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&start), pos);
    Rich(EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&end), pos + 1);
    if (point.x < start.x || point.y < start.y ||
        (end.y == start.y && point.x >= end.x) || (end.y != start.y && point.x - start.x > 32))
        return {};
    const auto target = page_.Link(static_cast<std::uint32_t>(pos));
    if (!target.empty())
        return ToWide(target);

    // Raw URLs inside code blocks are not MD4C link spans.
    const auto first = std::max<LRESULT>(0, pos - 2048);
    std::wstring line(4098, L'\0');
    TEXTRANGEW range{{static_cast<LONG>(first), static_cast<LONG>(pos + 2049)}, line.data()};
    const auto count = Rich(EM_GETTEXTRANGE, 0, reinterpret_cast<LPARAM>(&range));
    if (count <= 0)
        return {};
    line.resize(count);
    return std::wstring(::LinkAt(line, pos - first));
}

bool MarkdownPreview::NeedsWindow(std::size_t byte) const {
    return byte < refreshBefore_ || byte > refreshAfter_;
}

void MarkdownPreview::Follow(MarkdownLocation top) {
    if (pending_ || parsing_.valid() || applying_ || page_.anchors.empty())
        return;
    if (NeedsWindow(top.byte)) {
        Changed(25);
        return;
    }
    applying_ = true;
    const auto character = page_.Character(static_cast<std::uint32_t>(top.byte - begin_));
    const auto target = Rich(EM_EXLINEFROMCHAR, 0, character);
    const auto current = Rich(EM_GETFIRSTVISIBLELINE);
    if (top.bottom && end_ == length_)
        Rich(WM_VSCROLL, SB_BOTTOM);
    else if (target != current)
        Rich(EM_LINESCROLL, 0, target - current);
    lastLine_ = static_cast<int>(Rich(EM_GETFIRSTVISIBLELINE));
    applying_ = false;
}

std::optional<MarkdownLocation> MarkdownPreview::ReadScroll() {
    if (pending_ || parsing_.valid() || applying_ || page_.anchors.empty())
        return {};
    const auto line = static_cast<int>(Rich(EM_GETFIRSTVISIBLELINE));
    if (line == lastLine_)
        return {};
    lastLine_ = line;
    SCROLLINFO scroll{sizeof(scroll), SIF_RANGE | SIF_PAGE | SIF_POS};
    const bool bottom = end_ == length_ && line > 0 && GetScrollInfo(pane_, SB_VERT, &scroll) &&
                        scroll.nPos + static_cast<int>(scroll.nPage) >= scroll.nMax;
    const auto character = static_cast<std::uint32_t>(std::max<LRESULT>(0, Rich(EM_LINEINDEX, line)));
    const auto byte = begin_ + page_.Byte(character);
    if (NeedsWindow(byte))
        Changed(25);
    return MarkdownLocation{byte, bottom};
}
