#include "formatter_tools.h"
#include "portable.h"

#include <objbase.h>
#include <stdexcept>

namespace formatter {
namespace {
// Windows x64 upstream release assets. Keep the rustc driver and rustfmt in lockstep.
// List dependencies before the executable, which is published last.
constexpr Asset ruff[]{
    {L"https://github.com/astral-sh/ruff/releases/download/0.17.8/ruff-x86_64-pc-windows-msvc.zip",
     "ed862f3aa59beac013c20006dc283b2b8db9ffe2eae04d2fbe36e2ada9c2bed0", 10436119, L"ruff.exe"}
};
constexpr Asset shfmt[]{
    {L"https://github.com/mvdan/sh/releases/download/v3.15.0/shfmt_v3.15.0_windows_amd64.exe",
     "78a8d36b2e43fb791f47e34a8185f0252da0111dba89f86bc66482d0815859a5", 3917824, L""}
};
constexpr Asset gofmt[]{
    {L"https://dl.google.com/go/go1.27.5.windows-amd64.zip",
     "d32fac0b088b92c35df5c230fd5e8a71f3b68c5196c5c53dd349cbcb989e1847", 79174232, L"go/bin/gofmt.exe"}
};
constexpr Asset rustfmt[]{
    {L"https://static.rust-lang.org/dist/2026-12-24/rustc-1.101.0-x86_64-pc-windows-msvc.tar.gz",
     "9531527060ef4ac0af7a7e72555f82b697be75ccb0930876adf3bdbfcd5745aa", 138142437,
     L"rustc-1.101.0-x86_64-pc-windows-msvc/rustc/bin/rustc_driver-b695d68a1764dd57.dll"},
    {L"https://static.rust-lang.org/dist/2026-12-24/rustfmt-1.101.0-x86_64-pc-windows-msvc.tar.gz",
     "5fdc6f91fa5b5a113bc846bb42ee8be958dcfcc57bf14f8615560ba1c046e0d9", 4154849,
     L"rustfmt-1.101.0-x86_64-pc-windows-msvc/rustfmt-preview/bin/rustfmt.exe"}
};
constexpr Tool tools[]{
    {L"Python · Ruff 0.17.8", L"ruff.exe", ruff},
    {L"Shell · shfmt 3.15.0", L"shfmt.exe", shfmt},
    {L"Go · gofmt 1.27.5", L"gofmt.exe", gofmt},
    {L"Rust · rustfmt (Rust 1.101.0)", L"rustfmt.exe", rustfmt}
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

Path Tool::Installed() const {
    const auto folder = Directory();
    if (folder.empty() || !LocalEntry(folder, true))
        return {};
    for (const auto& asset : assets) {
        const auto file = folder / asset.FileName(executable);
        if (!LocalEntry(file, false))
            return {};
    }
    return folder / executable;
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
    std::error_code error;
    std::filesystem::remove_all(path, error);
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
