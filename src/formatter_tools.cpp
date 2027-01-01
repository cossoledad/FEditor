#include "formatter_tools.h"
#include "portable.h"

#include <objbase.h>
#include <array>
#include <charconv>
#include <fstream>
#include <stdexcept>

namespace formatter {
namespace {
// Windows x64 upstream release assets. Keep the rustc driver and rustfmt in lockstep.
// List dependencies before the executable, which is published last.
const Asset ruff[]{
    {L"https://github.com/astral-sh/ruff/releases/download/0.17.8/ruff-x86_64-pc-windows-msvc.zip",
     "ed862f3aa59beac013c20006dc283b2b8db9ffe2eae04d2fbe36e2ada9c2bed0", 10436119, L"ruff.exe"}
};
const Asset shfmt[]{
    {L"https://github.com/mvdan/sh/releases/download/v3.15.0/shfmt_v3.15.0_windows_amd64.exe",
     "78a8d36b2e43fb791f47e34a8185f0252da0111dba89f86bc66482d0815859a5", 3917824, L""}
};
const Asset gofmt[]{
    {L"https://dl.google.com/go/go1.27.5.windows-amd64.zip",
     "d32fac0b088b92c35df5c230fd5e8a71f3b68c5196c5c53dd349cbcb989e1847", 79174232, L"go/bin/gofmt.exe"}
};
const Asset rustfmt[]{
    {L"https://static.rust-lang.org/dist/2026-12-24/rustc-1.101.0-x86_64-pc-windows-msvc.tar.gz",
     "9531527060ef4ac0af7a7e72555f82b697be75ccb0930876adf3bdbfcd5745aa", 138142437,
     L"rustc-1.101.0-x86_64-pc-windows-msvc/rustc/bin/rustc_driver-b695d68a1764dd57.dll"},
    {L"https://static.rust-lang.org/dist/2026-12-24/rustfmt-1.101.0-x86_64-pc-windows-msvc.tar.gz",
     "5fdc6f91fa5b5a113bc846bb42ee8be958dcfcc57bf14f8615560ba1c046e0d9", 4154849,
     L"rustfmt-1.101.0-x86_64-pc-windows-msvc/rustfmt-preview/bin/rustfmt.exe"}
};
const Tool tools[]{
    {L"Python · Ruff", L"ruff.exe", {std::begin(ruff), std::end(ruff)}, "0.17.8"},
    {L"Shell · shfmt", L"shfmt.exe", {std::begin(shfmt), std::end(shfmt)}, "3.15.0"},
    {L"Go · gofmt", L"gofmt.exe", {std::begin(gofmt), std::end(gofmt)}, "1.27.5"},
    {L"Rust · rustfmt", L"rustfmt.exe", {std::begin(rustfmt), std::end(rustfmt)}, "1.101.0", "1.12.0"}
};

bool LocalEntry(const Path& path, bool directory) {
    const auto attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
           bool(attributes & FILE_ATTRIBUTE_DIRECTORY) == directory;
}

Path ToolRoot(bool create) {
    const auto data = PortableDataDirectory();
    if (data.empty())
        return {};
    if (create)
        CreateDirectoryW(data.c_str(), nullptr);
    if (!LocalEntry(data, true))
        return {};
    const auto path = data / L"Tools";
    if (create)
        CreateDirectoryW(path.c_str(), nullptr);
    if (!LocalEntry(path, true))
        return {};
    return path;
}
}

Path PortableToolRoot() { return ToolRoot(false); }

std::span<const Tool> Tools() { return tools; }

unsigned Tool::DownloadBytes() const {
    unsigned bytes = 0;
    for (const auto& asset : assets)
        bytes += asset.bytes;
    return bytes;
}

Path Tool::Directory() const {
    const auto root = ToolRoot(false);
    return root.empty() ? Path{} : root / Path(executable).stem();
}

bool IsDriver(std::wstring_view name) {
    if (!name.starts_with(L"rustc_driver-") || !name.ends_with(L".dll"))
        return false;
    const auto id = name.substr(13, name.size() - 17);
    return id.size() == 16 && id.find_first_not_of(L"0123456789abcdef") == id.npos;
}

Path Tool::Installed() const {
    const auto folder = Directory();
    if (folder.empty() || !LocalEntry(folder, true) || !LocalEntry(folder / executable, false))
        return {};
    if (assets.size() > 1) {
        // Rust ships a different versioned driver with each toolchain.
        auto driver = assets.front().FileName(executable);
        if (LocalEntry(folder / L"FEditor.version", false)) {
            std::error_code ec;
            if (std::filesystem::file_size(folder / L"FEditor.version", ec) > 256 || ec)
                return {};
            std::ifstream record(folder / L"FEditor.version");
            std::string release, digest, name;
            if (!(record >> release >> digest >> name) || !IsDriver(std::wstring(name.begin(), name.end())))
                return {};
            driver = name;
        }
        if (!LocalEntry(folder / driver, false))
            return {};
    }
    return folder / executable;
}

namespace {
using Version = std::array<unsigned, 3>;
Version ParseVersion(std::string_view text) {
    Version version{};
    for (unsigned i = 0; i < 3; ++i) {
        auto end = text.find('.');
        const auto part = text.substr(0, end);
        if (part.empty() || part.size() > 6 || (part.size() > 1 && part.front() == '0') ||
            part.find_first_not_of("0123456789") != part.npos)
            return {};
        std::from_chars(part.data(), part.data() + part.size(), version[i]);
        if (end == text.npos)
            return i ? version : Version{};
        text.remove_prefix(end + 1);
    }
    return {};
}
}

bool IsVersion(std::string_view version) { return ParseVersion(version) != Version{}; }

bool Newer(std::string_view candidate, std::string_view current) {
    return ParseVersion(candidate) > ParseVersion(current);
}

Path InstalledTool(std::wstring_view name) {
    for (const auto& tool : tools)
        if (name == tool.executable)
            return tool.Installed();
    return {};
}

Scratch::Scratch() {
    const auto root = ToolRoot(true);
    GUID id{};
    wchar_t name[40]{};
    if (root.empty() || FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, std::size(name)))
        throw std::runtime_error("Portable tool directory unavailable");
    path = root / name;
    if (!CreateDirectoryW(path.c_str(), nullptr))
        throw std::runtime_error("Cannot create tool workspace");
}

