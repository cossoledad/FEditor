#include "component_manager.h"
#include "diagram_components.h"

#include <memory>

namespace components {
namespace {
Version Label(const std::string& number, const std::string& component = {}) {
    std::wstring text(number.begin(), number.end());
    if (!component.empty())
        text = std::wstring(component.begin(), component.end()) + L" (Rust " + text + L")";
    return {number, std::move(text)};
}

Component DiagramLibrary(const diagrams::Package& pack) {
    Component entry{pack.title};
    entry.pinned = true;
    entry.runtime = &pack == &diagrams::Runtime();
    entry.bytes = pack.archive.bytes;
    entry.available = Label(pack.version);
    entry.refresh = [&pack](Component& value) { value.installed = Label(pack.Version()); };
    entry.check = [](Component& value, std::stop_token stop) {
        if (stop.stop_requested())
            return Result::cancelled;
        value.refresh(value);
        return value.checked = value.installed.number == "?" ? Result::checksum : Result::complete;
    };
    entry.install = [&pack](auto& progress, auto stop) { return pack.Change(true, progress, stop); };
    entry.remove = [&pack] {
        std::atomic<unsigned> progress{};
        return pack.Change(false, progress, {});
    };
    entry.refresh(entry);
    return entry;
}

Component Formatter(const formatter::Tool& source) {
    // Share the verified release description between lookup and installation.
    const auto tool = std::make_shared<formatter::Tool>(source);
    Component entry{source.title};
    entry.refresh = [tool](Component& value) {
        std::string component;
        auto version = InstalledVersion(*tool, &component);
        value.installed = Label(version, component);
        value.available = Label(tool->version, tool->component);
        value.bytes = tool->DownloadBytes();
    };
    entry.check = [tool](Component& value, std::stop_token stop) {
        const auto status = CheckLatest(*tool, stop);
        if (status != Result::cancelled) {
            value.checked = status;
            value.refresh(value);
        }
        return status;
    };
    entry.install = [tool](auto& progress, auto stop) { return Install(*tool, progress, stop); };
    entry.remove = [tool] { return Uninstall(*tool); };
    entry.refresh(entry);
    return entry;
}
}

bool Component::CanUpdate() const {
    return !Bundled() && formatter::IsVersion(installed.number) &&
           formatter::Newer(available.number, installed.number);
}

std::vector<Component> Catalog() {
    std::vector<Component> entries;
    entries.reserve(5 + formatter::Tools().size());
    entries.push_back({L"Markdown · MD4C", Label(MD4C_VERSION)});
    entries.push_back({L"clang-format", Label(CLANG_FORMAT_VERSION)});
    for (const auto& tool : formatter::Tools())
        entries.push_back(Formatter(tool));
    for (auto kind : {diagrams::Kind::mermaid, diagrams::Kind::plantuml})
        entries.push_back(DiagramLibrary(diagrams::Library(kind)));
    entries.push_back(DiagramLibrary(diagrams::Runtime()));
    return entries;
}

std::vector<Component*> Pending(std::vector<Component>& entries) {
    std::vector<Component*> result;
    for (auto& entry : entries)
        if (entry.CanUpdate())
            result.push_back(&entry);
    return result;
}
}
