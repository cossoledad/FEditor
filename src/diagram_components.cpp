#include "diagram_components.h"

#include <windows.h>
#include <algorithm>
#include <fstream>

namespace diagrams {
using namespace formatter;
namespace {
bool Regular(const Path& path, bool directory = false) {
    const auto flags = GetFileAttributesW(path.c_str());
    return flags != INVALID_FILE_ATTRIBUTES && !(flags & FILE_ATTRIBUTE_REPARSE_POINT) &&
           bool(flags & FILE_ATTRIBUTE_DIRECTORY) == directory;
}

const Package runtime{
    L"WebView2", L"Markdown · WebView2 (x64)", "159.0.4402.78",
    {L"https://msedge.sf.dl.delivery.mp.microsoft.com/filestreamingservice/files/bedba21e-005c-4139-81c2-3d01146d4940/Microsoft.WebView2.FixedVersionRuntime.159.0.4402.78.x64.cab",
     "d54077f554cd2c9091184320396a4264dc21507c21c5985b487287ab9840682a", 437108272,
     L"Microsoft.WebView2.FixedVersionRuntime.159.0.4402.78.x64"},
    {{L"", "480db2225ed98d5969e3a26f90dfb06c5954bfbda980fe789bbdb4b99b428ee5", 4796744, L"msedgewebview2.exe"}}
};

// Match the exact list of relative names and lengths in Microsoft's pinned
// CAB before moving an entire directory. Refuse to remove extra user files.
bool RuntimeLayout(const Path& dir, const Scratch& scratch) {
    std::vector<std::string> names;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(dir)) {
        const auto flags = GetFileAttributesW(entry.path().c_str());
        if (names.size() >= 274 || flags == INVALID_FILE_ATTRIBUTES || (flags & FILE_ATTRIBUTE_REPARSE_POINT))
            return false;
        names.push_back(entry.path().lexically_relative(dir).generic_string() + ":" +
                        std::to_string(entry.is_directory() ? 0 : entry.file_size()) + "\n");
    }
    std::ranges::sort(names);
    const auto manifest = scratch.path / L"layout";
    std::ofstream output(manifest, std::ios::binary);
    for (const auto& name : names)
        output << name;
    output.close();
    return output && VerifyFile(manifest, {L"", "36614b06578f874c0211c5f2c740bd34af3152f47a046bc156c98f73fc65c97b",
                                           9214, L""}, {});
}

const Package mermaid{
    L"Mermaid", L"Markdown · Mermaid", "13.0.0",
    {L"https://registry.npmjs.org/mermaid/-/mermaid-13.0.0.tgz",
     "b53f1c4cf2da9c6c17fc1f09c47e5468a53df95b946bf971de53fcd675e0400f", 4996405,
     L"package/dist/mermaid.min.js package/LICENSE package/THIRD_PARTY_NOTICES"},
    {{L"", "bf855332d909c8a5ec994c173e012110dea009ff1fc5d562cd736a76d4971bc5", 2661855, L"mermaid.min.js"}}
};
const Package plant{
    L"PlantUML", L"Markdown · PlantUML / Graphviz", "1.2026.10",
    {L"https://registry.npmjs.org/@plantuml/core/-/core-1.2026.10.tgz",
     "00e3d2849d443dd77d6ca9bdf8aedc63bd26ff86025972b617cb96f4678655ca", 3915590,
     L"package/plantuml.js package/viz-global.js package/LICENSE"},
    {{L"", "c6664799aaa464319b5e1070a69850b93a7ea23ee41a23e920a8f2086e7da21c", 3238458, L"plantuml.js"},
     {L"", "fc6ca2de83dd4e3fca967d5214122777890a5cd1ab101115a1f716fc84e6dc5e", 1445436, L"viz-global.js"}}
};
}

const Package& Runtime() { return runtime; }
const Package& Library(Kind kind) { return kind == Kind::mermaid ? mermaid : plant; }

Path Package::Directory() const {
    auto root = PortableToolRoot();
    return root.empty() ? root : root / folder;
}

bool Installed(Kind kind) {
    const auto& package = Library(kind);
    const auto path = package.Directory();
    return !path.empty() && Regular(path, true) && std::ranges::all_of(package.scripts,
        [&](const Asset& script) { return Regular(path / script.member); });
}

