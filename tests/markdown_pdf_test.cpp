#include "markdown_pdf.h"
#include "markdown_preview.h"
#include "diagram_channel.h"

#include <fstream>
#include <cstring>
#include <algorithm>
#include <iostream>
#include <thread>
#include <future>

#define CHECK(test) do { if (!(test)) { std::cerr << "Line " << __LINE__ << ": " #test "\n"; return 1; } } while (0)

TextSource Source(std::string_view text) {
    return {text.size(), [text](std::size_t pos, std::span<char> data) {
        if (pos + data.size() > text.size() || data.size() > 128 * 1024)
            return false;
        std::memcpy(data.data(), text.data() + pos, data.size());
        return true;
    }};
}

int Sections() {
    std::string text(128 * 1024 - 1, 'a');
    text += "\r\n\r\n~~~mermaid\r\n";
    text += std::string(128 * 1024 - 32, 'b');
    text += "\r\n\r\nC --> D\r\n~~~\r\n\r\n";
    for (int i = 0; i < 1000; ++i)
        text += "![a](x.png)\n\n![图](y.png)\n\n";
    text += "末尾";
    int parts = 0, diagrams = 0;
    std::string rejoined;
    const auto result = StreamMarkdownSections(Source(text), {}, [&](std::string_view part) {
        if (part.find("~~~mermaid") != part.npos) {
            if (part.find("C --> D\r\n~~~") == part.npos)
                return PdfResult::failed;
            ++diagrams;
        }
        ++parts;
        rejoined += part;
        return PdfResult::written;
    });
    CHECK(result == PdfResult::written && diagrams == 1 && parts >= 1000);
    rejoined.erase(std::remove(rejoined.begin(), rejoined.end(), '\r'), rejoined.end());
    CHECK(rejoined.starts_with(std::string(128 * 1024 - 1, 'a') + "\n\n~~~mermaid\n"));
    CHECK(rejoined.ends_with("![图](y.png)\n\n末尾"));
    CHECK(std::count(rejoined.begin(), rejoined.end(), '!') == 2000);
    auto complete = [](auto) { return PdfResult::written; };
    CHECK(StreamMarkdownSections(Source(std::string(524289, 'a')), {}, complete) == PdfResult::tooLarge);
    CHECK(StreamMarkdownSections({1, [](auto, auto) { return false; }}, {}, complete) == PdfResult::failed);
    std::stop_source stop;
    CHECK(StreamMarkdownSections(Source(text), stop.get_token(), [&](auto) {
        stop.request_stop();
        return PdfResult::written;
    }) == PdfResult::cancelled);
    return 0;
}

// Cancel while the WebView2 environment is creating its profile, before
// the controller can report a browser PID. Keep an unrelated workspace live.
int CancelStartup() {
    namespace fs = std::filesystem;
    formatter::Scratch other;
    const auto marker = other.path / "keep";
    std::ofstream(marker) << "other job";
    fs::path path;
    {
        formatter::Scratch scratch;
        path = scratch.path;
        std::ofstream(path / "print.html") << R"(<script src="/bridge.js"></script><body data-print>Test)";
        std::stop_source cancel;
        std::jthread observer([&](std::stop_token stop) {
            const auto profile = path / L"WebView";
            std::error_code error;
            while (!stop.stop_requested()) {
                if (fs::exists(profile, error)) {
                    cancel.request_stop();
                    return;
                }
                Sleep(1);
            }
        });
        const auto status = diagrams::PrintHtml(scratch, 1670, 2140, cancel.get_token());
        observer.request_stop();
        observer.join();
        CHECK(cancel.stop_requested());
        CHECK(status != diagrams::PrintStatus::complete);
    }
    CHECK(!fs::exists(path));
    Sleep(150);
    CHECK(!fs::exists(path) && fs::exists(marker));
    return 0;
}

