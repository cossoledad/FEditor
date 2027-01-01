#pragma once

#include "formatter_tools.h"

namespace diagrams {
enum class Kind { none, mermaid, plantuml, dot };
struct Package {
    const wchar_t* folder;
    const wchar_t* title;
    const char* version;
    formatter::Asset archive;
    std::vector<formatter::Asset> scripts;

    std::filesystem::path Directory() const;
    std::string Version() const;
    formatter::Result Change(bool install, std::atomic<unsigned>& progress, std::stop_token stop) const;
};

const Package& Runtime();
const Package& Library(Kind kind);
bool Installed(Kind kind);
}
