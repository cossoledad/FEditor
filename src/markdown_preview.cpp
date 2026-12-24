#include "markdown_preview.h"
#include "localization.h"
#include "editor_tab.h"
#include "Scintilla.h"

#include <commctrl.h>
#include <richedit.h>
#include <windowsx.h>
#include <algorithm>
#include <cstring>

namespace {
LRESULT CALLBACK DividerProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    switch (msg) {
    case WM_SETCURSOR: SetCursor(LoadCursorW(nullptr, IDC_SIZEWE)); return TRUE;
    case WM_LBUTTONDOWN: SetCapture(hwnd); return 0;
    case WM_LBUTTONUP: if (GetCapture() == hwnd) ReleaseCapture(); return 0;
    case WM_MOUSEMOVE:
        if (GetCapture() == hwnd) {
            POINT point{GET_X_LPARAM(l), 0};
            MapWindowPoints(hwnd, GetParent(hwnd), &point, 1);
            SendMessageW(GetParent(hwnd), markdownResize, 0, point.x);
        }
        return 0;
    case WM_LBUTTONDBLCLK: SendMessageW(GetParent(hwnd), markdownResize, 1, 0); return 0;
    }
    return DefSubclassProc(hwnd, msg, w, l);
}

LRESULT CALLBACK PreviewProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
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

MarkdownPreview::MarkdownPreview(HWND owner) : owner_(owner) {
    module_ = LoadLibraryExW(L"Msftedit.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module_)
        return;
    const auto instance = GetModuleHandleW(nullptr);
    divider_ = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOTIFY | SS_ETCHEDVERT,
                             0, 0, 0, 0, owner, nullptr, instance, nullptr);
    if (!divider_ || !SetWindowSubclass(divider_, DividerProc, 1, 0))
        return;
    pane_ = CreateWindowW(MSFTEDIT_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
                           ES_MULTILINE | ES_READONLY | ES_NOHIDESEL | ES_AUTOVSCROLL,
                           0, 0, 0, 0, owner, nullptr, instance, nullptr);
    if (!pane_)
        return;
    if (!SetWindowSubclass(pane_, PreviewProc, 1, 0)) {
        DestroyWindow(pane_);
        pane_ = nullptr;
        return;
    }
    Rich(EM_SETUNDOLIMIT, 0);
    Rich(EM_EXLIMITTEXT, 0, 4 * 1024 * 1024);
    Rich(EM_AUTOURLDETECT, 0);
    Rich(EM_SETEVENTMASK, 0, ENM_SCROLL);
    Changed(1);
}

MarkdownPreview::~MarkdownPreview() {
    KillTimer(owner_, markdownTimer);
    stop_.request_stop();
    if (pane_)
        DestroyWindow(pane_);
    if (divider_)
        DestroyWindow(divider_);
    if (module_)
        FreeLibrary(module_);
}

LRESULT MarkdownPreview::Rich(UINT message, WPARAM w, LPARAM l) const {
    return SendMessageW(pane_, message, w, l);
}

int MarkdownPreview::Place(int width, int top, int height, int split) {
    const auto dpi = GetDpiForWindow(owner_);
    const auto bar = MulDiv(5, dpi, 96);
    const auto available = std::max(0, width - bar);
    const auto left = MulDiv(available, split, 1000);
    MoveWindow(divider_, left, top, bar, height, TRUE);
    MoveWindow(pane_, left + bar, top, available - left, height, TRUE);
    const auto margin = MulDiv(14, dpi, 96);
    Rich(EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(margin, margin));
    return left;
}

void MarkdownPreview::Changed(UINT delay) {
    stop_.request_stop();
    pending_ = true;
    SetTimer(owner_, markdownTimer, delay, nullptr);
}

void MarkdownPreview::Start(HWND source, MarkdownLocation top, const EditorSettings& settings) {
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
    std::string text(end_ - begin_ + 1, '\0');
    Sci_TextRangeFull range{{static_cast<Sci_Position>(begin_), static_cast<Sci_Position>(end_)}, text.data()};
    if (doc(SCI_GETTEXTRANGEFULL, 0, reinterpret_cast<LPARAM>(&range)) != text.size() - 1)
        throw std::runtime_error("Markdown source unavailable");
    text.pop_back();
    HIGHCONTRASTW contrast{sizeof(contrast)};
    const bool high = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
                      (contrast.dwFlags & HCF_HIGHCONTRASTON);
    MarkdownStyle style{settings.chineseFontFace.empty() ? L"Segoe UI" : settings.chineseFontFace, settings.fontFace,
                        MulDiv(settings.fontSize * 2, settings.zoomPercent, 100), high};
    stop_ = std::stop_source{};
    parsing_ = std::async(std::launch::async,
        [text = std::move(text), style = std::move(style), token = stop_.get_token()] {
            return RenderMarkdown(text, style, token);
        });
    pending_ = false;
    SetTimer(owner_, markdownTimer, 16, nullptr);
}

void MarkdownPreview::Tick(HWND source, MarkdownLocation top, const EditorSettings& settings) {
    using namespace std::chrono_literals;
    try {
        if (parsing_.valid()) {
            if (parsing_.wait_for(0ms) != std::future_status::ready)
                return;
            auto page = parsing_.get();
            if (!pending_ && !NeedsWindow(top.byte)) {
                KillTimer(owner_, markdownTimer);
                Display(std::move(page), top);
                return;
            }
            pending_ = true;
        }
        if (pending_)
            Start(source, top, settings);
    } catch (...) {
        KillTimer(owner_, markdownTimer);
        pending_ = false;
        Display({}, top);
    }
}

void MarkdownPreview::Display(MarkdownPage page, MarkdownLocation top) {
    applying_ = true;
    Rich(WM_SETREDRAW, FALSE);
    std::string_view stream(page.rtf);
    EDITSTREAM input{reinterpret_cast<DWORD_PTR>(&stream), 0, ReadStream};
    if (!stream.empty())
        Rich(EM_STREAMIN, SF_RTF, reinterpret_cast<LPARAM>(&input));
    if (page.rtf.empty() || input.dwError) {
        Rich(WM_SETTEXT, 0, reinterpret_cast<LPARAM>(Tr(L"Markdown preview unavailable.")));
        page.anchors.clear();
    }
    page_.anchors = std::move(page.anchors);
    Rich(EM_SETMODIFY, FALSE);
    applying_ = false;
    Follow(top);
    Rich(WM_SETREDRAW, TRUE);
    InvalidateRect(pane_, nullptr, TRUE);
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
