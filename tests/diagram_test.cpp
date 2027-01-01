#include "diagram_engine.h"
#include "diagram_channel.h"
#include "component_manager.h"
#include "markdown_render.h"

#include <iostream>
#include <fstream>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "Failed at " << __LINE__ << ": " #expr "\n"; return 1; } } while (false)
int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && std::wstring_view(argv[1]).starts_with(diagrams::hostFlag))
        return diagrams::RunHost(argv[1]);
    using namespace diagrams;
    CHECK(Language("mermaid") == Kind::mermaid && Language("PlantUML") == Kind::plantuml);
    CHECK(Language("dot") == Kind::dot && Language("cpp") == Kind::none);
    CHECK(!Allowed(Kind::mermaid, "%%{init: {}}%%\ngraph TD"));
    CHECK(!Allowed(Kind::plantuml, "@startuml\n !include test\n@enduml"));
    CHECK(!Allowed(Kind::dot, std::string(33000, 'x')));
    CHECK(Allowed(Kind::plantuml, "Alice -> Bob : Hello!"));
    auto entries = components::Catalog();
    const auto first = entries.size() - 3;
    std::atomic<unsigned> bytes{};
    std::stop_source cancel;
    cancel.request_stop();
    for (auto i : {first,first+1}) {
        auto& entry = entries[i];
        CHECK(!entry.Bundled() && entry.bytes > 0);
        CHECK(entry.install(bytes, cancel.get_token()) == formatter::Result::cancelled);
        if (argc == 2 && std::wstring_view(argv[1]) == L"--download") {
            CHECK(entry.installed.number.empty());
            auto result = entry.install(bytes, {});
            std::cout << "Install " << i << " " << int(result) << " " << bytes << std::endl;
            CHECK(result == formatter::Result::complete && bytes == entry.bytes);
            entry.refresh(entry);
            CHECK(entry.installed.number == entry.available.number);
        }
    }
    const std::string single = "~~~mermaid\nflowchart LR\n A[开始] --> B[结束]\n~~~\n\n";
    const auto sample = single + single + "~~~puml\nAlice -> Bob: Hi\n~~~\n\n"
        "~~~dot\ndigraph G { A -> B }\n~~~\n\n[after](https://example.org)";
    MarkdownStyle style{L"Segoe UI", L"Consolas"};
    CHECK(RenderMarkdown(sample, style).diagrams.empty());
    style.enhanced = true;
    const auto page = RenderMarkdown(sample, style);
    CHECK(page.rtf.find("flowchart") != std::string::npos);
    CHECK(page.links.size() == 1 && page.Link(page.links[0].first) == "https://example.org");
    if (!Installed(Kind::mermaid))
        CHECK(page.rtf.find("Install in Help") != std::string::npos);
    style.highContrast = true;
    CHECK(RenderMarkdown(sample, style).diagrams.empty());
    style.highContrast = false;
    style.clippedEnd = true;
    CHECK(RenderMarkdown("~~~mermaid\nflowchart LR\nA-->B", style).diagrams.empty());
    style.clippedEnd = false;
    style.prefix = 12;
    CHECK(RenderMarkdown(single, style).diagrams.empty());
    style.prefix = 0;
    CHECK(RenderMarkdown("~~~plantuml\n!include external\n~~~", style).diagrams.empty());
    CHECK(RenderMarkdown("~~~mermaid\n" + std::string(33000, 'a') + "\n~~~", style).diagrams.empty());
    if (argc == 1) return 0;
    if (std::wstring_view(argv[1]) == L"--runtime") {
        auto& runtime = entries.back();
        CHECK(runtime.installed.number.empty());
        const auto result = runtime.install(bytes, {});
        std::cout << "Runtime status " << int(result) << ", bytes " << bytes << std::endl;
        CHECK(result == formatter::Result::complete && bytes == runtime.bytes);
        runtime.refresh(runtime);
        CHECK(runtime.installed.number == runtime.available.number);
    }
    CHECK(Installed(Kind::mermaid) && Installed(Kind::plantuml));
    CHECK(page.diagrams.size() == 3); // duplicate Mermaid fence is shared
    auto batch = Submit(page.diagrams, {}).get();
    for (const auto& item : batch) {
        std::cout << "Diagram " << int(item.kind) << ", status " << int(item.status)
                  << ", bytes " << (item.png ? item.png->size() : 0) << std::endl;
        CHECK(item.status == Status::ready && item.png && item.png->size() > 500);
    }
    style.cache = std::make_shared<Batch>(std::move(batch));
    const auto ready = RenderMarkdown(sample, style);
    CHECK(ready.rtf.find("\\dibitmap0") != std::string::npos && ready.rtf.find("flowchart") == std::string::npos);
    CHECK(ready.diagrams.size() == 3 && ready.diagrams[0].png == style.cache->front().png);
    CHECK(ready.links.size() == 1 && ready.Link(ready.links[0].first) == "https://example.org");
    const auto changed = RenderMarkdown("~~~mermaid\ngraph LR\n X-->Y\n~~~\n\n" + sample, style);
    CHECK(changed.diagrams.size() == 4 && changed.diagrams.front().status == Status::pending);
    const auto errors = Submit({{Kind::mermaid, "not a diagram"}, {Kind::mermaid, "sequenceDiagram\n A->>B: Test"}}, {}).get();
    CHECK(errors.front().status == Status::invalid && errors.back().status == Status::ready);
    CHECK(Submit({{Kind::plantuml, "!include test"}}, {}).get().front().status == Status::invalid);
    ReleaseIdle();
    if (std::wstring_view(argv[1]) == L"--download") {
        for (auto i : {first, first + 1}) {
            auto& entry = entries[i];
            const auto folder = Library(i == first ? Kind::mermaid : Kind::plantuml).Directory();
            const auto note = folder / "user.txt";
            CHECK(!std::filesystem::exists(note));
            std::ofstream(note) << "Keep";
            CHECK(entry.remove() == formatter::Result::complete && std::filesystem::exists(note));
            entry.refresh(entry);
            CHECK(entry.installed.number.empty());
            std::filesystem::remove(note);
            std::filesystem::remove(folder);
        }
    }
}