// A slow active renderer must not block cancellation of a queued export.
int CancelQueued() {
    using namespace std::chrono_literals;
    formatter::Scratch active, queued;
    // No bridge, so this page cannot report ready before cancellation.
    std::ofstream(active.path / "print.html") << "<body>Waiting";
    std::stop_source first, second;
    auto run = [&](const formatter::Scratch& dir, std::stop_token token) {
        return diagrams::PrintHtml(dir, 1670, 2140, token);
    };
    auto running = std::async(std::launch::async, run, std::cref(active), first.get_token());
    const auto deadline = GetTickCount64() + 10000;
    while (!std::filesystem::exists(active.path / L"WebView")) {
        if (running.wait_for(5ms) == std::future_status::ready || GetTickCount64() >= deadline) {
            first.request_stop();
            return 1;
        }
    }
    auto pending = std::async(std::launch::async, run, std::cref(queued), second.get_token());
    const bool waiting = pending.wait_for(50ms) == std::future_status::timeout;
    second.request_stop();
    const bool cancelled = pending.wait_for(2s) == std::future_status::ready;
    first.request_stop();
    running.get();
    CHECK(waiting && cancelled && pending.get() != diagrams::PrintStatus::complete);
    CHECK(std::filesystem::is_empty(queued.path));
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && std::wstring_view(argv[1]).starts_with(diagrams::hostFlag))
        return diagrams::RunHost(argv[1]);
    namespace fs = std::filesystem;
    const bool live = argc >= 3;
    CHECK(!Sections());
    const auto path = live ? fs::absolute(argv[2]) :
        fs::current_path() / (L"markdown-" + std::to_wstring(GetCurrentProcessId()) + L".pdf");
    std::string text = "# FEditor\n\nHello 中文\n\n## Table\n\n| A | B |\n|---|---|\n|123|456|\n\n";
    if (!live) {
        text += "```cpp\nint main() { return 0; }\n```\n\n";
        for (int i = 0; i < 95; ++i)
            text += "Paragraph " + std::to_string(i) + " 中文段落。\n\n";
    } else {
        std::ifstream in(argv[1], std::ios::binary);
        CHECK(in);
        text.assign(std::istreambuf_iterator<char>(in), {});
    }
    auto style = MarkdownPreviewStyle({}, live ? fs::absolute(argv[1]).parent_path() : fs::current_path(), 0, 96, true);
    const auto source = Source(text);
    auto paper = style;
    paper.pageHeightTwips = 14790;
    if (!live) {
        const auto page = RenderMarkdown(text, paper);
        CHECK(!page.rtf.empty() && !page.fallback && page.anchors.empty());
        CHECK(page.rtf.find("\\trowd") != page.rtf.npos && page.rtf.find("\\cf15") != page.rtf.npos);
        CHECK(RenderMarkdown("![image](missing.png)", paper).fallback);
    }
    std::stop_source cancel;
    cancel.request_stop();
    CHECK(WriteMarkdownPdf(path, source, style, cancel.get_token()) == PdfResult::cancelled);
    PdfLayout layout;
    CHECK(layout.Valid() && layout.Paper() == DMPAPER_A4);
    CHECK((PdfLayout{2159, 2794}.Paper() == DMPAPER_LETTER));
    CHECK((PdfLayout{2970, 4200}.Paper() == DMPAPER_A3));
    CHECK((PdfLayout{1480, 2100}.Paper() == DMPAPER_A5));
    CHECK((PdfLayout{2159, 3556}.Paper() == DMPAPER_LEGAL));
    CHECK((!PdfLayout{1670, 2140}.Paper()));
    CHECK((!PdfLayout{800, 800, 20, 21}.Valid()));
    CHECK((!PdfLayout{800, 800, 0, 0, 6, 10, L"Header"}.Valid()));
    CHECK((!PdfLayout{800, 800, 0, 0, 10, 6, L"", L"", 2}.Valid()));
    if (argc == 4) {
        layout = {1670, 2140, 14, 22, 20, 17, L"FEditor · Page {page}", L"中文页脚", 3};
        if (std::wstring_view(argv[3]) == L"--standard") {
            layout.width = 2100;
            layout.height = 2970;
        }
    }
    auto result = WriteMarkdownPdf(path, source, style, {}, layout);
    std::cerr << "PDF result " << static_cast<int>(result) << "\n";
    if (!live && result == PdfResult::unavailable)
        return 0;
    CHECK((result == PdfResult::written || (!live && result == PdfResult::basic)) && fs::file_size(path) > 100);
    if (!live) {
        auto preset = layout;
        preset.number = 1;
        preset.header = L"中文 {page}";
        preset.footer = L"Footer";
        const auto plain = WriteMarkdownPdf(path, Source("Simple page"), style, {}, preset);
        CHECK(plain == PdfResult::written || plain == PdfResult::unavailable);
        const auto before = SnapshotFile(path);
        preset.bottom = 0;
        CHECK(WriteMarkdownPdf(path, source, style, {}, preset) == PdfResult::failed);
        CHECK(before.Matches(SnapshotFile(path)));
        CHECK(before.status == FileStatus::present);
        CHECK(WriteMarkdownPdf(path, {1, [](auto, auto) { return false; }}, style) == PdfResult::failed);
        CHECK(before.Matches(SnapshotFile(path)));
        std::stop_source stop;
        auto interrupted = source;
        interrupted.read = [&](auto pos, auto bytes) {
            stop.request_stop();
            return source.read(pos, bytes);
        };
        CHECK(WriteMarkdownPdf(path, interrupted, style, stop.get_token()) == PdfResult::cancelled);
        CHECK(before.Matches(SnapshotFile(path)));
        CHECK(WriteMarkdownPdf(path, Source("![image](./missing.png)"), style) == PdfResult::withFallback);
        CHECK(!before.Matches(SnapshotFile(path)));
        const auto conflict = TextSource{source.size, [&](auto pos, auto bytes) {
            std::ofstream(path) << "Changed outside";
            return source.read(pos, bytes);
        }};
        CHECK(WriteMarkdownPdf(path, conflict, style) == PdfResult::failed);
        std::string line;
        CHECK(std::getline(std::ifstream(path), line) && line == "Changed outside");
        fs::remove(path);
        // Exercise custom paper independently of the Windows PDF driver.
        const auto svg = path.parent_path() / (path.stem().wstring() + L".svg");
        std::ofstream(svg) << R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="48"><circle cx="20" cy="20" r="14"/></svg>)";
        const std::string vector = "![local](" + svg.filename().string() + ")\n\n" + text;
        PdfLayout custom{1670, 2140, 14, 22, 20, 17, L"中文 {page}", L"Footer", 3};
        const auto status = WriteMarkdownPdf(path, Source(vector), style, {}, custom);
        fs::remove(svg);
        if (status == PdfResult::runtime)
            return 0;
        CHECK(status == PdfResult::written);
        CHECK(!CancelStartup());
        CHECK(!CancelQueued());
        {
            std::ifstream input(path, std::ios::binary);
            const std::string pdf(std::istreambuf_iterator<char>(input), {});
            const auto box = pdf.find("/MediaBox");
            CHECK(box != pdf.npos && pdf.find("/Subtype /Image") == pdf.npos);
            float width{}, height{};
            CHECK(sscanf_s(pdf.data() + box, "/MediaBox [0 0 %f %f", &width, &height) == 2);
            CHECK(width > 472 && width < 475 && height > 605 && height < 608);
            CHECK(pdf.find("/MediaBox", box + 1) != pdf.npos);
        }
        fs::remove(path);
    }
    return 0;
}