Scratch::~Scratch() {
    if (path.empty())
        return;
    std::error_code error;
    // A process may have just exited while Windows is still releasing its
    // last file handles. Retry only this instance's private directory.
    for (DWORD delay : {0u, 15u, 45u, 90u}) {
        if (delay)
            Sleep(delay);
        std::filesystem::remove_all(path, error);
        if (!error || (error.value() != ERROR_SHARING_VIOLATION && error.value() != ERROR_ACCESS_DENIED &&
                       error.value() != ERROR_DIR_NOT_EMPTY))
            break;
    }
}

// A private Unicode environment block. No inherited user caches, toolchain
// overrides or PATH, and no changes to the editor or the user's environment.
std::wstring Scratch::Environment() const {
    wchar_t windows[MAX_PATH]{};
    const auto count = GetWindowsDirectoryW(windows, MAX_PATH);
    if (!count || count >= MAX_PATH)
        throw std::runtime_error("Windows directory unavailable");
    std::wstring block;
    for (const std::wstring_view key : {L"APPDATA", L"HOME", L"LOCALAPPDATA", L"SystemRoot", L"TEMP", L"TMP",
                           L"USERPROFILE", L"WINDIR", L"XDG_CACHE_HOME", L"XDG_CONFIG_HOME"}) {
        block += key;
        block += L'=';
        block += (key == L"SystemRoot" || key == L"WINDIR") ?
            windows : path.c_str();
        block += L'\0';
    }
    return block; // c_str() supplies the second terminator.
}
}
