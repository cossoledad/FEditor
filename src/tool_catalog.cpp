#include "formatter_tools.h"

#include <windows.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace formatter {
namespace {
using namespace winrt::Windows::Data::Json;

void Require(bool condition) {
    if (!condition)
        throw std::runtime_error("Invalid formatter release metadata");
}

std::string Digest(std::string hash) {
    Require(hash.size() == 64 && hash.find_first_not_of("0123456789abcdef") == hash.npos);
    return hash;
}

unsigned Size(const JsonObject& item) {
    const double bytes = item.GetNamedNumber(L"size");
    Require(bytes > 0 && bytes <= 256 * 1024 * 1024 && std::floor(bytes) == bytes);
    return static_cast<unsigned>(bytes);
}

// Only version numbers, sizes and digests come from the network. Build all
// command arguments and archive members from fixed names and validated numbers.
Tool GitHub(Tool tool, std::string_view body) {
    // Keep the factory local to this short-lived worker apartment.
    const auto factory = winrt::get_activation_factory<IJsonObjectStatics>(winrt::name_of<JsonObject>());
    const auto release = factory.Parse(winrt::to_hstring(body));
    Require(!release.GetNamedBoolean(L"draft") && !release.GetNamedBoolean(L"prerelease"));
    const auto tag = winrt::to_string(release.GetNamedString(L"tag_name"));
    const bool shell = tool.executable == std::wstring_view(L"shfmt.exe");
    if (shell)
        Require(tag.starts_with('v'));
    tool.version = tag.substr(shell ? 1 : 0);
    Require(IsVersion(tool.version));
    const auto file = shell ? "shfmt_" + tag + "_windows_amd64.exe" : "ruff-x86_64-pc-windows-msvc.zip";
    const auto url = std::string("https://github.com/") + (shell ? "mvdan/sh" : "astral-sh/ruff") +
                     "/releases/download/" + tag + "/" + file;
    for (const auto& asset : release.GetNamedArray(L"assets")) {
        const auto item = asset.GetObject();
        if (winrt::to_string(item.GetNamedString(L"name")) != file)
            continue;
        const auto hash = winrt::to_string(item.GetNamedString(L"digest"));
        Require(hash.starts_with("sha256:"));
        tool.assets = {{std::wstring(url.begin(), url.end()), Digest(hash.substr(7)), Size(item),
                        shell ? L"" : L"ruff.exe"}};
        return tool;
    }
    throw std::runtime_error("Missing Windows asset");
}

Tool Go(Tool tool, std::string_view body) {
    const auto factory = winrt::get_activation_factory<IJsonArrayStatics>(winrt::name_of<JsonArray>());
    for (const auto& entry : factory.Parse(winrt::to_hstring(body))) {
        const auto release = entry.GetObject();
        if (!release.GetNamedBoolean(L"stable"))
            continue;
        const auto tag = winrt::to_string(release.GetNamedString(L"version"));
        Require(tag.starts_with("go") && IsVersion(tag.substr(2)));
        const auto file = tag + ".windows-amd64.zip";
        for (const auto& asset : release.GetNamedArray(L"files")) {
            const auto item = asset.GetObject();
            if (winrt::to_string(item.GetNamedString(L"filename")) != file)
                continue;
            tool.version = tag.substr(2);
            tool.assets = {{L"https://dl.google.com/go/" + std::wstring(file.begin(), file.end()),
                            Digest(winrt::to_string(item.GetNamedString(L"sha256"))), Size(item), L"go/bin/gofmt.exe"}};
            return tool;
        }
    }
    throw std::runtime_error("Missing Go release");
}

std::string Field(std::string_view section, std::string_view prefix) {
    const auto at = section.find(prefix);
    Require(at != section.npos);
    section.remove_prefix(at + prefix.size());
    const auto end = section.find('"');
    Require(end < 256);
    return std::string(section.substr(0, end));
}

Tool Rust(Tool tool, std::string_view body) {
    auto date = Field(body, "\ndate = \"");
    Require(date.size() == 10 && date[4] == '-' && date[7] == '-' &&
            date.find_first_not_of("0123456789-") == date.npos);
    const auto at = body.find("\n[pkg.rustfmt-preview]");
    Require(at != body.npos);
    const auto preview = body.substr(at + 1);
    tool.component = Field(preview.substr(0, preview.find("\n[")), "\nversion = \"");
    Require(IsVersion(tool.component));
    tool.assets.clear();
    for (const bool compiler : {true, false}) {
        const std::string package = compiler ? "rustc" : "rustfmt-preview";
        const auto header = "\n[pkg." + package + ".target.x86_64-pc-windows-msvc]";
        const auto start = body.find(header);
        Require(start != body.npos);
        auto section = body.substr(start + header.size());
        section = section.substr(0, section.find("\n["));
        const std::string prefix = compiler ? "rustc-" : "rustfmt-";
        const std::string suffix = "-x86_64-pc-windows-msvc";
        const auto url = Field(section, "\nurl = \"");
        const auto base = "https://static.rust-lang.org/dist/" + date + "/" + prefix;
        Require(url.starts_with(base) && url.ends_with(suffix + ".tar.gz"));
        auto version = url.substr(base.size(), url.size() - base.size() - suffix.size() - 7);
        Require(IsVersion(version) && (compiler || version == tool.version));
        tool.version = version;
        const auto member = prefix + version + suffix + "/" + package + "/bin/" +
                            (compiler ? "rustc_driver-*.dll" : "rustfmt.exe");
        // The Rust channel manifest supplies SHA-256 but no compressed length.
        tool.assets.push_back({std::wstring(url.begin(), url.end()), Digest(Field(section, "\nhash = \"")),
                               0, std::wstring(member.begin(), member.end())});
    }
    return tool;
}
}

const wchar_t* ReleaseFeed(const Tool& tool) {
    const std::wstring_view name(tool.executable);
    if (name == L"ruff.exe")
        return L"https://api.github.com/repos/astral-sh/ruff/releases/latest";
    if (name == L"shfmt.exe")
        return L"https://api.github.com/repos/mvdan/sh/releases/latest";
    if (name == L"gofmt.exe")
        return L"https://go.dev/dl/?mode=json";
    return L"https://static.rust-lang.org/dist/channel-rust-stable.toml";
}

bool ParseRelease(Tool& tool, std::string_view body) try {
    const std::wstring_view name(tool.executable);
    struct Apartment {
        Apartment() { winrt::init_apartment(); }
        ~Apartment() { winrt::uninit_apartment(); }
    } apartment;
    const auto release = name == L"gofmt.exe" ? Go(tool, body) :
                         name == L"rustfmt.exe" ? Rust(tool, body) : GitHub(tool, body);
    if (Newer(release.version, tool.version))
        tool = release;
    return true;
} catch (...) {
    return false;
}
}
