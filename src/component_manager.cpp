#include "component_manager.h"

#include <memory>

namespace components {
namespace {
Version Label(const std::string& number, const std::string& component = {}) {
    std::wstring text(number.begin(), number.end());
    if (!component.empty())
        text = std::wstring(component.begin(), component.end()) + L" (Rust " + text + L")";
    return {number, std::move(text)};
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
    entries.reserve(2 + formatter::Tools().size());
    entries.push_back({L"Markdown · MD4C", Label(MD4C_VERSION)});
    entries.push_back({L"clang-format", Label(CLANG_FORMAT_VERSION)});
    for (const auto& tool : formatter::Tools())
        entries.push_back(Formatter(tool));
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
