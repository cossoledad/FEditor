#include "markdown_pdf.h"
#include "markdown_preview.h"
#include "diagram_channel.h"

#include <fstream>
#include <cstring>
#include <algorithm>
#include <iostream>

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

int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && std::wstring_view(argv[1]).starts_with(diagrams::hostFlag))
        return diagrams::RunHost(argv[1]);
    namespace fs = std::filesystem;
    const bool live = argc == 3;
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
    auto result = WriteMarkdownPdf(path, source, style);
    std::cerr << "PDF result " << static_cast<int>(result) << "\n";
    if (!live && result == PdfResult::unavailable)
        return 0;
    CHECK(result == PdfResult::written && fs::file_size(path) > 100);
    if (!live) {
        const auto before = SnapshotFile(path);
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
    }
    return 0;
}