// Only manage complete, pinned packages. Never replace a user's directory.
std::string Package::Version() const try {
    const auto dir = Directory();
    if (dir.empty() || !std::filesystem::exists(dir))
        return {};
    if (!Regular(dir, true))
        return "?";
    if (std::ranges::none_of(scripts, [&](const Asset& file) { return std::filesystem::exists(dir / file.member); }))
        return {};
    for (const auto& script : scripts)
        if (!Regular(dir / script.member) || !VerifyFile(dir / script.member, script, {}))
            return "?";
    return version;
} catch (...) {
    return "?";
}

Result Package::Change(bool install, std::atomic<unsigned>& progress, std::stop_token stop) const try {
    if (stop.stop_requested())
        return Result::cancelled;
    Scratch scratch;
    const auto dir = Directory();
    const auto ready = scratch.path / (this == &runtime ? archive.member : L"ready");
    if (install) {
        auto result = FetchPackage(scratch, archive, archive.member, progress, stop);
        if (result != Result::complete)
            return result;
        if (this == &runtime) {
            if (!RuntimeLayout(ready, scratch) || !VerifyFile(ready / scripts[0].member, scripts[0], stop))
                return stop.stop_requested() ? Result::cancelled : Result::checksum;
            if (PrepareWebViewRuntime(scratch, ready, stop) != Result::complete)
                return stop.stop_requested() ? Result::cancelled : Result::unpack;
        } else {
            std::filesystem::create_directory(ready);
            const auto source = scratch.path / L"package";
            for (const auto& script : scripts) {
                const auto file = source / (this == &mermaid ? L"dist" : L"") / script.member;
                if (!Regular(file) || !VerifyFile(file, script, stop))
                    return stop.stop_requested() ? Result::cancelled : Result::checksum;
                std::filesystem::rename(file, ready / script.member);
            }
            std::filesystem::rename(source / L"LICENSE", ready / L"LICENSE");
            if (this == &mermaid)
                std::filesystem::rename(source / L"THIRD_PARTY_NOTICES", ready / L"THIRD_PARTY_NOTICES");
        }
    }
    if (dir.empty())
        return Result::storage;
    const auto lock = dir.parent_path() / L"install.lock";
    struct Guard {
        HANDLE handle;
        ~Guard() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
    } guard{CreateFileW(lock.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_FLAG_DELETE_ON_CLOSE, nullptr)};
    if (guard.handle == INVALID_HANDLE_VALUE)
        return Result::storage;
    const auto current = Version();
    if (stop.stop_requested())
        return Result::cancelled;
    if (current == "?")
        return Result::storage;
    if (current.empty()) {
        if (!install || MoveFileW(ready.c_str(), dir.c_str()))
            return Result::complete;
        if (this == &runtime || !Regular(dir, true))
            return Result::storage;
    }
    const auto backup = scratch.path / L"backup";
    if (this == &runtime) {
        if (!RuntimeLayout(dir, scratch) || !MoveFileW(dir.c_str(), backup.c_str()))
            return Result::storage;
        if (!install || MoveFileW(ready.c_str(), dir.c_str()))
            return Result::complete;
        if (!MoveFileW(backup.c_str(), dir.c_str()))
            scratch.path.clear(); // preserve backup if the directory was occupied during rollback
        return Result::storage;
    }
    std::vector<Path> paths{L"LICENSE"};
    if (this == &mermaid)
        paths.push_back(L"THIRD_PARTY_NOTICES");
    for (const auto& script : scripts)
        paths.push_back(script.member);
    if (current.empty() && std::ranges::any_of(paths, [&](const Path& file) {
            return std::filesystem::exists(dir / file);
        }))
        return Result::storage;
    std::filesystem::create_directory(backup);
    // Keep unrelated files, even when removing the last managed script.
    std::size_t moved = 0, added = 0;
    for (; moved < paths.size(); ++moved) {
        const auto file = dir / paths[moved];
        if (GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES &&
            (!Regular(file) || !MoveFileW(file.c_str(), (backup / paths[moved]).c_str())))
            break;
    }
    if (moved == paths.size()) {
        if (!install) {
            RemoveDirectoryW(dir.c_str());
            return Result::complete;
        }
        for (; added < paths.size(); ++added)
            if (!MoveFileW((ready / paths[added]).c_str(), (dir / paths[added]).c_str()))
                break;
        if (added == paths.size())
            return Result::complete;
    }
    while (added)
        DeleteFileW((dir / paths[--added]).c_str());
    bool restored = true;
    while (moved) {
        const auto& name = paths[--moved];
        const auto file = backup / name;
        if (GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES && !MoveFileW(file.c_str(), (dir / name).c_str()))
            restored = false;
    }
    if (!restored)
        scratch.path.clear();
    return Result::storage;
} catch (...) {
    return Result::storage;
}
}
